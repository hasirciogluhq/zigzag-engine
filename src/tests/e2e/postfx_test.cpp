#include "engine/interface/gpu_shader.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <glm/ext/matrix_transform.hpp>

namespace {

using namespace zigzag;

// --- half floats (RGBA16F pixels) ---

uint16_t toHalf(float value) {
    const auto bits = std::bit_cast<uint32_t>(value);
    const auto sign = static_cast<uint16_t>((bits >> 16) & 0x8000u);
    const int exponent = static_cast<int>((bits >> 23) & 0xFFu) - 127 + 15;
    const uint32_t mantissa = bits & 0x7FFFFFu;
    if (exponent <= 0) {
        return sign;
    }
    if (exponent >= 31) {
        return static_cast<uint16_t>(sign | 0x7C00u);
    }
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10) | (mantissa >> 13));
}

float fromHalf(uint16_t half) {
    const uint32_t sign = (half & 0x8000u) << 16;
    const uint32_t exponent = (half >> 10) & 0x1Fu;
    const uint32_t mantissa = half & 0x3FFu;
    if (exponent == 0) {
        const float value = static_cast<float>(mantissa) * std::ldexp(1.0f, -24);
        return sign != 0 ? -value : value;
    }
    if (exponent == 31) {
        return std::bit_cast<float>(sign | 0x7F800000u);
    }
    return std::bit_cast<float>(sign | ((exponent - 15 + 127) << 23) | (mantissa << 13));
}

// An image on the CPU: linear rgba per pixel, row 0 at the top.
struct Image_t {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<glm::vec4> pixels;

    [[nodiscard]] const glm::vec4& at(uint32_t x, uint32_t y) const { return pixels[y * width + x]; }
};

using PixelFn = std::function<glm::vec4(uint32_t x, uint32_t y)>;

// --- volume blending: no GPU needed (initialize without graphics) ---

class PostFxSettings : public testing::Test {
protected:
    void SetUp() override {
        postfx = e2e::interfaceOf<IPostFx>("postfx", kPostFxInterface);
        ASSERT_NE(postfx, nullptr);
        ASSERT_TRUE(postfx->initialize({}));
        stack = postfx->createStack();
        ASSERT_TRUE(stack.valid());
    }

    void TearDown() override { postfx->shutdown(); }

    float exposureAt(const glm::vec3& position) {
        postfx->resolve(stack, position);
        return std::get<float>(postfx->value(stack, kPostExposure, "exposure").value());
    }

    IPostFx* postfx = nullptr;
    PostStackId_t stack;
};

TEST_F(PostFxSettings, NewStackHoldsEveryEffectDisabled) {
    const std::vector<std::string> order = postfx->order(stack);
    EXPECT_EQ(order.size(), 13u);
    EXPECT_EQ(order.front(), kPostDepthOfField);
    EXPECT_EQ(order.back(), kPostGrain);
    for (const std::string& effect : order) {
        EXPECT_FALSE(postfx->enabled(stack, effect)) << effect;
    }
}

TEST_F(PostFxSettings, TypedSettersCheckTheType) {
    EXPECT_TRUE(postfx->setFloat(stack, kPostBloom, "threshold", 2.0f));
    EXPECT_FALSE(postfx->setInt(stack, kPostBloom, "threshold", 2));
    EXPECT_FALSE(postfx->setColor(stack, kPostBloom, "threshold", glm::vec4{1.0f}));
    EXPECT_TRUE(postfx->setColor(stack, kPostVignette, "color", glm::vec4{1.0f, 0.0f, 0.0f, 1.0f}));
    EXPECT_FALSE(postfx->setVec(stack, kPostVignette, "color", glm::vec4{1.0f}));
    EXPECT_TRUE(postfx->setInt(stack, kPostTonemap, "mode", 2));
    EXPECT_FALSE(postfx->setFloat(stack, kPostBloom, "nothing", 1.0f));
    EXPECT_FALSE(postfx->setFloat(stack, "nothing", "threshold", 1.0f));
    postfx->resolve(stack, glm::vec3{0.0f});
    EXPECT_FLOAT_EQ(std::get<float>(postfx->value(stack, kPostBloom, "threshold").value()), 2.0f);
    EXPECT_EQ(std::get<int>(postfx->value(stack, kPostTonemap, "mode").value()), 2);
}

TEST_F(PostFxSettings, SphereVolumeBlendsByDistance) {
    const PostVolumeId_t volume = postfx->createVolume(
        stack, {.shape = EPostVolumeShape::kSphere, .center = glm::vec3{0.0f}, .radius = 5.0f, .blendDistance = 5.0f});
    ASSERT_TRUE(volume.valid());
    ASSERT_TRUE(postfx->overrideValue(volume, kPostExposure, "exposure", 3.0f));
    EXPECT_NEAR(exposureAt(glm::vec3{0.0f}), 3.0f, 1e-5f);              // inside
    EXPECT_NEAR(exposureAt(glm::vec3{4.9f, 0.0f, 0.0f}), 3.0f, 1e-5f);  // inside, near the edge
    EXPECT_NEAR(exposureAt(glm::vec3{7.5f, 0.0f, 0.0f}), 2.0f, 1e-5f);  // half way through the blend band
    EXPECT_NEAR(exposureAt(glm::vec3{20.0f, 0.0f, 0.0f}), 1.0f, 1e-5f); // outside: the stack's own value
}

TEST_F(PostFxSettings, BoxVolumeAndWeight) {
    const PostVolumeId_t volume = postfx->createVolume(
        stack, {.shape = EPostVolumeShape::kBox, .center = glm::vec3{10.0f, 0.0f, 0.0f}, .halfExtents = glm::vec3{1.0f}, .weight = 0.5f});
    ASSERT_TRUE(postfx->overrideValue(volume, kPostExposure, "exposure", 5.0f));
    EXPECT_NEAR(exposureAt(glm::vec3{10.5f, 0.5f, -0.5f}), 3.0f, 1e-5f);
    EXPECT_NEAR(exposureAt(glm::vec3{12.0f, 0.0f, 0.0f}), 1.0f, 1e-5f);  // no blend distance: a hard edge
}

TEST_F(PostFxSettings, HigherPriorityWins) {
    const PostVolumeId_t high = postfx->createVolume(stack, {.priority = 2});
    const PostVolumeId_t low = postfx->createVolume(stack, {.priority = 1});
    ASSERT_TRUE(postfx->overrideValue(high, kPostExposure, "exposure", 7.0f));
    ASSERT_TRUE(postfx->overrideValue(low, kPostExposure, "exposure", 5.0f));
    EXPECT_NEAR(exposureAt(glm::vec3{0.0f}), 7.0f, 1e-5f);
    postfx->destroyVolume(high);
    EXPECT_NEAR(exposureAt(glm::vec3{0.0f}), 5.0f, 1e-5f);
}

TEST_F(PostFxSettings, DiscreteOverridesSwitchAtHalfWeight) {
    const PostVolumeId_t volume = postfx->createVolume(
        stack, {.shape = EPostVolumeShape::kSphere, .radius = 1.0f, .blendDistance = 10.0f});
    ASSERT_TRUE(postfx->overrideEnabled(volume, kPostBloom, true));
    ASSERT_TRUE(postfx->overrideValue(volume, kPostTonemap, "mode", 1));
    EXPECT_FALSE(postfx->overrideValue(volume, kPostTonemap, "mode", 1.0f));  // wrong type
    postfx->resolve(stack, glm::vec3{4.0f, 0.0f, 0.0f});                      // weight 0.7
    EXPECT_TRUE(postfx->enabled(stack, kPostBloom));
    EXPECT_EQ(std::get<int>(postfx->value(stack, kPostTonemap, "mode").value()), 1);
    postfx->resolve(stack, glm::vec3{8.0f, 0.0f, 0.0f});  // weight 0.3
    EXPECT_FALSE(postfx->enabled(stack, kPostBloom));
    EXPECT_EQ(std::get<int>(postfx->value(stack, kPostTonemap, "mode").value()), 0);
}

TEST_F(PostFxSettings, SetOrderMovesListedEffectsFirst) {
    const std::vector<std::string> first{kPostTonemap, kPostExposure};
    ASSERT_TRUE(postfx->setOrder(stack, first));
    const std::vector<std::string> order = postfx->order(stack);
    EXPECT_EQ(order[0], kPostTonemap);
    EXPECT_EQ(order[1], kPostExposure);
    EXPECT_EQ(order[2], kPostDepthOfField);
    EXPECT_EQ(order.size(), 13u);
    const std::vector<std::string> repeated{kPostTonemap, kPostTonemap};
    EXPECT_FALSE(postfx->setOrder(stack, repeated));
    const std::vector<std::string> unknown{"nothing"};
    EXPECT_FALSE(postfx->setOrder(stack, unknown));
    EXPECT_EQ(postfx->order(stack), order);
}

TEST_F(PostFxSettings, RegisteredEffectGoesToItsPlace) {
    ASSERT_TRUE(postfx->registerEffect({.name = "invert",
                                        .shader = "test_postfx_invert",
                                        .parameters = {{.name = "amount", .type = EPostParamType::kFloat, .defaultValue = 1.0f}},
                                        .place = EPostPlace::kAfter,
                                        .relativeTo = kPostTonemap}));
    const std::vector<std::string> order = postfx->order(stack);  // the existing stack got it too
    const auto tonemap = std::ranges::find(order, std::string{kPostTonemap});
    ASSERT_NE(tonemap, order.end());
    EXPECT_EQ(*(tonemap + 1), "invert");
    EXPECT_EQ(postfx->order(postfx->createStack()), order);

    EXPECT_FALSE(postfx->registerEffect({.name = "invert", .shader = "test_postfx_invert"}));  // taken
    EXPECT_FALSE(postfx->registerEffect({.name = "other", .shader = "x", .relativeTo = "nothing"}));
    EXPECT_FALSE(postfx->registerEffect(
        {.name = "bad", .shader = "x", .parameters = {{.name = "a", .type = EPostParamType::kInt, .defaultValue = 1.0f}}}));
}

TEST_F(PostFxSettings, PrePassesAreLimited) {
    PostEffectDesc_t desc{.name = "chain", .shader = "test_postfx_passes"};
    desc.prePasses.resize(kPostMaxPrePasses + 1);
    EXPECT_FALSE(postfx->registerEffect(desc));
    desc.prePasses.resize(1);
    desc.prePasses[0].entry.clear();
    EXPECT_FALSE(postfx->registerEffect(desc));
}

TEST_F(PostFxSettings, StaleIdsAreIgnored) {
    const PostVolumeId_t volume = postfx->createVolume(stack, {});
    postfx->destroyStack(stack);
    EXPECT_FALSE(postfx->setEnabled(stack, kPostBloom, true));
    EXPECT_FALSE(postfx->setFloat(stack, kPostBloom, "threshold", 1.0f));
    EXPECT_TRUE(postfx->order(stack).empty());
    EXPECT_FALSE(postfx->value(stack, kPostBloom, "threshold").has_value());
    EXPECT_FALSE(postfx->createVolume(stack, {}).valid());
    EXPECT_FALSE(postfx->overrideEnabled(volume, kPostBloom, true));  // went with its stack
    postfx->resolve(stack, glm::vec3{0.0f});

    const PostStackId_t reused = postfx->createStack();
    EXPECT_EQ(reused.index, stack.index);
    EXPECT_NE(reused.generation, stack.generation);
    EXPECT_FALSE(postfx->setEnabled(stack, kPostBloom, true));
    EXPECT_TRUE(postfx->setEnabled(reused, kPostBloom, true));
}

// --- rendering: an off-screen device, known inputs, read-back ---

class PostFxRender : public testing::Test {
protected:
    static void SetUpTestSuite() {
        graphics = e2e::interfaceOf<IGraphics>("graphics", kGraphicsInterface);
        shaders = e2e::interfaceOf<IShaders>("shaders", kShadersInterface);
        compiler = e2e::interfaceOf<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
        postfx = e2e::interfaceOf<IPostFx>("postfx", kPostFxInterface);
        auto* factory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        if (graphics == nullptr || shaders == nullptr || compiler == nullptr || postfx == nullptr || factory == nullptr) {
            return;
        }
        gpu = graphics->initialize({.window = nullptr});
        if (!gpu) {
            return;
        }
        vars = factory->createVars();
        shaders->initialize({.compiler = compiler, .vars = vars, .targets = {shaderTargetOf(graphics->capabilities().shaderFormat)}});
    }

    static void TearDownTestSuite() {
        if (gpu) {
            postfx->shutdown();
            graphics->shutdown();
            gpu = false;
        }
    }

    void SetUp() override {
        if (!gpu) {
            GTEST_SKIP() << "no GPU device";
        }
        ASSERT_TRUE(postfx->initialize({.graphics = graphics, .shaders = shaders, .vars = vars}));
        ASSERT_TRUE(waitReady()) << postfx->lastError();
        stack = postfx->createStack();
    }

    void TearDown() override {
        if (!gpu) {
            return;
        }
        for (const GpuTextureHandle_t texture : textures) {
            graphics->destroy(texture);
        }
        textures.clear();
        vars->clearSource(EVarSource::kUser);
        vars->commit();
    }

    // Pumps files, jobs, shaders and postfx until every postfx shader is on the GPU.
    static bool waitReady() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
        while (!postfx->ready()) {
            if (std::chrono::steady_clock::now() > deadline) {
                return false;
            }
            e2e::files()->pump();
            e2e::threads()->pumpMain();
            shaders->pump();
            postfx->pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return true;
    }

    GpuTextureHandle_t texture(uint32_t width, uint32_t height, EGpuFormat format, const PixelFn& pixel = {}) {
        std::vector<std::byte> bytes(std::size_t{width} * height * bytesPerPixel(format));
        for (uint32_t y = 0; pixel && y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const glm::vec4 c = pixel(x, y);
                const std::size_t i = (std::size_t{y} * width + x) * bytesPerPixel(format);
                for (int channel = 0; channel < 4; ++channel) {
                    if (format == EGpuFormat::kRgba16Float) {
                        const uint16_t half = toHalf(c[channel]);
                        std::memcpy(&bytes[i + channel * 2], &half, 2);
                    } else {
                        bytes[i + channel] = static_cast<std::byte>(std::lround(std::clamp(c[channel], 0.0f, 1.0f) * 255.0f));
                    }
                }
            }
        }
        const GpuTextureHandle_t handle = graphics->createTexture(
            {.width = width, .height = height, .format = format, .usage = EGpuTextureUsage::kSampled | EGpuTextureUsage::kColorTarget},
            bytes);
        textures.push_back(handle);
        return handle;
    }

    GpuTextureHandle_t hdr(uint32_t size, const PixelFn& pixel) { return texture(size, size, EGpuFormat::kRgba16Float, pixel); }

    Image_t read(GpuTextureHandle_t handle) {
        const GpuTextureInfo_t info = graphics->textureInfo(handle);
        const std::vector<std::byte> bytes = graphics->readTexture(handle);
        Image_t image{.width = info.width, .height = info.height};
        const uint32_t pixelBytes = bytesPerPixel(info.format);
        for (std::size_t i = 0; i + pixelBytes <= bytes.size(); i += pixelBytes) {
            glm::vec4 c{0.0f};
            for (int channel = 0; channel < 4; ++channel) {
                if (info.format == EGpuFormat::kRgba16Float) {
                    uint16_t half = 0;
                    std::memcpy(&half, &bytes[i + channel * 2], 2);
                    c[channel] = fromHalf(half);
                } else {
                    c[channel] = static_cast<float>(std::to_integer<uint8_t>(bytes[i + channel])) / 255.0f;
                }
            }
            image.pixels.push_back(c);
        }
        return image;
    }

    // Runs the stack from input into a new output texture and reads it back.
    Image_t run(GpuTextureHandle_t input, EGpuFormat format = EGpuFormat::kRgba16Float, float time = 0.0f) {
        const GpuTextureInfo_t info = graphics->textureInfo(input);
        const GpuTextureHandle_t output = texture(info.width, info.height, format);
        postfx->render({.stack = stack, .input = input, .output = output, .time = time});
        return read(output);
    }

    static inline IGraphics* graphics = nullptr;
    static inline IShaders* shaders = nullptr;
    static inline IShaderCompiler* compiler = nullptr;
    static inline IPostFx* postfx = nullptr;
    static inline IVars* vars = nullptr;
    static inline bool gpu = false;

    PostStackId_t stack;
    std::vector<GpuTextureHandle_t> textures;
};

glm::vec4 grey(float value) {
    return {value, value, value, 1.0f};
}

// Every pixel a different colour.
glm::vec4 gradient(uint32_t x, uint32_t y) {
    return {static_cast<float>(x) / 16.0f, static_cast<float>(y) / 16.0f, 0.5f, 1.0f};
}

TEST_F(PostFxRender, EmptyStackCopiesExactly) {
    const GpuTextureHandle_t input = texture(16, 16, EGpuFormat::kRgba8Unorm, gradient);
    const GpuTextureHandle_t output = texture(16, 16, EGpuFormat::kRgba8Unorm);
    postfx->render({.stack = stack, .input = input, .output = output});
    EXPECT_TRUE(postfx->stats().copied);
    EXPECT_EQ(graphics->readTexture(output), graphics->readTexture(input));
}

TEST_F(PostFxRender, ExposureScales) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostExposure, true));
    ASSERT_TRUE(postfx->setFloat(stack, kPostExposure, "exposure", 2.0f));
    const Image_t out = run(hdr(8, [](uint32_t, uint32_t) { return grey(0.25f); }));
    EXPECT_FALSE(postfx->stats().copied);
    EXPECT_NEAR(out.at(3, 3).r, 0.5f, 0.01f);
    EXPECT_NEAR(out.at(3, 3).g, 0.5f, 0.01f);
}

TEST_F(PostFxRender, TonemapMapsBrightValuesBelowOne) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostTonemap, true));
    const GpuTextureHandle_t input = hdr(8, [](uint32_t, uint32_t) { return grey(2.0f); });
    for (int mode = 0; mode < 3; ++mode) {
        ASSERT_TRUE(postfx->setInt(stack, kPostTonemap, "mode", mode));
        const float value = run(input).at(4, 4).r;
        EXPECT_LT(value, 1.0f) << "mode " << mode;
        EXPECT_GT(value, 0.5f) << "mode " << mode;
    }
    ASSERT_TRUE(postfx->setInt(stack, kPostTonemap, "mode", 1));  // Reinhard: 2 / 3
    EXPECT_NEAR(run(input).at(4, 4).r, 2.0f / 3.0f, 0.01f);
}

TEST_F(PostFxRender, VignetteDarkensCornersMoreThanTheCentre) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostVignette, true));
    const Image_t out = run(hdr(32, [](uint32_t, uint32_t) { return grey(0.8f); }));
    EXPECT_NEAR(out.at(16, 16).r, 0.8f, 0.01f);
    EXPECT_LT(out.at(0, 0).r, out.at(16, 16).r - 0.1f);
    EXPECT_LT(out.at(31, 31).r, out.at(16, 16).r - 0.1f);
}

TEST_F(PostFxRender, BloomSpreadsABrightPixel) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostBloom, true));
    const Image_t out = run(hdr(64, [](uint32_t x, uint32_t y) { return x == 32 && y == 32 ? grey(100.0f) : grey(0.0f); }));
    EXPECT_GT(out.at(35, 32).r, 0.01f);
    EXPECT_GT(out.at(32, 29).r, 0.01f);
    EXPECT_GT(out.at(35, 32).r, out.at(50, 32).r);
    EXPECT_LT(out.at(0, 0).r, out.at(35, 32).r * 0.2f);  // falls off with distance
    EXPECT_GT(postfx->stats().passes, 3u);
}

TEST_F(PostFxRender, BloomLevelsFollowQuality) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostBloom, true));
    const GpuTextureHandle_t input = hdr(256, [](uint32_t, uint32_t) { return grey(2.0f); });
    ASSERT_TRUE(vars->set("postfx_quality", 0).has_value());
    vars->commit();
    (void)run(input);
    const uint32_t low = postfx->stats().passes;
    ASSERT_TRUE(vars->set("postfx_quality", 2).has_value());
    vars->commit();
    (void)run(input);
    EXPECT_GT(postfx->stats().passes, low);
}

TEST_F(PostFxRender, PixelateMakesBlocks) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostPixelate, true));
    ASSERT_TRUE(postfx->setFloat(stack, kPostPixelate, "cellSize", 4.0f));
    const Image_t out = run(hdr(16, gradient));
    for (uint32_t y = 0; y < 16; ++y) {
        for (uint32_t x = 0; x < 16; ++x) {
            const glm::vec4& corner = out.at(x / 4 * 4, y / 4 * 4);
            EXPECT_NEAR(out.at(x, y).r, corner.r, 1e-3f) << x << "," << y;
            EXPECT_NEAR(out.at(x, y).g, corner.g, 1e-3f) << x << "," << y;
        }
    }
    EXPECT_GT(std::abs(out.at(4, 0).r - out.at(0, 0).r), 0.1f);  // neighbouring blocks differ
}

TEST_F(PostFxRender, PaletteReturnsOnlyPaletteColours) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostPalette, true));
    ASSERT_TRUE(postfx->setInt(stack, kPostPalette, "count", 2));
    ASSERT_TRUE(postfx->setColor(stack, kPostPalette, "color0", glm::vec4{0.0f, 0.0f, 0.0f, 1.0f}));
    ASSERT_TRUE(postfx->setColor(stack, kPostPalette, "color1", glm::vec4{1.0f, 0.5f, 0.0f, 1.0f}));
    const Image_t out = run(hdr(16, gradient));
    bool sawFirst = false;
    bool sawSecond = false;
    for (const glm::vec4& c : out.pixels) {
        const bool first = c.r < 0.01f && c.g < 0.01f && c.b < 0.01f;
        const bool second = std::abs(c.r - 1.0f) < 0.01f && std::abs(c.g - 0.5f) < 0.01f && c.b < 0.01f;
        EXPECT_TRUE(first || second) << c.r << " " << c.g << " " << c.b;
        sawFirst = sawFirst || first;
        sawSecond = sawSecond || second;
    }
    EXPECT_TRUE(sawFirst && sawSecond);
}

TEST_F(PostFxRender, SaturationZeroGivesGrey) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostGrading, true));
    ASSERT_TRUE(postfx->setFloat(stack, kPostGrading, "saturation", 0.0f));
    const Image_t out = run(hdr(8, [](uint32_t, uint32_t) { return glm::vec4{0.8f, 0.2f, 0.1f, 1.0f}; }));
    const glm::vec4& c = out.at(2, 2);
    EXPECT_NEAR(c.r, c.g, 1e-3f);
    EXPECT_NEAR(c.g, c.b, 1e-3f);
    EXPECT_GT(c.r, 0.1f);
}

TEST_F(PostFxRender, ChromaticAberrationSeparatesChannelsAtTheEdge) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostChromatic, true));
    ASSERT_TRUE(postfx->setFloat(stack, kPostChromatic, "amount", 4.0f));
    // A white column near the right edge and one in the middle.
    const Image_t out = run(hdr(32, [](uint32_t x, uint32_t) { return x == 28 || x == 16 ? grey(1.0f) : grey(0.0f); }));
    int separated = 0;
    for (uint32_t x = 20; x < 32; ++x) {
        const glm::vec4& c = out.at(x, 16);
        separated += std::abs(c.r - c.b) > 0.3f ? 1 : 0;
    }
    EXPECT_GT(separated, 0);
    EXPECT_NEAR(out.at(16, 16).r, out.at(16, 16).b, 0.05f);  // no shift in the centre
}

TEST_F(PostFxRender, FxaaSoftensAHardDiagonalEdge) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostFxaa, true));
    const GpuTextureHandle_t input = texture(32, 32, EGpuFormat::kRgba8Unorm, [](uint32_t x, uint32_t y) {
        return 2 * x > y + 8 ? grey(1.0f) : grey(0.0f);  // a steep diagonal: long stair steps
    });
    const Image_t out = run(input, EGpuFormat::kRgba8Unorm);
    int soft = 0;
    for (const glm::vec4& c : out.pixels) {
        soft += c.g > 0.05f && c.g < 0.95f ? 1 : 0;
    }
    EXPECT_GT(soft, 4);
}

TEST_F(PostFxRender, GrainIsDeterministicForTheSameTime) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostGrain, true));
    ASSERT_TRUE(postfx->setFloat(stack, kPostGrain, "intensity", 0.2f));
    const GpuTextureHandle_t input = hdr(16, [](uint32_t, uint32_t) { return grey(0.5f); });
    const Image_t a = run(input, EGpuFormat::kRgba16Float, 1.0f);
    const Image_t b = run(input, EGpuFormat::kRgba16Float, 1.0f);
    const Image_t c = run(input, EGpuFormat::kRgba16Float, 2.0f);
    EXPECT_EQ(a.pixels, b.pixels);
    EXPECT_NE(a.pixels, c.pixels);
    EXPECT_NE(a.at(0, 0).r, a.at(5, 3).r);  // it is noise, not a flat shift
}

TEST_F(PostFxRender, OrderMattersAndIsRespected) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostExposure, true));
    ASSERT_TRUE(postfx->setFloat(stack, kPostExposure, "exposure", 2.0f));
    ASSERT_TRUE(postfx->setEnabled(stack, kPostTonemap, true));
    ASSERT_TRUE(postfx->setInt(stack, kPostTonemap, "mode", 1));
    const GpuTextureHandle_t input = hdr(8, [](uint32_t, uint32_t) { return grey(1.0f); });
    EXPECT_NEAR(run(input).at(1, 1).r, 2.0f / 3.0f, 0.01f);  // exposure, then tonemap: 2 / (1 + 2)
    const std::vector<std::string> swapped{kPostTonemap, kPostExposure};
    ASSERT_TRUE(postfx->setOrder(stack, swapped));
    EXPECT_NEAR(run(input).at(1, 1).r, 1.0f, 0.01f);  // tonemap, then exposure: 0.5 * 2
    EXPECT_EQ(postfx->stats().effects, 2u);
}

TEST_F(PostFxRender, CustomEffectRunsAtItsPlace) {
    ASSERT_TRUE(postfx->registerEffect({.name = "invert",
                                        .shader = "test_postfx_invert",
                                        .parameters = {{.name = "amount", .type = EPostParamType::kFloat, .defaultValue = 1.0f}},
                                        .place = EPostPlace::kAfter,
                                        .relativeTo = kPostTonemap}));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "invert", true));
    ASSERT_TRUE(postfx->setEnabled(stack, kPostTonemap, true));
    ASSERT_TRUE(postfx->setInt(stack, kPostTonemap, "mode", 1));
    const GpuTextureHandle_t input = hdr(8, [](uint32_t, uint32_t) { return grey(0.25f); });
    EXPECT_NEAR(run(input).at(2, 2).r, 0.8f, 0.01f);  // tonemap 0.25 -> 0.2, then invert -> 0.8
    ASSERT_TRUE(postfx->setFloat(stack, "invert", "amount", 0.5f));
    EXPECT_NEAR(run(input).at(2, 2).r, 0.5f, 0.01f);
}

TEST_F(PostFxRender, PrePassesFeedTheEffect) {
    ASSERT_TRUE(postfx->registerEffect(
        {.name = "chain",
         .shader = "test_postfx_passes",
         .parameters = {{.name = "value", .type = EPostParamType::kFloat, .defaultValue = 0.5f}},
         .prePasses = {{.entry = "fragment_first", .width = 2, .height = 1},
                       {.shader = "test_postfx_passes", .entry = "fragment_second", .powerOfTwo = true, .halvings = 2}},
         .viewMatrices = true}));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "chain", true));
    const GpuTextureHandle_t output = texture(20, 20, EGpuFormat::kRgba16Float);
    postfx->render({.stack = stack,
                    .input = hdr(20, [](uint32_t, uint32_t) { return grey(0.0f); }),
                    .output = output,
                    .view = glm::translate(glm::mat4{1.0f}, glm::vec3{-3.0f, 0.0f, 0.0f})});
    const glm::vec4 c = read(output).at(10, 10);
    EXPECT_NEAR(c.r, 0.75f, 0.01f);
    EXPECT_NEAR(c.g, 3.0f, 0.01f);           // the eye
    EXPECT_NEAR(c.b, 1.0f / 8.0f, 0.001f);  // 20 -> 32 -> 16 -> 8 pixels
    EXPECT_EQ(postfx->stats().passes, 3u);
    EXPECT_EQ(postfx->stats().effects, 1u);
}

TEST_F(PostFxRender, VolumeChangesTheImageByCameraPosition) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostExposure, true));
    const PostVolumeId_t volume = postfx->createVolume(stack, {.shape = EPostVolumeShape::kSphere, .radius = 1.0f});
    ASSERT_TRUE(postfx->overrideValue(volume, kPostExposure, "exposure", 4.0f));
    const GpuTextureHandle_t input = hdr(8, [](uint32_t, uint32_t) { return grey(0.1f); });
    const GpuTextureHandle_t output = texture(8, 8, EGpuFormat::kRgba16Float);
    postfx->render({.stack = stack, .input = input, .output = output, .camera = {.position = glm::vec3{0.0f}}});
    EXPECT_NEAR(read(output).at(0, 0).r, 0.4f, 0.01f);
    postfx->render({.stack = stack, .input = input, .output = output, .camera = {.position = glm::vec3{5.0f}}});
    EXPECT_NEAR(read(output).at(0, 0).r, 0.1f, 0.01f);
}

TEST_F(PostFxRender, TargetsFollowAResize) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostBloom, true));
    ASSERT_TRUE(postfx->setEnabled(stack, kPostTonemap, true));  // bloom writes an intermediate target, then tonemap
    (void)run(hdr(64, [](uint32_t, uint32_t) { return grey(2.0f); }));
    const uint64_t bigBytes = postfx->stats().targetBytes;
    EXPECT_GT(postfx->stats().targets, 0u);

    const GpuTextureHandle_t small = hdr(32, [](uint32_t, uint32_t) { return grey(2.0f); });
    Image_t out;
    for (int i = 0; i < 10; ++i) {
        out = run(small);
    }
    EXPECT_EQ(out.width, 32u);
    // Only 32x32-sized targets are left: one full-size intermediate + bloom levels 16, 8, 4, 2.
    const uint64_t smallBytes = (32u * 32u + 16u * 16u + 8u * 8u + 4u * 4u + 2u * 2u) * 8u;
    EXPECT_EQ(postfx->stats().targets, 5u);
    EXPECT_EQ(postfx->stats().targetBytes, smallBytes);
    EXPECT_LT(smallBytes, bigBytes);
}

TEST_F(PostFxRender, VariablesDisableEffects) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostExposure, true));
    ASSERT_TRUE(postfx->setFloat(stack, kPostExposure, "exposure", 2.0f));
    const GpuTextureHandle_t input = hdr(8, [](uint32_t, uint32_t) { return grey(0.25f); });
    EXPECT_NEAR(run(input).at(0, 0).r, 0.5f, 0.01f);

    ASSERT_TRUE(vars->set("postfx_exposure", false).has_value());
    vars->commit();
    EXPECT_NEAR(run(input).at(0, 0).r, 0.25f, 0.01f);
    EXPECT_TRUE(postfx->stats().copied);

    ASSERT_TRUE(vars->set("postfx_exposure", true).has_value());
    ASSERT_TRUE(vars->set("postfx_enable", false).has_value());
    vars->commit();
    EXPECT_NEAR(run(input).at(0, 0).r, 0.25f, 0.01f);
    EXPECT_TRUE(postfx->stats().copied);
}

TEST_F(PostFxRender, StaleStackCopies) {
    ASSERT_TRUE(postfx->setEnabled(stack, kPostExposure, true));
    ASSERT_TRUE(postfx->setFloat(stack, kPostExposure, "exposure", 2.0f));
    postfx->destroyStack(stack);
    const Image_t out = run(hdr(8, [](uint32_t, uint32_t) { return grey(0.25f); }));
    EXPECT_TRUE(postfx->stats().copied);
    EXPECT_NEAR(out.at(0, 0).r, 0.25f, 0.01f);
}

TEST_F(PostFxRender, WithoutShadersItCopies) {
    ASSERT_TRUE(postfx->initialize({.graphics = graphics, .shaders = nullptr, .vars = vars}));
    EXPECT_FALSE(postfx->ready());
    stack = postfx->createStack();
    ASSERT_TRUE(postfx->setEnabled(stack, kPostExposure, true));
    ASSERT_TRUE(postfx->setFloat(stack, kPostExposure, "exposure", 2.0f));
    const Image_t out = run(hdr(8, [](uint32_t, uint32_t) { return grey(0.25f); }));
    EXPECT_TRUE(postfx->stats().copied);
    EXPECT_NEAR(out.at(0, 0).r, 0.25f, 0.01f);
}

}  // namespace
