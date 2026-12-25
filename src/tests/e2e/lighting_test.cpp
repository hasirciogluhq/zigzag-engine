#include "engine/interface/gpu_shader.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/lighting/math/lighting_math.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <random>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec4.hpp>

namespace {

using namespace zigzag;

// Camera at the origin looking down -Z, 60 degrees vertical, 16:9, 0.1 .. 100.
LightingView_t cameraView(const glm::vec3& eye = glm::vec3{0.0f}) {
    LightingView_t view;
    view.view = glm::lookAtRH(eye, eye + glm::vec3{0.0f, 0.0f, -1.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    view.projection = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f);
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.width = 1600;
    view.height = 900;
    return view;
}

LightSource_t pointLight(const glm::vec3& position, float range, int32_t priority = 0, bool shadows = false) {
    return {.kind = ELightKind::kPoint, .position = position, .range = range, .castsShadows = shadows, .priority = priority};
}

LightSource_t spotLight(const glm::vec3& position, int32_t priority, bool shadows = true) {
    return {.kind = ELightKind::kSpot, .position = position, .direction = {0.0f, 0.0f, -1.0f}, .range = 8.0f,
            .castsShadows = shadows, .priority = priority};
}

LightSource_t sun(bool shadows = true) {
    return {.kind = ELightKind::kDirectional, .direction = {-0.5f, -0.7f, -0.35f}, .color = {1.0f, 0.93f, 0.8f},
            .intensity = 3.2f, .castsShadows = shadows};
}

bool overlaps(const ShadowRect_t& a, const ShadowRect_t& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}

// lighting.dll with no graphics device: everything up to the GPU upload runs on the CPU.
class Lighting : public testing::Test {
protected:
    void SetUp() override {
        lighting = e2e::interfaceOf<ILighting>("lighting", kLightingInterface);
        ASSERT_NE(lighting, nullptr);
        auto* factory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        ASSERT_NE(factory, nullptr);
        vars = factory->createVars();
        ASSERT_TRUE(lighting->initialize({.vars = vars}));
    }

    void TearDown() override {
        if (lighting != nullptr) {
            lighting->shutdown();
        }
    }

    void setVar(const char* name, const VarValue_t& value) {
        ASSERT_TRUE(vars->set(name, value).has_value()) << name;
        vars->commit();
    }

    LightingFrame_t prepare(const LightingView_t& view = cameraView()) {
        LightingFrame_t frame;
        lighting->prepare(view, frame);
        return frame;
    }

    ILighting* lighting = nullptr;
    IVars* vars = nullptr;
};

// --- pure maths ---

TEST(LightingMath, ClusterIndexIsTheClusterWhoseBoxHoldsThePoint) {
    const LightingView_t view = cameraView();
    const ClusterGrid_t grid{.tilesX = 16, .tilesY = 9, .slices = 24, .nearPlane = 0.1f, .farPlane = 100.0f};
    std::mt19937 random{7};
    std::uniform_real_distribution<float> unit{-0.95f, 0.95f};
    std::uniform_real_distribution<float> depth{0.2f, 95.0f};
    for (int i = 0; i < 200; ++i) {
        const float d = depth(random);
        const glm::vec3 p = lighting::unprojectAtDepth(view.projection, unit(random), unit(random), d);
        const uint32_t cluster = lighting::clusterIndex(grid, view.projection, p);
        const uint32_t x = cluster % grid.tilesX;
        const uint32_t y = (cluster / grid.tilesX) % grid.tilesY;
        const uint32_t z = cluster / (grid.tilesX * grid.tilesY);
        const lighting::Box_t box = lighting::clusterBounds(grid, view.projection, x, y, z);
        EXPECT_TRUE(lighting::sphereTouchesBox(p, 1e-3f, box)) << "point " << i;
    }
}

TEST(LightingMath, CascadeSplitsCoverNearToDistanceWithoutGaps) {
    for (uint32_t count = 1; count <= kLightingMaxCascades; ++count) {
        const auto splits = lighting::cascadeSplits(0.1f, 60.0f, count);
        EXPECT_FLOAT_EQ(splits[0], 0.1f);
        EXPECT_FLOAT_EQ(splits[count], 60.0f);
        for (uint32_t c = 0; c < count; ++c) {
            EXPECT_LT(splits[c], splits[c + 1]) << "count " << count << " cascade " << c;
        }
    }
}

TEST(LightingMath, CascadeMatrixContainsTheSliceCorners) {
    const LightingView_t view = cameraView({3.0f, 2.0f, 1.0f});
    const auto splits = lighting::cascadeSplits(view.nearPlane, 60.0f, 4);
    for (uint32_t c = 0; c < 4; ++c) {
        const auto corners = lighting::frustumSliceCorners(view.view, view.projection, splits[c], splits[c + 1]);
        const lighting::ShadowMatrix_t m = lighting::cascadeMatrix(corners, sun().direction, 1024, 60.0f);
        for (const glm::vec3& corner : corners) {
            const glm::vec4 clip = m.viewProjection * glm::vec4{corner, 1.0f};
            const glm::vec3 ndc = glm::vec3{clip} / clip.w;
            EXPECT_LE(std::abs(ndc.x), 1.0001f);
            EXPECT_LE(std::abs(ndc.y), 1.0001f);
            EXPECT_GE(ndc.z, -1e-4f);
            EXPECT_LE(ndc.z, 1.0001f);
        }
    }
}

// A small camera move shifts the map by whole texels (same size, same sub-texel phase of a fixed world point).
TEST(LightingMath, CascadeMatrixIsStableUnderSmallCameraMoves) {
    const uint32_t resolution = 1024;
    const glm::vec3 world{4.37f, 0.0f, -7.91f};
    const auto texelOf = [&](const glm::vec3& eye) {
        const LightingView_t view = cameraView(eye);
        const auto corners = lighting::frustumSliceCorners(view.view, view.projection, 0.1f, 20.0f);
        const lighting::ShadowMatrix_t m = lighting::cascadeMatrix(corners, sun().direction, resolution, 60.0f);
        const glm::vec4 clip = m.viewProjection * glm::vec4{world, 1.0f};
        return std::pair{glm::vec2{clip.x * 0.5f + 0.5f, clip.y * 0.5f + 0.5f} * static_cast<float>(resolution), m.projection[0][0]};
    };
    const auto [base, scale] = texelOf({0.0f, 1.7f, 0.0f});
    for (const glm::vec3 move : {glm::vec3{0.013f, 0.0f, 0.0f}, glm::vec3{0.0f, 0.0f, 0.021f}, glm::vec3{-0.4f, 0.0f, 0.33f}}) {
        const auto [moved, movedScale] = texelOf(glm::vec3{0.0f, 1.7f, 0.0f} + move);
        EXPECT_FLOAT_EQ(movedScale, scale);
        const glm::vec2 shift = moved - base;
        EXPECT_NEAR(shift.x, std::round(shift.x), 2e-2f);
        EXPECT_NEAR(shift.y, std::round(shift.y), 2e-2f);
    }
}

TEST(LightingMath, AtlasPackingHasNoOverlapsAndStaysInside) {
    std::mt19937 random{3};
    std::uniform_int_distribution<int> pick{0, 4};
    std::vector<lighting::AtlasRequest_t> requests;
    for (int i = 0; i < 60; ++i) {
        const uint32_t size = 64u << pick(random);
        requests.push_back({.size = size, .count = (i % 7 == 0) ? 6u : 1u});
    }
    const uint32_t atlas = 2048;
    const std::vector<ShadowRect_t> rects = lighting::packAtlas(atlas, requests);
    uint32_t total = 0;
    for (const auto& r : requests) {
        total += r.count;
    }
    ASSERT_EQ(rects.size(), total);
    uint32_t placed = 0;
    uint32_t next = 0;
    for (const auto& request : requests) {
        const bool first = rects[next].width != 0;
        for (uint32_t i = 0; i < request.count; ++i) {
            const ShadowRect_t& r = rects[next + i];
            EXPECT_EQ(r.width != 0, first) << "a group is placed whole or not at all";
            if (r.width == 0) {
                continue;
            }
            ++placed;
            EXPECT_EQ(r.width, request.size);
            EXPECT_EQ(r.height, request.size);
            EXPECT_LE(r.x + r.width, atlas);
            EXPECT_LE(r.y + r.height, atlas);
        }
        next += request.count;
    }
    EXPECT_GT(placed, 0u);
    EXPECT_LT(placed, total) << "the requests are more than the atlas holds";
    for (size_t a = 0; a < rects.size(); ++a) {
        for (size_t b = a + 1; b < rects.size(); ++b) {
            if (rects[a].width != 0 && rects[b].width != 0) {
                EXPECT_FALSE(overlaps(rects[a], rects[b])) << a << " and " << b;
            }
        }
    }
}

// --- the module, CPU only ---

TEST_F(Lighting, ClustersMatchBruteForce) {
    std::mt19937 random{11};
    std::uniform_real_distribution<float> side{-30.0f, 30.0f};
    std::uniform_real_distribution<float> ahead{-90.0f, 2.0f};
    std::uniform_real_distribution<float> range{0.5f, 12.0f};
    for (int i = 0; i < 60; ++i) {
        (void)lighting->create(pointLight({side(random), side(random) * 0.5f, ahead(random)}, range(random)));
    }
    const LightingView_t view = cameraView();
    const LightingFrame_t frame = prepare(view);
    ASSERT_TRUE(lighting->clustered());
    const ClusterGrid_t& grid = frame.grid;
    const auto ranges = lighting->clusterRanges();
    const auto indices = lighting->clusterIndices();
    ASSERT_EQ(ranges.size(), grid.count());
    EXPECT_EQ(lighting->stats().clusterOverflow, 0u);

    // gpu index -> view-space sphere
    std::vector<glm::vec4> spheres;
    for (const VisibleLight_t& visible : frame.lights) {
        ASSERT_NE(visible.kind, ELightKind::kDirectional);
        const auto light = lighting->get(visible.handle);
        ASSERT_TRUE(light.has_value());
        ASSERT_EQ(visible.gpuIndex, spheres.size());
        spheres.emplace_back(glm::vec3{view.view * glm::vec4{light->position, 1.0f}}, light->range);
    }
    ASSERT_GT(spheres.size(), 10u);

    for (uint32_t z = 0; z < grid.slices; ++z) {
        for (uint32_t y = 0; y < grid.tilesY; ++y) {
            for (uint32_t x = 0; x < grid.tilesX; ++x) {
                const uint32_t cluster = x + grid.tilesX * (y + grid.tilesY * z);
                const lighting::Box_t box = lighting::clusterBounds(grid, view.projection, x, y, z);
                std::set<uint32_t> expected;
                for (uint32_t i = 0; i < spheres.size(); ++i) {
                    if (lighting::sphereTouchesBox(glm::vec3{spheres[i]}, spheres[i].w, box)) {
                        expected.insert(i);
                    }
                }
                const ClusterRange_t r = ranges[cluster];
                ASSERT_LE(r.offset + r.count, indices.size());
                const std::set<uint32_t> actual(indices.begin() + r.offset, indices.begin() + r.offset + r.count);
                EXPECT_EQ(actual.size(), r.count) << "no light twice in a cluster";
                EXPECT_EQ(actual, expected) << "cluster " << x << "," << y << "," << z;
            }
        }
    }
}

TEST_F(Lighting, TheSunGetsCascadesCoveringTheShadowDistance) {
    (void)lighting->create(sun());
    const LightingFrame_t frame = prepare();
    ASSERT_EQ(frame.cascadeCount, 4u);
    EXPECT_FLOAT_EQ(frame.cascadeSplits[0], 0.1f);
    EXPECT_FLOAT_EQ(frame.cascadeSplits[4], 60.0f);
    ASSERT_EQ(frame.shadowViews.size(), 4u);
    ASSERT_EQ(frame.lights.size(), 1u);
    EXPECT_EQ(frame.lights[0].firstShadow, 0);
    EXPECT_EQ(frame.lights[0].shadowCount, 4u);
    const LightingView_t view = cameraView();
    for (uint32_t c = 0; c < 4; ++c) {
        const ShadowView_t& shadow = frame.shadowViews[c];
        EXPECT_EQ(shadow.kind, EShadowViewKind::kCascade);
        EXPECT_EQ(shadow.index, c);
        EXPECT_TRUE(shadow.orthographic);
        EXPECT_GT(shadow.rect.width, 0u);
        const auto corners = lighting::frustumSliceCorners(view.view, view.projection, frame.cascadeSplits[c], frame.cascadeSplits[c + 1]);
        for (const glm::vec3& corner : corners) {
            const glm::vec4 clip = shadow.viewProjection * glm::vec4{corner, 1.0f};
            EXPECT_LE(std::abs(clip.x / clip.w), 1.0001f);
            EXPECT_LE(std::abs(clip.y / clip.w), 1.0001f);
        }
    }
    for (size_t a = 0; a < frame.shadowViews.size(); ++a) {
        for (size_t b = a + 1; b < frame.shadowViews.size(); ++b) {
            EXPECT_FALSE(overlaps(frame.shadowViews[a].rect, frame.shadowViews[b].rect));
        }
    }
}

TEST_F(Lighting, LightLimitDropsTheLowestPriority) {
    setVar("light_max", 5);
    for (int32_t p = 0; p < 10; ++p) {
        (void)lighting->create(pointLight({0.0f, 0.0f, -5.0f - static_cast<float>(p)}, 3.0f, p));
    }
    const LightingFrame_t frame = prepare();
    ASSERT_EQ(frame.lights.size(), 5u);
    EXPECT_EQ(frame.droppedLights, 5u);
    for (const VisibleLight_t& visible : frame.lights) {
        EXPECT_GE(lighting->get(visible.handle)->priority, 5);
    }
    EXPECT_EQ(lighting->stats().dropped, 5u);
}

TEST_F(Lighting, LightsOutsideTheViewAreLeftOut) {
    (void)lighting->create(pointLight({0.0f, 0.0f, -10.0f}, 2.0f));
    (void)lighting->create(pointLight({0.0f, 0.0f, 20.0f}, 2.0f));  // behind the camera
    EXPECT_EQ(prepare().lights.size(), 1u);
}

TEST_F(Lighting, StaleHandlesAreIgnored) {
    const LightHandle_t handle = lighting->create(pointLight({0.0f, 0.0f, -5.0f}, 3.0f));
    ASSERT_TRUE(handle.valid());
    lighting->destroy(handle);
    EXPECT_FALSE(lighting->set(handle, pointLight({1.0f, 0.0f, -5.0f}, 3.0f)));
    EXPECT_FALSE(lighting->get(handle).has_value());
    lighting->destroy(handle);  // twice: nothing
    const LightHandle_t reused = lighting->create(pointLight({0.0f, 0.0f, -6.0f}, 3.0f));
    EXPECT_EQ(reused.index, handle.index);
    EXPECT_NE(reused.generation, handle.generation);
    EXPECT_FALSE(lighting->get(handle).has_value());
    EXPECT_TRUE(lighting->get(reused).has_value());
    EXPECT_FALSE(lighting->set(LightHandle_t{}, pointLight({}, 1.0f)));
    EXPECT_EQ(prepare().lights.size(), 1u);
    EXPECT_EQ(lighting->stats().lights, 1u);
}

TEST_F(Lighting, PerFrameLightsVanishAfterTheFrame) {
    lighting->beginFrame();
    const std::array lights{pointLight({0.0f, 0.0f, -5.0f}, 3.0f), pointLight({2.0f, 0.0f, -8.0f}, 3.0f)};
    lighting->submit(lights);
    const LightingFrame_t frame = prepare();
    ASSERT_EQ(frame.lights.size(), 2u);
    EXPECT_FALSE(frame.lights[0].handle.valid());
    EXPECT_LT(frame.lights[0].submitted, 2u);
    EXPECT_EQ(prepare().lights.size(), 2u) << "a second view in the same frame sees them too";
    lighting->beginFrame();
    EXPECT_TRUE(prepare().lights.empty());
}

TEST_F(Lighting, VariablesChangeTheResult) {
    (void)lighting->create(sun());
    (void)lighting->create(pointLight({0.0f, 0.0f, -6.0f}, 5.0f, 0, true));

    setVar("shadow_cascades", 2);
    LightingFrame_t frame = prepare();
    EXPECT_EQ(frame.cascadeCount, 2u);
    EXPECT_EQ(frame.shadowViews.size(), 2u) << "medium quality: no point light shadows";
    EXPECT_EQ(frame.droppedShadows, 1u);

    setVar("shadow_quality", 3);
    frame = prepare();
    EXPECT_EQ(frame.shadowViews.size(), 2u + 6u) << "high quality: six faces for the point light";
    EXPECT_EQ(frame.droppedShadows, 0u);

    setVar("shadow_distance", 25.0f);
    frame = prepare();
    EXPECT_FLOAT_EQ(frame.cascadeSplits[frame.cascadeCount], 25.0f);

    setVar("shadow_quality", 0);
    frame = prepare();
    EXPECT_TRUE(frame.shadowViews.empty());
    EXPECT_EQ(frame.droppedShadows, 2u);
}

TEST_F(Lighting, ShadowsThatDoNotFitGoLowestPriorityFirst) {
    setVar("shadow_atlas_size", 512);  // medium: spots are 64 px, 64 of them fit, the view limit is 48
    for (int32_t p = 0; p < 60; ++p) {
        (void)lighting->create(spotLight({static_cast<float>(p % 10) - 5.0f, 0.0f, -3.0f - static_cast<float>(p / 10)}, p));
    }
    const LightingFrame_t frame = prepare();
    ASSERT_EQ(frame.lights.size(), 60u);
    EXPECT_EQ(frame.shadowViews.size(), kLightingMaxShadows);
    EXPECT_EQ(frame.droppedShadows, 60u - kLightingMaxShadows);
    int32_t lowestWith = 1000;
    int32_t highestWithout = -1;
    for (const VisibleLight_t& visible : frame.lights) {
        const int32_t priority = lighting->get(visible.handle)->priority;
        if (visible.firstShadow >= 0) {
            lowestWith = std::min(lowestWith, priority);
        } else {
            highestWithout = std::max(highestWithout, priority);
        }
    }
    EXPECT_GT(lowestWith, highestWithout);
    for (size_t a = 0; a < frame.shadowViews.size(); ++a) {
        const ShadowRect_t& r = frame.shadowViews[a].rect;
        EXPECT_LE(r.x + r.width, 512u);
        EXPECT_LE(r.y + r.height, 512u);
        for (size_t b = a + 1; b < frame.shadowViews.size(); ++b) {
            EXPECT_FALSE(overlaps(r, frame.shadowViews[b].rect));
        }
    }
}

TEST_F(Lighting, EnvironmentAndFogAreHandedOn) {
    Environment_t env;
    env.fog.density = 0.05f;
    env.fog.start = 12.0f;
    env.probeCount = 2;
    lighting->setEnvironment(env);
    EXPECT_EQ(lighting->environment().probeCount, 2u);
    const LightingFrame_t frame = prepare();
    EXPECT_FLOAT_EQ(frame.fog.density, 0.05f);
    EXPECT_FLOAT_EQ(frame.fog.start, 12.0f);
    EXPECT_TRUE(lighting->bindings().empty()) << "no device: nothing to bind";
}

// --- with a GPU: graphics.dll off-screen, shaders.dll + shadercompiler.dll ---

constexpr uint32_t kSize = 64;

struct TestVertex_t {
    glm::vec3 position;
};

class LightingGpu : public testing::Test {
protected:
    static void SetUpTestSuite() {
        graphics = e2e::interfaceOf<IGraphics>("graphics", kGraphicsInterface);
        compiler = e2e::interfaceOf<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
        shaders = e2e::interfaceOf<IShaders>("shaders", kShadersInterface);
        lighting = e2e::interfaceOf<ILighting>("lighting", kLightingInterface);
        auto* factory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        if (graphics == nullptr || compiler == nullptr || shaders == nullptr || lighting == nullptr || factory == nullptr) {
            return;
        }
        if (!graphics->initialize({.window = nullptr})) {
            skipReason = std::string("no GPU device: ") + graphics->lastError();
            return;
        }
        deviceUp = true;
        vars = factory->createVars();
        shaders->initialize({.compiler = compiler, .targets = {shaderTargetOf(graphics->capabilities().shaderFormat)}});
    }

    static void TearDownTestSuite() {
        if (deviceUp) {
            lighting->shutdown();
            graphics->shutdown();
            deviceUp = false;
        }
    }

    void SetUp() override {
        ASSERT_NE(graphics, nullptr);
        ASSERT_NE(compiler, nullptr);
        ASSERT_NE(shaders, nullptr);
        ASSERT_NE(lighting, nullptr);
        if (!skipReason.empty()) {
            GTEST_SKIP() << skipReason;
        }
        ASSERT_TRUE(lighting->initialize({.graphics = graphics, .shaders = shaders, .vars = vars})) << lighting->lastError();
    }

    // Pumps like a host's frame loop until every shader is ready (true) or one failed.
    static bool waitForShaders(std::span<const ShaderId_t> ids) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
        while (std::chrono::steady_clock::now() < deadline) {
            if (IThreads* threads = e2e::threads()) {
                threads->pumpMain();
            }
            if (IFiles* files = e2e::files()) {
                files->pump();
            }
            shaders->pump();
            bool ready = true;
            for (const ShaderId_t id : ids) {
                const EShaderState state = shaders->state(id).state;
                if (state == EShaderState::kFailed) {
                    return false;
                }
                ready = ready && state == EShaderState::kReady;
            }
            if (ready) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    static GpuShaderHandle_t makeShader(ShaderId_t id, EShaderStage stage) {
        std::string error;
        const GpuShaderHandle_t shader = makeGpuShader(*graphics, *shaders, id, stage, "lighting test", error);
        EXPECT_TRUE(shader.valid()) << error;
        return shader;
    }

    static GpuBufferHandle_t quad(float x0, float x1, float y, float z0, float z1) {
        const std::array<TestVertex_t, 6> vertices{TestVertex_t{{x0, y, z0}}, TestVertex_t{{x1, y, z0}}, TestVertex_t{{x1, y, z1}},
                                                   TestVertex_t{{x0, y, z0}}, TestVertex_t{{x1, y, z1}}, TestVertex_t{{x0, y, z1}}};
        return graphics->createBuffer({.sizeBytes = static_cast<uint32_t>(sizeof(vertices)), .usage = EGpuBufferUsage::kVertex, .debugName = "lighting test quad"},
                                      std::as_bytes(std::span{vertices}));
    }

    static void groundUnderARoof(std::string_view file, EGpuFormat format, LightingFrame_t& frame, std::vector<std::byte>& pixels);

    static GpuVertexLayout_t positionLayout() {
        GpuVertexLayout_t layout;
        layout.bufferCount = 1;
        layout.buffers[0] = {.stride = static_cast<uint32_t>(sizeof(TestVertex_t))};
        layout.attributeCount = 1;
        layout.attributes[0] = {.location = 0, .buffer = 0, .format = EGpuVertexFormat::kFloat3, .offset = 0};
        return layout;
    }

    static inline IGraphics* graphics = nullptr;
    static inline IShaderCompiler* compiler = nullptr;
    static inline IShaders* shaders = nullptr;
    static inline ILighting* lighting = nullptr;
    static inline IVars* vars = nullptr;
    static inline bool deviceUp = false;
    static inline std::string skipReason;
};

TEST_F(LightingGpu, BuffersAreCreatedAndBindingsListed) {
    const auto bindings = lighting->bindings();
    ASSERT_FALSE(bindings.empty());
    bool uniform = false;
    bool atlas = false;
    uint32_t storage = 0;
    for (const LightingBinding_t& binding : bindings) {
        EXPECT_EQ(binding.stage, EShaderStage::kFragment);
        switch (binding.kind) {
            case ELightingBinding::kUniform:
                uniform = true;
                EXPECT_EQ(binding.slot, kLightingUniformSlot);
                EXPECT_GT(binding.bytes.size(), 0u);
                EXPECT_LE(binding.bytes.size(), kGpuMaxUniformBytes);
                break;
            case ELightingBinding::kTexture:
                atlas = true;
                EXPECT_EQ(binding.slot, kLightingShadowAtlasSlot);
                EXPECT_TRUE(binding.texture.valid());
                EXPECT_TRUE(binding.sampler.valid());
                EXPECT_TRUE(isDepthFormat(graphics->textureInfo(binding.texture).format));
                break;
            case ELightingBinding::kStorageBuffer:
                EXPECT_TRUE(binding.buffer.valid());
                EXPECT_LE(binding.slot, kLightingIndicesSlot);
                ++storage;
                break;
        }
    }
    EXPECT_TRUE(uniform);
    EXPECT_TRUE(atlas);
    EXPECT_EQ(storage, lighting->clustered() ? 3u : 0u);
    EXPECT_EQ(lighting->shaderDefines().empty(), lighting->clustered());

    (void)lighting->create(sun());
    LightingFrame_t frame;
    lighting->prepare(cameraView(), frame);
    EXPECT_TRUE(frame.shadowAtlas.valid());
    EXPECT_EQ(graphics->textureInfo(frame.shadowAtlas).width, frame.shadowAtlasSize);
    lighting->upload();
    graphics->submit();
    EXPECT_STREQ(graphics->lastError(), "");
}

// Camera 10 m above a grey ground looking down; the sun shines straight down; a roof over the left half (x < 0) is
// drawn into the shadow atlas only. A red point light sits just above the lower right quarter. `file` draws the ground.
void LightingGpu::groundUnderARoof(std::string_view file, EGpuFormat format, LightingFrame_t& frame, std::vector<std::byte>& pixels) {
    ASSERT_TRUE(vars->set("shadow_cascades", 1).has_value());
    vars->commit();

    std::vector<ShaderDefine_t> litDefines{{.name = "TEST_LIT"}};
    for (const ShaderDefine_t& define : lighting->shaderDefines()) {
        litDefines.push_back(define);
    }
    const ShaderId_t vertexId = shaders->load("test_lighting", {.kind = EShaderKind::kVertex, .entry = "vertex_main"});
    const ShaderId_t shadowId = shaders->load("test_lighting", {.kind = EShaderKind::kFragment, .entry = "fragment_shadow"});
    const ShaderId_t litId = shaders->load(file, {.kind = EShaderKind::kFragment, .entry = "fragment_main", .defines = litDefines});
    const std::array ids{vertexId, shadowId, litId};
    ASSERT_TRUE(waitForShaders(ids)) << shaders->state(vertexId).error << shaders->state(shadowId).error << shaders->state(litId).error;

    const GpuShaderHandle_t vertex = makeShader(vertexId, EShaderStage::kVertex);
    const GpuShaderHandle_t shadowFragment = makeShader(shadowId, EShaderStage::kFragment);
    const GpuShaderHandle_t litFragment = makeShader(litId, EShaderStage::kFragment);
    ASSERT_TRUE(vertex.valid() && shadowFragment.valid() && litFragment.valid()) << graphics->lastError();

    Environment_t env;
    env.ambient.mode = EAmbientMode::kColor;
    env.ambient.color = glm::vec3{0.2f};
    lighting->setEnvironment(env);
    (void)lighting->create({.kind = ELightKind::kDirectional, .direction = {0.0f, -1.0f, 0.0f}, .intensity = 0.5f, .castsShadows = true});
    (void)lighting->create({.kind = ELightKind::kPoint, .position = {5.0f, 1.0f, 5.0f}, .color = {1.0f, 0.0f, 0.0f}, .intensity = 3.0f,
                            .range = 4.0f});

    LightingView_t view;
    view.view = glm::lookAtRH(glm::vec3{0.0f, 10.0f, 0.0f}, glm::vec3{0.0f}, glm::vec3{0.0f, 0.0f, -1.0f});
    view.projection = glm::perspectiveRH_ZO(glm::radians(90.0f), 1.0f, 0.1f, 50.0f);
    view.nearPlane = 0.1f;
    view.farPlane = 50.0f;
    view.width = kSize;
    view.height = kSize;
    lighting->prepare(view, frame);
    ASSERT_EQ(frame.shadowViews.size(), 1u);

    const GpuBufferHandle_t ground = quad(-10.0f, 10.0f, 0.0f, -10.0f, 10.0f);
    const GpuBufferHandle_t roof = quad(-10.0f, 0.0f, 2.0f, -10.0f, 10.0f);
    const GpuTextureHandle_t target = graphics->createTexture({.width = kSize, .height = kSize, .format = format,
                                                               .usage = EGpuTextureUsage::kSampled | EGpuTextureUsage::kColorTarget,
                                                               .debugName = "lighting test target"}, {});
    const std::array<std::byte, 4> white{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
    const GpuTextureHandle_t dummy = graphics->createTexture({.width = 1, .height = 1, .format = EGpuFormat::kRgba8Unorm,
                                                              .usage = EGpuTextureUsage::kSampled, .debugName = "lighting test white"}, white);
    const GpuSamplerHandle_t sampler = graphics->createSampler({});

    GpuPipelineDesc_t shadowDesc{.vertexShader = vertex, .fragmentShader = shadowFragment, .vertexLayout = positionLayout(),
                                 .depth = {.test = true, .write = true, .compare = EGpuCompare::kLess},
                                 .depthFormat = frame.shadowAtlasFormat, .debugName = "lighting test shadow"};
    const GpuPipelineHandle_t shadowPipeline = graphics->createPipeline(shadowDesc);
    GpuPipelineDesc_t litDesc{.vertexShader = vertex, .fragmentShader = litFragment, .vertexLayout = positionLayout(),
                              .colorTargetCount = 1, .debugName = "lighting test lit"};
    litDesc.colorTargets[0] = {.format = format};
    const GpuPipelineHandle_t litPipeline = graphics->createPipeline(litDesc);
    ASSERT_TRUE(ground.valid() && roof.valid() && target.valid() && dummy.valid() && sampler.valid() && shadowPipeline.valid() &&
                litPipeline.valid()) << graphics->lastError();

    // The renderer's part: the shadow views into the atlas.
    GpuRenderPassDesc_t shadowPass{.depth = {.texture = frame.shadowAtlas, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore}};
    graphics->beginRenderPass(shadowPass);
    graphics->bindPipeline(shadowPipeline);
    for (const ShadowView_t& shadow : frame.shadowViews) {
        graphics->setViewport({.x = static_cast<float>(shadow.rect.x), .y = static_cast<float>(shadow.rect.y),
                               .width = static_cast<float>(shadow.rect.width), .height = static_cast<float>(shadow.rect.height)});
        graphics->setScissor({.x = static_cast<int32_t>(shadow.rect.x), .y = static_cast<int32_t>(shadow.rect.y),
                              .width = shadow.rect.width, .height = shadow.rect.height});
        graphics->setUniforms(EShaderStage::kVertex, 0, shadow.viewProjection);
        graphics->bindVertexBuffer(0, roof, 0);
        graphics->draw(6, 1, 0);
    }
    graphics->endRenderPass();
    lighting->upload();

    // The scene with the light bindings.
    GpuRenderPassDesc_t scenePass{.colorCount = 1};
    scenePass.colors[0] = {.texture = target, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore, .clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    graphics->beginRenderPass(scenePass);
    graphics->bindPipeline(litPipeline);
    graphics->setUniforms(EShaderStage::kVertex, 0, view.projection * view.view);
    const glm::vec4 zero{0.0f};
    graphics->setUniforms(EShaderStage::kFragment, 0, zero);  // slots below the light block (unused by this shader)
    graphics->setUniforms(EShaderStage::kFragment, 1, zero);
    for (uint32_t slot = 0; slot < kLightingShadowAtlasSlot; ++slot) {
        graphics->bindTexture(EShaderStage::kFragment, slot, dummy, sampler);
    }
    bindLighting(*graphics, lighting->bindings());
    graphics->bindVertexBuffer(0, ground, 0);
    graphics->draw(6, 1, 0);
    graphics->endRenderPass();

    pixels = graphics->readTexture(target);
    EXPECT_EQ(pixels.size(), static_cast<size_t>(kSize) * kSize * bytesPerPixel(format)) << graphics->lastError();

    for (const GpuPipelineHandle_t p : {shadowPipeline, litPipeline}) {
        graphics->destroy(p);
    }
    for (const GpuShaderHandle_t s : {vertex, shadowFragment, litFragment}) {
        graphics->destroy(s);
    }
    graphics->destroy(ground);
    graphics->destroy(roof);
    graphics->destroy(target);
    graphics->destroy(dummy);
    graphics->destroy(sampler);
}

TEST_F(LightingGpu, LitAndShadowedPixels) {
    LightingFrame_t frame;
    std::vector<std::byte> pixels;
    ASSERT_NO_FATAL_FAILURE(groundUnderARoof("test_lighting", EGpuFormat::kRgba8Unorm, frame, pixels));
    ASSERT_EQ(pixels.size(), static_cast<size_t>(kSize) * kSize * 4);
    const auto at = [&](uint32_t x, uint32_t y, uint32_t channel) {
        return std::to_integer<int>(pixels[(static_cast<size_t>(y) * kSize + x) * 4 + channel]);
    };
    const int shadowed = at(16, 16, 1);  // under the roof (x < 0)
    const int lit = at(48, 16, 1);       // open sky (x > 0, z < 0)
    EXPECT_GT(shadowed, 10) << "ambient still reaches the shadow";
    EXPECT_GT(lit, shadowed + 60) << "lit " << lit << ", shadowed " << shadowed;
    EXPECT_GT(at(48, 48, 0), at(48, 16, 0) + 40) << "the red point light (clustered) adds red near it";
}

// One shader reads the atlas with SampleCmpLevelZero and with Load (test_shadow_atlas.hlsl).
TEST_F(LightingGpu, TheAtlasIsReadAsPlainDepthNextToTheComparison) {
    LightingFrame_t frame;
    std::vector<std::byte> pixels;
    ASSERT_NO_FATAL_FAILURE(groundUnderARoof("test_shadow_atlas", EGpuFormat::kRgba32Float, frame, pixels));
    ASSERT_EQ(pixels.size(), static_cast<size_t>(kSize) * kSize * sizeof(glm::vec4));
    const auto at = [&](uint32_t x, uint32_t y) {
        glm::vec4 value;
        std::memcpy(&value, pixels.data() + (static_cast<size_t>(y) * kSize + x) * sizeof(value), sizeof(value));
        return value;
    };
    const auto depthAt = [&](float height) {  // the sun shines straight down: the same everywhere at one height
        const glm::vec4 clip = frame.shadowViews[0].viewProjection * glm::vec4{0.0f, height, 0.0f, 1.0f};
        return clip.z / clip.w;
    };
    const glm::vec4 shadowed = at(16, 16);
    EXPECT_NEAR(shadowed.r, depthAt(2.0f), 1e-4f);  // the roof
    EXPECT_NEAR(shadowed.g, depthAt(0.0f), 1e-4f);  // the ground itself
    EXPECT_LT(shadowed.r, shadowed.g - 1e-3f);
    EXPECT_FLOAT_EQ(shadowed.b, 0.0f);
    const glm::vec4 lit = at(48, 16);
    EXPECT_FLOAT_EQ(lit.r, 1.0f);  // nothing drawn there
    EXPECT_FLOAT_EQ(lit.b, 1.0f);
}

}  // namespace
