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

// The parts are in lastError().
testing::AssertionResult refused(IPostFx* postfx, const PostEffectDesc_t& desc, const std::vector<std::string>& parts) {
    if (postfx->registerEffect(desc)) {
        return testing::AssertionFailure() << "'" << desc.name << "' was accepted";
    }
    const std::string error = postfx->lastError();
    for (const std::string& part : parts) {
        if (!error.contains(part)) {
            return testing::AssertionFailure() << "no '" << part << "' in: " << error;
        }
    }
    return testing::AssertionSuccess();
}

PostEffectDesc_t publisher(std::string name, std::string image, std::vector<PostReadDesc_t> reads = {}) {
    return {.name = std::move(name),
            .shader = "test_postfx_publish",
            .parameters = {{.name = "value", .type = EPostParamType::kFloat, .defaultValue = 0.5f}},
            .prePasses = {{.entry = "fragment_value", .halvings = 1, .publish = std::move(image)}},
            .reads = std::move(reads),
            .imagesOnly = true};
}

TEST_F(PostFxSettings, MoreTexturesThanAPassCanBindAreRefused) {
    PostEffectDesc_t desc{.name = "greedy", .shader = "test_postfx_read"};
    desc.prePasses.resize(8);
    desc.reads = {{.image = "a"}, {.image = "b"}};  // 7 fixed + 8 images + 2 reads
    EXPECT_TRUE(refused(postfx, desc, {"'greedy'", "17 textures", "at most 16"}));
    desc.reads.pop_back();
    EXPECT_TRUE(postfx->registerEffect(desc)) << postfx->lastError();

    desc.name = "greedy pass";
    desc.reads.assign(10, {});
    for (std::size_t i = 0; i < desc.reads.size(); ++i) {
        desc.reads[i].image = "image" + std::to_string(i);
    }
    desc.prePasses.resize(1);
    EXPECT_TRUE(refused(postfx, desc, {"'greedy pass'", "pre-pass 0", "17 textures"}));
}

TEST_F(PostFxSettings, APassReadsAtMostEightImagesDrawnBeforeIt) {
    PostEffectDesc_t desc{.name = "long", .shader = "test_postfx_publish"};
    desc.prePasses.resize(9);
    EXPECT_TRUE(refused(postfx, desc, {"'long'", "its own pass", "9 pre-pass images", "'images'"}));
    desc.images = {8};
    EXPECT_TRUE(postfx->registerEffect(desc)) << postfx->lastError();

    desc.name = "bad";
    desc.images = {9};
    EXPECT_TRUE(refused(postfx, desc, {"'bad'", "its own pass", "pre-pass 9"}));
    desc.images = {8};
    desc.prePasses[3].images = {3};  // itself
    EXPECT_TRUE(refused(postfx, desc, {"'bad'", "pre-pass 3"}));
    desc.prePasses[3].images = {1, 5};  // a later one
    EXPECT_TRUE(refused(postfx, desc, {"'bad'", "pre-pass 3", "pre-pass 5"}));
    desc.prePasses[3].images = {};
    desc.prePasses[3].format = EGpuFormat::kD32Float;
    EXPECT_TRUE(refused(postfx, desc, {"'bad'", "pre-pass 3", "format"}));
}

TEST_F(PostFxSettings, ImageNamesAreChecked) {
    EXPECT_TRUE(refused(postfx, {.name = "bad", .shader = "x", .reads = {{.image = ""}}}, {"'bad'", "read 0"}));
    EXPECT_TRUE(refused(postfx, {.name = "bad", .shader = "x", .reads = {{.image = "a"}, {.image = "a"}}}, {"'bad'", "'a'"}));
    EXPECT_TRUE(refused(postfx, {.name = "bad", .shader = "x", .reads = {{.image = "a", .fallback = INFINITY}}}, {"'bad'", "'a'"}));
    EXPECT_TRUE(refused(postfx, publisher("bad", "a", {{.image = "a"}}), {"'bad'", "'a'"}));  // its own image
    EXPECT_TRUE(refused(postfx, publisher("bad", ""), {"'bad'", "publishes no image"}));
    PostEffectDesc_t twice = publisher("bad", "a");
    twice.prePasses.push_back(twice.prePasses.front());
    EXPECT_TRUE(refused(postfx, twice, {"'bad'", "'a'"}));
}

TEST_F(PostFxSettings, EffectsThatNeedEachOtherAreRefused) {
    ASSERT_TRUE(postfx->registerEffect(publisher("first", "a", {{.image = "c"}})));
    ASSERT_TRUE(postfx->registerEffect(publisher("second", "b", {{.image = "a"}})));
    EXPECT_TRUE(refused(postfx, publisher("third", "c", {{.image = "b"}}), {"'third'", "circle", "'c'"}));
    EXPECT_TRUE(postfx->registerEffect(publisher("third", "c"))) << postfx->lastError();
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

    // A frame of one view: pump() like a host, then render into a target of the size.
    glm::vec4 frame(uint32_t historyId, bool valid, GpuTextureHandle_t input, glm::uvec2 size) {
        postfx->pump();
        const GpuTextureHandle_t output = texture(size.x, size.y, EGpuFormat::kRgba16Float);
        postfx->render({.stack = stack, .input = input, .output = output, .historyId = historyId, .historyValid = valid});
        return read(output).at(size.x / 2, size.y / 2);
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

PostEffectDesc_t reader(std::string name = "reader") {
    return {.name = std::move(name),
            .shader = "test_postfx_read",
            .prePasses = {{.entry = "fragment_double"}},
            .reads = {{.image = "glow", .fallback = 0.25f}, {.image = "light", .fallback = 1.0f}}};
}

TEST_F(PostFxRender, AnEffectReadsTheImageOfAnother) {
    ASSERT_TRUE(postfx->registerEffect(publisher("glow maker", "glow"))) << postfx->lastError();
    ASSERT_TRUE(postfx->registerEffect(publisher("light maker", "light"))) << postfx->lastError();
    ASSERT_TRUE(postfx->registerEffect(reader())) << postfx->lastError();
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "glow maker", true));
    ASSERT_TRUE(postfx->setEnabled(stack, "light maker", true));
    ASSERT_TRUE(postfx->setEnabled(stack, "reader", true));
    ASSERT_TRUE(postfx->setFloat(stack, "glow maker", "value", 3.0f));
    const GpuTextureHandle_t input = hdr(16, [](uint32_t, uint32_t) { return grey(0.125f); });

    glm::vec4 c = run(input).at(8, 8);
    EXPECT_NEAR(c.r, 3.125f, 0.01f);  // the picture went through the makers unchanged
    EXPECT_NEAR(c.g, 6.0f, 0.01f);
    EXPECT_NEAR(c.b, 0.5f, 0.01f);
    EXPECT_EQ(postfx->stats().passes, 4u);
    EXPECT_EQ(postfx->stats().effects, 3u);

    ASSERT_TRUE(postfx->setEnabled(stack, "glow maker", false));  // the fallback; the other image stays
    c = run(input).at(8, 8);
    EXPECT_NEAR(c.r, 0.375f, 0.01f);
    EXPECT_NEAR(c.g, 0.5f, 0.01f);
    EXPECT_NEAR(c.b, 0.5f, 0.01f);
    EXPECT_EQ(postfx->stats().passes, 3u);
    EXPECT_STREQ(postfx->lastError(), "");
}

TEST_F(PostFxRender, ImagesNobodyReadsAreNotMade) {
    ASSERT_TRUE(postfx->registerEffect(publisher("glow maker", "glow")));
    ASSERT_TRUE(postfx->registerEffect(publisher("chain", "light", {{.image = "glow"}})));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "glow maker", true));
    ASSERT_TRUE(postfx->setEnabled(stack, "chain", true));
    const GpuTextureHandle_t input = hdr(8, [](uint32_t, uint32_t) { return grey(0.25f); });
    EXPECT_NEAR(run(input).at(4, 4).r, 0.25f, 0.001f);
    EXPECT_EQ(postfx->stats().passes, 0u);
    EXPECT_EQ(postfx->stats().targets, 0u);
    EXPECT_TRUE(postfx->stats().copied);
}

TEST_F(PostFxRender, TheLastPublisherBeforeTheReaderCounts) {
    ASSERT_TRUE(postfx->registerEffect(reader()));
    ASSERT_TRUE(postfx->registerEffect(publisher("one", "glow")));
    ASSERT_TRUE(postfx->registerEffect(publisher("two", "glow")));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    for (const char* effect : {"one", "two", "reader", kPostExposure}) {
        ASSERT_TRUE(postfx->setEnabled(stack, effect, true));
    }
    ASSERT_TRUE(postfx->setFloat(stack, "one", "value", 1.0f));
    ASSERT_TRUE(postfx->setFloat(stack, "two", "value", 2.0f));
    const GpuTextureHandle_t input = hdr(8, [](uint32_t, uint32_t) { return grey(0.0f); });
    ASSERT_TRUE(postfx->setOrder(stack, std::vector<std::string>{"one", "two", kPostExposure, "reader"}));
    EXPECT_NEAR(run(input).at(4, 4).r, 2.0f, 0.01f);  // the image outlives the effect between them
    ASSERT_TRUE(postfx->setOrder(stack, std::vector<std::string>{"one", "reader", "two"}));
    EXPECT_NEAR(run(input).at(4, 4).r, 1.0f, 0.01f);
}

TEST_F(PostFxRender, AReadThatCannotBeServedIsReported) {
    ASSERT_TRUE(postfx->registerEffect(reader()));
    ASSERT_TRUE(postfx->registerEffect(publisher("glow maker", "glow")));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "reader", true));
    const GpuTextureHandle_t input = hdr(8, [](uint32_t, uint32_t) { return grey(0.0f); });
    const glm::vec4 c = run(input).at(4, 4);
    EXPECT_NEAR(c.r, 0.25f, 0.01f);
    EXPECT_NEAR(c.b, 1.0f, 0.01f);
    std::string error = postfx->lastError();  // glow is only off; light has no publisher at all
    EXPECT_TRUE(error.contains("'reader'") && error.contains("'light'")) << error;

    ASSERT_TRUE(postfx->setEnabled(stack, "glow maker", true));
    ASSERT_TRUE(postfx->setOrder(stack, std::vector<std::string>{"reader", "glow maker"}));
    EXPECT_NEAR(run(input).at(4, 4).r, 0.25f, 0.01f);
    error = postfx->lastError();
    EXPECT_TRUE(error.contains("'reader'") && error.contains("'glow'") && error.contains("'glow maker'")) << error;
}

// Twelve passes, each reading the one before, in several formats.
TEST_F(PostFxRender, ALongChainListsTheImagesItReads) {
    PostEffectDesc_t desc{.name = "long",
                          .shader = "test_postfx_publish",
                          .entry = "fragment_pair",
                          .parameters = {{.name = "value", .type = EPostParamType::kFloat, .defaultValue = 0.5f}},
                          .prePasses = {{.entry = "fragment_value", .format = EGpuFormat::kR32Float}},
                          .images = {11, 0}};
    for (uint32_t i = 1; i < 12; ++i) {
        desc.prePasses.push_back({.entry = "fragment_add_one", .halvings = i % 3, .images = {i - 1}});
    }
    ASSERT_TRUE(postfx->registerEffect(desc)) << postfx->lastError();
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "long", true));
    const glm::vec4 c = run(hdr(16, [](uint32_t, uint32_t) { return grey(0.0f); })).at(8, 8);
    EXPECT_NEAR(c.r, 11.5f, 0.02f);
    EXPECT_NEAR(c.g, 0.5f, 0.01f);
    EXPECT_EQ(postfx->stats().passes, 13u);
}

TEST_F(PostFxRender, APassDrawsIntoItsOwnFormat) {
    PostEffectDesc_t maker = publisher("glow maker", "glow");
    maker.prePasses[0].format = EGpuFormat::kR8Unorm;
    ASSERT_TRUE(postfx->registerEffect(maker));
    ASSERT_TRUE(postfx->registerEffect(reader()));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "glow maker", true));
    ASSERT_TRUE(postfx->setEnabled(stack, "reader", true));
    ASSERT_TRUE(postfx->setFloat(stack, "glow maker", "value", 7.0f));
    EXPECT_NEAR(run(hdr(16, [](uint32_t, uint32_t) { return grey(0.0f); })).at(8, 8).r, 1.0f, 0.01f);  // R8 ends at 1
    EXPECT_EQ(postfx->stats().targetBytes, 8u * 8u + 16u * 16u * 8u);  // the R8 image, the reader's RGBA16F pre-pass
}

struct SetupLog_t {
    PostPassContext_t context;
    std::string effect;
    std::vector<glm::uvec2> imageSizes;
    PostStackId_t stack;
    float value = 0.0f;
    uint32_t bytes = 200 * sizeof(glm::vec4);  // what it returns
};

uint32_t fillBlock(const PostPassContext_t& context, std::span<std::byte> block, void* user) {
    auto& log = *static_cast<SetupLog_t*>(user);
    log.context = context;
    log.imageSizes.assign(context.imageSizes.begin(), context.imageSizes.end());
    log.effect = context.effect;
    log.value = std::get<float>(context.postfx->value(context.stack, context.effect, "value").value());
    const glm::vec4 first{log.value};
    const glm::vec4 last{context.frame->time};
    std::memcpy(block.data(), &first, sizeof(first));
    if (log.bytes > sizeof(first)) {
        std::memcpy(block.data() + 199 * sizeof(last), &last, sizeof(last));
    }
    return log.bytes;
}

TEST_F(PostFxRender, SetupFillsThePassesOwnBlock) {
    SetupLog_t log;
    ASSERT_TRUE(postfx->registerEffect({.name = "setup",
                                        .shader = "test_postfx_publish",
                                        .entry = "fragment_pair",
                                        .parameters = {{.name = "value", .type = EPostParamType::kFloat, .defaultValue = 0.5f}},
                                        .prePasses = {{.entry = "fragment_value", .width = 4, .height = 2},
                                                      {.entry = "fragment_block", .halvings = 1, .setup = fillBlock, .user = &log}},
                                        .images = {1, 0}}))
        << postfx->lastError();
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "setup", true));
    const GpuTextureHandle_t input = hdr(16, [](uint32_t, uint32_t) { return grey(0.0f); });
    glm::vec4 c = run(input, EGpuFormat::kRgba16Float, 2.0f).at(8, 8);
    EXPECT_NEAR(c.r, 2.5f, 0.01f);  // the first and the last vector of the block
    EXPECT_NEAR(c.g, 0.5f, 0.01f);  // the pass without setup has its parameters
    EXPECT_EQ(log.context.inputSize, (glm::uvec2{16, 16}));
    EXPECT_EQ(log.context.outputSize, (glm::uvec2{8, 8}));
    EXPECT_EQ(log.context.quality, 1);
    EXPECT_EQ(log.imageSizes, (std::vector<glm::uvec2>{{4, 2}}));

    log.bytes = sizeof(glm::vec4);  // less than the shader declares: the rest is 0
    EXPECT_NEAR(run(input, EGpuFormat::kRgba16Float, 2.0f).at(8, 8).r, 0.5f, 0.01f);
    EXPECT_EQ(postfx->stats().passes, 3u);

    log.bytes = 0;  // skipped: white for the pass that reads it
    EXPECT_NEAR(run(input).at(8, 8).r, 1.0f, 0.01f);
    EXPECT_EQ(postfx->stats().passes, 2u);
    EXPECT_STREQ(postfx->lastError(), "");

    log.bytes = kGpuMaxUniformBytes + 16;
    (void)run(input);
    EXPECT_EQ(postfx->stats().passes, 2u);
    EXPECT_TRUE(std::string{postfx->lastError()}.contains("'setup'")) << postfx->lastError();
}

// The same description under two names: the setup function finds the settings of the one that runs.
TEST_F(PostFxRender, SetupKnowsTheNameOfTheEffect) {
    SetupLog_t log;
    PostEffectDesc_t desc{.name = "one",
                          .shader = "test_postfx_publish",
                          .entry = "fragment_pair",
                          .parameters = {{.name = "value", .type = EPostParamType::kFloat, .defaultValue = 0.5f}},
                          .prePasses = {{.entry = "fragment_value"}, {.entry = "fragment_block", .setup = fillBlock, .user = &log}},
                          .images = {1, 0}};
    ASSERT_TRUE(postfx->registerEffect(desc)) << postfx->lastError();
    desc.name = "two";
    ASSERT_TRUE(postfx->registerEffect(desc)) << postfx->lastError();
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setFloat(stack, "two", "value", 3.0f));
    const GpuTextureHandle_t input = hdr(8, [](uint32_t, uint32_t) { return grey(0.0f); });
    ASSERT_TRUE(postfx->setEnabled(stack, "one", true));
    EXPECT_NEAR(run(input).at(4, 4).r, 0.5f, 0.01f);
    EXPECT_EQ(log.effect, "one");
    ASSERT_TRUE(postfx->setEnabled(stack, "one", false));
    ASSERT_TRUE(postfx->setEnabled(stack, "two", true));
    EXPECT_NEAR(run(input).at(4, 4).r, 3.0f, 0.01f);
    EXPECT_EQ(log.effect, "two");
}

TEST_F(PostFxRender, APassHalvesEachSideOnItsOwn) {
    SetupLog_t log;
    ASSERT_TRUE(postfx->registerEffect({.name = "setup",
                                        .shader = "test_postfx_publish",
                                        .entry = "fragment_pair",
                                        .parameters = {{.name = "value", .type = EPostParamType::kFloat, .defaultValue = 0.5f}},
                                        .prePasses = {{.entry = "fragment_value", .heightHalvings = 2},
                                                      {.entry = "fragment_value", .halvings = 1, .widthHalvings = 1},
                                                      {.entry = "fragment_value", .powerOfTwo = true, .heightHalvings = 1},
                                                      {.entry = "fragment_value", .height = 5, .heightHalvings = 1},  // fixed: 5
                                                      {.entry = "fragment_value", .halvings = 31, .widthHalvings = ~0u},
                                                      {.entry = "fragment_block", .setup = fillBlock, .user = &log, .widthHalvings = 3}},
                                        .images = {0, 1}}))
        << postfx->lastError();
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "setup", true));
    (void)run(texture(48, 20, EGpuFormat::kRgba16Float, [](uint32_t, uint32_t) { return grey(0.0f); }));
    EXPECT_EQ(log.imageSizes, (std::vector<glm::uvec2>{{48, 5}, {12, 10}, {64, 16}, {48, 5}, {1, 1}}));
    EXPECT_EQ(log.context.outputSize, (glm::uvec2{6, 20}));
    EXPECT_STREQ(postfx->lastError(), "");
}

TEST_F(PostFxRender, ASkippedPassPublishesNothing) {
    SetupLog_t log{.bytes = 0};
    PostEffectDesc_t maker = publisher("setup", "glow");
    maker.prePasses[0].setup = fillBlock;
    maker.prePasses[0].user = &log;
    ASSERT_TRUE(postfx->registerEffect(maker));
    ASSERT_TRUE(postfx->registerEffect(reader()));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "setup", true));
    ASSERT_TRUE(postfx->setEnabled(stack, "reader", true));
    EXPECT_NEAR(run(hdr(8, [](uint32_t, uint32_t) { return grey(0.0f); })).at(4, 4).r, 0.25f, 0.01f);
}

PostEffectDesc_t counter() {
    return {.name = "counter",
            .shader = "test_postfx_kept",
            .parameters = {{.name = "step", .type = EPostParamType::kFloat, .defaultValue = 1.0f}},
            .prePasses = {{.entry = "fragment_count", .halvings = 1, .keep = true}}};
}

TEST_F(PostFxRender, AKeptImageCountsTheFramesOfItsView) {
    ASSERT_TRUE(postfx->registerEffect(counter())) << postfx->lastError();
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "counter", true));
    const GpuTextureHandle_t input = hdr(16, [](uint32_t, uint32_t) { return grey(0.0f); });
    const auto expect = [&](uint32_t view, bool valid, const glm::vec4& wanted, const char* what) {
        EXPECT_EQ(frame(view, valid, input, {16, 16}), wanted) << what;
    };
    expect(1, false, {1.0f, 0.0f, 0.0f, 1.0f}, "the first frame");
    expect(1, true, {2.0f, 1.0f, 1.0f, 1.0f}, "the second");
    expect(2, true, {1.0f, 0.0f, 0.0f, 1.0f}, "another view has no image yet, whatever the caller says");
    expect(1, true, {3.0f, 2.0f, 1.0f, 1.0f}, "the third");
    expect(2, true, {2.0f, 1.0f, 1.0f, 1.0f}, "the other view counts for itself");
    EXPECT_EQ(postfx->stats().targets, 3u);  // one per view and one to draw into
    expect(0, true, {1.0f, 0.0f, 0.0f, 1.0f}, "without an id nothing is kept");
    expect(0, true, {1.0f, 0.0f, 0.0f, 1.0f}, "nor here");
    expect(1, false, {1.0f, 0.0f, 0.0f, 1.0f}, "a cut");
    expect(1, true, {2.0f, 1.0f, 1.0f, 1.0f}, "after the cut");

    const PostStackId_t first = stack;
    stack = postfx->createStack();
    ASSERT_TRUE(postfx->setEnabled(stack, "counter", true));
    expect(1, true, {1.0f, 0.0f, 0.0f, 1.0f}, "the same id in another stack");
    stack = first;
    expect(1, true, {3.0f, 2.0f, 1.0f, 1.0f}, "the first stack goes on");

    const GpuTextureHandle_t small = hdr(8, [](uint32_t, uint32_t) { return grey(0.0f); });
    EXPECT_EQ(frame(1, true, small, {8, 8}), (glm::vec4{1.0f, 0.0f, 0.0f, 1.0f}));  // a new size starts over
    EXPECT_EQ(frame(1, true, small, {8, 8}), (glm::vec4{2.0f, 1.0f, 1.0f, 1.0f}));
    EXPECT_STREQ(postfx->lastError(), "");
}

TEST_F(PostFxRender, KeptImagesAreFreedWithTheirViewStackOrEffect) {
    ASSERT_TRUE(postfx->registerEffect(counter()));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    const GpuTextureHandle_t input = hdr(16, [](uint32_t, uint32_t) { return grey(0.0f); });
    (void)frame(1, true, input, {16, 16});
    EXPECT_EQ(postfx->stats().targets, 0u);  // registered but off

    ASSERT_TRUE(postfx->setEnabled(stack, "counter", true));
    (void)frame(1, true, input, {16, 16});
    EXPECT_EQ(postfx->stats().targets, 1u);
    ASSERT_TRUE(postfx->setEnabled(stack, "counter", false));
    (void)frame(1, true, input, {16, 16});
    EXPECT_EQ(postfx->stats().targets, 0u);  // off
    ASSERT_TRUE(postfx->setEnabled(stack, "counter", true));
    EXPECT_EQ(frame(1, true, input, {16, 16}).g, 0.0f);  // on again: from the start

    for (int i = 0; i < 3; ++i) {
        postfx->pump();
    }
    EXPECT_EQ(postfx->stats().targets, 1u);
    postfx->pump();
    EXPECT_EQ(postfx->stats().targets, 0u);  // the view is gone

    (void)frame(1, true, input, {16, 16});
    EXPECT_EQ(postfx->stats().targets, 1u);
    postfx->destroyStack(stack);
    EXPECT_EQ(postfx->stats().targets, 0u);
}

TEST_F(PostFxRender, AnotherEffectReadsAKeptImage) {
    PostEffectDesc_t maker = counter();
    maker.prePasses[0].publish = "glow";
    maker.imagesOnly = true;
    ASSERT_TRUE(postfx->registerEffect(maker));
    ASSERT_TRUE(postfx->registerEffect(reader()));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "counter", true));
    ASSERT_TRUE(postfx->setEnabled(stack, "reader", true));
    const GpuTextureHandle_t input = hdr(16, [](uint32_t, uint32_t) { return grey(0.0f); });
    for (int i = 1; i <= 4; ++i) {
        EXPECT_EQ(frame(1, true, input, {16, 16}).r, static_cast<float>(i));
    }
}

TEST_F(PostFxRender, SceneEffectsRunBeforeThePictureIsEnlarged) {
    ASSERT_TRUE(postfx->registerEffect({.name = "scene",
                                        .shader = "test_postfx_publish",
                                        .entry = "fragment_scene",
                                        .place = EPostPlace::kBefore,
                                        .relativeTo = "",
                                        .stage = EPostStage::kScene}));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "scene", true));
    const GpuTextureHandle_t half = hdr(16, [](uint32_t, uint32_t) { return grey(0.25f); });
    glm::vec4 c = frame(0, false, half, {32, 32});
    EXPECT_EQ(postfx->stats().pixelsShaded, 16u * 16u);  // a quarter of the output
    EXPECT_NEAR(c.r, 0.25f, 0.001f);
    EXPECT_EQ(c.g, 16.0f);
    EXPECT_FALSE(postfx->stats().copied);

    ASSERT_TRUE(postfx->setEnabled(stack, kPostExposure, true));
    ASSERT_TRUE(postfx->setFloat(stack, kPostExposure, "exposure", 2.0f));
    c = frame(0, false, half, {32, 32});
    EXPECT_EQ(postfx->stats().pixelsShaded, 16u * 16u + 32u * 32u);
    EXPECT_NEAR(c.r, 0.5f, 0.001f);
    EXPECT_EQ(c.g, 32.0f);

    // One size: straight into the output, no more passes than before.
    ASSERT_TRUE(postfx->setEnabled(stack, kPostExposure, false));
    (void)frame(0, false, half, {16, 16});
    EXPECT_EQ(postfx->stats().passes, 1u);

    // Encoded outputs get the encoding from the copy that enlarges.
    const GpuTextureHandle_t output = texture(32, 32, EGpuFormat::kRgba8Unorm);
    postfx->render({.stack = stack, .input = half, .output = output, .encodeSrgb = true});
    EXPECT_NEAR(read(output).at(16, 16).r, 0.537f, 0.01f);
    EXPECT_STREQ(postfx->lastError(), "");
}

// Render scale 0.5: exposure enlarges the picture, then the effect gets it at the output size.
TEST_F(PostFxRender, APassCanFollowTheSizeOfThePictureItsEffectReceives) {
    SetupLog_t log;
    PostEffectDesc_t desc{.name = "setup",
                          .shader = "test_postfx_publish",
                          .entry = "fragment_pair",
                          .parameters = {{.name = "value", .type = EPostParamType::kFloat, .defaultValue = 0.5f}},
                          .place = EPostPlace::kAfter,
                          .prePasses = {{.entry = "fragment_value"},
                                        {.entry = "fragment_value", .halvings = 1, .sourceSize = true},
                                        {.entry = "fragment_block", .setup = fillBlock, .user = &log, .sourceSize = true}},
                          .images = {0, 1}};
    ASSERT_TRUE(postfx->registerEffect(desc)) << postfx->lastError();
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "setup", true));
    const GpuTextureHandle_t half = hdr(16, [](uint32_t, uint32_t) { return grey(0.0f); });
    (void)frame(0, false, half, {32, 32});  // nothing in front: the effect receives the scene picture
    EXPECT_EQ(log.context.inputSize, (glm::uvec2{16, 16}));
    EXPECT_EQ(log.imageSizes, (std::vector<glm::uvec2>{{16, 16}, {8, 8}}));
    EXPECT_EQ(log.context.outputSize, (glm::uvec2{16, 16}));

    ASSERT_TRUE(postfx->setEnabled(stack, kPostExposure, true));
    (void)frame(0, false, half, {32, 32});
    EXPECT_EQ(log.context.inputSize, (glm::uvec2{32, 32}));
    EXPECT_EQ(log.imageSizes, (std::vector<glm::uvec2>{{16, 16}, {16, 16}}));  // the first keeps today's size
    EXPECT_EQ(log.context.outputSize, (glm::uvec2{32, 32}));
}

TEST_F(PostFxRender, ASceneEffectAfterAnOutputEffectIsSkipped) {
    ASSERT_TRUE(postfx->registerEffect({.name = "scene", .shader = "test_postfx_publish", .entry = "fragment_scene",
                                        .needs = EPostNeed::kMotion, .stage = EPostStage::kScene}));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "scene", true));
    ASSERT_TRUE(postfx->setEnabled(stack, kPostExposure, true));  // stands before it
    const GpuTextureHandle_t input = hdr(16, [](uint32_t, uint32_t) { return grey(0.25f); });
    EXPECT_NEAR(frame(0, false, input, {32, 32}).g, 0.25f, 0.001f);
    EXPECT_EQ(postfx->stats().effects, 1u);
    EXPECT_EQ(postfx->needs(stack, glm::vec3{0.0f}).flags, EPostNeed::kNone);
    const std::string error = postfx->lastError();
    EXPECT_TRUE(error.contains("'scene'") && error.contains("'exposure'")) << error;
    ASSERT_TRUE(postfx->setOrder(stack, std::vector<std::string>{"scene"}));
    EXPECT_EQ(frame(0, false, input, {32, 32}).g, 16.0f);
    EXPECT_EQ(postfx->needs(stack, glm::vec3{0.0f}).flags, EPostNeed::kMotion);
}

TEST_F(PostFxRender, NeedsAreTheUnionOfWhatRuns) {
    const auto effect = [](std::string name, EPostNeed needs, uint32_t samples) {
        return PostEffectDesc_t{.name = std::move(name), .shader = "test_postfx_invert", .needs = needs, .jitterSamples = samples};
    };
    ASSERT_TRUE(postfx->registerEffect(effect("surface", EPostNeed::kSurface, 100)));
    ASSERT_TRUE(postfx->registerEffect(effect("few", EPostNeed::kJitter, 4)));
    ASSERT_TRUE(postfx->registerEffect(effect("many", EPostNeed::kJitter | EPostNeed::kMotion, 16)));
    EXPECT_TRUE(refused(postfx, effect("none", EPostNeed::kJitter, 0), {"'none'", "jitterSamples"}));
    ASSERT_TRUE(waitReady());
    const auto at = [&](float x) { return postfx->needs(stack, glm::vec3{x, 0.0f, 0.0f}); };
    EXPECT_EQ(at(0.0f).flags, EPostNeed::kNone);
    EXPECT_EQ(at(0.0f).jitterSamples, 0u);

    ASSERT_TRUE(postfx->setEnabled(stack, "surface", true));
    ASSERT_TRUE(postfx->setEnabled(stack, "few", true));
    EXPECT_EQ(at(0.0f).flags, EPostNeed::kSurface | EPostNeed::kJitter);
    EXPECT_EQ(at(0.0f).jitterSamples, 4u);

    const PostVolumeId_t volume = postfx->createVolume(stack, {.shape = EPostVolumeShape::kSphere, .radius = 1.0f});
    ASSERT_TRUE(postfx->overrideEnabled(volume, "many", true));  // by position
    EXPECT_EQ(at(0.0f).flags, EPostNeed::kSurface | EPostNeed::kJitter | EPostNeed::kMotion);
    EXPECT_EQ(at(0.0f).jitterSamples, 16u);
    EXPECT_EQ(at(9.0f).jitterSamples, 4u);

    ASSERT_TRUE(vars->set("postfx_enable", false).has_value());
    vars->commit();
    EXPECT_EQ(at(0.0f).flags, EPostNeed::kNone);
    EXPECT_EQ(postfx->needs({}, glm::vec3{0.0f}).flags, EPostNeed::kNone);
}

TEST_F(PostFxRender, AnOptionalReadIsNotReported) {
    PostEffectDesc_t desc = reader();
    desc.reads[0].optional = true;
    desc.reads[1].optional = true;
    ASSERT_TRUE(postfx->registerEffect(desc));
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "reader", true));
    EXPECT_NEAR(run(hdr(8, [](uint32_t, uint32_t) { return grey(0.0f); })).at(4, 4).r, 0.25f, 0.01f);
    EXPECT_STREQ(postfx->lastError(), "");
}

uint32_t fillOwn(const PostPassContext_t& context, std::span<std::byte> block, void*) {
    const glm::vec4 value{context.historyValid ? 2.0f : 1.0f};
    std::memcpy(block.data(), &value, sizeof(value));
    return sizeof(value);
}

PostEffectDesc_t computeEffect() {
    return {.name = "compute",
            .shader = "test_postfx_compute",
            .prePasses = {{.entry = "compute_volume", .width = 5, .height = 3, .keep = true, .compute = true, .depth = 3},
                          {.entry = "compute_flat", .format = EGpuFormat::kRgba16Float, .setup = fillOwn, .compute = true}}};
}

TEST_F(PostFxRender, ComputePassesFeedTheEffect) {
    if (!graphics->capabilities().compute) {
        GTEST_SKIP() << "no compute";
    }
    ASSERT_TRUE(postfx->registerEffect(computeEffect())) << postfx->lastError();
    ASSERT_TRUE(waitReady()) << postfx->lastError();
    ASSERT_TRUE(postfx->setEnabled(stack, "compute", true));
    const GpuTextureHandle_t input = hdr(20, [](uint32_t, uint32_t) { return grey(0.5f); });
    const auto once = [&](bool valid) {
        postfx->pump();
        const GpuTextureHandle_t output = texture(20, 20, EGpuFormat::kRgba16Float);
        postfx->render({.stack = stack,
                        .input = input,
                        .output = output,
                        .view = glm::translate(glm::mat4{1.0f}, glm::vec3{-3.0f, 0.0f, 0.0f}),
                        .historyId = 7,
                        .historyValid = valid});
        return read(output);
    };
    const auto expectAll = [](const Image_t& image, const glm::vec4& wanted) {
        for (const glm::vec4& pixel : image.pixels) {  // the groups cover the last pixels too
            ASSERT_EQ(pixel, wanted);
        }
    };
    expectAll(once(false), {2.5f, 1.0f, 3.0f, 2.5f});
    EXPECT_EQ(postfx->stats().passes, 3u);
    EXPECT_EQ(postfx->stats().pixelsShaded, 5u * 3u * 3u + 2u * 20u * 20u);
    expectAll(once(true), {5.0f, 2.0f, 3.0f, 5.0f});  // last frame's volume on top
    expectAll(once(true), {7.5f, 2.0f, 3.0f, 7.5f});
    EXPECT_STREQ(postfx->lastError(), "");
    EXPECT_STREQ(graphics->lastError(), "");
}

TEST_F(PostFxRender, WrongComputePassesAreRefused) {
    if (!graphics->capabilities().compute) {
        GTEST_SKIP() << "no compute";
    }
    PostEffectDesc_t desc = computeEffect();
    desc.prePasses[0].compute = false;
    EXPECT_TRUE(refused(postfx, desc, {"'compute'", "pre-pass 0", "3D"}));
    desc = computeEffect();
    desc.prePasses[0].publish = "volume";
    EXPECT_TRUE(refused(postfx, desc, {"'compute'", "pre-pass 0", "publishes a 3D image"}));
    desc = computeEffect();
    desc.prePasses[1].format = EGpuFormat::kD32Float;
    EXPECT_TRUE(refused(postfx, desc, {"'compute'", "pre-pass 1", "format"}));

    // A device without compute.
    auto& caps = const_cast<GpuCaps_t&>(graphics->capabilities());
    caps.compute = false;
    EXPECT_TRUE(refused(postfx, computeEffect(), {"'compute'", "compute_volume", "this device cannot run"}));
    caps.compute = true;
}

TEST_F(PostFxRender, AShaderThatDoesNotFitItsPassIsReported) {
    if (!graphics->capabilities().compute) {
        GTEST_SKIP() << "no compute";
    }
    const auto errorOf = [&](const PostEffectDesc_t& desc) {
        EXPECT_TRUE(postfx->initialize({.graphics = graphics, .shaders = shaders, .vars = vars}));
        EXPECT_TRUE(waitReady());
        EXPECT_TRUE(postfx->registerEffect(desc)) << postfx->lastError();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (std::string{postfx->lastError()}.empty() && std::chrono::steady_clock::now() < deadline) {
            e2e::files()->pump();
            e2e::threads()->pumpMain();
            shaders->pump();
            postfx->pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        EXPECT_FALSE(postfx->ready());
        EXPECT_FALSE(postfx->effectReady(desc.name));
        EXPECT_FALSE(postfx->effectReady("no such effect"));
        EXPECT_TRUE(postfx->effectReady(kPostTonemap));  // the others are not held back
        return std::string{postfx->lastError()};
    };
    PostEffectDesc_t desc = computeEffect();
    desc.prePasses[1].setup = nullptr;
    std::string error = errorOf(desc);
    EXPECT_TRUE(error.contains("compute_flat") && error.contains("TestOwn_t")) << error;
    desc = {.name = "compute",
            .shader = "test_postfx_compute",
            .prePasses = {{.entry = "compute_unknown", .publish = "image", .compute = true}},
            .imagesOnly = true};
    error = errorOf(desc);
    EXPECT_TRUE(error.contains("compute_unknown") && error.contains("'postPass0'")) << error;
    desc = computeEffect();
    desc.prePasses[0].depth = 1;
    error = errorOf(desc);
    EXPECT_TRUE(error.contains("Volume")) << error;
    desc = computeEffect();
    desc.entry = "fragment_wrong";
    error = errorOf(desc);
    EXPECT_TRUE(error.contains("postPass0")) << error;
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
