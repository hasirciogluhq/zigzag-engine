#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_threads.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ostream>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <glm/vec4.hpp>

namespace {

using namespace zigzag;

constexpr uint32_t kSize = 64;  // every target is kSize x kSize RGBA8

struct Rgba_t {
    int r = 0;
    int g = 0;
    int b = 0;
    int a = 0;
};

std::ostream& operator<<(std::ostream& out, const Rgba_t& c) {
    return out << "(" << c.r << ", " << c.g << ", " << c.b << ", " << c.a << ")";
}

// rgb within `tolerance` (alpha of the target is not checked: blend modes treat it differently per backend).
testing::AssertionResult closeTo(const Rgba_t& actual, const Rgba_t& expected, int tolerance = 3) {
    if (std::abs(actual.r - expected.r) <= tolerance && std::abs(actual.g - expected.g) <= tolerance &&
        std::abs(actual.b - expected.b) <= tolerance) {
        return testing::AssertionSuccess();
    }
    return testing::AssertionFailure() << "pixel " << actual << ", expected " << expected;
}

// Vertices, indices and commands as a user builds them; quads are two triangles.
struct ListBuilder_t {
    std::vector<Draw2DVertex_t> vertices;
    std::vector<uint32_t> indices;
    std::vector<Draw2DCommand_t> commands;

    void quad(float x, float y, float w, float h, uint32_t color, Draw2DCommand_t state = {}, glm::vec2 uv0 = {0.0f, 0.0f},
              glm::vec2 uv1 = {1.0f, 1.0f}) {
        const uint32_t base = static_cast<uint32_t>(vertices.size());
        vertices.push_back({.position = {x, y}, .uv = {uv0.x, uv0.y}, .color = color});
        vertices.push_back({.position = {x + w, y}, .uv = {uv1.x, uv0.y}, .color = color});
        vertices.push_back({.position = {x + w, y + h}, .uv = {uv1.x, uv1.y}, .color = color});
        vertices.push_back({.position = {x, y + h}, .uv = {uv0.x, uv1.y}, .color = color});
        state.firstIndex = static_cast<uint32_t>(indices.size());
        state.indexCount = 6;
        state.baseVertex = 0;
        for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) {
            indices.push_back(base + i);
        }
        commands.push_back(state);
    }

    [[nodiscard]] Draw2DList_t list() const { return {.vertices = vertices, .indices = indices, .commands = commands}; }
};

// graphics.dll (an off-screen device), shaders.dll with shadercompiler.dll, and draw2d.dll, as a host wires them.
// Each test draws into a kSize x kSize render target cleared to a known colour and reads the pixels back.
// Without a GPU (CI, no Metal / Vulkan / D3D12 device) the tests are skipped.
class Draw2D : public testing::Test {
protected:
    static void SetUpTestSuite() {
        graphics = e2e::interfaceOf<IGraphics>("graphics", kGraphicsInterface);
        compiler = e2e::interfaceOf<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
        shaders = e2e::interfaceOf<IShaders>("shaders", kShadersInterface);
        draw2d = e2e::interfaceOf<IDraw2D>("draw2d", kDraw2DInterface);
        if (graphics == nullptr || compiler == nullptr || shaders == nullptr || draw2d == nullptr) {
            return;
        }
        if (!graphics->initialize({.window = nullptr})) {
            skipReason = std::string("no GPU device: ") + graphics->lastError();
            return;
        }
        deviceUp = true;
        shaders->initialize({.compiler = compiler, .targets = {shaderTarget(graphics->capabilities().shaderFormat)}});
        if (!draw2d->initialize({.graphics = graphics, .shaders = shaders})) {
            skipReason = "draw2d initialize failed: " + draw2d->lastError();
            return;
        }
        shadersReady = waitForShaders();
    }

    static void TearDownTestSuite() {
        if (deviceUp) {
            draw2d->shutdown();
            graphics->shutdown();
            deviceUp = false;
        }
    }

    void SetUp() override {
        ASSERT_NE(graphics, nullptr);
        ASSERT_NE(compiler, nullptr);
        ASSERT_NE(shaders, nullptr);
        ASSERT_NE(draw2d, nullptr);
        if (!skipReason.empty()) {
            GTEST_SKIP() << skipReason;
        }
        ASSERT_TRUE(shadersReady) << "draw2d shaders not ready: " << shaders->state(vertexId()).error << " "
                                  << shaders->state(fragmentId()).error;
        target = makeTarget(kSize, kSize);
        ASSERT_TRUE(target.valid()) << graphics->lastError();
    }

    void TearDown() override {
        if (target.valid()) {
            graphics->destroy(target);
        }
    }

    static EShaderTarget shaderTarget(EGpuShaderFormat format) {
        switch (format) {
            case EGpuShaderFormat::kSpirv: return EShaderTarget::kSpirv;
            case EGpuShaderFormat::kMsl: return EShaderTarget::kMsl;
            case EGpuShaderFormat::kDxil: return EShaderTarget::kDxil;
        }
        return EShaderTarget::kSpirv;
    }

    // The same name + options give the same id draw2d got.
    static ShaderId_t vertexId() { return shaders->load("draw2d", {.kind = EShaderKind::kVertex, .entry = "vertexMain"}); }
    static ShaderId_t fragmentId() { return shaders->load("draw2d", {.kind = EShaderKind::kFragment, .entry = "fragmentMain"}); }

    // Pumps like a host's frame loop until both stages are ready or failed (a cold compile takes a few seconds).
    static bool waitForShaders() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
        while (std::chrono::steady_clock::now() < deadline) {
            if (IThreads* threads = e2e::threads()) {
                threads->pumpMain();
            }
            if (IFiles* files = e2e::files()) {
                files->pump();
            }
            shaders->pump();
            const EShaderState vertex = shaders->state(vertexId()).state;
            const EShaderState fragment = shaders->state(fragmentId()).state;
            if (vertex == EShaderState::kReady && fragment == EShaderState::kReady) {
                return true;
            }
            if (vertex == EShaderState::kFailed || fragment == EShaderState::kFailed) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    static GpuTextureHandle_t makeTarget(uint32_t width, uint32_t height) {
        return graphics->createTexture({.width = width,
                                        .height = height,
                                        .format = EGpuFormat::kRgba8Unorm,
                                        .usage = EGpuTextureUsage::kSampled | EGpuTextureUsage::kColorTarget,
                                        .debugName = "draw2d test target"},
                                       {});
    }

    static void clear(GpuTextureHandle_t texture, glm::vec4 color) {
        GpuRenderPassDesc_t pass{.colorCount = 1};
        pass.colors[0] = {.texture = texture, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore, .clearColor = color};
        graphics->beginRenderPass(pass);
        graphics->endRenderPass();
    }

    void draw(const ListBuilder_t& builder) {
        draw2d->submit(builder.list());
        draw2d->flush(packGraphicsTexture(target), kSize, kSize);
    }

    void readBack() {
        pixels = graphics->readTexture(target);
        ASSERT_EQ(pixels.size(), static_cast<size_t>(kSize) * kSize * 4) << graphics->lastError();
    }

    [[nodiscard]] Rgba_t at(uint32_t x, uint32_t y) const {
        const size_t offset = (static_cast<size_t>(y) * kSize + x) * 4;
        if (offset + 3 >= pixels.size()) {
            return {-1, -1, -1, -1};
        }
        return {std::to_integer<int>(pixels[offset]), std::to_integer<int>(pixels[offset + 1]),
                std::to_integer<int>(pixels[offset + 2]), std::to_integer<int>(pixels[offset + 3])};
    }

    static Draw2DTexture_t makeTexture(uint32_t width, uint32_t height, EDraw2DFormat format, const std::vector<uint8_t>& bytes,
                                       EDraw2DFilter filter = EDraw2DFilter::kNearest) {
        const auto span = std::as_bytes(std::span(bytes));
        return draw2d->createTexture({.width = width, .height = height, .format = format, .filter = filter, .name = "test"}, span);
    }

    static inline IGraphics* graphics = nullptr;
    static inline IShaderCompiler* compiler = nullptr;
    static inline IShaders* shaders = nullptr;
    static inline IDraw2D* draw2d = nullptr;
    static inline std::string skipReason;
    static inline bool deviceUp = false;
    static inline bool shadersReady = false;

    GpuTextureHandle_t target;
    std::vector<std::byte> pixels;
};

const uint32_t kRed = packColor(255, 0, 0);
const uint32_t kGreen = packColor(0, 255, 0);
const uint32_t kWhite = packColor(255, 255, 255);
const glm::vec4 kBlack{0.0f, 0.0f, 0.0f, 1.0f};

TEST_F(Draw2D, SolidQuadLandsOnItsPixels) {
    clear(target, kBlack);
    ListBuilder_t builder;
    builder.quad(8, 8, 16, 16, kRed);
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(8, 8), {255, 0, 0}));
    EXPECT_TRUE(closeTo(at(23, 23), {255, 0, 0}));
    EXPECT_TRUE(closeTo(at(7, 7), {0, 0, 0}));
    EXPECT_TRUE(closeTo(at(24, 24), {0, 0, 0}));
    EXPECT_TRUE(closeTo(at(40, 40), {0, 0, 0}));
    EXPECT_EQ(draw2d->stats().drawCalls, 1u);
}

TEST_F(Draw2D, TexturedQuadSamplesNearest) {
    clear(target, kBlack);
    // 2x2: red, green / blue, white
    const Draw2DTexture_t texture =
        makeTexture(2, 2, EDraw2DFormat::kRgba8, {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255});
    ASSERT_NE(texture, kNoDraw2DTexture) << draw2d->lastError();
    ListBuilder_t builder;
    builder.quad(0, 0, 32, 32, kWhite, {.texture = texture});
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(1, 1), {255, 0, 0}));
    EXPECT_TRUE(closeTo(at(15, 15), {255, 0, 0}));  // nearest: no blend with the neighbours at the texel edge
    EXPECT_TRUE(closeTo(at(17, 1), {0, 255, 0}));
    EXPECT_TRUE(closeTo(at(1, 17), {0, 0, 255}));
    EXPECT_TRUE(closeTo(at(30, 30), {255, 255, 255}));
    draw2d->destroyTexture(texture);
}

TEST_F(Draw2D, AlphaModeUsesTheRedChannelAsCoverage) {
    clear(target, kBlack);
    const Draw2DTexture_t texture = makeTexture(2, 2, EDraw2DFormat::kR8, {255, 0, 128, 255});
    ASSERT_NE(texture, kNoDraw2DTexture) << draw2d->lastError();
    ListBuilder_t builder;
    builder.quad(0, 0, 32, 32, kGreen, {.texture = texture, .mode = EDraw2DMode::kAlpha});
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(8, 8), {0, 255, 0}));
    EXPECT_TRUE(closeTo(at(24, 8), {0, 0, 0}));
    EXPECT_TRUE(closeTo(at(8, 24), {0, 128, 0}));
    draw2d->destroyTexture(texture);
}

TEST_F(Draw2D, SdfModeHasASharpEdgeWhenMagnified) {
    clear(target, kBlack);
    // Two texels, linear: the distance climbs from 0 to 1 across the middle of the quad; 0.5 (the edge) is at x = 32.
    const Draw2DTexture_t texture = makeTexture(2, 1, EDraw2DFormat::kR8, {0, 255}, EDraw2DFilter::kLinear);
    ASSERT_NE(texture, kNoDraw2DTexture) << draw2d->lastError();
    ListBuilder_t builder;
    builder.quad(0, 0, 64, 16, kWhite, {.texture = texture, .mode = EDraw2DMode::kSdf});
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(10, 8), {0, 0, 0}));
    EXPECT_TRUE(closeTo(at(29, 8), {0, 0, 0}));   // plain coverage would already be grey here
    EXPECT_TRUE(closeTo(at(35, 8), {255, 255, 255}));
    EXPECT_TRUE(closeTo(at(54, 8), {255, 255, 255}));
    draw2d->destroyTexture(texture);
}

TEST_F(Draw2D, VertexAlphaBlendsOverTheBackground) {
    clear(target, {0.0f, 0.0f, 1.0f, 1.0f});
    ListBuilder_t builder;
    builder.quad(0, 0, 32, 32, packColor(255, 0, 0, 128));
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(16, 16), {128, 0, 127}, 4));
    EXPECT_TRUE(closeTo(at(48, 48), {0, 0, 255}));
}

TEST_F(Draw2D, AdditiveAddsToTheBackground) {
    clear(target, {100.0f / 255.0f, 0.0f, 0.0f, 1.0f});
    ListBuilder_t builder;
    builder.quad(0, 0, 32, 32, packColor(100, 50, 0), {.blend = EDraw2DBlend::kAdditive});
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(16, 16), {200, 50, 0}));
    EXPECT_TRUE(closeTo(at(48, 48), {100, 0, 0}));
}

TEST_F(Draw2D, OpaqueReplacesTheTarget) {
    clear(target, {0.0f, 0.0f, 1.0f, 1.0f});
    ListBuilder_t builder;
    builder.quad(0, 0, 32, 32, packColor(255, 0, 0, 10), {.blend = EDraw2DBlend::kOpaque});
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(16, 16), {255, 0, 0}));
}

TEST_F(Draw2D, ScissorCutsTheQuad) {
    clear(target, kBlack);
    ListBuilder_t builder;
    builder.quad(0, 0, 64, 64, kGreen, {.scissor = {.x = 16, .y = 16, .width = 16, .height = 16}});
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(16, 16), {0, 255, 0}));
    EXPECT_TRUE(closeTo(at(31, 31), {0, 255, 0}));
    EXPECT_TRUE(closeTo(at(15, 15), {0, 0, 0}));
    EXPECT_TRUE(closeTo(at(32, 32), {0, 0, 0}));
    EXPECT_TRUE(closeTo(at(48, 8), {0, 0, 0}));
}

TEST_F(Draw2D, RoundedClipDropsTheCorners) {
    clear(target, kBlack);
    ListBuilder_t builder;
    builder.quad(0, 0, 64, 64, kGreen, {.clip = {.x = 8, .y = 8, .width = 48, .height = 48}, .clipRadius = 16});
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(32, 32), {0, 255, 0}));
    EXPECT_TRUE(closeTo(at(32, 9), {0, 255, 0}));   // the middle of the top edge is inside
    EXPECT_TRUE(closeTo(at(9, 9), {0, 0, 0}));      // the corner is cut away
    EXPECT_TRUE(closeTo(at(54, 54), {0, 0, 0}));
    EXPECT_TRUE(closeTo(at(4, 32), {0, 0, 0}));     // outside the clip rectangle
}

TEST_F(Draw2D, TransformMovesAndScales) {
    clear(target, kBlack);
    ListBuilder_t builder;
    Draw2DCommand_t state;
    state.transform = glm::mat3x2(2.0f, 0.0f, 0.0f, 2.0f, 32.0f, 16.0f);  // scale 2, then move by (32, 16)
    builder.quad(0, 0, 8, 8, kRed, state);
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(33, 17), {255, 0, 0}));
    EXPECT_TRUE(closeTo(at(47, 31), {255, 0, 0}));
    EXPECT_TRUE(closeTo(at(4, 4), {0, 0, 0}));
    EXPECT_TRUE(closeTo(at(49, 33), {0, 0, 0}));
}

TEST_F(Draw2D, LaterDrawsCoverEarlierOnes) {
    clear(target, kBlack);
    ListBuilder_t first;
    first.quad(0, 0, 32, 32, kRed);
    first.quad(8, 8, 16, 16, kGreen);
    ListBuilder_t second;
    second.quad(12, 12, 8, 8, packColor(0, 0, 255));
    draw2d->submit(first.list());
    draw2d->submit(second.list());
    draw2d->flush(packGraphicsTexture(target), kSize, kSize);
    readBack();
    EXPECT_TRUE(closeTo(at(2, 2), {255, 0, 0}));
    EXPECT_TRUE(closeTo(at(9, 9), {0, 255, 0}));
    EXPECT_TRUE(closeTo(at(16, 16), {0, 0, 255}));
}

TEST_F(Draw2D, PartialUpdateChangesOnlyItsRectangle) {
    clear(target, kBlack);
    std::vector<uint8_t> red;
    for (int i = 0; i < 16; ++i) {
        red.insert(red.end(), {255, 0, 0, 255});
    }
    const Draw2DTexture_t texture = makeTexture(4, 4, EDraw2DFormat::kRgba8, red);
    ASSERT_NE(texture, kNoDraw2DTexture) << draw2d->lastError();
    std::vector<uint8_t> blue;
    for (int i = 0; i < 4; ++i) {
        blue.insert(blue.end(), {0, 0, 255, 255});
    }
    ASSERT_TRUE(draw2d->updateTexture(texture, 2, 0, 2, 2, std::as_bytes(std::span(blue)))) << draw2d->lastError();
    EXPECT_FALSE(draw2d->updateTexture(texture, 3, 3, 2, 2, std::as_bytes(std::span(blue))));  // outside
    ListBuilder_t builder;
    builder.quad(0, 0, 64, 64, kWhite, {.texture = texture});  // 16 pixels per texel
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(40, 8), {0, 0, 255}));
    EXPECT_TRUE(closeTo(at(56, 24), {0, 0, 255}));
    EXPECT_TRUE(closeTo(at(8, 8), {255, 0, 0}));
    EXPECT_TRUE(closeTo(at(40, 40), {255, 0, 0}));
    draw2d->destroyTexture(texture);
}

TEST_F(Draw2D, EqualStatesMergeIntoOneDraw) {
    clear(target, kBlack);
    ListBuilder_t builder;
    for (int i = 0; i < 100; ++i) {
        Draw2DCommand_t state;
        if (i % 2 == 1) {
            state.transform = glm::mat3x2(1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f);  // other transforms still merge
        }
        builder.quad(static_cast<float>(i % 10) * 6, static_cast<float>(i / 10) * 6, 4, 4, kGreen, state);
    }
    draw(builder);
    EXPECT_EQ(draw2d->stats().lists, 1u);
    EXPECT_EQ(draw2d->stats().commands, 100u);
    EXPECT_EQ(draw2d->stats().drawCalls, 1u);
    EXPECT_EQ(draw2d->stats().indices, 600u);

    const Draw2DTexture_t texture = makeTexture(1, 1, EDraw2DFormat::kRgba8, {255, 255, 255, 255});
    ASSERT_NE(texture, kNoDraw2DTexture) << draw2d->lastError();
    ListBuilder_t split;
    split.quad(0, 0, 4, 4, kGreen);
    split.quad(8, 0, 4, 4, kGreen);
    split.quad(16, 0, 4, 4, kGreen, {.texture = texture});
    draw(split);
    EXPECT_EQ(draw2d->stats().drawCalls, 2u);
    EXPECT_EQ(draw2d->stats().textureSwitches, 1u);
    draw2d->destroyTexture(texture);
}

TEST_F(Draw2D, WrappedRenderTargetIsDrawable) {
    const GpuTextureHandle_t scene = makeTarget(16, 16);
    ASSERT_TRUE(scene.valid()) << graphics->lastError();
    clear(scene, {1.0f, 0.0f, 1.0f, 1.0f});
    const Draw2DTexture_t wrapped = draw2d->wrapTexture(packGraphicsTexture(scene), 16, 16);
    ASSERT_NE(wrapped, kNoDraw2DTexture) << draw2d->lastError();

    clear(target, kBlack);
    ListBuilder_t builder;
    builder.quad(0, 0, 32, 32, kWhite, {.texture = wrapped});
    draw(builder);
    readBack();
    EXPECT_TRUE(closeTo(at(16, 16), {255, 0, 255}));
    EXPECT_TRUE(closeTo(at(48, 48), {0, 0, 0}));

    draw2d->destroyTexture(wrapped);
    EXPECT_NE(graphics->textureInfo(scene).format, EGpuFormat::kUndefined);  // forgotten, not destroyed
    graphics->destroy(scene);
}

TEST_F(Draw2D, FlushWithNothingSubmittedIsANoOp) {
    clear(target, {0.0f, 1.0f, 0.0f, 1.0f});
    draw2d->flush(packGraphicsTexture(target), kSize, kSize);
    EXPECT_EQ(draw2d->stats().drawCalls, 0u);
    EXPECT_EQ(draw2d->stats().commands, 0u);
    readBack();
    EXPECT_TRUE(closeTo(at(10, 10), {0, 255, 0}));
}

TEST_F(Draw2D, DestroyedTextureIsIgnored) {
    clear(target, kBlack);
    const Draw2DTexture_t texture = makeTexture(1, 1, EDraw2DFormat::kRgba8, {255, 255, 255, 255});
    ASSERT_NE(texture, kNoDraw2DTexture) << draw2d->lastError();
    draw2d->destroyTexture(texture);
    draw2d->destroyTexture(texture);  // twice: nothing happens
    const std::vector<uint8_t> pixel{1, 2, 3, 4};
    EXPECT_FALSE(draw2d->updateTexture(texture, 0, 0, 1, 1, std::as_bytes(std::span(pixel))));

    ListBuilder_t builder;
    builder.quad(0, 0, 32, 32, kRed, {.texture = texture});
    draw(builder);
    EXPECT_EQ(draw2d->stats().drawCalls, 0u);
    readBack();
    EXPECT_TRUE(closeTo(at(16, 16), {0, 0, 0}));
}

TEST_F(Draw2D, SwapchainFlushWithoutAFrameDrawsNothing) {
    ListBuilder_t builder;
    builder.quad(0, 0, 32, 32, kRed);
    draw2d->submit(builder.list());
    draw2d->flush(0, kSize, kSize);  // an off-screen device has no swapchain image
    EXPECT_EQ(draw2d->stats().drawCalls, 0u);
    EXPECT_FALSE(draw2d->lastError().empty());
}

}  // namespace
