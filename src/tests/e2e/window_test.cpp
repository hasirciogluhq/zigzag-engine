#include "engine/core/anim/skinned_model.hpp"
#include "engine/core/primitives.hpp"
#include "engine/interface/gpu_shader.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_platform.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_renderer.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_text.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/i_visibility.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

namespace {

using namespace zigzag;

constexpr uint32_t kSize = 64;  // off-screen targets: kSize x kSize RGBA8, read back with IGraphics::readTexture

struct Pixel_t {
    int r = 0;
    int g = 0;
    int b = 0;
    int a = 0;
};

// The renderer with everything it is built on, wired the way a host wires it: platform window -> graphics ->
// shadercompiler + shaders -> lighting -> materials (with lighting's defines), postfx, visibility, text -> renderer.
// Without a display (CI, ssh) the window cannot be created and every test is skipped, not failed.
// Pixels are checked off-screen: views into an RGBA8 texture, read back. The modules are process-wide, so the suite
// sets them up once.
class Window : public testing::Test {
protected:
    static void SetUpTestSuite() {
        platform = e2e::interfaceOf<IPlatform>("platform", kPlatformInterface);
        graphics = e2e::interfaceOf<IGraphics>("graphics", kGraphicsInterface);
        compiler = e2e::interfaceOf<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
        shaders = e2e::interfaceOf<IShaders>("shaders", kShadersInterface);
        materials = e2e::interfaceOf<IMaterials>("materials", kMaterialsInterface);
        lighting = e2e::interfaceOf<ILighting>("lighting", kLightingInterface);
        postfx = e2e::interfaceOf<IPostFx>("postfx", kPostFxInterface);
        visibilityFactory = e2e::interfaceOf<IVisibilityFactory>("visibility", kVisibilityFactoryInterface);
        text = e2e::interfaceOf<IText>("text", kTextInterface);
        renderer = e2e::interfaceOf<IRenderer>("render", kRendererInterface);
        auto* varsFactory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        if (platform == nullptr || graphics == nullptr || compiler == nullptr || shaders == nullptr || materials == nullptr ||
            lighting == nullptr || postfx == nullptr || visibilityFactory == nullptr || text == nullptr || renderer == nullptr ||
            varsFactory == nullptr) {
            setupError = "a module or interface is missing";
            return;
        }
        if (!graphics->initialize({})) {  // off-screen first: a GPU that only fails with a window is an error, not a skip
            skipReason = std::string{"no GPU device: "} + graphics->lastError();
            return;
        }
        graphics->shutdown();
        if (!platform->createWindow({.title = "zigzag e2e", .width = 320, .height = 240, .hidden = true})) {
            skipReason = "no display: window could not be created";
            return;
        }
        hasWindow = true;
        vars = varsFactory->createVars();
        for (const auto& [name, value] : startVars) {
            std::ignore = vars->set(name, value, EVarSource::kConfig);  // as a config file read before the modules start
        }
        startVars.clear();
        if (!graphics->initialize({.window = platform->nativeWindow(), .vars = vars})) {
            setupError = std::string{"graphics: "} + graphics->lastError();
            return;
        }
        shaders->initialize({.compiler = compiler, .vars = vars, .targets = {shaderTargetOf(graphics->capabilities().shaderFormat)}});
        if (!lighting->initialize({.graphics = graphics, .shaders = shaders, .vars = vars})) {
            setupError = std::string{"lighting: "} + lighting->lastError();
            return;
        }
        Environment_t environment = lighting->environment();
        environment.fog.density = 0.0f;  // colours below are checked unfogged
        environment.ambient.intensity = 0.2f;
        lighting->setEnvironment(environment);
        if (!materials->initialize({.graphics = graphics, .shaders = shaders, .vars = vars, .defines = lighting->shaderDefines()})) {
            setupError = std::string{"materials: "} + materials->lastError();
            return;
        }
        if (!postfx->initialize({.graphics = graphics, .shaders = shaders, .vars = vars})) {
            setupError = std::string{"postfx: "} + postfx->lastError();
            return;
        }
        world = visibilityFactory->createWorld();
        text->bindVars(vars);
        font = text->createFamily(std::array{text->loadFontFile("fonts/DejaVuSans.ttf")});
        if (!renderer->initialize(rendererDesc())) {
            setupError = std::string{"render: "} + renderer->lastError();
            return;
        }

        MaterialTemplateDesc_t blend = materials->templateInfo(materials->findTemplate("unlit")).desc;
        blend.name = "window_test_blend";
        blend.state.blend = EGpuBlend::kAlpha;
        blend.state.depthWrite = false;
        blend.state.queue = EMaterialQueue::kTransparent;
        blend.state.castShadow = false;
        blendTemplate = materials->createTemplate(blend);
    }

    static void TearDownTestSuite() {
        if (!hasWindow) {
            return;
        }
        renderer->shutdown();  // before the modules it draws with
        if (world != nullptr) {
            visibilityFactory->destroyWorld(world);
            world = nullptr;
        }
        postfx->shutdown();
        materials->shutdown();
        lighting->shutdown();
        graphics->shutdown();
        platform->shutdown();
        hasWindow = false;
    }

    void SetUp() override {
        if (!skipReason.empty()) {
            GTEST_SKIP() << skipReason;
        }
        ASSERT_TRUE(setupError.empty()) << setupError;
    }

    void TearDown() override {
        for (const MeshHandle_t mesh : meshes) {
            renderer->destroyMesh(mesh);
        }
        for (const MaterialId_t material : ownMaterials) {
            materials->destroy(material);
        }
        for (const GpuTextureHandle_t texture : targets) {
            graphics->destroy(texture);
        }
        for (const LightHandle_t light : lights) {
            lighting->destroy(light);
        }
        for (const VisibilityHandle_t object : objects) {
            world->remove(object);
        }
    }

    static RendererDesc_t rendererDesc() {
        return {.graphics = graphics, .shaders = shaders, .materials = materials, .lighting = lighting, .visibility = world,
                .postfx = postfx, .text = text, .vars = vars};
    }

    // --- resources, freed by TearDown ---

    MeshHandle_t box() {
        const MeshData_t data = makeBoxMesh("box");
        const MeshHandle_t mesh = renderer->createMesh(makeMeshDesc<Vertex_t, uint32_t>("box", data.vertices, data.indices));
        meshes.push_back(mesh);
        return mesh;
    }

    MeshHandle_t plane(float halfExtent) {
        const MeshData_t data = makePlaneMesh("plane", halfExtent);
        const MeshHandle_t mesh = renderer->createMesh(makeMeshDesc<Vertex_t, uint32_t>("plane", data.vertices, data.indices));
        meshes.push_back(mesh);
        return mesh;
    }

    // The coarse mesh of the LOD tests: 2 triangles (the box has 12) facing +Z, 3 wide (the box is 1 wide), so a pixel
    // at kBesideBox shows the clear colour for the box and the material for the quad.
    MeshHandle_t quad() {
        constexpr float kHalf = 1.5f;
        const glm::vec3 normal{0.0f, 0.0f, 1.0f};
        const std::array<Vertex_t, 4> vertices{Vertex_t{.position = {-kHalf, -kHalf, 0.0f}, .normal = normal},
                                               Vertex_t{.position = {kHalf, -kHalf, 0.0f}, .normal = normal},
                                               Vertex_t{.position = {kHalf, kHalf, 0.0f}, .normal = normal},
                                               Vertex_t{.position = {-kHalf, kHalf, 0.0f}, .normal = normal}};
        const std::array<uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
        const MeshHandle_t mesh = renderer->createMesh(makeMeshDesc<Vertex_t, uint32_t>("quad", vertices, indices));
        meshes.push_back(mesh);
        return mesh;
    }

    static constexpr float kBesideBox = 1.1f;

    // A visibility object around box() and quad() at `center`, scaled.
    VisibilityHandle_t object(const glm::vec3& center, float scale, const std::array<float, kVisibilityMaxLods - 1>& lodDistances) {
        const glm::vec3 half = glm::vec3{1.5f, 1.5f, 0.5f} * scale;
        const VisibilityHandle_t handle = world->add({.min = center - half, .max = center + half}, {.lodDistances = lodDistances});
        EXPECT_NE(handle, 0u);
        objects.push_back(handle);
        return handle;
    }

    // The box with every vertex on joint 0.
    MeshHandle_t skinnedBox() {
        const MeshData_t data = makeBoxMesh("skinned");
        std::vector<anim::SkinnedVertex_t> vertices;
        for (const Vertex_t& vertex : data.vertices) {
            vertices.push_back({.position = vertex.position, .normal = vertex.normal, .uv = vertex.uv, .joints = {0, 0, 0, 0},
                                .weights = {1.0f, 0.0f, 0.0f, 0.0f}});
        }
        const MeshHandle_t mesh = renderer->createMesh(makeMeshDesc<anim::SkinnedVertex_t, uint32_t>(
            "skinned", vertices, data.indices, EVertexLayout::kPosNormalUvSkin));
        meshes.push_back(mesh);
        return mesh;
    }

    MaterialId_t material(std::string_view templateName, const glm::vec4& color) {
        const MaterialTemplateId_t id = templateName == "window_test_blend" ? blendTemplate : materials->findTemplate(templateName);
        const MaterialId_t instance = materials->create(id);
        EXPECT_TRUE(materials->setColor(instance, "base_color", color)) << templateName;
        ownMaterials.push_back(instance);
        return instance;
    }

    GpuTextureHandle_t target(uint32_t width = kSize, uint32_t height = kSize) {
        const GpuTextureHandle_t texture = graphics->createTexture({.width = width, .height = height, .format = EGpuFormat::kRgba8Unorm,
                                                                    .usage = EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled,
                                                                    .debugName = "window-test-target"}, {});
        EXPECT_TRUE(texture.valid()) << graphics->lastError();
        targets.push_back(texture);
        return texture;
    }

    // --- frames ---

    // Camera at (0, 0, 5) looking toward -Z, 60 degrees, square.
    static ViewDesc_t frontView(GpuTextureHandle_t into) {
        return {.view = glm::lookAtRH(glm::vec3{0.0f, 0.0f, 5.0f}, glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f}),
                .projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 1.0f, 0.1f, 100.0f),
                .target = into};
    }

    // frontView() from `distance` metres in front of the origin.
    static ViewDesc_t viewFrom(float distance, GpuTextureHandle_t into) {
        ViewDesc_t view = frontView(into);
        view.view = glm::lookAtRH(glm::vec3{0.0f, 0.0f, distance}, glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
        return view;
    }

    // The pixel of a viewFrom() image that shows (x, y) on the plane `distance` metres in front of the camera.
    static Pixel_t pixelAt(const std::vector<std::byte>& pixels, float distance, float x, float y) {
        const float half = static_cast<float>(kSize) / 2.0f;
        const float pixelsPerMetre = half / (distance * std::tan(glm::radians(30.0f)));
        return pixel(pixels, kSize, static_cast<uint32_t>(half + x * pixelsPerMetre), static_cast<uint32_t>(half - y * pixelsPerMetre));
    }

    static void pump() {
        if (IThreads* threads = e2e::threads()) {
            threads->pumpMain();
        }
        if (IFiles* files = e2e::files()) {
            files->pump();
        }
        shaders->pump();
        materials->pump();
        postfx->pump();
        std::ignore = platform->pollEvents();
    }

    // One frame: views and draws come from `fill`, called between beginFrame and endFrame.
    static void frame(const std::function<void()>& fill) {
        lighting->beginFrame();
        renderer->beginFrame({.timeSeconds = 0.0f, .deltaSeconds = 1.0f / 60.0f});
        fill();
        renderer->endFrame();
    }

    // Draws the frame until every shader it needs is ready and `done` (if given) holds, for a few frames in a row.
    // Never longer than the timeout; the caller checks the pixels after.
    static bool settle(const std::function<void()>& fill, const std::function<bool()>& done = {}) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        int quiet = 0;
        while (std::chrono::steady_clock::now() < deadline) {
            pump();
            frame(fill);
            const bool ready = shaders->pending() == 0 && materials->stats().compiling == 0 && postfx->ready() &&
                               renderer->stats().fallbacks == 0 && (!done || done());
            quiet = ready ? quiet + 1 : 0;
            if (quiet >= 3) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        // What was still not ready, so a timeout names its cause.
        const RenderStats_t& stats = renderer->stats();
        ADD_FAILURE() << "not settled: shaders pending " << shaders->pending() << ", materials compiling "
                      << materials->stats().compiling << ", postfx ready " << postfx->ready() << ", fallbacks " << stats.fallbacks
                      << ", not drawn " << stats.notDrawn << ", batches " << stats.batches << ", done "
                      << (!done || done()) << "; renderer: " << renderer->lastError() << "; graphics: " << graphics->lastError();
        return false;
    }

    static Pixel_t pixel(const std::vector<std::byte>& pixels, uint32_t width, uint32_t x, uint32_t y) {
        const size_t at = (static_cast<size_t>(y) * width + x) * 4;
        if (at + 3 >= pixels.size()) {
            return {};
        }
        return {std::to_integer<int>(pixels[at]), std::to_integer<int>(pixels[at + 1]), std::to_integer<int>(pixels[at + 2]),
                std::to_integer<int>(pixels[at + 3])};
    }

    static inline IPlatform* platform = nullptr;
    static inline IGraphics* graphics = nullptr;
    static inline IShaderCompiler* compiler = nullptr;
    static inline IShaders* shaders = nullptr;
    static inline IMaterials* materials = nullptr;
    static inline ILighting* lighting = nullptr;
    static inline IPostFx* postfx = nullptr;
    static inline IVisibilityFactory* visibilityFactory = nullptr;
    static inline IVisibilityWorld* world = nullptr;
    static inline IText* text = nullptr;
    static inline IRenderer* renderer = nullptr;
    static inline IVars* vars = nullptr;
    static inline std::vector<std::pair<std::string, VarValue_t>> startVars;  // for the next SetUpTestSuite()
    static inline FamilyId_t font = kNoFamily;
    static inline MaterialTemplateId_t blendTemplate;
    static inline bool hasWindow = false;
    static inline std::string skipReason;
    static inline std::string setupError;

    std::vector<MeshHandle_t> meshes;
    std::vector<MaterialId_t> ownMaterials;
    std::vector<GpuTextureHandle_t> targets;
    std::vector<LightHandle_t> lights;
    std::vector<VisibilityHandle_t> objects;
};

TEST_F(Window, HasADrawableSizeAndANativeHandle) {
    EXPECT_NE(platform->nativeWindow(), nullptr);
    EXPECT_GE(platform->drawableSize().x, 320);
    EXPECT_GE(platform->drawableSize().y, 240);
    EXPECT_GE(platform->pixelDensity(), 1.0f);
    EXPECT_FALSE(platform->keyDownByName("W"));
}

TEST_F(Window, RendererReportsItsBackend) {
    EXPECT_STREQ(renderer->capabilities().backendName, graphics->capabilities().backendName);
    EXPECT_GT(renderer->capabilities().maxTextureSize, 0u);
    EXPECT_TRUE(renderer->capabilities().depthZeroToOne);
    EXPECT_EQ(renderer->capabilities().maxViews, kMaxViews);
}

TEST_F(Window, MeshesAreCreatedAndDestroyedByHandle) {
    const MeshHandle_t mesh = box();
    ASSERT_TRUE(mesh.valid()) << renderer->lastError();
    const MeshHandle_t skinned = skinnedBox();
    ASSERT_TRUE(skinned.valid()) << renderer->lastError();
    renderer->destroyMesh(mesh);
    renderer->destroyMesh(mesh);  // twice: nothing
    renderer->destroyMesh(skinned);
}

TEST_F(Window, EmptyMeshIsRejectedWithAnError) {
    EXPECT_FALSE(renderer->createMesh({}).valid());
    EXPECT_STRNE(renderer->lastError(), "");
}

TEST_F(Window, RendererNeedsGraphicsShadersAndMaterials) {
    renderer->shutdown();
    EXPECT_FALSE(renderer->initialize({}));
    EXPECT_STRNE(renderer->lastError(), "");
    EXPECT_FALSE(renderer->initialize({.graphics = graphics, .shaders = shaders}));
    ASSERT_TRUE(renderer->initialize(rendererDesc())) << renderer->lastError();
}

TEST_F(Window, AFrameWithNothingSubmittedClears) {
    const GpuTextureHandle_t into = target();
    ViewDesc_t view = frontView(into);
    view.clearColor = {0.25f, 0.5f, 0.75f, 1.0f};
    ASSERT_TRUE(settle([&] { renderer->setView(view); }));
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    for (const auto& [x, y] : {std::pair{0u, 0u}, std::pair{kSize / 2, kSize / 2}, std::pair{kSize - 1, kSize - 1}}) {
        const Pixel_t p = pixel(pixels, kSize, x, y);
        EXPECT_NEAR(p.r, 64, 3);
        EXPECT_NEAR(p.g, 128, 3);
        EXPECT_NEAR(p.b, 191, 3);
    }
    EXPECT_EQ(renderer->stats().views, 1u);
    EXPECT_EQ(renderer->stats().batches, 0u);
}

TEST_F(Window, AnUnlitBoxIsDrawnAndCounted) {
    const GpuTextureHandle_t into = target();
    const DrawItem_t item{.mesh = box(), .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f})};
    ASSERT_TRUE(settle([&] {
        renderer->setView(frontView(into));
        renderer->submit(item);
    })) << renderer->lastError();
    const RenderStats_t& stats = renderer->stats();
    EXPECT_EQ(stats.submitted, 1u);
    EXPECT_EQ(stats.visible, 1u);
    EXPECT_EQ(stats.batches, 1u);
    EXPECT_EQ(stats.triangles, 12u);  // no light, no shadow pass
    EXPECT_GE(stats.meshes, 1u);
    const Pixel_t centre = pixel(graphics->readTexture(into), kSize, kSize / 2, kSize / 2);
    EXPECT_GT(centre.r, 240);
    EXPECT_LT(centre.g, 10);
}

TEST_F(Window, SeveralViewsInOneFrameLandInTheirViewports) {
    const GpuTextureHandle_t into = target(kSize * 2, kSize);
    // Left view shows layer 0 (nothing), right view shows layer 1 (the red box).
    ViewDesc_t left = frontView(into);
    left.width = kSize;
    left.layerMask = 1u << 0;
    left.clearColor = {0.0f, 0.0f, 1.0f, 1.0f};
    ViewDesc_t right = left;
    right.x = kSize;
    right.layerMask = 1u << 1;
    right.clearColor = {0.0f, 1.0f, 0.0f, 1.0f};
    const DrawItem_t item{.mesh = box(), .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f}), .layer = 1};
    ASSERT_TRUE(settle([&] {
        renderer->setView(left);
        renderer->setView(right);
        renderer->submit(item);
    }));
    EXPECT_EQ(renderer->stats().views, 2u);
    EXPECT_EQ(renderer->stats().batches, 1u);
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    const Pixel_t leftCentre = pixel(pixels, kSize * 2, kSize / 2, kSize / 2);
    const Pixel_t rightCentre = pixel(pixels, kSize * 2, kSize + kSize / 2, kSize / 2);
    const Pixel_t rightCorner = pixel(pixels, kSize * 2, kSize * 2 - 1, 0);
    EXPECT_GT(leftCentre.b, 240);   // left: its clear colour
    EXPECT_GT(rightCentre.r, 240);  // right: the box
    EXPECT_GT(rightCorner.g, 240);  // right: its clear colour around the box
}

TEST_F(Window, RenderToTextureAndTheSwapchainInOneFrame) {
    const GpuTextureHandle_t into = target();
    const DrawItem_t item{.mesh = box(), .material = material("unlit", {0.0f, 1.0f, 0.0f, 1.0f})};
    const auto fill = [&] {
        renderer->setView(frontView({}));  // the swapchain: the renderer begins and ends the graphics frame itself
        renderer->setView(frontView(into));
        renderer->submit(item);
    };
    ASSERT_TRUE(settle(fill));
    EXPECT_FALSE(graphics->currentFrame().has_value());  // ended by the renderer
    const Pixel_t centre = pixel(graphics->readTexture(into), kSize, kSize / 2, kSize / 2);
    EXPECT_GT(centre.g, 240);
}

TEST_F(Window, InstancedDrawsAreCountedAsOneBatch) {
    const GpuTextureHandle_t into = target();
    const MeshHandle_t mesh = box();
    const MaterialId_t red = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f});
    std::vector<DrawItem_t> items;
    for (int i = 0; i < 10; ++i) {
        const glm::mat4 transform = glm::scale(glm::translate(glm::mat4{1.0f}, glm::vec3{-2.25f + 0.5f * static_cast<float>(i), 0.0f, 0.0f}),
                                               glm::vec3{0.3f});
        items.push_back({.mesh = mesh, .material = red, .transform = transform});
    }
    ASSERT_TRUE(settle(
        [&] {
            renderer->setView(frontView(into));
            renderer->submit(items);
        },
        [] { return renderer->stats().batches == 1; }))
        << "instanced variant never became ready: " << renderer->lastError();
    EXPECT_EQ(renderer->stats().batches, 1u);
    EXPECT_EQ(renderer->stats().instances, 10u);
    EXPECT_EQ(renderer->stats().triangles, 120u);
    // Each instance must land at its own place: the boxes sit at x = -2.25 + 0.5 i (0.3 wide), with gaps between.
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    const float pixelsPerMetre = static_cast<float>(kSize) / 2.0f / (5.0f * std::tan(glm::radians(30.0f)));
    const auto column = [&](float x) { return static_cast<uint32_t>(static_cast<float>(kSize) / 2.0f + x * pixelsPerMetre); };
    for (int i = 0; i < 10; ++i) {
        EXPECT_GT(pixel(pixels, kSize, column(-2.25f + 0.5f * static_cast<float>(i)), kSize / 2).r, 240) << "box " << i;
    }
    EXPECT_LT(pixel(pixels, kSize, kSize / 2, kSize / 2).r, 10) << "the gap between two boxes";
}

TEST_F(Window, CulledObjectsAreNotDrawn) {
    const GpuTextureHandle_t into = target();
    const MeshHandle_t mesh = box();
    const MaterialId_t red = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f});
    const glm::mat4 behind = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 0.0f, 20.0f});  // behind the camera
    const VisibilityHandle_t inFront = world->add({.min = glm::vec3{-0.5f}, .max = glm::vec3{0.5f}}, {});
    const VisibilityHandle_t outOfView = world->add({.min = glm::vec3{-0.5f, -0.5f, 19.5f}, .max = glm::vec3{0.5f, 0.5f, 20.5f}}, {});
    ASSERT_NE(inFront, 0u);
    ASSERT_NE(outOfView, 0u);
    ASSERT_TRUE(settle([&] {
        renderer->setView(frontView(into));
        renderer->submit({.mesh = mesh, .material = red, .visibility = inFront});
        renderer->submit({.mesh = mesh, .material = red, .transform = behind, .visibility = outOfView});
    }));
    EXPECT_EQ(renderer->stats().submitted, 2u);
    EXPECT_EQ(renderer->stats().culled, 1u);
    EXPECT_EQ(renderer->stats().visible, 1u);
    EXPECT_EQ(renderer->stats().triangles, 12u);
    world->remove(inFront);
    world->remove(outOfView);
}

TEST_F(Window, TheCoarseMeshIsDrawnBeyondTheLodDistance) {
    const GpuTextureHandle_t into = target();
    const std::array lods{quad()};
    const DrawItem_t item{.mesh = box(), .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f}), .lods = lods,
                          .visibility = object(glm::vec3{0.0f}, 1.0f, {8.0f})};
    const auto drawFrom = [&](float distance) {
        return settle([&] {
            renderer->setView(viewFrom(distance, into));
            renderer->submit(item);
        });
    };
    ASSERT_TRUE(drawFrom(5.0f));
    EXPECT_EQ(renderer->stats().triangles, 12u);
    EXPECT_EQ(renderer->stats().lodDraws, 0u);
    std::vector<std::byte> pixels = graphics->readTexture(into);
    EXPECT_GT(pixelAt(pixels, 5.0f, 0.0f, 0.0f).r, 240);
    EXPECT_LT(pixelAt(pixels, 5.0f, kBesideBox, 0.0f).r, 10);

    ASSERT_TRUE(drawFrom(10.0f));
    EXPECT_EQ(renderer->stats().triangles, 2u);
    EXPECT_EQ(renderer->stats().lodDraws, 1u);
    pixels = graphics->readTexture(into);
    EXPECT_GT(pixelAt(pixels, 10.0f, kBesideBox, 0.0f).r, 240);
}

TEST_F(Window, TwoViewsInOneFramePickTheirOwnLod) {
    const GpuTextureHandle_t nearTarget = target();
    const GpuTextureHandle_t farTarget = target();
    const std::array lods{quad()};
    const DrawItem_t item{.mesh = box(), .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f}), .lods = lods,
                          .visibility = object(glm::vec3{0.0f}, 1.0f, {8.0f})};
    ASSERT_TRUE(settle([&] {
        renderer->setView(viewFrom(5.0f, nearTarget));
        renderer->setView(viewFrom(10.0f, farTarget));
        renderer->submit(item);
    }));
    EXPECT_EQ(renderer->stats().batches, 2u);
    EXPECT_EQ(renderer->stats().triangles, 14u);
    EXPECT_EQ(renderer->stats().lodDraws, 1u);
    EXPECT_LT(pixelAt(graphics->readTexture(nearTarget), 5.0f, kBesideBox, 0.0f).r, 10);
    EXPECT_GT(pixelAt(graphics->readTexture(farTarget), 10.0f, kBesideBox, 0.0f).r, 240);
}

// Three near and three far objects of one mesh and material: one instanced draw per LOD.
TEST_F(Window, InstancedDrawsDoNotMixLods) {
    const GpuTextureHandle_t into = target();
    const MeshHandle_t mesh = box();
    const std::array lods{quad()};
    const MaterialId_t red = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f});
    constexpr std::array<float, kVisibilityMaxLods - 1> kDistances{8.0f};
    std::vector<DrawItem_t> items;
    for (const float side : {-1.0f, 0.0f, 1.0f}) {
        const glm::vec3 nearCenter{1.5f * side, -1.0f, 0.0f};    // 5 m from the camera
        const glm::vec3 farCenter{4.0f * side, 3.0f, -10.0f};  // 15 m
        items.push_back({.mesh = mesh, .material = red,
                         .transform = glm::scale(glm::translate(glm::mat4{1.0f}, nearCenter), glm::vec3{0.5f}), .lods = lods,
                         .visibility = object(nearCenter, 0.5f, kDistances)});
        items.push_back({.mesh = mesh, .material = red, .transform = glm::translate(glm::mat4{1.0f}, farCenter), .lods = lods,
                         .visibility = object(farCenter, 1.0f, kDistances)});
    }
    ASSERT_TRUE(settle(
        [&] {
            renderer->setView(frontView(into));
            renderer->submit(items);
        },
        [] { return renderer->stats().batches == 2; }));
    EXPECT_EQ(renderer->stats().instances, 6u);
    EXPECT_EQ(renderer->stats().lodDraws, 3u);
    EXPECT_EQ(renderer->stats().triangles, 3u * 12u + 3u * 2u);
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    for (const float side : {-1.0f, 0.0f, 1.0f}) {
        EXPECT_GT(pixelAt(pixels, 5.0f, 1.5f * side, -1.0f).r, 240) << "near " << side;
        EXPECT_GT(pixelAt(pixels, 15.0f, 4.0f * side + kBesideBox, 3.0f).r, 240) << "far " << side;
    }
    EXPECT_LT(pixelAt(pixels, 5.0f, 0.5f * kBesideBox, -1.0f).r, 10) << "a near object drew the coarse mesh";
}

TEST_F(Window, ALodBeyondTheListDrawsTheLastEntry) {
    const GpuTextureHandle_t into = target();
    const std::array lods{quad()};
    DrawItem_t item{.mesh = box(), .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f}), .lods = lods,
                    .visibility = object(glm::vec3{0.0f}, 1.0f, {1.0f, 2.0f, 3.0f})};  // LOD 3 from 5 m
    const auto fill = [&] {
        renderer->setView(frontView(into));
        renderer->submit(item);
    };
    ASSERT_TRUE(settle(fill));
    EXPECT_EQ(renderer->stats().triangles, 2u);
    EXPECT_EQ(renderer->stats().lodDraws, 1u);
    EXPECT_GT(pixelAt(graphics->readTexture(into), 5.0f, kBesideBox, 0.0f).r, 240);

    item.lods = {};  // no LOD meshes: always the base mesh
    ASSERT_TRUE(settle(fill));
    EXPECT_EQ(renderer->stats().triangles, 12u);
    EXPECT_EQ(renderer->stats().lodDraws, 0u);
}

TEST_F(Window, AnUnusableLodMeshFallsBackToTheNextFinerOne) {
    const GpuTextureHandle_t into = target();
    const MeshHandle_t coarse = quad();
    const MeshHandle_t stale = quad();
    renderer->destroyMesh(stale);
    const MeshHandle_t otherLayout = skinnedBox();
    DrawItem_t item{.mesh = box(), .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f}),
                    .visibility = object(glm::vec3{0.0f}, 1.0f, {1.0f, 2.0f, 3.0f})};  // LOD 3 from 5 m
    const auto fill = [&] {
        renderer->setView(frontView(into));
        renderer->submit(item);
    };
    const std::array toCoarse{coarse, otherLayout, stale};
    item.lods = toCoarse;
    ASSERT_TRUE(settle(fill));
    EXPECT_EQ(renderer->stats().triangles, 2u);
    EXPECT_EQ(renderer->stats().lodDraws, 1u);
    EXPECT_GT(pixelAt(graphics->readTexture(into), 5.0f, kBesideBox, 0.0f).r, 240);

    const std::array toBase{stale, otherLayout};
    item.lods = toBase;
    ASSERT_TRUE(settle(fill));
    EXPECT_EQ(renderer->stats().triangles, 12u);
    EXPECT_EQ(renderer->stats().lodDraws, 0u);
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    EXPECT_GT(pixelAt(pixels, 5.0f, 0.0f, 0.0f).r, 240);
    EXPECT_LT(pixelAt(pixels, 5.0f, kBesideBox, 0.0f).r, 10);
}

// The spot light is 14 m away (LOD 1 on its own), the camera 5 m (LOD 0).
TEST_F(Window, AShadowUsesTheLodOfTheCameraView) {
    const GpuTextureHandle_t into = target();
    lights.push_back(lighting->create({.kind = ELightKind::kSpot, .position = {10.0f, 10.0f, 0.0f}, .direction = {-1.0f, -1.0f, 0.0f},
                                       .range = 25.0f, .castsShadows = true}));
    const std::array lods{quad()};
    const DrawItem_t item{.mesh = box(), .material = material("lit", {1.0f, 1.0f, 1.0f, 1.0f}), .lods = lods,
                          .visibility = object(glm::vec3{0.0f}, 1.0f, {8.0f})};
    ViewDesc_t view = frontView(into);
    const auto fill = [&] {
        renderer->setView(view);
        renderer->submit(item);
    };
    const auto shadowDrawn = [] { return renderer->stats().shadowDrawCalls == 1; };
    ASSERT_TRUE(settle(fill, shadowDrawn));
    EXPECT_EQ(renderer->stats().visible, 1u);
    EXPECT_EQ(renderer->stats().triangles, 24u);  // the box in both passes

    // The camera looks away: only the light sees the object, with its own LOD.
    view.view = glm::lookAtRH(glm::vec3{0.0f, 0.0f, 5.0f}, glm::vec3{0.0f, 0.0f, 10.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    ASSERT_TRUE(settle(fill, shadowDrawn));
    EXPECT_EQ(renderer->stats().visible, 0u);
    EXPECT_EQ(renderer->stats().triangles, 2u);
}

// The picker's answer replaces the distance rule (LOD 0 at 5 m), in the shadow too; kLodByDistance and no picker keep it.
TEST_F(Window, ALodPickerReplacesTheDistanceRule) {
    struct Picker final : ILodPicker {
        uint32_t lod = 1;
        std::vector<LodRequest_t> seen;
        glm::mat4 transform{0.0f};
        glm::vec3 eye{0.0f};
        void pick(const LodView_t& view, std::span<LodRequest_t> requests) override {
            seen.assign(requests.begin(), requests.end());
            eye = view.eye;
            for (LodRequest_t& request : requests) {
                transform = *request.transform;
                request.lod = lod;
            }
        }
    } picker;
    const GpuTextureHandle_t into = target();
    const std::array lods{quad()};
    const MaterialId_t red = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f});
    const DrawItem_t item{.mesh = box(), .material = red, .lods = lods, .visibility = object(glm::vec3{0.0f}, 1.0f, {8.0f})};
    const DrawItem_t withoutLods{.mesh = box(), .material = red, .transform = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 1.5f, 0.0f})};
    const auto triangles = [&](ILodPicker* used) {
        renderer->setLodPicker(used);
        EXPECT_TRUE(settle([&] {
            renderer->setView(viewFrom(5.0f, into));
            renderer->submit(item);
            renderer->submit(withoutLods);
        }));
        return renderer->stats().triangles;
    };
    EXPECT_EQ(triangles(&picker), 14u);
    ASSERT_EQ(picker.seen.size(), 1u);  // only the draw with LOD meshes
    EXPECT_EQ(picker.seen[0].mesh, item.mesh);
    EXPECT_EQ(picker.seen[0].lodCount, 1u);
    EXPECT_EQ(picker.seen[0].lod, kLodByDistance);
    EXPECT_EQ(picker.transform, item.transform);
    EXPECT_NEAR(picker.eye.z, 5.0f, 1e-4f);
    picker.lod = kLodByDistance;
    EXPECT_EQ(triangles(&picker), 24u);
    picker.lod = 1;
    EXPECT_EQ(triangles(nullptr), 24u);
}

// A sun from the side above: the box at (0, 2, 0) shadows the ground at x = 2; the ground at x = -3 is lit.
TEST_F(Window, ALitAndAShadowedPixelThroughTheLitMaterial) {
    const GpuTextureHandle_t into = target();
    const LightHandle_t sun = lighting->create({.kind = ELightKind::kDirectional, .direction = {1.0f, -1.0f, 0.0f},
                                                .color = glm::vec3{1.0f}, .intensity = 2.0f, .castsShadows = true});
    lights.push_back(sun);
    const MaterialId_t white = material("lit", {1.0f, 1.0f, 1.0f, 1.0f});
    const DrawItem_t ground{.mesh = plane(6.0f), .material = white};
    const DrawItem_t caster{.mesh = box(), .material = white, .transform = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 2.0f, 0.0f})};
    // Looking straight down from y = 10; +X is to the right of the image, the image row of z = 0 is the middle one.
    const ViewDesc_t view{.view = glm::lookAtRH(glm::vec3{0.0f, 10.0f, 0.0f}, glm::vec3{0.0f}, glm::vec3{0.0f, 0.0f, -1.0f}),
                          .projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 1.0f, 0.1f, 100.0f),
                          .target = into};
    ASSERT_TRUE(settle([&] {
        renderer->setView(view);
        renderer->submit(ground);
        renderer->submit(caster);
    })) << renderer->lastError();
    EXPECT_GE(renderer->stats().shadowViews, 1u);
    EXPECT_GE(renderer->stats().shadowDrawCalls, 1u);
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    const float pixelsPerMetre = static_cast<float>(kSize) / 2.0f / (10.0f * std::tan(glm::radians(30.0f)));
    const auto column = [&](float x) { return static_cast<uint32_t>(static_cast<float>(kSize) / 2.0f + x * pixelsPerMetre); };
    const Pixel_t lit = pixel(pixels, kSize, column(-3.0f), kSize / 2);
    const Pixel_t shadowed = pixel(pixels, kSize, column(2.0f), kSize / 2);
    EXPECT_GT(lit.r, 100);
    EXPECT_GT(lit.r, shadowed.r * 2) << "lit " << lit.r << ", shadowed " << shadowed.r;
}

TEST_F(Window, ATransparentObjectBlendsOverAnOpaqueOne) {
    ASSERT_TRUE(blendTemplate.valid()) << materials->lastError();
    const GpuTextureHandle_t into = target();
    const MeshHandle_t mesh = box();
    const DrawItem_t opaque{.mesh = mesh, .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f}),
                            .transform = glm::scale(glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 0.0f, -1.0f}), glm::vec3{2.0f})};
    const DrawItem_t glass{.mesh = mesh, .material = material("window_test_blend", {0.0f, 0.0f, 1.0f, 0.5f}),
                           .transform = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 0.0f, 1.0f})};
    ASSERT_TRUE(settle([&] {
        renderer->setView(frontView(into));
        renderer->submit(glass);  // submitted first: the renderer still draws it after the opaque box
        renderer->submit(opaque);
    }));
    const Pixel_t centre = pixel(graphics->readTexture(into), kSize, kSize / 2, kSize / 2);
    // The built-in templates are double sided, so the glass box blends twice at half alpha (back face, then front
    // face): a quarter of the red stays and three quarters are blue.
    EXPECT_NEAR(centre.r, 64, 10);
    EXPECT_NEAR(centre.b, 191, 10);
    EXPECT_LT(centre.g, 10);
}

TEST_F(Window, ASkinnedMeshDrawsWithItsBones) {
    const GpuTextureHandle_t into = target();
    const std::array<glm::mat4, 1> bones{glm::translate(glm::mat4{1.0f}, glm::vec3{1.5f, 0.0f, 0.0f})};
    const DrawItem_t item{.mesh = skinnedBox(), .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f}), .bones = bones};
    ASSERT_TRUE(settle([&] {
        renderer->setView(frontView(into));
        renderer->submit(item);
    })) << renderer->lastError();
    EXPECT_EQ(renderer->stats().batches, 1u);
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    const float pixelsPerMetre = static_cast<float>(kSize) / 2.0f / (5.0f * std::tan(glm::radians(30.0f)));
    const auto moved = static_cast<uint32_t>(static_cast<float>(kSize) / 2.0f + 1.5f * pixelsPerMetre);
    EXPECT_GT(pixel(pixels, kSize, moved, kSize / 2).r, 200);       // where the bone moved it
    EXPECT_LT(pixel(pixels, kSize, kSize / 2, kSize / 2).r, 50);    // not in its bind pose
}

TEST_F(Window, WorldSpaceTextDrawsPixels) {
    ASSERT_NE(font, kNoFamily) << text->lastError();
    const GpuTextureHandle_t into = target();
    const auto fill = [&] {
        renderer->setView(frontView(into));
        renderer->submitText({.family = font, .utf8 = "HELLO", .height = 1.0f, .color = {1.0f, 1.0f, 1.0f, 1.0f}});
    };
    ASSERT_TRUE(settle(fill)) << renderer->lastError();
    EXPECT_EQ(renderer->stats().textGlyphs, 5u);
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    int lit = 0;
    for (uint32_t y = 0; y < kSize; ++y) {
        for (uint32_t x = 0; x < kSize; ++x) {
            lit += pixel(pixels, kSize, x, y).r > 128 ? 1 : 0;
        }
    }
    EXPECT_GT(lit, 20);

    // A billboard faces the camera too.
    ASSERT_TRUE(settle([&] {
        renderer->setView(frontView(into));
        renderer->submitText({.family = font, .utf8 = "HI", .height = 1.0f, .color = {1.0f, 1.0f, 1.0f, 1.0f}, .billboard = true});
    }));
    EXPECT_EQ(renderer->stats().textGlyphs, 2u);
}

TEST_F(Window, ThePostStackOfAViewIsApplied) {
    // A custom effect, the way a game adds one (registered once per process; a repeated run finds it registered).
    std::ignore = postfx->registerEffect({.name = "window_test_invert",
                                          .shader = "test_postfx_invert",
                                          .parameters = {{.name = "amount", .type = EPostParamType::kFloat, .defaultValue = 1.0f}}});
    const PostStackId_t stack = postfx->createStack();
    ASSERT_TRUE(postfx->setEnabled(stack, "window_test_invert", true)) << postfx->lastError();
    const GpuTextureHandle_t into = target();
    ViewDesc_t view = frontView(into);
    view.clearColor = {0.1f, 0.2f, 0.3f, 1.0f};
    view.postStack = stack;
    ASSERT_TRUE(settle([&] { renderer->setView(view); }));
    const Pixel_t p = pixel(graphics->readTexture(into), kSize, kSize / 2, kSize / 2);
    EXPECT_NEAR(p.r, 230, 4);
    EXPECT_NEAR(p.g, 204, 4);
    EXPECT_NEAR(p.b, 179, 4);
    postfx->destroyStack(stack);
}

TEST_F(Window, DebugLinesDraw) {
    const GpuTextureHandle_t into = target();
    ASSERT_TRUE(settle([&] {
        renderer->setView(frontView(into));
        renderer->submitDebugLine({-3.0f, 0.0f, 0.0f}, {3.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f});
    }));
    EXPECT_EQ(renderer->stats().debugLines, 1u);
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    int green = 0;
    for (uint32_t y = kSize / 2 - 2; y <= kSize / 2 + 2; ++y) {
        green += pixel(pixels, kSize, kSize / 4, y).g > 200 ? 1 : 0;
    }
    EXPECT_GE(green, 1);
}

TEST_F(Window, DestroyedOrInvalidHandlesAreSkippedQuietly) {
    const GpuTextureHandle_t into = target();
    const MeshHandle_t mesh = box();
    const MaterialId_t red = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f});
    const MeshHandle_t live = box();
    renderer->destroyMesh(mesh);
    ASSERT_TRUE(settle([&] {
        renderer->setView(frontView(into));
        renderer->submit({.mesh = mesh, .material = red});            // stale mesh
        renderer->submit({.mesh = MeshHandle_t{}, .material = red});  // never valid
        renderer->submit({.mesh = live, .material = MaterialId_t{}}); // no material
    }));
    EXPECT_EQ(renderer->stats().batches, 0u);
    EXPECT_EQ(renderer->stats().triangles, 0u);
}

// --- scene depth for transparent materials ---

// A red box (front face at z = 1) and a blue quad that crosses that face at x = 0 under 45 degrees: left of the line
// the quad is -x metres in front of the face, right of it behind.
class SceneDepth : public Window {
protected:
    static constexpr float kFade = 0.5f;

    MaterialId_t fading(bool sceneDepth) {
        const std::string name = sceneDepth ? "window_test_soft" : "window_test_hard";
        MaterialTemplateId_t id = materials->findTemplate(name);
        if (!id.valid()) {
            MaterialTemplateDesc_t desc{.name = name};
            desc.passes[0].shader = "test_scene_depth";
            desc.parameters = {{.name = "base_color", .type = EMaterialParamType::kColor, .defaultValue = glm::vec4{0.0f, 0.0f, 1.0f, 1.0f}},
                               {.name = "fade_distance", .defaultValue = glm::vec4{kFade}}};
            desc.state = {.blend = EGpuBlend::kAlpha, .depthWrite = false, .cull = EGpuCullMode::kNone,
                          .queue = EMaterialQueue::kTransparent, .sceneDepth = sceneDepth};
            id = materials->createTemplate(desc);
            EXPECT_TRUE(id.valid()) << materials->lastError();
        }
        ownMaterials.push_back(materials->create(id));
        return ownMaterials.back();
    }

    std::vector<DrawItem_t> scene(MaterialId_t quadMaterial) {
        const glm::mat4 tilted = glm::rotate(glm::translate(glm::mat4{1.0f}, {0.0f, 0.0f, 1.0f}), glm::radians(45.0f), {0.0f, 1.0f, 0.0f});
        return {{.mesh = quad(), .material = quadMaterial, .transform = tilted},
                {.mesh = box(), .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f}), .transform = glm::scale(glm::mat4{1.0f}, glm::vec3{2.0f})}};
    }

    // The pixel that shows a world position in a view with an explicit rectangle.
    static Pixel_t shown(const std::vector<std::byte>& pixels, uint32_t targetWidth, const ViewDesc_t& view, const glm::vec3& at) {
        const glm::vec4 clip = view.projection * view.view * glm::vec4{at, 1.0f};
        const float u = clip.x / clip.w * 0.5f + 0.5f;
        const float v = 0.5f - clip.y / clip.w * 0.5f;
        return pixel(pixels, targetWidth, view.x + static_cast<uint32_t>(u * static_cast<float>(view.width)),
                     view.y + static_cast<uint32_t>(v * static_cast<float>(view.height)));
    }

    // Blue of the quad `gap` metres in front of the box face (gap < 0: behind it).
    static int blueAt(const std::vector<std::byte>& pixels, uint32_t targetWidth, const ViewDesc_t& view, float gap) {
        return shown(pixels, targetWidth, view, {-gap, 0.0f, 1.0f + gap}).b;
    }

    static void expectSoft(const std::vector<std::byte>& pixels, uint32_t targetWidth, const ViewDesc_t& view, int tolerance) {
        EXPECT_NEAR(blueAt(pixels, targetWidth, view, 0.1f), 51, tolerance);    // 0.1 / kFade
        EXPECT_NEAR(blueAt(pixels, targetWidth, view, 0.25f), 128, tolerance);  // 0.25 / kFade
        EXPECT_GT(blueAt(pixels, targetWidth, view, 0.7f), 250);
        EXPECT_LT(blueAt(pixels, targetWidth, view, -0.2f), 5);  // the depth test stays
    }
};

TEST_F(SceneDepth, ATransparentQuadFadesWhereItMeetsTheOpaqueBox) {
    const GpuTextureHandle_t into = target(256, 256);
    ViewDesc_t view = frontView(into);
    view.width = view.height = 256;
    const std::vector<DrawItem_t> items = scene(fading(true));
    ASSERT_TRUE(settle([&] {
        renderer->setView(view);
        renderer->submit(items);
    })) << renderer->lastError();
    expectSoft(graphics->readTexture(into), 256, view, 12);
    EXPECT_EQ(renderer->stats().passes, 3u);  // opaque, linear depth, transparent
    EXPECT_EQ(renderer->stats().drawCalls, 3u);
    EXPECT_EQ(renderer->stats().batches, 2u);
}

TEST_F(SceneDepth, WithoutTheFlagTheQuadIsCutHardInOnePass) {
    const GpuTextureHandle_t into = target(256, 256);
    ViewDesc_t view = frontView(into);
    view.width = view.height = 256;
    const std::vector<DrawItem_t> items = scene(fading(false));
    ASSERT_TRUE(settle([&] {
        renderer->setView(view);
        renderer->submit(items);
    })) << renderer->lastError();
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    EXPECT_GT(blueAt(pixels, 256, view, 0.1f), 250);
    EXPECT_LT(blueAt(pixels, 256, view, -0.1f), 5);
    EXPECT_EQ(renderer->stats().passes, 1u);
    EXPECT_EQ(renderer->stats().drawCalls, 2u);
}

// Two rectangles of one target (perspective and orthographic, different sizes) and a third view into another texture.
TEST_F(SceneDepth, ViewsOfDifferentSizesEachReadTheirOwnDepth) {
    const GpuTextureHandle_t shared = target(400, 256);
    const GpuTextureHandle_t other = target(180, 180);
    ViewDesc_t left = frontView(shared);
    left.width = left.height = 256;
    ViewDesc_t right = viewFrom(4.0f, shared);
    right.x = 256;
    right.y = 40;
    right.width = right.height = 144;
    right.projection = glm::orthoRH_ZO(-1.5f, 1.5f, -1.5f, 1.5f, 0.5f, 30.0f);
    ViewDesc_t third = viewFrom(3.5f, other);
    third.width = third.height = 180;
    const std::vector<DrawItem_t> items = scene(fading(true));
    ASSERT_TRUE(settle([&] {
        renderer->setView(left);
        renderer->setView(right);
        renderer->setView(third);
        renderer->submit(items);
    })) << renderer->lastError();
    EXPECT_EQ(renderer->stats().passes, 9u);
    const std::vector<std::byte> pixels = graphics->readTexture(shared);
    expectSoft(pixels, 400, left, 12);
    expectSoft(pixels, 400, right, 16);
    expectSoft(graphics->readTexture(other), 180, third, 12);
}

TEST_F(SceneDepth, TheFadeIsTheSameWithRenderScale) {
    const GpuTextureHandle_t into = target(256, 256);
    ViewDesc_t view = frontView(into);
    view.width = view.height = 256;
    const std::vector<DrawItem_t> items = scene(fading(true));
    for (const float scale : {0.5f, 2.0f}) {
        ASSERT_TRUE(vars->set("render_scale", scale).has_value());
        vars->commit();
        const bool settled = settle([&] {
            renderer->setView(view);
            renderer->submit(items);
        });
        vars->clear("render_scale", EVarSource::kUser);
        vars->commit();
        ASSERT_TRUE(settled) << renderer->lastError();
        SCOPED_TRACE(scale);
        expectSoft(graphics->readTexture(into), 256, view, 16);
    }
}

// --- the history of a view ---

// What the count pass saw, once per render() of a stack with the effect. The modules live as long as the process, and so do
// the effects: the log is static.
struct HistoryFrame_t {
    PostRenderDesc_t desc;
    bool kept = false;  // the kept image is there
};
std::vector<HistoryFrame_t> historyLog;

// Adds 0.1 per frame to the kept image (fragment_count of test_postfx_kept.hlsl).
uint32_t countStep(const PostPassContext_t& context, std::span<std::byte> block, void*) {
    historyLog.push_back({.desc = *context.frame, .kept = context.historyValid});
    constexpr glm::vec4 kStep{0.1f};
    std::memcpy(block.data(), &kStep, sizeof(kStep));
    return sizeof(kStep);
}

bool sameBits(const glm::mat4& a, const glm::mat4& b) {
    return std::memcmp(&a, &b, sizeof(a)) == 0;
}

class ViewHistory : public Window {
protected:
    static constexpr char kCount[] = "window_test_history";
    static constexpr char kJitter[] = "window_test_jitter";

    void SetUp() override {
        Window::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        // At the size of the scene, before everything else (a repeated run finds both registered).
        std::ignore = postfx->registerEffect({.name = kCount,
                                              .shader = "test_postfx_kept",
                                              .parameters = {{.name = "step", .defaultValue = 0.1f}},
                                              .relativeTo = "",
                                              .prePasses = {{.entry = "fragment_count", .halvings = 1, .setup = countStep, .keep = true}},
                                              .stage = EPostStage::kScene});
        // Leaves the picture as it is.
        std::ignore = postfx->registerEffect({.name = kJitter,
                                              .shader = "test_postfx_invert",
                                              .parameters = {{.name = "amount", .defaultValue = 0.0f}},
                                              .needs = EPostNeed::kJitter,
                                              .jitterSamples = 8});
        stack = postfx->createStack();
        ASSERT_TRUE(postfx->setEnabled(stack, kCount, true)) << postfx->lastError();
    }

    void TearDown() override {
        if (stack.valid()) {
            postfx->destroyStack(stack);
        }
        if (hasWindow) {
            renderer->setLodPicker(nullptr);
            vars->clear("render_scale", EVarSource::kUser);
            vars->commit();
        }
        Window::TearDown();
    }

    ViewDesc_t view(GpuTextureHandle_t into, uint32_t historyId, float distance = 5.0f) const {
        ViewDesc_t desc = viewFrom(distance, into);
        desc.postStack = stack;
        desc.historyId = historyId;
        return desc;
    }

    // One frame like a host's, and what the count pass saw in each of its views.
    static std::vector<HistoryFrame_t> draw(const std::vector<ViewDesc_t>& views, const std::vector<DrawItem_t>& items = {}) {
        pump();
        historyLog.clear();
        clock += 1.0f / 60.0f;
        lighting->beginFrame();
        renderer->beginFrame({.timeSeconds = clock, .deltaSeconds = 1.0f / 60.0f});
        for (const ViewDesc_t& desc : views) {
            renderer->setView(desc);
        }
        renderer->submit(items);
        renderer->endFrame();
        return historyLog;
    }

    // The number of frames the picture shows (0.1 each).
    int counted(GpuTextureHandle_t from, uint32_t width = kSize, uint32_t x = kSize / 2) const {
        return static_cast<int>(std::lround(pixel(graphics->readTexture(from), width, x, 4).r / 25.5));
    }

    static inline float clock = 0.0f;
    PostStackId_t stack;
};

TEST_F(ViewHistory, TheMatricesOfTheLastFrameArrive) {
    const GpuTextureHandle_t into = target();
    const ViewDesc_t first = view(into, 7, 5.0f);
    ViewDesc_t second = view(into, 7, 6.0f);
    second.projection = glm::perspectiveRH_ZO(glm::radians(50.0f), 1.0f, 0.1f, 100.0f);
    ASSERT_TRUE(settle([&] { renderer->setView(first); }));
    ASSERT_EQ(draw({first}).size(), 1u);
    const HistoryFrame_t seen = draw({second}).at(0);
    EXPECT_TRUE(seen.desc.historyValid);
    EXPECT_TRUE(seen.kept);
    EXPECT_EQ(seen.desc.historyId, 7u);
    EXPECT_TRUE(sameBits(seen.desc.previousView, first.view));
    EXPECT_TRUE(sameBits(seen.desc.previousProjection, first.projection));
    EXPECT_TRUE(sameBits(seen.desc.view, second.view));
    EXPECT_TRUE(sameBits(seen.desc.projection, second.projection));  // nobody wants jitter: the game's own bits
    EXPECT_EQ(seen.desc.jitter, glm::vec2{0.0f});
    EXPECT_EQ(seen.desc.previousJitter, glm::vec2{0.0f});
    EXPECT_FLOAT_EQ(seen.desc.deltaSeconds, 1.0f / 60.0f);

    std::ignore = draw({});  // a frame without the view: the last matrices are two frames old, and so says the time
    const HistoryFrame_t later = draw({first}).at(0);
    EXPECT_TRUE(later.desc.historyValid);
    EXPECT_TRUE(sameBits(later.desc.previousView, second.view));
    EXPECT_FLOAT_EQ(later.desc.deltaSeconds, 2.0f / 60.0f);

    for (int i = 0; i < 6; ++i) {  // pictures drawn on the side in the same frame of the host: neither time nor age
        renderer->beginFrame({.timeSeconds = clock, .deltaSeconds = 1.0f / 60.0f});
        renderer->endFrame();
    }
    const HistoryFrame_t after = draw({first}).at(0);
    EXPECT_TRUE(after.desc.historyValid);
    EXPECT_FLOAT_EQ(after.desc.deltaSeconds, 1.0f / 60.0f);

    ViewDesc_t cut = second;
    cut.cameraCut = true;
    const HistoryFrame_t jumped = draw({cut}).at(0);
    EXPECT_FALSE(jumped.desc.historyValid);
    EXPECT_FALSE(jumped.kept);
    EXPECT_TRUE(sameBits(jumped.desc.previousView, cut.view));  // nothing moved
    EXPECT_TRUE(sameBits(jumped.desc.previousProjection, cut.projection));
    EXPECT_TRUE(draw({second}).at(0).desc.historyValid);
}

TEST_F(ViewHistory, AKeptImageCountsUntilTheCameraJumpsTheSizeChangesOrTheViewIsGone) {
    const GpuTextureHandle_t into = target();
    ViewDesc_t desc = view(into, 7);
    ASSERT_TRUE(settle([&] { renderer->setView(desc); }));
    const auto expect = [&](int wanted, const ViewDesc_t& shown, const char* what) {
        std::ignore = draw({shown});
        EXPECT_EQ(counted(shown.target), wanted) << what;
    };
    ViewDesc_t cut = desc;
    cut.cameraCut = true;
    expect(1, cut, "a cut");
    expect(2, desc, "after the cut");
    expect(3, desc, "the next frame");
    std::ignore = draw({});
    expect(4, desc, "one frame without the view");
    ViewDesc_t part = desc;
    part.height = 40;
    expect(1, part, "a new size");
    expect(2, part, "which stays");
    expect(1, desc, "the old size again");
    expect(2, desc, "which stays");
    ASSERT_TRUE(vars->set("render_scale", 0.5f).has_value());
    vars->commit();
    expect(1, desc, "render_scale");
    expect(2, desc, "which stays");
    for (int i = 0; i < 4; ++i) {
        std::ignore = draw({});
    }
    expect(1, desc, "more than 3 frames without the view");
    desc.historyId = 0;
    expect(1, desc, "without an id nothing is kept");
    const HistoryFrame_t seen = draw({desc}).at(0);
    EXPECT_FALSE(seen.desc.historyValid);
    EXPECT_TRUE(sameBits(seen.desc.previousView, desc.view));
    EXPECT_FLOAT_EQ(seen.desc.deltaSeconds, 1.0f / 60.0f);
}

TEST_F(ViewHistory, TwoViewsOfAFrameDoNotMix) {
    const GpuTextureHandle_t into = target(kSize * 2, kSize);
    ViewDesc_t left = view(into, 1, 5.0f);
    left.width = kSize;
    ViewDesc_t right = view(into, 2, 8.0f);
    right.width = kSize;
    right.x = kSize;
    ASSERT_TRUE(settle([&] { renderer->setView(left); }));
    left.cameraCut = true;
    std::ignore = draw({left});
    left.cameraCut = false;
    std::ignore = draw({left});
    std::ignore = draw({left, right});
    const std::vector<HistoryFrame_t> seen = draw({right, left});  // the order does not matter
    ASSERT_EQ(seen.size(), 2u);
    EXPECT_TRUE(sameBits(seen[0].desc.previousView, right.view));
    EXPECT_TRUE(sameBits(seen[1].desc.previousView, left.view));
    EXPECT_EQ(counted(into, kSize * 2, kSize / 2), 4);
    EXPECT_EQ(counted(into, kSize * 2, kSize + kSize / 2), 2);

    right.historyId = 1;
    const std::vector<HistoryFrame_t> shared = draw({left, right});
    ASSERT_EQ(shared.size(), 2u);
    EXPECT_TRUE(shared[0].desc.historyValid);
    EXPECT_FALSE(shared[1].desc.historyValid);
    EXPECT_EQ(shared[1].desc.historyId, 0u);
    EXPECT_TRUE(std::string{renderer->lastError()}.contains("historyId 1")) << renderer->lastError();
    EXPECT_TRUE(draw({left}).at(0).desc.historyValid);
}

// Remembers what it was asked with.
class CAskedLodPicker final : public ILodPicker {
public:
    void pick(const LodView_t& view, std::span<LodRequest_t>) override { projection = view.projection; }
    glm::mat4 projection{0.0f};
};

TEST_F(ViewHistory, JitterMovesOnlyThePictureAndAddsUpToZero) {
    ASSERT_TRUE(postfx->setEnabled(stack, kJitter, true)) << postfx->lastError();
    lights.push_back(lighting->create({.kind = ELightKind::kDirectional, .direction = {1.0f, -1.0f, -0.5f}, .intensity = 2.0f, .castsShadows = true}));
    CAskedLodPicker picker;
    renderer->setLodPicker(&picker);

    // The left and the upper edge of the quad lie on the centre of pixel (20, 20), so a jitter to the right or down
    // uncovers it.
    const GpuTextureHandle_t into = target();
    ViewDesc_t desc = view(into, 7);
    desc.projection = glm::orthoRH_ZO(0.0f, 64.0f, 0.0f, 64.0f, 0.1f, 100.0f);  // one unit per pixel, y up
    const MeshHandle_t mesh = quad();                                          // 3 x 3 around the origin
    const std::array lods{mesh};
    const glm::vec3 centre{20.5f + 15.0f, 64.0f - 20.5f - 15.0f, 0.0f};
    const DrawItem_t item{.mesh = mesh, .material = material("unlit", {0.0f, 1.0f, 0.0f, 1.0f}),
                          .transform = glm::scale(glm::translate(glm::mat4{1.0f}, centre), glm::vec3{10.0f, 10.0f, 1.0f}), .lods = lods};
    ASSERT_TRUE(settle([&] {
        renderer->setView(desc);
        renderer->submit(item);
    }));

    std::vector<HistoryFrame_t> frames;
    for (int i = 0; i < 9; ++i) {
        frames.push_back(draw({desc}, {item}).at(0));
        EXPECT_TRUE(sameBits(picker.projection, desc.projection)) << "LODs are picked without the jitter";
    }
    glm::vec2 sum{0.0f};
    for (int i = 0; i < 8; ++i) {
        const PostRenderDesc_t& now = frames[i].desc;
        const PostRenderDesc_t& next = frames[i + 1].desc;
        sum += now.jitter;
        EXPECT_LE(std::abs(now.jitter.x), 0.5f);
        EXPECT_LE(std::abs(now.jitter.y), 0.5f);
        EXPECT_NE(now.jitter, next.jitter);
        EXPECT_EQ(next.previousJitter, now.jitter);
        EXPECT_EQ(next.historyFrames, now.historyFrames + 1);
        EXPECT_TRUE(sameBits(next.previousProjection, now.projection));
        EXPECT_EQ(now.sun.matrices, next.sun.matrices) << "shadows do not move with the jitter";
        // A point of the scene is drawn `jitter` pixels to the right and down.
        const glm::vec4 point{12.0f, 30.0f, -5.0f, 1.0f};
        const glm::vec4 moved = now.projection * now.view * point;
        const glm::vec4 still = desc.projection * desc.view * point;
        EXPECT_NEAR((moved.x / moved.w - still.x / still.w) * 32.0f, now.jitter.x, 1e-3f);
        EXPECT_NEAR((moved.y / moved.w - still.y / still.w) * -32.0f, now.jitter.y, 1e-3f);
    }
    EXPECT_NEAR(sum.x, 0.0f, 1e-5f);
    EXPECT_NEAR(sum.y, 0.0f, 1e-5f);
    EXPECT_EQ(frames[8].desc.jitter, frames[0].desc.jitter);  // the pattern repeats

    // The same in perspective, where w is the distance.
    ViewDesc_t deep = view(into, 8);
    const PostRenderDesc_t shown = draw({deep}).at(0).desc;
    EXPECT_NE(shown.jitter, glm::vec2{0.0f});
    const glm::vec4 point{0.3f, 0.7f, -4.0f, 1.0f};
    const glm::vec4 moved = shown.projection * shown.view * point;
    const glm::vec4 still = deep.projection * deep.view * point;
    EXPECT_NEAR((moved.x / moved.w - still.x / still.w) * 32.0f, shown.jitter.x, 1e-3f);
    EXPECT_NEAR((moved.y / moved.w - still.y / still.w) * -32.0f, shown.jitter.y, 1e-3f);

    // In the picture. Without the count effect, which paints over it: the places are those of the frames above.
    ASSERT_TRUE(postfx->setEnabled(stack, kCount, false));
    uint32_t uncovered = 0;
    for (int i = 1; i <= 8; ++i) {
        std::ignore = draw({desc}, {item});
        const glm::vec2 jitter = frames[i % 8].desc.jitter;
        const Pixel_t corner = pixel(graphics->readTexture(into), kSize, 20, 20);
        const bool covered = jitter.x < 0.0f && jitter.y < 0.0f;
        EXPECT_EQ(corner.g > 128, covered) << "jitter " << jitter.x << ", " << jitter.y;
        uncovered += covered ? 0 : 1;
    }
    EXPECT_GT(uncovered, 0u);
    EXPECT_LT(uncovered, 8u);

    // Without an id: the game's own bits.
    ASSERT_TRUE(postfx->setEnabled(stack, kCount, true));
    desc.historyId = 0;
    const HistoryFrame_t plain = draw({desc}, {item}).at(0);
    EXPECT_TRUE(sameBits(plain.desc.projection, desc.projection));
    EXPECT_EQ(plain.desc.jitter, glm::vec2{0.0f});

    // A picture of a quarter of the pixels needs four times as many places.
    vars->set("render_scale", 0.5f);
    vars->commit();
    const ViewDesc_t small = view(into, 9);
    std::vector<glm::vec2> places;
    for (int i = 0; i < 33; ++i) {
        places.push_back(draw({small}, {item}).at(0).desc.jitter);
    }
    EXPECT_EQ(places[32], places[0]);
    EXPECT_EQ(std::ranges::count(places, places[0]), 2);
}

// The same scene with and without an id, when no effect wants a history: the same passes and the same picture.
TEST_F(ViewHistory, AnIdCostsNothingWithoutAnEffectThatWantsIt) {
    ASSERT_TRUE(postfx->setEnabled(stack, kCount, false));
    ASSERT_TRUE(postfx->setEnabled(stack, kPostTonemap, true));
    const GpuTextureHandle_t into = target();
    const std::vector<DrawItem_t> items{{.mesh = box(), .material = material("unlit", {0.8f, 0.4f, 0.1f, 1.0f}),
                                         .transform = glm::rotate(glm::mat4{1.0f}, 0.5f, {0.3f, 1.0f, 0.0f})}};
    ASSERT_TRUE(settle([&] {
        renderer->setView(view(into, 0));
        renderer->submit(items);
    }));
    const RenderStats_t before = renderer->stats();
    const PostFxStats_t postBefore = postfx->stats();
    const std::vector<std::byte> picture = graphics->readTexture(into);
    for (int i = 0; i < 3; ++i) {
        std::ignore = draw({view(into, 7)}, items);
        EXPECT_TRUE(graphics->readTexture(into) == picture);
    }
    EXPECT_EQ(renderer->stats().passes, before.passes);
    EXPECT_EQ(renderer->stats().drawCalls, before.drawCalls);
    EXPECT_EQ(postfx->stats().passes, postBefore.passes);
    EXPECT_LE(postfx->stats().targets, postBefore.targets);
}

// --- the surface pass ---

class Surface : public Window {
protected:
    static constexpr char kEffect[] = "window_test_surface";
    static constexpr uint32_t kPixels = 128;
    enum EMode : int { kNormal, kNormalByCompute, kRoughness, kLastFrame, kPicture };

    void SetUp() override {
        Window::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        std::ignore = postfx->registerEffect({.name = kEffect,
                                              .shader = "test_postfx_surface",
                                              .parameters = {{.name = "mode", .type = EPostParamType::kInt, .defaultValue = 0}},
                                              .prePasses = {{.entry = "compute_surface", .compute = true}},
                                              .viewMatrices = true,
                                              .needs = EPostNeed::kSurface});
        stack = postfx->createStack();
        ASSERT_TRUE(postfx->setEnabled(stack, kEffect, true)) << postfx->lastError();
    }

    void TearDown() override {
        if (stack.valid()) {
            postfx->destroyStack(stack);
        }
        if (hasWindow) {
            vars->clear("render_scale", EVarSource::kUser);
            vars->clear("graphics_gpu_times", EVarSource::kUser);
            vars->commit();
        }
        Window::TearDown();
    }

    // What the effect writes, not rounded to 8 bits.
    GpuTextureHandle_t floatTarget(uint32_t width = kPixels, uint32_t height = kPixels) {
        targets.push_back(graphics->createTexture({.width = width, .height = height, .format = EGpuFormat::kRgba16Float,
                                                   .usage = EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled,
                                                   .debugName = "surface-test-target"}, {}));
        EXPECT_TRUE(targets.back().valid()) << graphics->lastError();
        return targets.back();
    }

    ViewDesc_t view(GpuTextureHandle_t into) const {
        ViewDesc_t desc = frontView(into);
        desc.postStack = stack;
        return desc;
    }

    // The game's own material of test_surface.hlsl.
    MaterialId_t own(const std::string& name, bool withSurface, bool alphaTest = false, float alpha = 1.0f, bool lights = false) {
        MaterialTemplateId_t id = materials->findTemplate(name);
        if (!id.valid()) {
            MaterialTemplateDesc_t desc{.name = name};
            desc.passes[0].shader = "test_surface";
            desc.parameters = {{.name = "base_color", .type = EMaterialParamType::kColor, .defaultValue = glm::vec4{1.0f}},
                               {.name = "roughness", .defaultValue = glm::vec4{0.25f}},
                               {.name = "reflectance", .defaultValue = glm::vec4{0.6f}}};
            desc.textures = {{.name = "base_color_map"}};
            desc.state.cull = EGpuCullMode::kNone;
            desc.state.queue = alphaTest ? EMaterialQueue::kAlphaTest : EMaterialQueue::kOpaque;
            if (withSurface) {
                desc.surface = {.shader = "test_surface", .fragmentEntry = "fragment_surface"};
            }
            if (lights) {
                desc.surface.defines = {{.name = "TEST_LIGHTS_IN_SURFACE"}};
            }
            id = materials->createTemplate(desc);
            EXPECT_TRUE(id.valid()) << materials->lastError();
        }
        ownMaterials.push_back(materials->create(id));
        EXPECT_TRUE(materials->setColor(ownMaterials.back(), "base_color", {1.0f, 1.0f, 1.0f, alpha}));
        return ownMaterials.back();
    }

    std::vector<glm::vec4> shot(const ViewDesc_t& from, const std::vector<DrawItem_t>& items, EMode mode) {
        EXPECT_TRUE(postfx->setInt(stack, kEffect, "mode", mode));
        EXPECT_TRUE(settle([&] {
            renderer->setView(from);
            renderer->submit(items);
        }));
        return texels(from.target);
    }

    static std::vector<glm::vec4> texels(GpuTextureHandle_t from) {
        const std::vector<std::byte> bytes = graphics->readTexture(from);
        std::vector<glm::vec4> result(bytes.size() / 8);
        for (size_t i = 0; i < result.size(); ++i) {
            uint64_t half = 0;
            std::memcpy(&half, bytes.data() + i * 8, 8);
            result[i] = glm::unpackHalf4x16(half);
        }
        return result;
    }

    static constexpr size_t kCentre = kPixels / 2 * kPixels + kPixels / 2;

    static void expectNormal(const glm::vec4& texel, const glm::vec3& normal, float tolerance = 0.003f) {
        const glm::vec3 wanted = glm::normalize(normal);
        EXPECT_EQ(texel.w, 1.0f) << "nothing drawn";
        EXPECT_NEAR(texel.x, wanted.x, tolerance);
        EXPECT_NEAR(texel.y, wanted.y, tolerance);
        EXPECT_NEAR(texel.z, wanted.z, tolerance);
    }

    // The face of a box or quad that looks along +Z before `turn`, as test_surface.hlsl leans it.
    static glm::vec3 leaning(const glm::mat4& turn) {
        glm::vec3 n = glm::mat3{turn} * glm::vec3{0.0f, 0.0f, 1.0f};
        n.x -= n.z * 0.5f;
        return n;
    }

    static glm::mat4 turned() {
        return glm::rotate(glm::rotate(glm::mat4{1.0f}, 0.4f, {0.0f, 1.0f, 0.0f}), -0.3f, {1.0f, 0.0f, 0.0f});
    }

    PostStackId_t stack;
};

TEST_F(Surface, ALitBoxHasItsNormalRoughnessAndReflectance) {
    const ViewDesc_t from = view(floatTarget());
    const MaterialId_t plastic = material("lit", {1.0f, 1.0f, 1.0f, 1.0f});
    materials->setFloat(plastic, "roughness", 0.3f);
    materials->setFloat(plastic, "specular", 0.05f);
    const std::vector<DrawItem_t> items{{.mesh = box(), .material = plastic, .transform = turned()}};
    const glm::vec3 normal = glm::mat3{turned()} * glm::vec3{0.0f, 0.0f, 1.0f};
    for (const EMode mode : {kNormal, kNormalByCompute}) {
        SCOPED_TRACE(mode);
        const std::vector<glm::vec4> image = shot(from, items, mode);
        expectNormal(image[kCentre], normal);
        EXPECT_EQ(image[0].w, 0.0f) << "the sky is no surface";
    }
    const glm::vec4 dull = shot(from, items, kRoughness)[kCentre];
    EXPECT_NEAR(dull.x, 0.3f, 0.001f);
    EXPECT_NEAR(dull.y, 0.05f, 0.001f);
    // Metal mirrors with its own colour.
    materials->setFloat(plastic, "metallic", 1.0f);
    EXPECT_NEAR(shot(from, items, kRoughness)[kCentre].y, 1.0f, 0.001f);
    materials->setColor(plastic, "base_color", {0.0f, 0.0f, 0.0f, 1.0f});
    EXPECT_GT(shot(from, items, kRoughness)[kCentre].y, 0.0f) << "0 would mean unknown";
}

TEST_F(Surface, ALitNormalMapAndMapsArriveAndUnlitMirrorsNothing) {
    const ViewDesc_t from = view(floatTarget());
    const MaterialId_t lit = material("lit", {1.0f, 1.0f, 1.0f, 1.0f});
    const auto pixel = [&](const std::array<uint8_t, 4>& rgba) {
        targets.push_back(graphics->createTexture({.width = 1, .height = 1, .format = EGpuFormat::kRgba8Unorm}, std::as_bytes(std::span{rgba})));
        return targets.back();
    };
    materials->setTexture(lit, "normal_map", pixel({218, 128, 218, 255}));  // 45 degrees along u
    materials->setTexture(lit, "metallic_roughness_map", pixel({0, 128, 0, 255}));
    materials->setFloat(lit, "roughness", 1.0f);
    const MeshHandle_t mesh = box();
    const glm::vec4 texel = shot(from, {{.mesh = mesh, .material = lit}}, kNormal)[kCentre];
    EXPECT_EQ(texel.w, 1.0f);
    EXPECT_NEAR(std::abs(texel.x), std::sqrt(0.5f), 0.01f);
    EXPECT_NEAR(texel.z, std::sqrt(0.5f), 0.01f);
    EXPECT_NEAR(shot(from, {{.mesh = mesh, .material = lit}}, kRoughness)[kCentre].x, 128.0f / 255.0f, 0.001f);

    const glm::vec4 plain = shot(from, {{.mesh = mesh, .material = material("unlit", {1.0f, 1.0f, 1.0f, 1.0f})}}, kRoughness)[kCentre];
    EXPECT_EQ(plain.x, 1.0f);
    EXPECT_NEAR(plain.y, 0.001f, 0.0001f);
}

// glTF's rule: red leans the normal to where u grows, green to where v shrinks (up in the picture). It must not matter how the
// texture lies on the mesh, nor from which side one looks.
TEST_F(Surface, ANormalMapLeansTheNormalAsGltfSays) {
    ViewDesc_t from = view(floatTarget());
    const auto pixel = [&](const std::array<uint8_t, 4>& rgba) {
        targets.push_back(graphics->createTexture({.width = 1, .height = 1, .format = EGpuFormat::kRgba8Unorm}, std::as_bytes(std::span{rgba})));
        return targets.back();
    };
    const std::array maps{pixel({218, 128, 218, 255}), pixel({128, 218, 218, 255})};
    constexpr std::array kNames{"red", "green"};
    for (const bool mirrorU : {false, true}) {
        for (const bool mirrorV : {false, true}) {
            const auto corner = [&](float x, float y) {
                const glm::vec2 uv{x * 0.5f + 0.5f, 0.5f - y * 0.5f};  // v grows downwards
                return Vertex_t{.position = {x, y, 0.0f}, .normal = {0.0f, 0.0f, 1.0f},
                                .uv = {mirrorU ? 1.0f - uv.x : uv.x, mirrorV ? 1.0f - uv.y : uv.y}};
            };
            const std::array vertices{corner(-1.0f, -1.0f), corner(1.0f, -1.0f), corner(1.0f, 1.0f), corner(-1.0f, 1.0f)};
            meshes.push_back(renderer->createMesh(makeMeshDesc<Vertex_t, uint32_t>("mapped quad", vertices, std::array<uint32_t, 6>{0, 1, 2, 0, 2, 3})));
            for (size_t map = 0; map < maps.size(); ++map) {
                const MaterialId_t lit = material("lit", {1.0f, 1.0f, 1.0f, 1.0f});
                materials->setTexture(lit, "normal_map", maps[map]);
                const glm::vec3 lean = map == 0 ? glm::vec3{mirrorU ? -1.0f : 1.0f, 0.0f, 0.0f} : glm::vec3{0.0f, mirrorV ? -1.0f : 1.0f, 0.0f};
                for (const float side : {1.0f, -1.0f}) {
                    SCOPED_TRACE(testing::Message() << kNames[map] << ", u mirrored " << mirrorU << ", v mirrored " << mirrorV << ", from z " << side);
                    from.view = glm::lookAtRH(glm::vec3{0.0f, 0.0f, 3.0f * side}, glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
                    expectNormal(shot(from, {{.mesh = meshes.back(), .material = lit}}, kNormal)[kCentre], glm::vec3{0.0f, 0.0f, 1.0f} + lean, 0.01f);
                }
            }
        }
    }
}

// The pairing that no other test has: the vertex shader of a game with a fragment shader of the engine.
TEST_F(Surface, AMaterialWithoutASurfaceShaderGivesTheNormalOfItsFaces) {
    const MaterialId_t plain = own("window_test_no_surface", false);
    const std::vector<DrawItem_t> items{{.mesh = box(), .material = plain, .transform = turned()}};
    const ViewDesc_t from = view(floatTarget());
    const std::vector<glm::vec4> image = shot(from, items, kNormal);
    expectNormal(image[kCentre], leaning(turned()));
    EXPECT_EQ(image[0].w, 0.0f);
    EXPECT_EQ(materials->lastError(plain), "");
    const glm::vec4 rough = shot(from, items, kRoughness)[kCentre];
    EXPECT_EQ(rough.x, 1.0f);
    EXPECT_EQ(rough.y, 0.0f) << "unknown";

    // Seen from behind the normal turns around: it always looks to the camera.
    ViewDesc_t behind = from;
    behind.view = glm::lookAtRH(glm::vec3{0.0f, 0.0f, -5.0f}, glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    expectNormal(shot(behind, items, kNormal)[kCentre], -leaning(turned()));
    // Far away, where the depth buffer has hardly any steps left, and without perspective.
    ViewDesc_t far = from;
    far.view = glm::lookAtRH(glm::vec3{0.0f, 0.0f, 400.0f}, glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    far.projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 1.0f, 0.1f, 1000.0f);
    const DrawItem_t large{.mesh = items[0].mesh, .material = plain, .transform = turned() * glm::scale(glm::mat4{1.0f}, glm::vec3{60.0f})};
    expectNormal(shot(far, {large}, kNormal)[kCentre], leaning(turned()), 0.01f);
    ViewDesc_t flat = from;
    flat.projection = glm::orthoRH_ZO(-2.0f, 2.0f, -2.0f, 2.0f, 0.1f, 100.0f);
    expectNormal(shot(flat, items, kNormal)[kCentre], leaning(turned()));
}

TEST_F(Surface, AMaterialsOwnSurfaceShaderDrawsInstancedSkinnedAndDynamicMeshes) {
    const ViewDesc_t from = view(floatTarget());
    const glm::mat4 half = glm::scale(glm::mat4{1.0f}, glm::vec3{0.8f});
    const auto at = [&](float x) { return glm::translate(glm::mat4{1.0f}, {x, 0.0f, -x * 0.5f}) * turned() * half; };  // undoes the lean
    const auto shown = [](const std::vector<glm::vec4>& image, float x) {
        const float pixelsPerMetre = static_cast<float>(kPixels) / 2.0f / (5.0f * std::tan(glm::radians(30.0f)));
        return image[kPixels / 2 * kPixels + static_cast<size_t>(static_cast<float>(kPixels) / 2.0f + x * pixelsPerMetre)];
    };
    const MeshData_t data = makeBoxMesh("dynamic");
    const MeshHandle_t dynamic = renderer->createMesh({.debugName = "dynamic", .maxVertices = 64, .maxIndices = 64});
    meshes.push_back(dynamic);
    ASSERT_TRUE(renderer->updateMesh(dynamic, std::as_bytes(std::span{data.vertices}), std::as_bytes(std::span{data.indices})));
    const std::array bones{turned()};

    for (const bool withSurface : {true, false}) {
        SCOPED_TRACE(withSurface);
        const MaterialId_t mine = own(withSurface ? "window_test_own_surface" : "window_test_no_surface", withSurface);
        const MeshHandle_t mesh = box();
        const std::vector<glm::vec4> row = shot(from, {{.mesh = mesh, .material = mine, .transform = at(-1.5f)},
                                                       {.mesh = mesh, .material = mine, .transform = at(0.0f)},
                                                       {.mesh = mesh, .material = mine, .transform = at(1.5f)}}, kNormal);
        EXPECT_EQ(renderer->stats().surfaceDrawCalls, 1u) << "one instanced draw";
        for (const float x : {-1.5f, 0.0f, 1.5f}) {
            SCOPED_TRACE(x);
            expectNormal(shown(row, x), leaning(turned()));
        }
        // The bone turns the box, not the transform.
        expectNormal(shot(from, {{.mesh = skinnedBox(), .material = mine, .bones = bones}}, kNormal)[kCentre], leaning(turned()));
        expectNormal(shot(from, {{.mesh = dynamic, .material = mine, .transform = turned()}}, kNormal)[kCentre], leaning(turned()));
    }
    const glm::vec4 rough = shot(from, {{.mesh = box(), .material = own("window_test_own_surface", true)}}, kRoughness)[kCentre];
    EXPECT_NEAR(rough.x, 0.25f, 0.001f);
    EXPECT_NEAR(rough.y, 0.6f, 0.001f);
}

// The weapon in the hand: wider than the world's field of view and squeezed in front of it.
TEST_F(Surface, AFieldOfViewOfItsOwnIsRightWithASurfaceShaderAndCloseWithoutOne) {
    const ViewDesc_t from = view(floatTarget());
    glm::mat4 held = turned();
    held[0][3] = 1.3f;
    const MeshHandle_t mesh = box();
    expectNormal(shot(from, {{.mesh = mesh, .material = own("window_test_own_surface", true), .transform = held}}, kNormal)[kCentre],
                 leaning(turned()));
    const glm::vec4 fallback = shot(from, {{.mesh = mesh, .material = own("window_test_no_surface", false), .transform = held}}, kNormal)[kCentre];
    // The engine does not know the other projection: the normal is that of the box as it looks, widened on the screen.
    const float off = glm::degrees(std::acos(glm::dot(glm::normalize(leaning(turned())), glm::normalize(glm::vec3{fallback}))));
    RecordProperty("degreesOff", std::to_string(off));
    EXPECT_EQ(fallback.w, 1.0f);
    EXPECT_GT(off, 0.5f);
    EXPECT_LT(off, 15.0f);
}

TEST_F(Surface, HolesAreCutAndAlphaTestedMaterialsWithoutAShaderAreMissing) {
    const ViewDesc_t from = view(floatTarget());
    const MeshHandle_t mesh = box();
    const auto drawn = [&](MaterialId_t with) { return shot(from, {{.mesh = mesh, .material = with}}, kNormal)[kCentre].w == 1.0f; };
    EXPECT_TRUE(drawn(own("window_test_cutout_surface", true, true, 1.0f)));
    EXPECT_FALSE(drawn(own("window_test_cutout_surface", true, true, 0.2f)));
    EXPECT_FALSE(drawn(own("window_test_cutout_plain", false, true, 1.0f)));

    MaterialTemplateDesc_t cutout = materials->templateInfo(materials->findTemplate("lit")).desc;  // as games make theirs
    cutout.name = "window_test_cutout_lit";
    cutout.state.queue = EMaterialQueue::kAlphaTest;
    if (!materials->findTemplate(cutout.name).valid()) {
        ASSERT_TRUE(materials->createTemplate(cutout).valid());
    }
    EXPECT_TRUE(drawn(material(cutout.name, {1.0f, 1.0f, 1.0f, 1.0f})));
    EXPECT_FALSE(drawn(material(cutout.name, {1.0f, 1.0f, 1.0f, 0.2f})));
}

TEST_F(Surface, OnlyWhatTheDepthImageHoldsIsDrawn) {
    const ViewDesc_t from = view(floatTarget());
    const DrawItem_t solid{.mesh = box(), .material = material("lit", {1.0f, 1.0f, 1.0f, 1.0f}), .transform = turned()};
    const DrawItem_t glass{.mesh = quad(), .material = material("window_test_blend", {0.0f, 0.4f, 1.0f, 0.5f}),
                           .transform = glm::translate(glm::mat4{1.0f}, {0.0f, 0.0f, 2.0f})};
    MaterialTemplateDesc_t mark = materials->templateInfo(materials->findTemplate("unlit")).desc;  // opaque queue, no depth
    mark.name = "window_test_mark";
    mark.state.depthWrite = false;
    if (!materials->findTemplate(mark.name).valid()) {
        ASSERT_TRUE(materials->createTemplate(mark).valid());
    }
    const DrawItem_t unsorted{.mesh = glass.mesh, .material = material(mark.name, {1.0f, 0.0f, 0.0f, 1.0f}), .transform = glass.transform};
    ownMaterials.push_back(materials->create(materials->findTemplate("sky")));
    const DrawItem_t sky{.material = ownMaterials.back(), .fullscreen = true};
    const std::vector<glm::vec4> image = shot(from, {sky, solid, glass, unsorted}, kNormal);
    expectNormal(image[kCentre], glm::mat3{turned()} * glm::vec3{0.0f, 0.0f, 1.0f});
    EXPECT_EQ(image[0].w, 0.0f);
    EXPECT_EQ(renderer->stats().surfaceDrawCalls, 1u);
}

TEST_F(Surface, ASurfaceShaderThatReadsLightsFailsWithWhatToWrite) {
    const ViewDesc_t from = view(floatTarget());
    const MaterialId_t wrong = own("window_test_lit_surface", true, false, 1.0f, true);
    const std::vector<DrawItem_t> items{{.mesh = box(), .material = wrong, .transform = turned()}};
    // The engine's stand-in keeps the shape in the pass; it does not lean.
    expectNormal(shot(from, items, kNormal)[kCentre], glm::mat3{turned()} * glm::vec3{0.0f, 0.0f, 1.0f});
    EXPECT_NE(materials->lastError(wrong).find("ZIGZAG_PASS_COLOR"), std::string::npos) << materials->lastError(wrong);
    EXPECT_NE(materials->lastError(wrong).find("fragment_surface"), std::string::npos);
}

TEST_F(Surface, ViewsOfDifferentSizesAndScalesEachHaveTheirOwn) {
    vars->set("render_scale", 0.5f);
    vars->commit();
    const GpuTextureHandle_t shared = floatTarget(192, 96);
    ViewDesc_t left = view(shared);
    left.width = 96;
    ViewDesc_t right = view(shared);
    right.x = 100;
    right.y = 10;
    right.width = right.height = 64;
    right.view = glm::lookAtRH(glm::vec3{5.0f, 0.0f, 0.0f}, glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    ViewDesc_t plain = frontView(floatTarget());  // no effect: no pass for it
    const std::vector<DrawItem_t> items{{.mesh = box(), .material = material("lit", {1.0f, 1.0f, 1.0f, 1.0f})}};
    ASSERT_TRUE(settle([&] {
        for (const ViewDesc_t& each : {left, right, plain}) {
            renderer->setView(each);
        }
        renderer->submit(items);
    }));
    const std::vector<glm::vec4> image = texels(shared);
    expectNormal(image[48 * 192 + 48], {0.0f, 0.0f, 1.0f});
    expectNormal(image[(10 + 32) * 192 + 100 + 32], {1.0f, 0.0f, 0.0f});
    EXPECT_EQ(renderer->stats().passes, 3u + 2u);
    EXPECT_EQ(renderer->stats().surfaceDrawCalls, 2u);
}

TEST_F(Surface, WithoutAnEffectThatWantsItNothingIsDrawnOrMade) {
    const GpuTextureHandle_t into = floatTarget();
    const std::vector<DrawItem_t> items{{.mesh = box(), .material = material("lit", {1.0f, 0.5f, 0.2f, 1.0f}), .transform = turned()},
                                        {.mesh = plane(3.0f), .material = own("window_test_own_surface", true)}};
    const std::vector<glm::vec4> with = shot(view(into), items, kPicture);
    const RenderStats_t on = renderer->stats();
    EXPECT_EQ(on.surfaceDrawCalls, 2u);

    ASSERT_TRUE(postfx->setEnabled(stack, kEffect, false));
    ASSERT_TRUE(settle([&] {
        renderer->setView(view(into));
        renderer->submit(items);
    }));
    const RenderStats_t off = renderer->stats();
    EXPECT_EQ(off.surfaceDrawCalls, 0u);
    EXPECT_EQ(on.passes, off.passes + 1);
    EXPECT_EQ(on.drawCalls, off.drawCalls + 2);
    EXPECT_EQ(on.batches, off.batches);
    EXPECT_EQ(on.instances, off.instances);
    EXPECT_TRUE(texels(into) == with) << "the pass must not change the picture";
}

TEST_F(Surface, AnEffectCanReadThePictureBeforeTheTransparentDraws) {
    static constexpr char kOpaque[] = "window_test_opaque";
    std::ignore = postfx->registerEffect({.name = kOpaque,
                                          .shader = "test_postfx_opaque",
                                          .parameters = {{.name = "mode", .type = EPostParamType::kInt, .defaultValue = 0}},
                                          .prePasses = {{.entry = "compute_opaque", .compute = true, .outputSize = true}},
                                          .needs = EPostNeed::kOpaque});
    ASSERT_TRUE(postfx->setEnabled(stack, kEffect, false));
    ASSERT_TRUE(postfx->setEnabled(stack, kOpaque, true)) << postfx->lastError();
    const DrawItem_t wall{.mesh = quad(), .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f})};
    const DrawItem_t glass{.mesh = quad(), .material = material("window_test_blend", {0.0f, 0.0f, 1.0f, 0.5f}),
                           .transform = glm::translate(glm::mat4{1.0f}, {0.0f, 0.0f, 1.0f})};
    const glm::vec4 red{1.0f, 0.0f, 0.0f, 1.0f};
    for (const float scale : {1.0f, 0.5f}) {
        SCOPED_TRACE(scale);
        vars->set("render_scale", scale);
        vars->commit();
        const ViewDesc_t from = view(floatTarget());
        const auto shown = [&](int mode, const std::vector<DrawItem_t>& items) {
            EXPECT_TRUE(postfx->setInt(stack, kOpaque, "mode", mode));
            EXPECT_TRUE(settle([&] {
                renderer->setView(from);
                renderer->submit(items);
            }));
            return texels(from.target)[kCentre];
        };
        for (const int mode : {0, 1}) {
            EXPECT_EQ(shown(mode, {wall, glass}), red) << mode;
        }
        EXPECT_EQ(renderer->stats().passes, 2u) << "the picture is copied between the opaque draws and the others";
        EXPECT_GT(shown(2, {wall, glass}).b, 0.4f);
        EXPECT_EQ(shown(0, {wall}), red);
        EXPECT_EQ(renderer->stats().passes, 1u) << "nothing transparent: no copy";
    }
    ASSERT_TRUE(postfx->setEnabled(stack, kOpaque, false));
    ASSERT_TRUE(settle([&] {
        renderer->setView(view(floatTarget()));
        renderer->submit(wall);
        renderer->submit(glass);
    }));
    EXPECT_EQ(renderer->stats().passes, 1u);
}

TEST_F(Surface, TheMatricesOfTheLastFrameAndTheJitterReachTheShader) {
    std::ignore = postfx->registerEffect({.name = "window_test_surface_jitter", .shader = "test_postfx_invert",
                                          .parameters = {{.name = "amount", .defaultValue = 0.0f}}, .needs = EPostNeed::kJitter});
    ASSERT_TRUE(postfx->setEnabled(stack, "window_test_surface_jitter", true));
    ASSERT_TRUE(postfx->setOrder(stack, std::array<std::string, 2>{"window_test_surface_jitter", kEffect}));
    ASSERT_TRUE(postfx->setInt(stack, kEffect, "mode", kLastFrame));
    ViewDesc_t from = view(floatTarget());
    from.historyId = 91;
    ASSERT_TRUE(settle([&] { renderer->setView(from); }));
    float before = 0.0f;
    for (int i = 0; i < 4; ++i) {
        SCOPED_TRACE(i);
        const float distance = 5.0f + static_cast<float>(i);
        const float angle = glm::radians(60.0f - static_cast<float>(i) * 5.0f);
        from.view = glm::lookAtRH(glm::vec3{0.0f, 0.0f, distance}, glm::vec3{0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
        from.projection = glm::perspectiveRH_ZO(angle, 1.0f, 0.1f, 100.0f);
        pump();
        renderer->beginFrame({.timeSeconds = 5000.0f + static_cast<float>(i), .deltaSeconds = 1.0f});
        renderer->setView(from);
        renderer->endFrame();
        const glm::vec4 seen = texels(from.target)[kCentre];
        EXPECT_LT(std::abs(seen.z), 0.5f);
        if (i > 0) {
            EXPECT_NEAR(seen.x, -(distance - 1.0f), 0.01f);
            EXPECT_NEAR(seen.y, 1.0f / std::tan((angle + glm::radians(5.0f)) / 2.0f), 0.002f);
            EXPECT_EQ(seen.w, before);
            EXPECT_NE(seen.z, before);
        }
        before = seen.z;
    }
}

// What the pass costs a scene of many draws. Only recorded (--gtest_output=json): the numbers are of this machine.
TEST_F(Surface, TheCostOfManyDrawsIsRecorded) {
    ViewDesc_t from = view(floatTarget(1920, 1080));
    from.projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
    from.view = glm::lookAtRH(glm::vec3{0.0f, 12.0f, 30.0f}, glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    ASSERT_TRUE(postfx->setInt(stack, kEffect, "mode", kPicture));
    const std::vector<MeshHandle_t> shapes{box(), box()};
    for (const std::string_view kind : {"lit", "ownSurface", "fallback"}) {
        std::vector<DrawItem_t> items;
        std::vector<MaterialId_t> looks;
        for (int i = 0; i < 50; ++i) {
            looks.push_back(kind == "lit" ? material("lit", {1.0f, 0.02f * static_cast<float>(i), 0.5f, 1.0f})
                                          : own(kind == "fallback" ? "window_test_no_surface" : "window_test_own_surface", kind != "fallback"));
        }
        for (int i = 0; i < 2000; ++i) {  // a carpet of boxes; no two neighbours share mesh and material
            const glm::vec3 place{static_cast<float>(i % 50) - 25.0f, 0.0f, static_cast<float>(i / 50) - 20.0f};
            items.push_back({.mesh = shapes[static_cast<size_t>(i % 2)], .material = looks[static_cast<size_t>(i % 50)],
                             .transform = glm::translate(glm::mat4{1.0f}, place) * turned()});
        }
        vars->set("render_instancing", false);
        vars->commit();
        const auto scene = [&] {
            renderer->setView(from);
            renderer->submit(items);
        };
        EXPECT_TRUE(settle(scene));
        vars->set("graphics_gpu_times", true);
        vars->commit();
        std::array<std::vector<float>, 2> times;
        for (int i = 0; i < 30; ++i) {
            frame(scene);
            for (const GpuPassTime_t& time : graphics->gpuTimes()) {
                if (time.name == "render-surface" || time.name == "render-color") {
                    times[time.name == "render-color" ? 1 : 0].push_back(time.upperBoundMs);
                }
            }
        }
        vars->clear("graphics_gpu_times", EVarSource::kUser);
        vars->clear("render_instancing", EVarSource::kUser);
        vars->commit();
        EXPECT_EQ(renderer->stats().surfaceDrawCalls, 2000u);
        for (size_t i = 0; i < times.size(); ++i) {
            ASSERT_FALSE(times[i].empty());
            std::ranges::sort(times[i]);
            RecordProperty(std::string{kind} + (i == 0 ? "SurfaceMs" : "ColorMs"), std::to_string(times[i][times[i].size() / 2]));
        }
    }
}

// --- the motion pass ---

class Motion : public Window {
protected:
    static constexpr char kEffect[] = "window_test_motion";
    static constexpr char kJitter[] = "window_test_motion_jitter";
    static constexpr uint32_t kPixels = 256;
    static constexpr float kTolerance = 0.1f;  // pixels
    enum EMode : int { kMotion, kMotionByCompute, kDifference, kPicture };

    void SetUp() override {
        Window::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        std::ignore = postfx->registerEffect({.name = kEffect,
                                              .shader = "test_postfx_motion",
                                              .parameters = {{.name = "mode", .type = EPostParamType::kInt, .defaultValue = 0}},
                                              .prePasses = {{.entry = "compute_motion", .compute = true}},
                                              .viewMatrices = true,
                                              .needs = EPostNeed::kMotion});
        std::ignore = postfx->registerEffect({.name = kJitter, .shader = "test_postfx_invert",
                                              .parameters = {{.name = "amount", .defaultValue = 0.0f}}, .needs = EPostNeed::kJitter});
        stack = postfx->createStack();
        ASSERT_TRUE(postfx->setEnabled(stack, kEffect, true)) << postfx->lastError();
        ASSERT_TRUE(postfx->setOrder(stack, std::array<std::string, 2>{kJitter, kEffect}));
        targets.push_back(graphics->createTexture({.width = kPixels, .height = kPixels, .format = EGpuFormat::kRgba16Float,
                                                   .usage = EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled,
                                                   .debugName = "motion-test-target"}, {}));
        ASSERT_TRUE(targets.back().valid()) << graphics->lastError();
        camera = frontView(targets.back());
        camera.postStack = stack;
        camera.historyId = 71;
    }

    void TearDown() override {
        if (stack.valid()) {
            postfx->destroyStack(stack);
        }
        if (hasWindow) {
            vars->clear("render_scale", EVarSource::kUser);
            vars->clear("render_instancing", EVarSource::kUser);
            vars->clear("graphics_gpu_times", EVarSource::kUser);
            vars->commit();
        }
        Window::TearDown();
    }

    // The material of test_motion.hlsl.
    MaterialId_t drifting(const std::string& name, bool withMotion, bool wrongBones = false) {
        MaterialTemplateId_t id = materials->findTemplate(name);
        if (!id.valid()) {
            MaterialTemplateDesc_t desc{.name = name};
            desc.passes[0].shader = "test_motion";
            if (withMotion) {
                desc.motion = {.shader = "test_motion", .vertexEntry = "vertex_motion"};
            }
            if (wrongBones) {
                desc.passes[0].defines = desc.motion.defines = {{.name = "TEST_BONES_DIRECTLY"}};
            }
            id = materials->createTemplate(desc);
            EXPECT_TRUE(id.valid()) << materials->lastError();
        }
        ownMaterials.push_back(materials->create(id));
        return ownMaterials.back();
    }

    void mode(EMode value) const { EXPECT_TRUE(postfx->setInt(stack, kEffect, "mode", value)); }

    // Until every shader is there. The game's time stands still in it.
    void warm(const std::vector<DrawItem_t>& items) const {
        ASSERT_TRUE(settle([&] {
            renderer->setView(camera);
            renderer->submit(items);
        }));
    }

    // One frame, a tenth of a second after the last one unless `seconds` says otherwise.
    void draw(const std::vector<DrawItem_t>& items, float seconds = 0.1f) const {
        clock += seconds;
        pump();
        lighting->beginFrame();
        renderer->beginFrame({.timeSeconds = clock, .deltaSeconds = seconds});
        renderer->setView(camera);
        renderer->submit(items);
        renderer->endFrame();
    }

    std::vector<glm::vec4> image() const {
        const std::vector<std::byte> bytes = graphics->readTexture(camera.target);
        std::vector<glm::vec4> result(bytes.size() / 8);
        for (size_t i = 0; i < result.size(); ++i) {
            uint64_t half = 0;
            std::memcpy(&half, bytes.data() + i * 8, 8);
            result[i] = glm::unpackHalf4x16(half);
        }
        return result;
    }

    static glm::vec2 pixelOf(const glm::mat4& viewProjection, const glm::vec3& at) {
        const glm::vec4 clip = viewProjection * glm::vec4{at, 1.0f};
        return (glm::vec2{clip.x, -clip.y} / clip.w * 0.5f + 0.5f) * static_cast<float>(kPixels);
    }

    // At the pixel that shows `now`, a point that was at `before` in the frame seen by `last`. The motion of the pixel's own point
    // differs from that by less than the tolerance, because the tests look at places where it changes slowly.
    void expectMoved(const std::vector<glm::vec4>& picture, const glm::vec3& now, const glm::vec3& before, const ViewDesc_t& last) const {
        const glm::vec2 here = pixelOf(camera.projection * camera.view, now);
        const glm::vec2 wanted = here - pixelOf(last.projection * last.view, before);
        const glm::vec4 texel = picture[static_cast<size_t>(here.y) * kPixels + static_cast<size_t>(here.x)];
        EXPECT_NEAR(texel.x, wanted.x, kTolerance);
        EXPECT_NEAR(texel.y, wanted.y, kTolerance);
    }

    void expectMoved(const std::vector<glm::vec4>& picture, const glm::vec3& now, const glm::vec3& before) const {
        expectMoved(picture, now, before, camera);
    }

    static glm::mat4 at(const glm::vec3& place) { return glm::translate(glm::mat4{1.0f}, place); }

    PostStackId_t stack;
    ViewDesc_t camera;
    static inline float clock = 9000.0f;
};

TEST_F(Motion, ABoxMovedByAKnownDistanceGivesThatVector) {
    DrawItem_t moving{.mesh = box(), .material = material("lit", {1.0f, 1.0f, 1.0f, 1.0f}), .motionId = 5};
    const DrawItem_t wall{.mesh = quad(), .material = material("unlit", {1.0f, 1.0f, 1.0f, 1.0f}), .transform = at({0.0f, 0.0f, -1.0f})};
    const glm::vec3 step{0.31f, -0.17f, 0.0f};
    const glm::vec3 face{0.0f, 0.0f, 0.5f};
    for (const bool jitter : {false, true}) {
        SCOPED_TRACE(jitter);
        ASSERT_TRUE(postfx->setEnabled(stack, kJitter, jitter));
        warm({moving, wall});
        for (const EMode read : {kMotion, kMotionByCompute}) {
            SCOPED_TRACE(read);
            mode(read);
            for (int i = 0; i < 3; ++i) {  // three places of the jitter
                moving.transform = at({0.0f, 0.0f, 0.0f});
                draw({moving, wall});
                moving.transform = at(step);
                draw({moving, wall});
                EXPECT_EQ(renderer->stats().motionDrawCalls, 2u);
                const std::vector<glm::vec4> picture = image();
                expectMoved(picture, face + step, face);
                expectMoved(picture, {-1.0f, 0.9f, -1.0f}, {-1.0f, 0.9f, -1.0f});  // the wall stands still
                EXPECT_NEAR(picture[0].x, 0.0f, 0.001f) << "the sky too";
            }
        }
    }
    // The camera moves as well: both add up. Then the box stands still: only the camera is left.
    mode(kMotion);
    const ViewDesc_t last = camera;
    camera.view = glm::lookAtRH(glm::vec3{0.6f, 0.2f, 4.7f}, glm::vec3{0.1f, 0.0f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    moving.transform = at(step + step);
    draw({moving, wall});
    expectMoved(image(), face + step + step, face + step, last);
    camera.view = last.view;
    ViewDesc_t before = last;
    before.view = glm::lookAtRH(glm::vec3{0.6f, 0.2f, 4.7f}, glm::vec3{0.1f, 0.0f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    draw({moving, wall});
    EXPECT_EQ(renderer->stats().motionDrawCalls, 1u) << "it did not move itself";
    expectMoved(image(), face + step + step, face + step + step, before);
}

TEST_F(Motion, ASmallerPictureAndAnOrthographicCameraGiveTheSameVector) {
    DrawItem_t moving{.mesh = box(), .material = material("lit", {1.0f, 1.0f, 1.0f, 1.0f}), .motionId = 5};
    const glm::vec3 step{0.31f, -0.17f, 0.0f};
    const glm::vec3 face{0.0f, 0.0f, 0.5f};
    const glm::mat4 perspective = camera.projection;
    for (const bool flat : {false, true}) {
        for (const float scale : {1.0f, 0.5f}) {
            SCOPED_TRACE(testing::Message() << "orthographic " << flat << ", render_scale " << scale);
            camera.projection = flat ? glm::orthoRH_ZO(-2.0f, 2.0f, -2.0f, 2.0f, 0.1f, 20.0f) : perspective;
            vars->set("render_scale", scale);
            vars->commit();
            moving.transform = glm::mat4{1.0f};
            warm({moving});
            draw({moving});
            draw({moving});
            const ViewDesc_t last = camera;
            camera.view = glm::translate(glm::mat4{1.0f}, {0.1f, 0.05f, 0.0f}) * camera.view;
            moving.transform = at(step);
            draw({moving});
            EXPECT_EQ(renderer->stats().motionDrawCalls, 2u);
            expectMoved(image(), face + step, face, last);
            camera.view = last.view;
        }
    }
}

TEST_F(Motion, ABoneMovesTheSkinAlone) {
    const glm::vec3 step{-0.2f, 0.25f, 0.0f};
    const glm::vec3 face{0.0f, 0.0f, 0.5f};
    std::array bones{glm::mat4{1.0f}, glm::mat4{1.0f}};
    for (const bool own : {false, true}) {
        SCOPED_TRACE(own);
        const MaterialId_t skin = own ? drifting("window_test_drift", true) : material("lit", {1.0f, 1.0f, 1.0f, 1.0f});
        const DrawItem_t item{.mesh = skinnedBox(), .material = skin, .transform = at({own ? -clock * 0.5f : 0.0f, 0.0f, 0.0f}),
                              .bones = bones, .motionId = 6};
        bones[0] = glm::mat4{1.0f};
        warm({item});
        draw({item}, 0.0f);
        bones[0] = at(step);
        draw({item}, 0.0f);
        EXPECT_EQ(renderer->stats().motionDrawCalls, 2u);
        expectMoved(image(), face + step, face);
        draw({item}, 0.0f);
        expectMoved(image(), face + step, face + step);
    }
}

TEST_F(Motion, EachInstanceHasItsOwn) {
    const MeshHandle_t mesh = box();
    const std::array<glm::vec3, 3> steps{glm::vec3{0.1f, 0.0f, 0.0f}, glm::vec3{0.0f}, glm::vec3{0.0f, -0.3f, 0.0f}};
    for (const bool own : {false, true}) {
        SCOPED_TRACE(own);
        const MaterialId_t look = own ? drifting("window_test_drift", true) : material("lit", {1.0f, 1.0f, 1.0f, 1.0f});
        const auto row = [&](float moved) {
            std::vector<DrawItem_t> items;
            for (size_t i = 0; i < steps.size(); ++i) {
                const glm::vec3 place{-1.5f + 1.5f * static_cast<float>(i) - (own ? clock * 0.5f : 0.0f), 0.0f, 0.0f};
                items.push_back({.mesh = mesh, .material = look, .transform = at(place + steps[i] * moved) * glm::scale(glm::mat4{1.0f}, glm::vec3{0.8f}),
                                 .motionId = 10 + i});
            }
            return items;
        };
        warm(row(0.0f));
        draw(row(0.0f), 0.0f);
        draw(row(1.0f), 0.0f);
        EXPECT_EQ(renderer->stats().motionDrawCalls, 2u) << "one instanced draw";
        const std::vector<glm::vec4> picture = image();
        for (size_t i = 0; i < steps.size(); ++i) {
            SCOPED_TRACE(i);
            const glm::vec3 face{-1.5f + 1.5f * static_cast<float>(i), 0.0f, 0.4f};
            expectMoved(picture, face + steps[i], face);
        }
    }
}

TEST_F(Motion, AShaderWithTimeAndAFieldOfViewOfItsOwnMovesWithoutAnId) {
    const float seconds = 0.4f;
    const glm::vec3 face{0.0f, 0.0f, 0.5f};
    DrawItem_t item{.mesh = box(), .material = drifting("window_test_drift", true)};
    warm({item});
    item.transform = at({-(clock + seconds) * 0.5f, 0.0f, 0.0f});  // in the middle in the second frame
    draw({item}, 0.0f);
    draw({item}, seconds);
    expectMoved(image(), face, face - glm::vec3{seconds * 0.5f, 0.0f, 0.0f});

    // The weapon in the hand: on the screen 1.8 times as far from the middle, and in front of everything.
    ASSERT_TRUE(postfx->setEnabled(stack, kJitter, true));
    item.motionId = 8;
    item.transform[0][3] = 1.8f;
    for (int i = 0; i < 4; ++i) {  // places of the jitter
        draw({item}, 0.0f);
        const glm::vec4 still = image()[kPixels * kPixels / 2 + kPixels / 2];
        EXPECT_NEAR(still.x, 0.0f, i == 0 ? 100.0f : 0.02f);
        EXPECT_NEAR(still.y, 0.0f, 0.02f);
    }
    const ViewDesc_t last = camera;
    camera.view = glm::translate(glm::mat4{1.0f}, {0.0f, -0.1f, 0.0f}) * camera.view;
    draw({item}, seconds);
    const glm::vec2 centre{static_cast<float>(kPixels) / 2.0f};
    const glm::vec3 now = face + glm::vec3{seconds * 0.5f, 0.0f, 0.0f};
    const glm::vec2 here = centre + (pixelOf(camera.projection * camera.view, now) - centre) * 1.8f;
    const glm::vec2 before = centre + (pixelOf(last.projection * last.view, face) - centre) * 1.8f;
    const glm::vec4 texel = image()[static_cast<size_t>(here.y) * kPixels + static_cast<size_t>(here.x)];
    EXPECT_NEAR(texel.x, (here - before).x, kTolerance);
    EXPECT_NEAR(texel.y, (here - before).y, kTolerance);
}

TEST_F(Motion, AStillSceneWithAMovingCameraAgreesWithDepthAndMatrices) {
    const glm::vec3 far{800.0f, 20.0f, -600.0f};  // a place far from the origin of the world
    std::vector<DrawItem_t> items{{.mesh = plane(40.0f), .material = material("lit", {1.0f, 1.0f, 1.0f, 1.0f}), .transform = at(far)}};
    const MeshHandle_t mesh = box();
    for (int i = 0; i < 12; ++i) {
        items.push_back({.mesh = mesh, .material = items[0].material,
                         .transform = at(far + glm::vec3{static_cast<float>(i % 4) * 2.0f - 3.0f, 0.5f, static_cast<float>(i) * -1.5f}),
                         .motionId = i % 2 == 0 ? 0u : static_cast<uint64_t>(100 + i)});
    }
    const auto looking = [&](float t) {
        return glm::lookAtRH(far + glm::vec3{0.3f * t, 2.0f + 0.1f * t, 5.0f - 0.4f * t}, far + glm::vec3{0.2f * t, 1.0f, 0.0f},
                             glm::vec3{0.0f, 1.0f, 0.0f});
    };
    camera.view = looking(0.0f);
    mode(kDifference);
    warm(items);
    ASSERT_TRUE(postfx->setEnabled(stack, kJitter, true));
    for (int step = 1; step < 5; ++step) {
        SCOPED_TRACE(step);
        camera.view = looking(static_cast<float>(step));
        draw(items);
        EXPECT_EQ(renderer->stats().motionDrawCalls, 1u) << "nothing moved itself";
        float worst = 0.0f;
        size_t surfaces = 0;
        for (const glm::vec4& texel : image()) {
            if (texel.z == 1.0f) {
                worst = std::max({worst, texel.x, texel.y});
                ++surfaces;
            }
        }
        EXPECT_GT(surfaces, kPixels * kPixels / 3);
        EXPECT_LT(worst, kTolerance);
        RecordProperty("worstPixels", std::to_string(worst));
    }
    // The sky is infinitely far: walking does not move it, turning does.
    mode(kMotion);
    camera.view = glm::lookAtRH(far, far + glm::vec3{0.0f, 1.0f, -1.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    draw({});
    camera.view = glm::translate(glm::mat4{1.0f}, {3.0f, 1.0f, 2.0f}) * camera.view;
    draw({});
    EXPECT_NEAR(glm::length(glm::vec2{image()[kPixels * kPixels / 2 + kPixels / 2]}), 0.0f, 0.01f);
    camera.view = glm::rotate(glm::mat4{1.0f}, 0.05f, {0.0f, 1.0f, 0.0f}) * camera.view;  // to the right: the picture goes left
    draw({});
    const float wanted = -std::tan(0.05f) / std::tan(glm::radians(30.0f)) * static_cast<float>(kPixels) / 2.0f;
    EXPECT_NEAR(image()[kPixels * kPixels / 2 + kPixels / 2].x, wanted, 0.2f);
}

TEST_F(Motion, NewThingsCutsAndIdsThatComeBackGiveNoFalseMotion) {
    const MeshHandle_t mesh = box();
    const MaterialId_t look = material("lit", {1.0f, 1.0f, 1.0f, 1.0f});
    const auto placed = [&](float x, uint64_t id) { return DrawItem_t{.mesh = mesh, .material = look, .transform = at({x, 0.0f, 0.0f}), .motionId = id}; };
    const auto still = [&](const char* why) {
        for (const glm::vec4& texel : image()) {
            if (std::abs(texel.x) > 0.001f || std::abs(texel.y) > 0.001f) {
                ADD_FAILURE() << why << ": " << texel.x << ", " << texel.y;
                return;
            }
        }
    };
    const auto middle = [&] { return image()[kPixels * kPixels / 2 + kPixels / 2].x; };
    warm({placed(0.0f, 1)});
    draw({placed(0.0f, 1)});
    draw({placed(0.2f, 2)});
    still("a new thing");
    draw({placed(0.0f, 1)});
    still("an id that was gone for a frame");
    draw({placed(0.2f, 1)});
    EXPECT_GT(middle(), 5.0f);
    draw({placed(0.2f, 0)});
    draw({placed(-0.2f, 1)});
    still("an id left out for one frame");
    DrawItem_t other = placed(0.2f, 1);
    other.mesh = box();
    draw({other});
    still("another mesh");

    // The camera jumps in the frame in which the box moves.
    camera.view = viewFrom(6.0f, {}).view;
    camera.cameraCut = true;
    other.transform = at({0.0f, 0.0f, 0.0f});
    draw({other});
    still("a cut");
    EXPECT_EQ(renderer->stats().motionDrawCalls, 0u);
    camera.cameraCut = false;
    other.transform = at({0.2f, 0.0f, 0.0f});
    draw({other});
    EXPECT_GT(middle(), 5.0f) << "the frame after the cut has a last one";

    // The time stands still (a pause menu): a frame is a frame.
    draw({other}, 0.0f);
    still("the box stopped with the time");
    other.transform = at({0.0f, 0.0f, 0.0f});
    draw({other}, 0.0f);
    EXPECT_LT(middle(), -5.0f);

    // Two draws with one number.
    draw({placed(-0.6f, 9), placed(0.9f, 9)});
    EXPECT_NE(std::string{renderer->lastError()}.find("motionId 9"), std::string::npos) << renderer->lastError();
    draw({placed(-0.6f, 9), placed(0.6f, 9)});
    still("the second one of a shared number");
}

// endFrame() for each view, as a host with several windows does.
TEST_F(Motion, SeveralEndFramesOfOneTimeAreOneFrame) {
    DrawItem_t moving{.mesh = box(), .material = material("lit", {1.0f, 1.0f, 1.0f, 1.0f}), .motionId = 5};
    warm({moving});
    ViewDesc_t second = camera;
    second.historyId = 72;
    const auto both = [&] {
        clock += 0.1f;
        for (const ViewDesc_t& each : {second, camera}) {
            renderer->beginFrame({.timeSeconds = clock, .deltaSeconds = 0.1f});
            renderer->setView(each);
            renderer->submit(moving);
            renderer->endFrame();
        }
    };
    both();
    moving.transform = at({0.2f, 0.0f, 0.0f});
    both();
    expectMoved(image(), {0.2f, 0.0f, 0.5f}, {0.0f, 0.0f, 0.5f});
}

TEST_F(Motion, OnlyTheVisiblePartOfAThingMoves) {
    // Left half of the texture: a hole.
    const std::array<uint8_t, 8> halves{255, 255, 255, 0, 255, 255, 255, 255};
    targets.push_back(graphics->createTexture({.width = 2, .height = 1, .format = EGpuFormat::kRgba8Unorm}, std::as_bytes(std::span{halves})));
    MaterialTemplateDesc_t cutout = materials->templateInfo(materials->findTemplate("lit")).desc;
    cutout.name = "window_test_motion_cutout";
    cutout.state.queue = EMaterialQueue::kAlphaTest;
    if (!materials->findTemplate(cutout.name).valid()) {
        ASSERT_TRUE(materials->createTemplate(cutout).valid());
    }
    const MaterialId_t holes = material(cutout.name, {1.0f, 1.0f, 1.0f, 1.0f});
    const GpuSamplerHandle_t nearest = graphics->createSampler({.minFilter = EGpuFilter::kNearest, .magFilter = EGpuFilter::kNearest});
    ASSERT_TRUE(materials->setTexture(holes, "base_color_map", targets.back(), nearest));

    const MaterialId_t solid = material("unlit", {1.0f, 1.0f, 1.0f, 1.0f});
    const DrawItem_t wall{.mesh = plane(20.0f), .material = solid,
                          .transform = at({0.0f, 0.0f, -2.0f}) * glm::rotate(glm::mat4{1.0f}, glm::radians(90.0f), {1.0f, 0.0f, 0.0f})};
    const DrawItem_t post{.mesh = box(), .material = solid,
                          .transform = at({0.0f, 1.2f, 1.5f}) * glm::scale(glm::mat4{1.0f}, glm::vec3{4.0f, 0.5f, 0.2f})};
    DrawItem_t moving{.mesh = box(), .material = holes, .transform = at({0.0f, 0.4f, 0.0f}), .motionId = 3};
    warm({wall, post, moving});
    draw({wall, post, moving});
    moving.transform = at({0.0f, 0.5f, 0.0f});
    draw({wall, post, moving});
    const std::vector<glm::vec4> picture = image();
    expectMoved(picture, {0.25f, 0.4f, 0.5f}, {0.25f, 0.3f, 0.5f});
    const auto still = [&](const glm::vec3& place) { expectMoved(picture, place, place); };
    still({-0.2f, 0.3f, 0.5f});  // through the hole one sees the wall
    still({0.25f, 1.2f, 1.6f});  // the post in front of it
    graphics->destroy(nearest);
}

TEST_F(Motion, AMaterialThatMovesItsVerticesWithoutAMotionShaderKeepsTheMotionOfTheCamera) {
    DrawItem_t item{.mesh = box(), .material = drifting("window_test_drift_plain", false), .transform = at({-clock * 0.5f, 0.0f, 0.0f}), .motionId = 4};
    warm({item});
    draw({item}, 0.0f);
    item.transform = at({0.2f - clock * 0.5f, 0.0f, 0.0f});  // the engine looks for it far away
    draw({item}, 0.0f);
    expectMoved(image(), {0.2f, 0.0f, 0.5f}, {0.2f, 0.0f, 0.5f});
}

TEST_F(Motion, AMotionShaderThatReadsTheBonesDirectlyFailsWithTheirName) {
    const std::array bones{glm::mat4{1.0f}};
    const MaterialId_t wrong = drifting("window_test_drift_bones", true, true);
    warm({{.mesh = skinnedBox(), .material = wrong, .bones = bones, .motionId = 4}});
    EXPECT_NE(materials->lastError(wrong).find("bones"), std::string::npos) << materials->lastError(wrong);
    EXPECT_NE(materials->lastError(wrong).find("test_motion.hlsl"), std::string::npos) << materials->lastError(wrong);
}

TEST_F(Motion, WithoutAnEffectThatWantsItNothingIsDrawnOrStored) {
    const std::array bones{glm::mat4{1.0f}, glm::mat4{1.0f}};
    const std::vector<DrawItem_t> items{{.mesh = box(), .material = material("lit", {1.0f, 0.5f, 0.2f, 1.0f}), .motionId = 1},
                                        {.mesh = skinnedBox(), .material = material("lit", {0.0f, 0.5f, 0.2f, 1.0f}),
                                         .transform = at({1.2f, 0.0f, 0.0f}), .bones = bones, .motionId = 2}};
    mode(kPicture);
    warm(items);
    draw(items);
    const std::vector<glm::vec4> with = image();
    const RenderStats_t on = renderer->stats();
    EXPECT_EQ(on.motionDrawCalls, 1u);
    EXPECT_GT(on.motionBytes, 0u);

    // Without a historyId there is no last frame, and nothing to store for it.
    camera.historyId = 0;
    draw(items);
    draw(items);
    EXPECT_EQ(renderer->stats().motionDrawCalls, 0u);
    EXPECT_EQ(renderer->stats().motionBytes, 0u);
    camera.historyId = 71;

    ASSERT_TRUE(postfx->setEnabled(stack, kEffect, false));
    draw(items);
    draw(items);
    const RenderStats_t off = renderer->stats();
    EXPECT_EQ(off.motionDrawCalls, 0u);
    EXPECT_EQ(off.motionBytes, 0u);
    EXPECT_EQ(on.passes, off.passes + 1);
    EXPECT_EQ(on.drawCalls, off.drawCalls + 1);
    EXPECT_EQ(on.batches, off.batches);
    EXPECT_TRUE(image() == with) << "the pass must not change the picture";
}

// What the pass costs a scene of many draws. Only recorded (--gtest_output=json): the numbers are of this machine.
TEST_F(Motion, TheCostOfManyDrawsIsRecorded) {
    targets.push_back(graphics->createTexture({.width = 1920, .height = 1080, .format = EGpuFormat::kRgba16Float,
                                               .usage = EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled}, {}));
    camera.target = targets.back();
    camera.projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
    camera.view = glm::lookAtRH(glm::vec3{0.0f, 12.0f, 30.0f}, glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    mode(kPicture);
    vars->set("render_instancing", false);
    vars->commit();
    const std::vector<MeshHandle_t> shapes{box(), box()};
    const std::vector<MeshHandle_t> skins{skinnedBox(), skinnedBox()};
    std::vector<MaterialId_t> looks;
    for (int i = 0; i < 50; ++i) {
        looks.push_back(material("lit", {1.0f, 0.02f * static_cast<float>(i), 0.5f, 1.0f}));
    }
    std::vector<glm::mat4> bones(64, glm::mat4{1.0f});
    struct Case_t {
        const char* name;
        int moving;
        bool skinned;
    };
    for (const Case_t& kind : {Case_t{"still", 0, false}, Case_t{"moving100", 100, false}, Case_t{"moving2000", 2000, false},
                               Case_t{"skinned100", 100, true}}) {
        SCOPED_TRACE(kind.name);
        std::vector<DrawItem_t> items;
        for (int i = 0; i < 2000; ++i) {
            const glm::vec3 place{static_cast<float>(i % 50) - 25.0f, 0.0f, static_cast<float>(i / 50) - 20.0f};
            const bool skinned = kind.skinned && i % 20 == 0;
            items.push_back({.mesh = (skinned ? skins : shapes)[static_cast<size_t>(i % 2)], .material = looks[static_cast<size_t>(i % 50)],
                             .transform = at(place), .bones = skinned ? std::span<const glm::mat4>{bones} : std::span<const glm::mat4>{},
                             .motionId = static_cast<uint64_t>(i + 1)});
        }
        const auto move = [&](int step) {
            bones[0] = at({0.0f, 0.01f * static_cast<float>(step), 0.0f});
            for (int i = 0; i < kind.moving && !kind.skinned; ++i) {
                items[static_cast<size_t>(i * (2000 / kind.moving))].transform[3][1] = 0.01f * static_cast<float>(step);
            }
        };
        int step = 0;
        warm(items);
        move(++step);
        draw(items);
        vars->set("graphics_gpu_times", true);
        vars->commit();
        std::array<std::vector<float>, 2> times;
        std::vector<float> cpu;
        for (int i = 0; i < 30; ++i) {
            move(++step);
            draw(items);
            for (const GpuPassTime_t& time : graphics->gpuTimes()) {
                if (time.name == "render-motion" || time.name == "render-color") {
                    times[time.name == "render-color" ? 1 : 0].push_back(time.upperBoundMs);
                }
            }
        }
        EXPECT_EQ(renderer->stats().motionDrawCalls, 1u + static_cast<uint32_t>(kind.moving));
        RecordProperty(std::string{kind.name} + "Bytes", std::to_string(renderer->stats().motionBytes));
        vars->clear("graphics_gpu_times", EVarSource::kUser);
        vars->commit();
        // The CPU side: whole frames with the effect and without what it wants.
        for (const uint32_t id : {71u, 0u}) {
            camera.historyId = id;
            draw(items);
            cpu.clear();
            for (int i = 0; i < 30; ++i) {
                move(++step);
                const auto start = std::chrono::steady_clock::now();
                draw(items);
                cpu.push_back(std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count());
            }
            std::ranges::sort(cpu);
            RecordProperty(std::string{kind.name} + (id != 0 ? "CpuMsOn" : "CpuMsOff"), std::to_string(cpu[cpu.size() / 2]));
        }
        camera.historyId = 71;
        for (size_t i = 0; i < 2; ++i) {
            ASSERT_FALSE(times[i].empty());
            std::ranges::sort(times[i]);
            RecordProperty(std::string{kind.name} + (i == 0 ? "MotionMs" : "ColorMs"), std::to_string(times[i][times[i].size() / 2]));
        }
    }
}

// --- the sun's shadows in a post effect ---

// A slanted sun over a ground with a floating box: the box centre (0, 2, 0) throws its shadow around x = 2.
class SunShadow : public Window {
protected:
    static constexpr char kEffect[] = "window_test_sun";

    void SetUp() override {
        Window::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        // Every parameter and texture an effect may have, next to the sun's data (a repeated run finds it registered).
        PostEffectDesc_t desc{.name = kEffect, .shader = "test_postfx_sun", .sunShadow = true};
        for (uint32_t i = 0; i < kPostMaxParams; ++i) {
            desc.parameters.push_back({.name = "p" + std::to_string(i), .defaultValue = i + 1 == kPostMaxParams ? 0.5f : 0.0f});
        }
        for (uint32_t i = 0; i < kPostMaxTextures; ++i) {
            desc.parameters.push_back({.name = "t" + std::to_string(i), .type = EPostParamType::kTexture, .defaultValue = GpuTextureHandle_t{}});
        }
        std::ignore = postfx->registerEffect(desc);
        stack = postfx->createStack();
        ASSERT_TRUE(postfx->setEnabled(stack, kEffect, true)) << postfx->lastError();
    }

    void TearDown() override {
        if (stack.valid()) {
            postfx->destroyStack(stack);
        }
        Window::TearDown();
    }

    void addSun(bool castsShadows) {
        lights.push_back(lighting->create({.kind = ELightKind::kDirectional, .direction = {1.0f, -1.0f, 0.0f},
                                           .color = glm::vec3{0.5f}, .intensity = 1.0f, .castsShadows = castsShadows}));
    }

    std::vector<DrawItem_t> scene() {
        const MaterialId_t white = material("lit", {1.0f, 1.0f, 1.0f, 1.0f});
        return {{.mesh = plane(6.0f), .material = white},
                {.mesh = box(), .material = white, .transform = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, 2.0f, 0.0f})}};
    }

    // Straight down onto (x, 0, 0) from `height`.
    ViewDesc_t above(GpuTextureHandle_t into, float x, float height, uint32_t size) const {
        return {.view = glm::lookAtRH(glm::vec3{x, height, 0.0f}, glm::vec3{x, 0.0f, 0.0f}, glm::vec3{0.0f, 0.0f, -1.0f}),
                .projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 1.0f, 0.1f, 100.0f),
                .target = into, .width = size, .height = size, .postStack = stack};
    }

    // The pixel that shows the ground at (x, 0, 0).
    static Pixel_t groundAt(const std::vector<std::byte>& pixels, uint32_t targetWidth, const ViewDesc_t& view, float x) {
        const glm::vec4 clip = view.projection * view.view * glm::vec4{x, 0.0f, 0.0f, 1.0f};
        const float u = clip.x / clip.w * 0.5f + 0.5f;
        return pixel(pixels, targetWidth, view.x + static_cast<uint32_t>(u * static_cast<float>(view.width)), view.y + view.height / 2);
    }

    // The box spans x +-0.5 and y 1.5..2.5, so its shadow covers x = 1..3 of the ground.
    static void expectShadowOnlyAtTwo(const std::vector<std::byte>& pixels, uint32_t targetWidth, const ViewDesc_t& view) {
        EXPECT_EQ(groundAt(pixels, targetWidth, view, 2.0f).r, 0);
        EXPECT_EQ(groundAt(pixels, targetWidth, view, 3.4f).r, 255);
        EXPECT_EQ(groundAt(pixels, targetWidth, view, 0.75f).r, 255);
    }

    PostStackId_t stack;
};

TEST_F(SunShadow, APostEffectTellsLitFromShadowed) {
    addSun(true);
    const GpuTextureHandle_t into = target(128, 128);
    const ViewDesc_t view = above(into, 0.0f, 10.0f, 128);
    const std::vector<DrawItem_t> items = scene();
    ASSERT_TRUE(settle([&] {
        renderer->setView(view);
        renderer->submit(items);
    })) << renderer->lastError();
    const std::vector<std::byte> pixels = graphics->readTexture(into);
    expectShadowOnlyAtTwo(pixels, 128, view);
    const Pixel_t p = groundAt(pixels, 128, view, 3.2f);
    EXPECT_NEAR(p.g, 90, 2);   // 0.5 * sin 45
    EXPECT_NEAR(p.b, 128, 2);  // the effect's own last parameter and last texture still arrive
}

// The atlas is shared: each view must get its own cascades. Different cameras, sizes and targets in one frame.
TEST_F(SunShadow, TwoViewsInOneFrameEachGetTheirOwn) {
    addSun(true);
    const GpuTextureHandle_t shared = target(256, 128);
    const GpuTextureHandle_t other = target(96, 96);
    const ViewDesc_t first = above(shared, 0.0f, 10.0f, 128);
    ViewDesc_t second = above(shared, 2.0f, 30.0f, 100);
    second.x = 140;
    second.y = 20;
    const ViewDesc_t third = above(other, 1.5f, 6.0f, 96);
    const std::vector<DrawItem_t> items = scene();
    ASSERT_TRUE(settle([&] {
        for (const ViewDesc_t& view : {first, second, third}) {
            renderer->setView(view);
        }
        renderer->submit(items);
    })) << renderer->lastError();
    const std::vector<std::byte> pixels = graphics->readTexture(shared);
    expectShadowOnlyAtTwo(pixels, 256, first);
    expectShadowOnlyAtTwo(pixels, 256, second);
    expectShadowOnlyAtTwo(graphics->readTexture(other), 96, third);
}

TEST_F(SunShadow, ASunWithoutShadowsLightsEverything) {
    addSun(false);
    const GpuTextureHandle_t into = target(128, 128);
    const ViewDesc_t view = above(into, 0.0f, 10.0f, 128);
    const std::vector<DrawItem_t> items = scene();
    ASSERT_TRUE(settle([&] {
        renderer->setView(view);
        renderer->submit(items);
    })) << renderer->lastError();
    const Pixel_t p = groundAt(graphics->readTexture(into), 128, view, 2.0f);
    EXPECT_EQ(p.r, 255);
    EXPECT_NEAR(p.g, 90, 2);
}

// --- dynamic meshes ---

class DynamicMesh : public Window {
protected:
    struct Geometry_t {
        std::vector<Vertex_t> vertices;
        std::vector<uint32_t> indices;
    };

    static constexpr uint32_t kColumns = 8;

    static void addQuad(Geometry_t& out, const glm::vec3& low, const glm::vec3& high) {
        const auto first = static_cast<uint32_t>(out.vertices.size());
        const glm::vec3 normal{0.0f, 0.0f, 1.0f};
        out.vertices.push_back({.position = low, .normal = normal});
        out.vertices.push_back({.position = {high.x, low.y, low.z}, .normal = normal});
        out.vertices.push_back({.position = high, .normal = normal});
        out.vertices.push_back({.position = {low.x, high.y, low.z}, .normal = normal});
        for (const uint32_t corner : {0u, 1u, 2u, 0u, 2u, 3u}) {
            out.indices.push_back(first + corner);
        }
    }

    // The middle of column c on the plane z = 0 of frontView().
    static float columnX(uint32_t c) { return -2.45f + 0.7f * static_cast<float>(c); }

    // The first `count` columns, each its own quad.
    static Geometry_t columns(uint32_t count) {
        Geometry_t out;
        for (uint32_t c = 0; c < count; ++c) {
            addQuad(out, {columnX(c) - 0.3f, -1.0f, 0.0f}, {columnX(c) + 0.3f, 1.0f, 0.0f});
        }
        return out;
    }

    static Geometry_t boxAt(const glm::vec3& center) {
        const MeshData_t data = makeBoxMesh("dynamic box");
        Geometry_t out{.vertices = data.vertices, .indices = data.indices};
        for (Vertex_t& vertex : out.vertices) {
            vertex.position += center;
        }
        return out;
    }

    MeshHandle_t dynamicMesh(uint32_t maxVertices, uint32_t maxIndices, EVertexLayout layout = EVertexLayout::kPosNormalUv,
                             EIndexType indexType = EIndexType::kUint32) {
        const MeshHandle_t mesh = renderer->createMesh(
            {.debugName = "dynamic", .layout = layout, .indexType = indexType, .maxVertices = maxVertices, .maxIndices = maxIndices});
        EXPECT_TRUE(mesh.valid()) << renderer->lastError();
        meshes.push_back(mesh);
        return mesh;
    }

    static bool update(MeshHandle_t mesh, const Geometry_t& geometry) {
        return renderer->updateMesh(mesh, std::as_bytes(std::span{geometry.vertices}), std::as_bytes(std::span{geometry.indices}));
    }

    // The same geometry in the skinned layout with 16-bit indices.
    static bool updateSkinned(MeshHandle_t mesh, const Geometry_t& geometry) {
        std::vector<anim::SkinnedVertex_t> vertices;
        for (const Vertex_t& vertex : geometry.vertices) {
            vertices.push_back({.position = vertex.position, .normal = vertex.normal, .uv = vertex.uv, .joints = {0, 0, 0, 0},
                                .weights = {1.0f, 0.0f, 0.0f, 0.0f}});
        }
        const std::vector<uint16_t> indices(geometry.indices.begin(), geometry.indices.end());
        return renderer->updateMesh(mesh, std::as_bytes(std::span{vertices}), std::as_bytes(std::span{indices}));
    }

    static void expectColumns(const std::vector<std::byte>& pixels, uint32_t count) {
        for (uint32_t c = 0; c < kColumns; ++c) {
            const int red = pixelAt(pixels, 5.0f, columnX(c), 0.0f).r;
            EXPECT_TRUE(c < count ? red > 240 : red < 10) << "column " << c << " of " << count << ": " << red;
        }
    }
};

// Every frame draws into its own texture and nothing is read before the last one, so a frame whose data was
// overwritten while the GPU still read it shows the wrong columns.
TEST_F(DynamicMesh, AHundredFramesEachShowTheirOwnUpdate) {
    constexpr uint32_t kFrames = 100;
    const MeshHandle_t mesh = dynamicMesh(kColumns * 4, kColumns * 6);
    const MaterialId_t red = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f});
    std::vector<GpuTextureHandle_t> images;
    for (uint32_t i = 0; i < kFrames; ++i) {
        images.push_back(target());
    }
    ASSERT_TRUE(update(mesh, columns(1)));
    ASSERT_TRUE(settle([&] {
        renderer->setView(frontView(images[0]));
        renderer->submit({.mesh = mesh, .material = red});
    }));
    const auto countOf = [](uint32_t i) { return i * 7 % (kColumns + 1); };  // grows, shrinks and is empty by turns
    for (uint32_t i = 0; i < kFrames; ++i) {
        ASSERT_TRUE(update(mesh, columns(countOf(i)))) << renderer->lastError();
        frame([&] {
            renderer->setView(frontView(images[i]));
            renderer->submit({.mesh = mesh, .material = red});
        });
        EXPECT_EQ(renderer->stats().triangles, countOf(i) * 2);
        EXPECT_EQ(renderer->stats().batches, countOf(i) == 0 ? 0u : 1u);
    }
    for (uint32_t i = 0; i < kFrames; ++i) {
        SCOPED_TRACE(i);
        expectColumns(graphics->readTexture(images[i]), countOf(i));
    }
}

TEST_F(DynamicMesh, RefusedUpdatesLeaveTheMeshAsItWas) {
    const GpuTextureHandle_t into = target();
    const MeshHandle_t mesh = dynamicMesh(12, 18);
    const MaterialId_t red = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f});
    ASSERT_TRUE(update(mesh, columns(3)));  // exactly full

    const auto refused = [](MeshHandle_t handle, const Geometry_t& geometry) {
        const bool ok = update(handle, geometry);
        EXPECT_STRNE(renderer->lastError(), "");
        return !ok;
    };
    EXPECT_TRUE(refused(mesh, columns(4)));  // over the limit
    Geometry_t noVertices = columns(1);
    noVertices.vertices.clear();
    EXPECT_TRUE(refused(mesh, noVertices));
    const std::array<std::byte, 33> ragged{};
    EXPECT_FALSE(renderer->updateMesh(mesh, ragged, {}));
    EXPECT_TRUE(refused(box(), columns(1)));  // static
    EXPECT_TRUE(refused({}, columns(1)));
    const MeshHandle_t stale = dynamicMesh(4, 6);
    renderer->destroyMesh(stale);
    EXPECT_TRUE(refused(stale, columns(1)));
    EXPECT_FALSE(renderer->createMesh({.maxVertices = 4}).valid());  // room for vertices only

    ASSERT_TRUE(settle([&] {
        renderer->setView(frontView(into));
        renderer->submit({.mesh = mesh, .material = red});
    }));
    expectColumns(graphics->readTexture(into), 3);
}

TEST_F(DynamicMesh, TheShadowFollowsTheUpdateInEveryLayout) {
    const GpuTextureHandle_t into = target();
    lights.push_back(lighting->create({.kind = ELightKind::kDirectional, .direction = {1.0f, -1.0f, 0.0f}, .color = glm::vec3{1.0f},
                                       .intensity = 2.0f, .castsShadows = true}));
    const MaterialId_t white = material("lit", {1.0f, 1.0f, 1.0f, 1.0f});
    const DrawItem_t ground{.mesh = plane(6.0f), .material = white};
    ViewDesc_t view = frontView(into);  // from above, +X to the right
    view.view = glm::lookAtRH(glm::vec3{0.0f, 10.0f, 0.0f}, glm::vec3{0.0f}, glm::vec3{0.0f, 0.0f, -1.0f});
    for (const bool skinned : {false, true}) {
        SCOPED_TRACE(skinned);
        const MeshHandle_t mesh = skinned ? dynamicMesh(64, 64, EVertexLayout::kPosNormalUvSkin, EIndexType::kUint16) : dynamicMesh(64, 64);
        // The light travels along (1, -1): a box at height 2 shadows the ground 2 metres further along x.
        const auto brightness = [&](float casterX) {
            const Geometry_t geometry = boxAt({casterX, 2.0f, 0.0f});
            EXPECT_TRUE(skinned ? updateSkinned(mesh, geometry) : update(mesh, geometry)) << renderer->lastError();
            EXPECT_TRUE(settle([&] {
                renderer->setView(view);
                renderer->submit(ground);
                renderer->submit({.mesh = mesh, .material = white});
            }));
            const std::vector<std::byte> pixels = graphics->readTexture(into);
            return std::pair{pixelAt(pixels, 10.0f, -3.0f, 0.0f).r, pixelAt(pixels, 10.0f, 2.0f, 0.0f).r};
        };
        const auto [leftLit, rightDark] = brightness(0.0f);
        EXPECT_GT(leftLit, rightDark * 2);
        const auto [leftDark, rightLit] = brightness(-5.0f);
        EXPECT_GT(rightLit, leftDark * 2);
    }
}

TEST_F(DynamicMesh, TransparentSortingFollowsTheNewVertices) {
    const GpuTextureHandle_t into = target();
    const MeshHandle_t moving = dynamicMesh(4, 6);
    const MaterialId_t red = material("window_test_blend", {1.0f, 0.0f, 0.0f, 0.5f});
    const MaterialId_t blue = material("window_test_blend", {0.0f, 0.0f, 1.0f, 0.5f});
    const MeshHandle_t fixed = quad();  // z = 0
    const auto centreWith = [&](float z) {
        Geometry_t geometry;
        addQuad(geometry, {-1.0f, -1.0f, z}, {1.0f, 1.0f, z});
        EXPECT_TRUE(update(moving, geometry));
        EXPECT_TRUE(settle([&] {
            renderer->setView(frontView(into));
            renderer->submit({.mesh = moving, .material = red});
            renderer->submit({.mesh = fixed, .material = blue});
        }));
        return pixelAt(graphics->readTexture(into), 5.0f, 0.0f, 0.0f);
    };
    const Pixel_t inFront = centreWith(1.0f);
    EXPECT_NEAR(inFront.r, 128, 6);
    EXPECT_NEAR(inFront.b, 64, 6);
    const Pixel_t behind = centreWith(-1.0f);
    EXPECT_NEAR(behind.r, 64, 6);
    EXPECT_NEAR(behind.b, 128, 6);
}

// Two views, shadows, transparency, text and lines with none of the optional features: what it costs is fixed here, so
// a new feature cannot make every game pay for it. The picture's hash differs per device, so it is only recorded
// (--gtest_output=json) to compare two builds on one machine.
// --- the light stage ---

class LightStage : public Window {
protected:
    static constexpr char kOcclusion[] = "window_test_light";
    static constexpr char kHalve[] = "window_test_light_halve";
    static constexpr char kCount[] = "window_test_light_count";
    static constexpr char kJitter[] = "window_test_light_jitter";
    static constexpr uint32_t kPixels = 128;
    enum EMode : int { kValues, kChess, kDepth };

    static void SetUpTestSuite() {
        startVars = {{"light_screen_occlusion", true}};
        Window::SetUpTestSuite();
    }

    void SetUp() override {
        Window::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        registerEffects();
        stack = postfx->createStack();
        lights.push_back(lighting->create({.kind = ELightKind::kDirectional, .direction = {0.3f, -0.5f, -1.0f}, .intensity = 2.0f}));
        lights.push_back(lighting->create({.kind = ELightKind::kDirectional, .direction = {-1.0f, -0.2f, -1.0f}, .color = {0.0f, 0.0f, 1.0f}}));
        lights.push_back(lighting->create({.kind = ELightKind::kPoint, .position = {1.0f, 1.0f, 2.0f}, .color = {0.0f, 1.0f, 0.0f}, .intensity = 3.0f}));
        targets.push_back(graphics->createTexture({.width = kPixels, .height = kPixels, .format = EGpuFormat::kRgba16Float,
                                                   .usage = EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled,
                                                   .debugName = "light-test-target"}, {}));
        camera = frontView(targets.back());
        camera.postStack = stack;
        items = {{.mesh = quad(), .material = material("lit", {0.8f, 0.7f, 0.6f, 1.0f})}};
    }

    static void registerEffects() {
        const PostPassDesc_t occlusion{.entry = "fragment_occlusion", .format = EGpuFormat::kRg8Unorm, .publish = kPostLightOcclusion};
        std::ignore = postfx->registerEffect({.name = kOcclusion,
                                              .shader = "test_postfx_light",
                                              .parameters = {{.name = "ambient", .defaultValue = 1.0f},
                                                             {.name = "sun", .defaultValue = 1.0f},
                                                             {.name = "mode", .type = EPostParamType::kInt, .defaultValue = 0}},
                                              .requiresDepth = true,
                                              .prePasses = {occlusion},
                                              .imagesOnly = true,
                                              .needs = EPostNeed::kSurface,
                                              .stage = EPostStage::kLight});
        std::ignore = postfx->registerEffect({.name = kHalve,
                                              .shader = "test_postfx_light",
                                              .place = EPostPlace::kAfter,
                                              .relativeTo = kOcclusion,
                                              .prePasses = {{.entry = "fragment_halve", .format = EGpuFormat::kRg8Unorm, .publish = kPostLightOcclusion}},
                                              .reads = {{.image = kPostLightOcclusion}},
                                              .imagesOnly = true,
                                              .stage = EPostStage::kLight});
        std::ignore = postfx->registerEffect({.name = kCount,
                                              .shader = "test_postfx_light",
                                              .prePasses = {{.entry = "fragment_count", .keep = true},
                                                            {.entry = "fragment_counted", .format = EGpuFormat::kRg8Unorm, .publish = kPostLightOcclusion}},
                                              .imagesOnly = true,
                                              .stage = EPostStage::kLight});
        std::ignore = postfx->registerEffect({.name = kJitter,
                                              .shader = "test_postfx_invert",
                                              .parameters = {{.name = "amount", .defaultValue = 0.0f}},
                                              .needs = EPostNeed::kJitter,
                                              .stage = EPostStage::kScene});
    }

    void TearDown() override {
        if (stack.valid()) {
            postfx->destroyStack(stack);
        }
        if (hasWindow) {
            vars->clear("render_scale", EVarSource::kUser);
            vars->commit();
        }
        Window::TearDown();
    }

    std::vector<glm::vec4> shot() {
        EXPECT_TRUE(settle([&] {
            renderer->setView(camera);
            renderer->submit(items);
        }));
        const std::vector<std::byte> bytes = graphics->readTexture(camera.target);
        std::vector<glm::vec4> result(bytes.size() / 8);
        for (size_t i = 0; i < result.size(); ++i) {
            uint64_t half = 0;
            std::memcpy(&half, bytes.data() + i * 8, 8);
            result[i] = glm::unpackHalf4x16(half);
        }
        return result;
    }

    std::vector<glm::vec4> with(float ambient, float sun, EMode mode = kValues) {
        EXPECT_TRUE(postfx->setEnabled(stack, kOcclusion, true)) << postfx->lastError();
        EXPECT_TRUE(postfx->setFloat(stack, kOcclusion, "ambient", ambient));
        EXPECT_TRUE(postfx->setFloat(stack, kOcclusion, "sun", sun));
        EXPECT_TRUE(postfx->setInt(stack, kOcclusion, "mode", mode));
        return shot();
    }

    static constexpr size_t kCentre = kPixels / 2 * kPixels + kPixels / 2;

    PostStackId_t stack;
    ViewDesc_t camera;
    std::vector<DrawItem_t> items;
};

TEST_F(LightStage, EachChannelDarkensItsLightOnly) {
    const std::vector<glm::vec4> off = shot();
    EXPECT_EQ(renderer->stats().surfaceDrawCalls, 0u) << "no effect wants it";
    const std::vector<glm::vec4> all = with(1.0f, 1.0f);
    EXPECT_EQ(renderer->stats().surfaceDrawCalls, 1u);
    EXPECT_EQ(postfx->stats().effects, 1u);
    EXPECT_TRUE(all == off) << "all light is the picture without the effect";

    const std::vector<glm::vec4> noAmbient = with(0.0f, 1.0f);
    const std::vector<glm::vec4> noSun = with(1.0f, 0.0f);
    const std::vector<glm::vec4> neither = with(0.0f, 0.0f);
    const Ambient_t ambient = lighting->environment().ambient;
    const glm::vec3 albedo{std::pow(0.8f, 2.2f), std::pow(0.7f, 2.2f), std::pow(0.6f, 2.2f)};
    const glm::vec3 wanted = albedo * (ambient.sky + ambient.ground) * 0.5f * ambient.intensity * 0.9f;  // the quad looks along +Z
    for (const size_t pixel : {kCentre, kCentre + 20, kCentre - kPixels * 15}) {
        const glm::vec3 lost{all[pixel] - noAmbient[pixel]};
        const glm::vec3 sun{all[pixel] - noSun[pixel]};
        const glm::vec3 rest{neither[pixel]};
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(lost[c], wanted[c], 0.002f);
            EXPECT_GT(sun[c], 0.05f);
            EXPECT_NEAR(all[pixel][c], lost[c] + sun[c] + rest[c], 0.004f);
        }
        EXPECT_GT(rest.g, 0.05f) << "the point light stays";
        EXPECT_GT(rest.b, 0.05f) << "the second directional light stays";
    }
    const std::vector<glm::vec4> half = with(0.5f, 1.0f);
    EXPECT_NEAR(all[kCentre].b - half[kCentre].b, wanted.b * 0.5f, 0.003f);
}

TEST_F(LightStage, EveryPixelTakesItsOwnValue) {
    const std::vector<glm::vec4> all = with(1.0f, 1.0f);
    const std::vector<glm::vec4> dark = with(0.0f, 1.0f);
    const auto check = [&](const std::vector<glm::vec4>& chess) {
        size_t wrong = 0;
        for (uint32_t y = 32; y < 96; ++y) {
            for (uint32_t x = 32; x < 96; ++x) {
                const size_t at = y * kPixels + x;
                const float wanted = ((x + y) & 1) == 0 ? all[at].b : dark[at].b;
                // The jitter moves the highlights of the lights a little too. A lookup half a pixel beside would be 0.5.
                wrong += std::abs(chess[at].b - wanted) > (all[at].b - dark[at].b) * 0.2f ? 1 : 0;
            }
        }
        EXPECT_EQ(wrong, 0u);
    };
    check(with(1.0f, 1.0f, kChess));

    // The picture moves with the jitter, and the occlusion with it.
    ASSERT_TRUE(postfx->setEnabled(stack, kJitter, true)) << postfx->lastError();
    camera.historyId = 90;
    for (int i = 0; i < 3; ++i) {
        check(shot());
        EXPECT_EQ(renderer->lastError(), std::string{});
    }
}

TEST_F(LightStage, TheEffectSeesTheSurfacesAndTheirDepth) {
    for (const float scale : {1.0f, 0.5f}) {
        SCOPED_TRACE(scale);
        vars->set("render_scale", scale);
        vars->commit();
        const std::vector<glm::vec4> dark = with(0.0f, 1.0f);
        const std::vector<glm::vec4> seen = with(1.0f, 1.0f, kDepth);
        // Drawn: no ambient light. The depth 5 m away with planes at 0.1 and 100 m is 0.981 of the sun.
        const float sun = with(0.0f, 1.0f)[kCentre].r - with(0.0f, 0.0f)[kCentre].r;
        EXPECT_NEAR(dark[kCentre].r - seen[kCentre].r, sun * (1.0f - 0.981f), 0.006f);
    }
}

TEST_F(LightStage, AnEffectTakesWhatTheOneBeforeItMade) {
    const float full = with(1.0f, 1.0f)[kCentre].b;
    const float none = with(0.0f, 1.0f)[kCentre].b;
    const float sunless = with(0.0f, 0.0f)[kCentre].b;
    ASSERT_TRUE(postfx->setEnabled(stack, kHalve, true)) << postfx->lastError();
    const float halved = with(0.5f, 1.0f)[kCentre].b;
    EXPECT_EQ(postfx->stats().effects, 2u);
    EXPECT_NEAR(halved, sunless + (full - none) * 0.25f + (none - sunless) * 0.5f, 0.004f);
    // Alone it halves all the light.
    ASSERT_TRUE(postfx->setEnabled(stack, kOcclusion, false));
    EXPECT_NEAR(shot()[kCentre].b, sunless + (full - sunless) * 0.5f, 0.004f);
    EXPECT_EQ(postfx->stats().effects, 1u);
    // An effect whose image the next one replaces unread does not run.
    ASSERT_TRUE(postfx->setEnabled(stack, kHalve, false));
    ASSERT_TRUE(postfx->setOrder(stack, std::array<std::string, 2>{kHalve, kOcclusion}));
    ASSERT_TRUE(postfx->setEnabled(stack, kHalve, true));
    EXPECT_NEAR(with(1.0f, 1.0f)[kCentre].b, full, 0.002f);
    EXPECT_EQ(postfx->stats().effects, 1u);
}

TEST_F(LightStage, KeptImagesReachTheNextFrame) {
    const float full = with(1.0f, 1.0f)[kCentre].b;
    const float none = with(0.0f, 1.0f)[kCentre].b;
    ASSERT_TRUE(postfx->setEnabled(stack, kOcclusion, false));
    ASSERT_TRUE(postfx->setEnabled(stack, kCount, true)) << postfx->lastError();
    std::ignore = shot();
    camera.historyId = 91;
    camera.cameraCut = true;
    for (const float ambient : {0.25f, 0.5f, 0.75f, 1.0f}) {
        pump();
        frame([&] {
            renderer->setView(camera);
            renderer->submit(items);
        });
        camera.cameraCut = false;
        const std::vector<std::byte> bytes = graphics->readTexture(camera.target);
        uint64_t bits = 0;
        std::memcpy(&bits, bytes.data() + kCentre * 8, 8);
        EXPECT_NEAR(glm::unpackHalf4x16(bits).b, none + (full - none) * ambient, 0.003f) << ambient;
    }
}

TEST_F(LightStage, WhatCannotWorkIsRefusedWithTheReason) {
    const auto refused = [&](PostEffectDesc_t desc, const char* reason) {
        desc.name = "window_test_light_refused";
        desc.shader = "test_postfx_light";
        EXPECT_FALSE(postfx->registerEffect(desc));
        EXPECT_NE(std::string{postfx->lastError()}.find(reason), std::string::npos) << postfx->lastError();
    };
    const std::vector<PostPassDesc_t> passes{{.entry = "fragment_occlusion", .publish = kPostLightOcclusion}};
    refused({.prePasses = passes, .stage = EPostStage::kLight}, "set imagesOnly");
    refused({.prePasses = passes, .imagesOnly = true, .needs = EPostNeed::kMotion, .stage = EPostStage::kLight}, "only need kSurface");
    refused({.prePasses = passes, .imagesOnly = true}, "only an effect of the stage kLight can");
}

// The variable is off, as by default.
class LightStageOff : public LightStage {
protected:
    static void SetUpTestSuite() { Window::SetUpTestSuite(); }
};

TEST_F(LightStageOff, TheEffectIsNamedAndDoesNotRun) {
    EXPECT_FALSE(lighting->setScreenOcclusion({}));
    EXPECT_EQ(lighting->shaderDefines().size(), lighting->clustered() ? 0u : 1u);
    const std::vector<glm::vec4> off = shot();
    EXPECT_TRUE(with(0.0f, 0.0f) == off);
    EXPECT_EQ(renderer->stats().surfaceDrawCalls, 0u);
    EXPECT_EQ(postfx->stats().effects, 0u);
    EXPECT_NE(std::string{renderer->lastError()}.find("light_screen_occlusion 1"), std::string::npos) << renderer->lastError();
}

TEST_F(Window, ASceneWithoutOptionalFeaturesCostsTheSame) {
    const GpuTextureHandle_t into = target(256, 256);
    lights.push_back(lighting->create({.kind = ELightKind::kDirectional, .direction = {1.0f, -1.0f, -0.5f}, .intensity = 2.0f, .castsShadows = true}));
    lights.push_back(lighting->create({.kind = ELightKind::kPoint, .position = {1.0f, 1.0f, 2.0f}, .color = {1.0f, 0.3f, 0.1f}, .intensity = 3.0f}));
    const MeshHandle_t mesh = box();
    const MaterialId_t white = material("lit", {0.8f, 0.7f, 0.6f, 1.0f});
    const DrawItem_t ground{.mesh = plane(6.0f), .material = white, .transform = glm::translate(glm::mat4{1.0f}, {0.0f, -1.0f, 0.0f})};
    const DrawItem_t solid{.mesh = mesh, .material = white, .transform = glm::rotate(glm::mat4{1.0f}, 0.5f, {0.3f, 1.0f, 0.0f})};
    const DrawItem_t glass{.mesh = mesh, .material = material("window_test_blend", {0.0f, 0.4f, 1.0f, 0.5f}),
                           .transform = glm::translate(glm::mat4{1.0f}, {0.6f, 0.0f, 0.8f})};
    ASSERT_TRUE(settle([&] {
        ViewDesc_t left = frontView(into);
        left.width = 128;
        ViewDesc_t right = left;
        right.x = 128;
        right.height = 100;
        renderer->setView(left);
        renderer->setView(right);
        for (const DrawItem_t& item : {ground, solid, glass}) {
            renderer->submit(item);
        }
        renderer->submitText({.family = font, .utf8 = "HI", .height = 0.5f, .color = glm::vec4{1.0f}});
        renderer->submitDebugLine({-3.0f, 0.5f, 0.0f}, {3.0f, 0.5f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f});
    }));
    uint64_t hash = 1469598103934665603ull;
    for (const std::byte b : graphics->readTexture(into)) {
        hash = (hash ^ std::to_integer<uint64_t>(b)) * 1099511628211ull;
    }
    const RenderStats_t& s = renderer->stats();
    RecordProperty("picture", std::to_string(hash));
    EXPECT_EQ(s.passes, 4u);  // shadow + colour, per view
    EXPECT_EQ(s.drawCalls, 26u);
    EXPECT_EQ(s.shadowDrawCalls, 16u);
    EXPECT_EQ(s.triangles, 164u);
    EXPECT_EQ(s.batches, 6u);
}

// graphics_gpu_times sends every pass alone: more command buffers, the same picture, the same passes.
TEST_F(Window, MeasuringTheGpuKeepsThePicture) {
    const GpuTextureHandle_t into = target(128, 128);
    lights.push_back(lighting->create({.kind = ELightKind::kDirectional, .direction = {1.0f, -1.0f, -0.5f}, .intensity = 2.0f, .castsShadows = true}));
    const MaterialId_t white = material("lit", {0.8f, 0.7f, 0.6f, 1.0f});
    const DrawItem_t ground{.mesh = plane(6.0f), .material = white, .transform = glm::translate(glm::mat4{1.0f}, {0.0f, -1.0f, 0.0f})};
    const DrawItem_t solid{.mesh = box(), .material = white, .transform = glm::rotate(glm::mat4{1.0f}, 0.5f, {0.3f, 1.0f, 0.0f})};
    const auto scene = [&] {
        renderer->setView(frontView(into));
        renderer->submit(ground);
        renderer->submit(solid);
    };
    const auto commandBuffersOfAFrame = [&] {
        const uint32_t before = graphics->stats().commandBuffers;
        frame(scene);
        return graphics->stats().commandBuffers - before;
    };
    ASSERT_TRUE(settle(scene));
    EXPECT_EQ(commandBuffersOfAFrame(), 1u);
    EXPECT_TRUE(graphics->gpuTimes().empty());
    const uint32_t passes = renderer->stats().passes;
    const std::vector<std::byte> picture = graphics->readTexture(into);

    ASSERT_TRUE(vars->set("graphics_gpu_times", true).has_value());
    vars->commit();
    const uint32_t sent = commandBuffersOfAFrame();
    const std::span<const GpuPassTime_t> passTimes = graphics->gpuTimes();
    const std::vector<GpuPassTime_t> times(passTimes.begin(), passTimes.end());
    const std::vector<std::byte> measured = graphics->readTexture(into);
    vars->clear("graphics_gpu_times", EVarSource::kUser);
    vars->commit();

    EXPECT_TRUE(measured == picture);
    EXPECT_EQ(sent, times.size());
    EXPECT_EQ(renderer->stats().passes, passes);
    std::vector<std::string> names;
    for (const GpuPassTime_t& time : times) {
        if (time.kind != EGpuPassKind::kCopy) {
            names.push_back(time.name);
        }
    }
    EXPECT_EQ(names, (std::vector<std::string>{"render-shadows", "render-color"}));

    EXPECT_EQ(commandBuffersOfAFrame(), 1u);
    EXPECT_TRUE(graphics->gpuTimes().empty());
}

// The host begins the graphics frame: the renderer draws into it and leaves presenting to the host.
TEST_F(Window, RendererDrawsIntoAFrameTheHostBegan) {
    const DrawItem_t item{.mesh = box(), .material = material("unlit", {1.0f, 0.0f, 0.0f, 1.0f})};
    const GpuTextureHandle_t warmUp = target();
    ASSERT_TRUE(settle([&] {
        renderer->setView(frontView(warmUp));
        renderer->submit(item);
    }));
    for (int i = 0; i < 3; ++i) {
        pump();
        if (!graphics->beginFrame()) {
            continue;  // minimized or covered: no swapchain image
        }
        frame([&] {
            renderer->setView(frontView({}));
            renderer->submit(item);
        });
        EXPECT_TRUE(graphics->currentFrame().has_value());  // still open: the host ends it
        graphics->endFrame();
        EXPECT_EQ(renderer->stats().views, 1u);
        EXPECT_EQ(renderer->stats().batches, 1u);
    }
}

}  // namespace
