#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_platform.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

namespace {

using namespace zigzag;

// graphics.dll through Graphics001. The device is created off-screen (no window, no swapchain) and pictures are
// checked by reading render targets back. A window is still opened first: without a display (CI, ssh) there is
// no GPU to talk to either, and the tests are skipped, not failed.
//
// Shaders: the shader modules do not exist yet, so the drawing tests carry their own MSL and run on Metal only.
constexpr std::string_view kTestMsl = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct VertexIn_t { float2 position [[attribute(0)]]; };
struct VertexOut_t { float4 position [[position]]; };
struct Color_t { float4 color; };

vertex VertexOut_t vertex_main(VertexIn_t in [[stage_in]]) {
    VertexOut_t out;
    out.position = float4(in.position, 0.0, 1.0);
    return out;
}

vertex VertexOut_t vertex_fullscreen(uint id [[vertex_id]]) {
    const float2 p = float2((id << 1) & 2, id & 2);
    VertexOut_t out;
    out.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
    return out;
}

fragment float4 fragment_color(constant Color_t& c [[buffer(0)]]) {
    return c.color;
}
)MSL";

constexpr uint32_t kSize = 16;
using Pixel_t = std::array<uint8_t, 4>;
constexpr Pixel_t kRed{255, 0, 0, 255};
constexpr Pixel_t kBlack{0, 0, 0, 255};

Pixel_t pixelAt(const std::vector<std::byte>& pixels, uint32_t width, uint32_t x, uint32_t y) {
    const size_t offset = (static_cast<size_t>(y) * width + x) * 4;
    return {std::to_integer<uint8_t>(pixels[offset]), std::to_integer<uint8_t>(pixels[offset + 1]),
            std::to_integer<uint8_t>(pixels[offset + 2]), std::to_integer<uint8_t>(pixels[offset + 3])};
}

std::vector<std::byte> bytesOf(std::initializer_list<uint8_t> values) {
    std::vector<std::byte> bytes;
    for (const uint8_t value : values) {
        bytes.push_back(std::byte{value});
    }
    return bytes;
}

class Graphics : public testing::Test {
protected:
    void SetUp() override {
        platform = e2e::interfaceOf<IPlatform>("platform", kPlatformInterface);
        graphics = e2e::interfaceOf<IGraphics>("graphics", kGraphicsInterface);
        ASSERT_NE(platform, nullptr);
        ASSERT_NE(graphics, nullptr);
        if (!platform->createWindow({.title = "zigzag graphics e2e", .width = 320, .height = 240, .hidden = true})) {
            GTEST_SKIP() << "no display: window could not be created";
        }
        hasWindow = true;
        if (!graphics->initialize({})) {
            GTEST_SKIP() << "no GPU device: " << graphics->lastError();
        }
    }

    void TearDown() override {
        if (hasWindow) {
            graphics->shutdown();
            platform->shutdown();
        }
    }

    // The test shaders exist only in MSL.
    [[nodiscard]] bool canDraw() const { return graphics->capabilities().shaderFormat == EGpuShaderFormat::kMsl; }

    [[nodiscard]] GpuShaderHandle_t shader(EShaderStage stage, const char* entry, uint32_t uniforms) const {
        return graphics->createShader({.stage = stage,
                                       .format = EGpuShaderFormat::kMsl,
                                       .code = std::as_bytes(std::span{kTestMsl.data(), kTestMsl.size()}),
                                       .entryPoint = entry,
                                       .uniformBufferCount = uniforms,
                                       .debugName = entry});
    }

    [[nodiscard]] GpuTextureHandle_t target() const {
        return graphics->createTexture({.width = kSize, .height = kSize, .format = EGpuFormat::kRgba8Unorm,
                                        .usage = EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled, .debugName = "target"}, {});
    }

    [[nodiscard]] GpuPipelineHandle_t colorPipeline(GpuShaderHandle_t vertex, const GpuVertexLayout_t& layout) const {
        return graphics->createPipeline({.vertexShader = vertex,
                                         .fragmentShader = shader(EShaderStage::kFragment, "fragment_color", 1),
                                         .vertexLayout = layout,
                                         .colorTargetCount = 1,
                                         .colorTargets = {{{.format = EGpuFormat::kRgba8Unorm}}},
                                         .debugName = "test-color"});
    }

    // Clears the target to black, then runs draw inside the pass with the pipeline bound and red as the colour.
    template <typename Draw>
    void drawInto(GpuTextureHandle_t texture, GpuPipelineHandle_t pipeline, Draw&& draw) const {
        GpuRenderPassDesc_t pass{.colorCount = 1, .debugName = "test"};
        pass.colors[0] = {.texture = texture, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore, .clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
        graphics->beginRenderPass(pass);
        graphics->bindPipeline(pipeline);
        graphics->setUniforms(EShaderStage::kFragment, 0, glm::vec4{1.0f, 0.0f, 0.0f, 1.0f});
        draw();
        graphics->endRenderPass();
    }

    IPlatform* platform = nullptr;
    IGraphics* graphics = nullptr;
    bool hasWindow = false;
};

TEST_F(Graphics, CreatesADeviceAndReportsItsCapabilities) {
    const GpuCaps_t& caps = graphics->capabilities();
    EXPECT_NE(caps.backend, EGraphicsBackend::kAuto);
    EXPECT_STRNE(caps.backendName, "");
    EXPECT_GT(caps.maxTextureSize, 0u);
    EXPECT_TRUE(caps.depthZeroToOne);
    EXPECT_TRUE(isDepthFormat(caps.depthFormat));
    EXPECT_EQ(caps.swapchainFormat, EGpuFormat::kUndefined);  // off-screen
    EXPECT_TRUE(graphics->supportsFormat(EGpuFormat::kRgba8Unorm, EGpuTextureUsage::kSampled | EGpuTextureUsage::kColorTarget));
    EXPECT_FALSE(graphics->beginFrame().has_value());  // no swapchain
    EXPECT_FALSE(graphics->currentFrame().has_value());
    EXPECT_FALSE(graphics->initialize({}));            // already initialized
}

TEST_F(Graphics, BufferRoundTrip) {
    const std::vector<std::byte> data = bytesOf({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});
    const GpuBufferHandle_t buffer = graphics->createBuffer({.sizeBytes = 16, .usage = EGpuBufferUsage::kVertex, .debugName = "round-trip"}, data);
    ASSERT_TRUE(buffer.valid()) << graphics->lastError();
    EXPECT_EQ(graphics->readBuffer(buffer, 0, 16), data);

    const std::vector<std::byte> patch = bytesOf({100, 101, 102, 103});
    graphics->updateBuffer(buffer, 4, patch, EGpuUpdateMode::kPreserve);
    const std::vector<std::byte> after = graphics->readBuffer(buffer, 0, 16);
    ASSERT_EQ(after.size(), 16u);
    EXPECT_EQ(after[3], std::byte{4});
    EXPECT_EQ(after[4], std::byte{100});
    EXPECT_EQ(after[7], std::byte{103});
    EXPECT_EQ(after[8], std::byte{9});
    EXPECT_EQ(graphics->readBuffer(buffer, 8, 4), bytesOf({9, 10, 11, 12}));

    EXPECT_TRUE(graphics->readBuffer(buffer, 12, 8).empty());  // out of range
    graphics->destroy(buffer);
}

TEST_F(Graphics, TextureRoundTripAndSubRectangleUpload) {
    std::vector<std::byte> pixels(4 * 4 * 4);
    for (size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = std::byte{static_cast<uint8_t>(i)};
    }
    const GpuTextureHandle_t texture = graphics->createTexture({.width = 4, .height = 4, .format = EGpuFormat::kRgba8Unorm, .debugName = "pattern"}, pixels);
    ASSERT_TRUE(texture.valid()) << graphics->lastError();
    EXPECT_EQ(graphics->readTexture(texture), pixels);

    const GpuTextureInfo_t info = graphics->textureInfo(texture);
    EXPECT_EQ(info.width, 4u);
    EXPECT_EQ(info.height, 4u);
    EXPECT_EQ(info.format, EGpuFormat::kRgba8Unorm);

    const std::vector<std::byte> white(2 * 2 * 4, std::byte{255});
    graphics->uploadTexture({.texture = texture, .x = 1, .y = 2, .width = 2, .height = 2}, white);
    const std::vector<std::byte> after = graphics->readTexture(texture);
    ASSERT_EQ(after.size(), pixels.size());
    EXPECT_EQ(pixelAt(after, 4, 0, 0), pixelAt(pixels, 4, 0, 0));
    EXPECT_EQ(pixelAt(after, 4, 1, 2), (Pixel_t{255, 255, 255, 255}));
    EXPECT_EQ(pixelAt(after, 4, 2, 3), (Pixel_t{255, 255, 255, 255}));
    EXPECT_EQ(pixelAt(after, 4, 3, 3), pixelAt(pixels, 4, 3, 3));
    EXPECT_EQ(pixelAt(after, 4, 1, 1), pixelAt(pixels, 4, 1, 1));

    // A region read gives only that rectangle.
    EXPECT_EQ(graphics->readTexture({.texture = texture, .x = 1, .y = 2, .width = 2, .height = 2}), white);
    graphics->destroy(texture);
}

TEST_F(Graphics, MipChainAndArrayTexturesAreCreated) {
    const GpuTextureHandle_t mips = graphics->createTexture({.width = 16, .height = 8, .mipLevels = 0, .format = EGpuFormat::kRgba8Unorm}, {});
    ASSERT_TRUE(mips.valid()) << graphics->lastError();
    EXPECT_EQ(graphics->textureInfo(mips).mipLevels, 5u);  // 16, 8, 4, 2, 1

    const std::vector<std::byte> layers(2 * 2 * 4 * 3, std::byte{7});
    const GpuTextureHandle_t array = graphics->createTexture({.width = 2, .height = 2, .layers = 3, .format = EGpuFormat::kRgba8Unorm}, layers);
    ASSERT_TRUE(array.valid()) << graphics->lastError();
    EXPECT_EQ(graphics->textureInfo(array).layers, 3u);
    EXPECT_EQ(graphics->readTexture({.texture = array, .layer = 2}), std::vector<std::byte>(2 * 2 * 4, std::byte{7}));
    graphics->destroy(mips);
    graphics->destroy(array);
}

TEST_F(Graphics, DrawsATriangleIntoAnOffscreenTarget) {
    if (!canDraw()) {
        GTEST_SKIP() << "test shaders are MSL only";
    }
    // Lower-left half of the target in clip space (y up). Read back with row 0 at the top.
    const std::array<glm::vec2, 3> vertices{glm::vec2{-1.0f, -1.0f}, glm::vec2{1.0f, -1.0f}, glm::vec2{-1.0f, 1.0f}};
    const GpuBufferHandle_t buffer = graphics->createBuffer({.sizeBytes = sizeof(vertices), .usage = EGpuBufferUsage::kVertex}, std::as_bytes(std::span{vertices}));
    const GpuTextureHandle_t texture = target();
    const GpuVertexLayout_t layout{.bufferCount = 1,
                                   .buffers = {{{.stride = sizeof(glm::vec2)}}},
                                   .attributeCount = 1,
                                   .attributes = {{{.location = 0, .format = EGpuVertexFormat::kFloat2}}}};
    const GpuPipelineHandle_t pipeline = colorPipeline(shader(EShaderStage::kVertex, "vertex_main", 0), layout);
    ASSERT_TRUE(buffer.valid() && texture.valid() && pipeline.valid()) << graphics->lastError();

    drawInto(texture, pipeline, [&] {
        graphics->bindVertexBuffer(0, buffer, 0);
        graphics->draw(3, 1, 0);
    });
    EXPECT_EQ(graphics->stats().drawCalls, 1u);
    EXPECT_GE(graphics->stats().renderPasses, 1u);

    const std::vector<std::byte> pixels = graphics->readTexture(texture);
    ASSERT_EQ(pixels.size(), kSize * kSize * 4u) << graphics->lastError();
    EXPECT_EQ(pixelAt(pixels, kSize, 1, kSize - 2), kRed);    // bottom left: inside
    EXPECT_EQ(pixelAt(pixels, kSize, kSize - 2, 1), kBlack);  // top right: outside
}

TEST_F(Graphics, ScissorCutsADraw) {
    if (!canDraw()) {
        GTEST_SKIP() << "test shaders are MSL only";
    }
    const GpuTextureHandle_t texture = target();
    const GpuPipelineHandle_t pipeline = colorPipeline(shader(EShaderStage::kVertex, "vertex_fullscreen", 0), {});
    ASSERT_TRUE(texture.valid() && pipeline.valid()) << graphics->lastError();

    drawInto(texture, pipeline, [&] {
        graphics->setScissor({.x = 0, .y = 0, .width = kSize / 2, .height = kSize});
        graphics->draw(3, 1, 0);
    });
    const std::vector<std::byte> pixels = graphics->readTexture(texture);
    ASSERT_EQ(pixels.size(), kSize * kSize * 4u) << graphics->lastError();
    EXPECT_EQ(pixelAt(pixels, kSize, 2, kSize / 2), kRed);
    EXPECT_EQ(pixelAt(pixels, kSize, kSize - 3, kSize / 2), kBlack);

    // The next pass starts with the whole target again.
    drawInto(texture, pipeline, [&] { graphics->draw(3, 1, 0); });
    EXPECT_EQ(pixelAt(graphics->readTexture(texture), kSize, kSize - 3, kSize / 2), kRed);
}

TEST_F(Graphics, DestroyIsDeferredUntilTheCommandsAreSubmitted) {
    const std::vector<std::byte> data(64, std::byte{1});
    const GpuBufferHandle_t buffer = graphics->createBuffer({.sizeBytes = 64, .usage = EGpuBufferUsage::kVertex}, {});
    const GpuTextureHandle_t texture = graphics->createTexture({.width = 4, .height = 4, .format = EGpuFormat::kRgba8Unorm}, {});
    ASSERT_TRUE(buffer.valid() && texture.valid()) << graphics->lastError();

    graphics->updateBuffer(buffer, 0, data, EGpuUpdateMode::kDiscard);  // recorded, not yet submitted
    graphics->uploadTexture({.texture = texture}, data);
    graphics->destroy(buffer);
    graphics->destroy(texture);
    EXPECT_EQ(graphics->stats().pendingDestroys, 2u);
    EXPECT_EQ(graphics->stats().buffers, 0u);

    graphics->submit();
    graphics->waitIdle();
    EXPECT_EQ(graphics->stats().pendingDestroys, 0u);
}

TEST_F(Graphics, StaleAndInvalidHandlesAreIgnored) {
    const GpuTextureHandle_t texture = graphics->createTexture({.width = 2, .height = 2, .format = EGpuFormat::kRgba8Unorm}, {});
    const GpuBufferHandle_t buffer = graphics->createBuffer({.sizeBytes = 16, .usage = EGpuBufferUsage::kIndex}, {});
    ASSERT_TRUE(texture.valid() && buffer.valid());
    graphics->destroy(texture);
    graphics->destroy(texture);  // twice: no-op
    graphics->destroy(buffer);
    graphics->destroy(GpuPipelineHandle_t{});

    EXPECT_EQ(graphics->textureInfo(texture).width, 0u);
    EXPECT_TRUE(graphics->readTexture(texture).empty());
    EXPECT_TRUE(graphics->readBuffer(buffer, 0, 4).empty());
    graphics->updateBuffer(buffer, 0, bytesOf({1, 2, 3, 4}), EGpuUpdateMode::kPreserve);
    graphics->uploadTexture({.texture = texture}, std::vector<std::byte>(16));
    graphics->generateMips(texture);

    const GpuTextureHandle_t reused = graphics->createTexture({.width = 2, .height = 2, .format = EGpuFormat::kRgba8Unorm}, {});
    ASSERT_TRUE(reused.valid());
    EXPECT_NE(reused, texture);  // the slot may be reused, the generation is not
    EXPECT_EQ(graphics->textureInfo(texture).width, 0u);
    EXPECT_EQ(graphics->textureInfo(reused).width, 2u);
    graphics->submit();
    graphics->destroy(reused);
}

TEST_F(Graphics, PresentsFramesToTheWindow) {
    graphics->shutdown();
    ASSERT_TRUE(graphics->initialize({.window = platform->nativeWindow()})) << graphics->lastError();
    EXPECT_NE(graphics->capabilities().swapchainFormat, EGpuFormat::kUndefined);
    int presented = 0;
    for (int i = 0; i < 3; ++i) {
        std::ignore = platform->pollEvents();
        const std::optional<GpuFrame_t> frame = graphics->beginFrame();
        if (!frame) {
            continue;  // some systems give a hidden window no image
        }
        ++presented;
        EXPECT_TRUE(frame->target.valid());
        EXPECT_GT(frame->width, 0u);
        ASSERT_TRUE(graphics->currentFrame().has_value());
        EXPECT_EQ(graphics->currentFrame()->target, frame->target);
        GpuRenderPassDesc_t pass{.colorCount = 1, .debugName = "clear"};
        pass.colors[0] = {.texture = frame->target, .clearColor = {0.1f, 0.2f, 0.3f, 1.0f}};
        graphics->beginRenderPass(pass);
        graphics->endRenderPass();
        graphics->endFrame();
        EXPECT_FALSE(graphics->currentFrame().has_value());
        EXPECT_EQ(graphics->stats().renderPasses, 1u);
    }
    EXPECT_STREQ(graphics->lastError(), "");
#ifdef __APPLE__
    EXPECT_EQ(presented, 3);  // Metal draws for a hidden window too: the test must not pass without a frame
#else
    RecordProperty("presented", presented);
#endif
}

}  // namespace
