#include "engine/interface/gpu_shader.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace {

using namespace zigzag;
using namespace std::chrono_literals;

constexpr uint32_t kSize = 8;
constexpr auto kTimeout = 120s;  // a cold shader cache compiles every material shader once

struct Vertex_t {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
};
static_assert(sizeof(Vertex_t) == 32);

// A triangle that covers the whole target (clip space, the view and object blocks are identity).
constexpr std::array<Vertex_t, 3> kTriangle{{{{-1.0f, -1.0f, 0.5f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}},
                                             {{3.0f, -1.0f, 0.5f}, {0.0f, 0.0f, 1.0f}, {2.0f, 1.0f}},
                                             {{-1.0f, 3.0f, 0.5f}, {0.0f, 0.0f, 1.0f}, {0.0f, -1.0f}}}};

GpuVertexLayout_t meshLayout() {
    GpuVertexLayout_t layout{.bufferCount = 1, .attributeCount = 3};
    layout.buffers[0] = {.stride = 32};
    layout.attributes[0] = {.location = 0, .format = EGpuVertexFormat::kFloat3, .offset = 0};
    layout.attributes[1] = {.location = 1, .format = EGpuVertexFormat::kFloat3, .offset = 12};
    layout.attributes[2] = {.location = 2, .format = EGpuVertexFormat::kFloat2, .offset = 24};
    return layout;
}

GpuVertexLayout_t skinnedLayout() {
    GpuVertexLayout_t layout = meshLayout();
    layout.buffers[0].stride = 52;
    layout.attributeCount = 5;
    layout.attributes[3] = {.location = 3, .format = EGpuVertexFormat::kUByte4Norm, .offset = 32};
    layout.attributes[4] = {.location = 4, .format = EGpuVertexFormat::kFloat4, .offset = 36};
    return layout;
}

using Pixel_t = std::array<int, 4>;

void expectNear(const Pixel_t& pixel, const Pixel_t& expected) {
    for (std::size_t i = 0; i < 4; ++i) {
        EXPECT_NEAR(pixel[i], expected[i], 3) << "channel " << i;
    }
}

// graphics (off-screen) + shadercompiler + shaders + materials, a colour pass into an 8x8 RGBA8 target.
class Materials : public testing::Test {
protected:
    void SetUp() override {
        graphics = e2e::interfaceOf<IGraphics>("graphics", kGraphicsInterface);
        compiler = e2e::interfaceOf<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
        shaders = e2e::interfaceOf<IShaders>("shaders", kShadersInterface);
        materials = e2e::interfaceOf<IMaterials>("materials", kMaterialsInterface);
        auto* varsFactory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        ASSERT_NE(graphics, nullptr);
        ASSERT_NE(compiler, nullptr);
        ASSERT_NE(shaders, nullptr);
        ASSERT_NE(materials, nullptr);
        ASSERT_NE(varsFactory, nullptr);
        if (!graphics->initialize({.window = nullptr})) {
            GTEST_SKIP() << "no GPU: " << graphics->lastError();
        }
        hasGpu = true;
        vars = varsFactory->createVars();
        shaders->initialize({.compiler = compiler, .vars = vars, .targets = {shaderTargetOf(graphics->capabilities().shaderFormat)}});
        ASSERT_TRUE(materials->initialize({.graphics = graphics, .shaders = shaders, .vars = vars})) << materials->lastError();

        target = graphics->createTexture({.width = kSize,
                                          .height = kSize,
                                          .format = EGpuFormat::kRgba8Unorm,
                                          .usage = EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled,
                                          .debugName = "materials test target"},
                                         {});
        triangle = graphics->createBuffer({.sizeBytes = sizeof(kTriangle), .usage = EGpuBufferUsage::kVertex},
                                          std::as_bytes(std::span{kTriangle}));
        ASSERT_TRUE(target.valid() && triangle.valid()) << graphics->lastError();
        pass = registerPass(meshLayout());
        ASSERT_TRUE(pass.valid());
    }

    void TearDown() override {
        if (!hasGpu) {
            return;
        }
        materials->shutdown();
        graphics->destroy(target);
        graphics->destroy(triangle);
        for (GpuTextureHandle_t texture : textures) {
            graphics->destroy(texture);
        }
        graphics->shutdown();
        if (!mounted.empty()) {
            std::ignore = e2e::files()->unmount(mounted);
            std::filesystem::remove_all(mounted);
        }
    }

    MaterialPassId_t registerPass(const GpuVertexLayout_t& layout) {
        MaterialPassDesc_t desc{.name = "test", .kind = EMaterialPass::kColor, .vertexLayout = layout, .colorTargetCount = 1};
        desc.colorFormats[0] = EGpuFormat::kRgba8Unorm;
        return materials->registerPass(desc);
    }

    // One frame of a host: files, main-thread jobs (material files), shaders, materials.
    void pumpOnce(bool mainJobs = true) {
        e2e::files()->pump();
        if (mainJobs) {
            e2e::threads()->pumpMain();
        }
        shaders->pump();
        materials->pump();
        std::this_thread::sleep_for(2ms);
    }

    template <typename Done>
    [[nodiscard]] bool pumpUntil(Done done, bool mainJobs = true) {
        const auto end = std::chrono::steady_clock::now() + kTimeout;
        while (std::chrono::steady_clock::now() < end) {
            pumpOnce(mainJobs);
            if (done()) {
                return true;
            }
        }
        return false;
    }

    PreparedMaterial_t prepare(MaterialId_t material, MaterialPassId_t onPass, EMaterialVariant variant = EMaterialVariant::kNone) {
        PreparedMaterial_t out;
        materials->prepare(std::span{&material, 1}, onPass, variant, std::span{&out, 1});
        return out;
    }

    PreparedMaterial_t prepare(MaterialId_t material) { return prepare(material, pass); }

    // Pumps until the material's own pipeline is ready, then returns its prepared state.
    PreparedMaterial_t prepareReady(MaterialId_t material, MaterialPassId_t onPass, EMaterialVariant variant = EMaterialVariant::kNone) {
        PreparedMaterial_t out;
        EXPECT_TRUE(pumpUntil([&] {
            out = prepare(material, onPass, variant);
            return out.ready || out.status == EMaterialStatus::kError;
        }));
        EXPECT_TRUE(out.ready) << materials->lastError(material);
        return out;
    }

    PreparedMaterial_t prepareReady(MaterialId_t material) { return prepareReady(material, pass); }

    // Draws the full-screen triangle with a prepared material and reads the centre pixel.
    Pixel_t draw(const PreparedMaterial_t& prepared) {
        GpuRenderPassDesc_t renderPass{.colorCount = 1};
        renderPass.colors[0] = {.texture = target, .load = EGpuLoadOp::kClear, .clearColor = {0.0f, 0.0f, 0.0f, 0.0f}};
        graphics->beginRenderPass(renderPass);
        graphics->bindPipeline(prepared.pipeline);
        const MaterialViewBlock_t view{};
        graphics->setUniforms(EShaderStage::kVertex, kMaterialViewSlot, view);
        graphics->setUniforms(EShaderStage::kFragment, kMaterialViewSlot, view);
        graphics->setUniforms(EShaderStage::kVertex, kMaterialObjectSlot, MaterialObjectBlock_t{});
        if (prepared.parameterSize > 0) {
            graphics->setUniformBytes(prepared.parameterStage, prepared.parameterSlot,
                                      std::span{prepared.parameters, prepared.parameterSize});
        }
        for (const MaterialTextureBinding_t& binding : prepared.textures) {
            graphics->bindTexture(binding.stage, binding.slot, binding.texture, binding.sampler);
        }
        graphics->bindVertexBuffer(0, triangle, 0);
        graphics->draw(3, 1, 0);
        graphics->endRenderPass();

        const std::vector<std::byte> pixels = graphics->readTexture(target);
        Pixel_t pixel{-1, -1, -1, -1};
        const std::size_t offset = (kSize / 2 * kSize + kSize / 2) * 4;
        if (pixels.size() >= offset + 4) {
            for (std::size_t i = 0; i < 4; ++i) {
                pixel[i] = static_cast<int>(pixels[offset + i]);
            }
        }
        return pixel;
    }

    MaterialId_t unlit() { return materials->create(materials->findTemplate("unlit")); }

    // A folder mounted above assets/ for files a test writes.
    std::filesystem::path mountScratch() {
        mounted = std::filesystem::temp_directory_path() / "zigzag_materials_test";
        std::filesystem::remove_all(mounted);
        std::filesystem::create_directories(mounted / "materials");
        EXPECT_TRUE(e2e::files()->mount(mounted, {.priority = 100}));
        return mounted;
    }

    IGraphics* graphics = nullptr;
    IShaderCompiler* compiler = nullptr;
    IShaders* shaders = nullptr;
    IMaterials* materials = nullptr;
    IVars* vars = nullptr;
    bool hasGpu = false;
    GpuTextureHandle_t target;
    GpuBufferHandle_t triangle;
    std::vector<GpuTextureHandle_t> textures;
    MaterialPassId_t pass;
    std::filesystem::path mounted;
};

void writeFile(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text;
}

TEST_F(Materials, BuiltInTemplatesExist) {
    for (const char* name : {"lit", "rim", "unlit", "sprite", "sprite_lit", "sky"}) {
        const MaterialTemplateId_t id = materials->findTemplate(name);
        EXPECT_TRUE(id.valid()) << name;
        EXPECT_EQ(materials->templateInfo(id).state, EMaterialTemplateState::kReady) << name;
    }
    EXPECT_FALSE(materials->findTemplate("no_such_template").valid());
}

TEST_F(Materials, ParameterReachesTheShader) {
    const MaterialId_t material = unlit();
    ASSERT_TRUE(materials->setColor(material, "base_color", {1.0f, 0.0f, 0.0f, 1.0f}));
    EXPECT_FALSE(materials->setFloat(material, "base_color", 1.0f));  // wrong type
    EXPECT_FALSE(materials->setColor(material, "no_such_parameter", {}));
    const PreparedMaterial_t prepared = prepareReady(material);
    ASSERT_TRUE(prepared.pipeline.valid());
    EXPECT_GT(prepared.parameterSize, 0u);
    expectNear(draw(prepared), {255, 0, 0, 255});

    ASSERT_TRUE(materials->setColor(material, "base_color", {0.0f, 0.0f, 1.0f, 1.0f}));
    expectNear(draw(prepare(material)), {0, 0, 255, 255});
}

TEST_F(Materials, TextureReachesTheShader) {
    constexpr std::array<uint8_t, 4> kGreen{0, 255, 0, 255};
    const GpuTextureHandle_t texture = graphics->createTexture({.width = 1, .height = 1, .format = EGpuFormat::kRgba8Unorm},
                                                               std::as_bytes(std::span{kGreen}));
    ASSERT_TRUE(texture.valid());
    textures.push_back(texture);

    const MaterialId_t material = unlit();
    ASSERT_TRUE(materials->setTexture(material, "base_color_map", texture));
    EXPECT_FALSE(materials->setTexture(material, "no_such_texture", texture));
    const PreparedMaterial_t prepared = prepareReady(material);
    ASSERT_FALSE(prepared.textures.empty());
    EXPECT_EQ(prepared.textures[0].slot, 0u);
    EXPECT_EQ(prepared.textures[0].texture, texture);
    expectNear(draw(prepared), {0, 255, 0, 255});

    ASSERT_TRUE(materials->setTexture(material, "base_color_map", {}));  // back to white
    expectNear(draw(prepare(material)), {255, 255, 255, 255});
}

TEST_F(Materials, InstancesShareAPipelineWithTheirOwnParameters) {
    const MaterialId_t red = unlit();
    const MaterialId_t blue = unlit();
    ASSERT_TRUE(materials->setColor(red, "base_color", {1.0f, 0.0f, 0.0f, 1.0f}));
    ASSERT_TRUE(materials->setColor(blue, "base_color", {0.0f, 0.0f, 1.0f, 1.0f}));
    const PreparedMaterial_t a = prepareReady(red);
    const PreparedMaterial_t b = prepareReady(blue);
    EXPECT_EQ(a.pipeline, b.pipeline);
    ASSERT_EQ(a.parameterSize, b.parameterSize);
    EXPECT_NE(std::memcmp(a.parameters, b.parameters, a.parameterSize), 0);
    expectNear(draw(a), {255, 0, 0, 255});
    expectNear(draw(b), {0, 0, 255, 255});
}

TEST_F(Materials, SortKeysGroupByPipeline) {
    MaterialTemplateDesc_t desc = materials->templateInfo(materials->findTemplate("unlit")).desc;
    desc.name = "test_unlit_blended";
    desc.state.blend = EGpuBlend::kAlpha;
    const MaterialTemplateId_t blended = materials->createTemplate(desc);
    ASSERT_TRUE(blended.valid()) << materials->lastError();

    const std::array<MaterialId_t, 3> ids{unlit(), materials->create(blended), unlit()};
    std::array<PreparedMaterial_t, 3> out{};
    ASSERT_TRUE(pumpUntil([&] {
        materials->prepare(ids, pass, EMaterialVariant::kNone, out);
        return out[0].ready && out[1].ready && out[2].ready;
    }));
    const auto pipelineBits = [](const PreparedMaterial_t& p) { return p.sortKey >> 40; };
    EXPECT_EQ(pipelineBits(out[0]), pipelineBits(out[2]));
    EXPECT_NE(pipelineBits(out[0]), pipelineBits(out[1]));
    EXPECT_EQ(out[0].pipeline, out[2].pipeline);
    EXPECT_NE(out[0].pipeline, out[1].pipeline);
    EXPECT_NE(out[0].sortKey, out[2].sortKey);  // instances still differ
}

TEST_F(Materials, CompilingShaderGivesTheFallbackThenTheRealOne) {
    // A define no other test uses: a new variant, so the shader is compiling when first asked for.
    MaterialTemplateDesc_t desc = materials->templateInfo(materials->findTemplate("unlit")).desc;
    desc.name = "test_unlit_unique";
    // Kept under 2^31: the define becomes an integer literal in the shader.
    const std::string unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count() % 1'000'000'000);
    for (MaterialShaderDesc_t& shader : desc.passes) {
        shader.defines.push_back({.name = "ZIGZAG_TEST_UNIQUE", .value = unique});
    }
    const MaterialId_t material = materials->create(materials->createTemplate(desc));
    ASSERT_TRUE(materials->setColor(material, "base_color", {0.0f, 1.0f, 0.0f, 1.0f}));
    const PreparedMaterial_t first = prepare(material);
    EXPECT_EQ(first.status, EMaterialStatus::kFallback);
    EXPECT_FALSE(first.ready);

    // A material file that is still loading also draws the fallback: main-thread jobs are held back here, so the
    // file stays unread while the fallback's own shaders become ready.
    const MaterialId_t loading = materials->create(materials->loadTemplate("materials/test_green.json"));
    PreparedMaterial_t standIn;
    ASSERT_TRUE(pumpUntil(
        [&] {
            standIn = prepare(loading);
            return standIn.pipeline.valid();
        },
        false));
    EXPECT_EQ(standIn.status, EMaterialStatus::kFallback);
    expectNear(draw(standIn), {128, 128, 128, 255});

    const PreparedMaterial_t real = prepareReady(material);
    expectNear(draw(real), {0, 255, 0, 255});
    const PreparedMaterial_t loaded = prepareReady(loading);
    expectNear(draw(loaded), {0, 255, 0, 255});
}

TEST_F(Materials, FailingShaderGivesTheErrorMaterial) {
    const MaterialId_t material = materials->create(materials->loadTemplate("materials/test_broken.json"));
    ASSERT_TRUE(material.valid());
    PreparedMaterial_t prepared;
    ASSERT_TRUE(pumpUntil([&] {
        prepared = prepare(material);
        return prepared.status == EMaterialStatus::kError && prepared.pipeline.valid();
    }));
    EXPECT_FALSE(prepared.ready);
    EXPECT_FALSE(materials->lastError(material).empty());
    EXPECT_NE(materials->lastError(material).find("test_broken"), std::string::npos) << materials->lastError(material);
    expectNear(draw(prepared), {255, 0, 255, 255});
}

TEST_F(Materials, BrokenMaterialFileGivesTheErrorMaterial) {
    const std::filesystem::path root = mountScratch();
    writeFile(root / "materials" / "not_json.json", "{ this is not json");
    const MaterialTemplateId_t id = materials->loadTemplate("materials/not_json.json");
    const MaterialId_t material = materials->create(id);
    ASSERT_TRUE(pumpUntil([&] { return materials->templateInfo(id).state != EMaterialTemplateState::kLoading; }));
    EXPECT_EQ(materials->templateInfo(id).state, EMaterialTemplateState::kFailed);
    EXPECT_EQ(prepare(material).status, EMaterialStatus::kError);
    EXPECT_FALSE(materials->lastError(material).empty());
    EXPECT_FALSE(materials->loadTemplate("../outside.json").valid());
}

TEST_F(Materials, HotReloadOfAMaterialFileChangesTheLook) {
    const std::filesystem::path file = mountScratch() / "materials" / "hot.json";
    writeFile(file, R"({"name": "test_hot", "base": "unlit", "defaults": {"base_color": [1, 0, 0, 1]}})");
    const MaterialTemplateId_t id = materials->loadTemplate("materials/hot.json");
    EXPECT_EQ(materials->loadTemplate("materials/hot.json"), id);
    const MaterialId_t material = materials->create(id);
    expectNear(draw(prepareReady(material)), {255, 0, 0, 255});
    EXPECT_EQ(materials->findTemplate("test_hot"), id);
    const uint32_t revision = materials->templateInfo(id).revision;

    // Let the watch take its starting state, then change the file.
    const auto settle = std::chrono::steady_clock::now() + 1500ms;
    while (std::chrono::steady_clock::now() < settle) {
        pumpOnce();
    }
    writeFile(file, R"({"name": "test_hot", "base": "unlit", "defaults": {"base_color": [0, 0, 1, 1]}})");
    ASSERT_TRUE(pumpUntil([&] { return materials->templateInfo(id).revision != revision; }));
    EXPECT_GE(materials->stats().fileReloads, 1u);
    EXPECT_TRUE(materials->alive(material));
    expectNear(draw(prepareReady(material)), {0, 0, 255, 255});
}

TEST_F(Materials, StaleHandlesAreIgnored) {
    const MaterialId_t material = unlit();
    ASSERT_TRUE(materials->alive(material));
    materials->destroy(material);
    EXPECT_FALSE(materials->alive(material));
    EXPECT_FALSE(materials->setFloat(material, "alpha_cutoff", 0.1f));
    EXPECT_FALSE(materials->setColor(material, "base_color", {1.0f, 1.0f, 1.0f, 1.0f}));
    EXPECT_FALSE(materials->templateOf(material).valid());
    materials->destroy(material);  // twice: nothing happens

    const MaterialId_t reused = unlit();  // takes the freed slot with a new generation
    EXPECT_TRUE(materials->alive(reused));
    EXPECT_FALSE(materials->alive(material));
    const PreparedMaterial_t prepared = prepare(material);
    EXPECT_EQ(prepared.status, EMaterialStatus::kInvalid);
    EXPECT_FALSE(prepared.pipeline.valid());

    EXPECT_FALSE(materials->create(MaterialTemplateId_t{.index = 9999, .generation = 1}).valid());
    EXPECT_EQ(prepare(reused, MaterialPassId_t{.index = 77, .generation = 5}).status, EMaterialStatus::kInvalid);
}

TEST_F(Materials, VariantsGiveDifferentPipelines) {
    const MaterialPassId_t skinnedPass = registerPass(skinnedLayout());
    const MaterialId_t material = unlit();
    const PreparedMaterial_t plain = prepareReady(material, pass, EMaterialVariant::kNone);
    const PreparedMaterial_t skinned = prepareReady(material, skinnedPass, EMaterialVariant::kSkinned);
    EXPECT_TRUE(plain.pipeline.valid());
    EXPECT_TRUE(skinned.pipeline.valid());
    EXPECT_NE(plain.pipeline, skinned.pipeline);
    EXPECT_EQ(materials->describe(material, skinnedPass, EMaterialVariant::kSkinned).vertexLayout.buffers[0].stride, 52u);
    EXPECT_GE(materials->stats().variants, 4u);  // two vertex and two fragment shaders at least
}

TEST_F(Materials, TemplateStateReachesThePipelineDescription) {
    const MaterialTemplateId_t id = materials->loadTemplate("materials/test_green.json");
    ASSERT_TRUE(pumpUntil([&] { return materials->templateInfo(id).state != EMaterialTemplateState::kLoading; }));
    ASSERT_EQ(materials->templateInfo(id).state, EMaterialTemplateState::kReady) << materials->templateInfo(id).error;
    const MaterialId_t material = materials->create(id);

    const GpuPipelineDesc_t desc = materials->describe(material, pass, EMaterialVariant::kNone);
    EXPECT_EQ(desc.colorTargetCount, 1u);
    EXPECT_EQ(desc.colorTargets[0].blend, EGpuBlend::kAlpha);
    EXPECT_EQ(desc.colorTargets[0].format, EGpuFormat::kRgba8Unorm);
    EXPECT_FALSE(desc.depth.write);
    EXPECT_EQ(desc.cull, EGpuCullMode::kNone);  // from the base template

    const PreparedMaterial_t prepared = prepareReady(material);
    EXPECT_EQ(prepared.queue, EMaterialQueue::kTransparent);
    EXPECT_EQ(prepared.sortKey >> 61, static_cast<uint64_t>(EMaterialQueue::kTransparent));

    // Transparent materials draw in no depth pass.
    MaterialPassDesc_t depthDesc{.name = "depth", .kind = EMaterialPass::kDepth, .vertexLayout = meshLayout(),
                                 .colorTargetCount = 0, .depthFormat = graphics->capabilities().depthFormat};
    const MaterialPassId_t depthPass = materials->registerPass(depthDesc);
    EXPECT_EQ(prepare(material, depthPass).status, EMaterialStatus::kSkipped);
}

TEST_F(Materials, SceneDepthFromAFileIsVeryFarUntilTheRendererBindsIt) {
    writeFile(mountScratch() / "materials" / "soft.json", R"({
        "name": "test_soft", "passes": {"color": {"shader": "test_scene_depth"}},
        "parameters": [{"name": "base_color", "type": "color", "default": [0, 0, 1, 1]}, {"name": "fade_distance", "default": 0.5}],
        "state": {"queue": "transparent", "cull": "none", "scene_depth": true}})");
    const MaterialTemplateId_t id = materials->loadTemplate("materials/soft.json");
    const MaterialId_t material = materials->create(id);
    const PreparedMaterial_t prepared = prepareReady(material);
    EXPECT_TRUE(materials->templateInfo(id).desc.state.sceneDepth);
    EXPECT_TRUE(prepared.sceneDepth);
    ASSERT_EQ(prepared.textures.size(), kMaterialSceneDepthSlot + 1);
    EXPECT_EQ(prepared.textures.back().slot, kMaterialSceneDepthSlot);
    expectNear(draw(prepared), {0, 0, 255, 255});  // nothing near: not faded
    EXPECT_FALSE(prepareReady(unlit()).sceneDepth);
}

TEST_F(Materials, AFileGivesItsOwnSurfaceShaderAndInheritsOnlyTheOneThatFits) {
    const std::filesystem::path folder = mountScratch() / "materials";
    const auto surfaceOf = [&](const char* name, const std::string& passes) {
        writeFile(folder / (std::string{name} + ".json"), R"({"name": "test_)" + std::string{name} + R"(", "base": "lit", "passes": {)" + passes + "}}");
        const MaterialTemplateId_t id = materials->loadTemplate("materials/" + std::string{name} + ".json");
        EXPECT_TRUE(pumpUntil([&] { return materials->templateInfo(id).state == EMaterialTemplateState::kReady; }))
            << materials->templateInfo(id).error;
        return materials->templateInfo(id).desc.surface;
    };
    EXPECT_EQ(surfaceOf("surface_inherited", "").shader, "material_lit");
    // The vertices of another shader may be somewhere else.
    EXPECT_EQ(surfaceOf("surface_other_color", R"("color": {"shader": "test_surface"})").shader, "");
    EXPECT_EQ(surfaceOf("surface_cleared", R"("surface": null)").shader, "");
    const MaterialShaderDesc_t own = surfaceOf("surface_own", R"("color": {"shader": "test_surface"},
        "surface": {"shader": "test_surface", "fragment": "fragment_surface"})");
    EXPECT_EQ(own.shader, "test_surface");
    EXPECT_EQ(own.fragmentEntry, "fragment_surface");
}

TEST_F(Materials, AFileGivesItsOwnMotionShaderAndInheritsOnlyTheOneThatFits) {
    MaterialTemplateDesc_t base = materials->templateInfo(materials->findTemplate("lit")).desc;
    base.name = "test_motion_base";
    base.motion = {.shader = "test_motion", .vertexEntry = "vertex_motion"};
    ASSERT_TRUE(materials->createTemplate(base).valid());
    const std::filesystem::path folder = mountScratch() / "materials";
    const auto motionOf = [&](const char* name, const std::string& passes) {
        writeFile(folder / (std::string{name} + ".json"),
                  R"({"name": "test_)" + std::string{name} + R"(", "base": "test_motion_base", "passes": {)" + passes + "}}");
        const MaterialTemplateId_t id = materials->loadTemplate("materials/" + std::string{name} + ".json");
        EXPECT_TRUE(pumpUntil([&] { return materials->templateInfo(id).state == EMaterialTemplateState::kReady; }))
            << materials->templateInfo(id).error;
        return materials->templateInfo(id).desc.motion;
    };
    EXPECT_EQ(motionOf("motion_inherited", "").shader, "test_motion");
    EXPECT_EQ(motionOf("motion_other_color", R"("color": {"shader": "test_surface"})").shader, "");
    EXPECT_EQ(motionOf("motion_cleared", R"("motion": null)").shader, "");
    const MaterialShaderDesc_t own = motionOf("motion_own", R"("color": {"shader": "test_motion"},
        "motion": {"shader": "test_motion", "vertex": "vertex_motion"})");
    EXPECT_EQ(own.shader, "test_motion");
    EXPECT_EQ(own.vertexEntry, "vertex_motion");
}

TEST_F(Materials, SceneDepthNeedsATransparentQueueAndAFreeTextureSlot) {
    MaterialTemplateDesc_t desc{.name = "test_scene_depth_rules"};
    desc.passes[0].shader = "test_scene_depth";
    desc.state.sceneDepth = true;
    EXPECT_FALSE(materials->createTemplate(desc).valid());  // opaque
    desc.state.queue = EMaterialQueue::kTransparent;
    for (uint32_t i = 0; i < kMaterialMaxTextures; ++i) {
        desc.textures.push_back({.name = "map" + std::to_string(i)});
    }
    EXPECT_FALSE(materials->createTemplate(desc).valid());  // slot 7 is taken
    desc.textures.pop_back();
    EXPECT_TRUE(materials->createTemplate(desc).valid()) << materials->lastError();
}

}  // namespace
