#include "engine/interface/gpu_shader.hpp"
#include "engine/interface/i_platform.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace {

using namespace zigzag;

// graphics_gpu_times: what a pass costs, measured by sending it alone. Times are only compared with each other.

constexpr uint32_t kSize = 512;

// `steps` decides how much work the same pass is. The result depends on every step, so none is optimized away.
constexpr char kWork[] = R"(
RWTexture2D<float4> image : register(u0, space1);
cbuffer Work : register(b0, space2) { uint4 steps; };

[numthreads(8, 8, 1)]
void compute_work(uint3 id : SV_DispatchThreadID) {
    float value = float(id.x + id.y) * 0.001;
    for (uint i = 0; i < steps.x; ++i) {
        value = sin(value * 1.7 + 0.3) + cos(value);
    }
    image[id.xy] = float4(frac(value), 0.25, 0.5, 1.0);
}
)";

struct Work_t {
    uint32_t steps = 0;
    uint32_t pad[3]{};
};

class GpuTimes : public testing::Test {
protected:
    void SetUp() override {
        platform = e2e::interfaceOf<IPlatform>("platform", kPlatformInterface);
        graphics = e2e::interfaceOf<IGraphics>("graphics", kGraphicsInterface);
        auto* varsFactory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        ASSERT_NE(platform, nullptr);
        ASSERT_NE(graphics, nullptr);
        ASSERT_NE(varsFactory, nullptr);
        vars = varsFactory->createVars();
        if (!platform->createWindow({.title = "zigzag gpu times e2e", .width = 320, .height = 240, .hidden = true})) {
            GTEST_SKIP() << "no display: window could not be created";
        }
        hasWindow = true;
        if (!graphics->initialize({.vars = vars})) {
            GTEST_SKIP() << "no GPU device: " << graphics->lastError();
        }
    }

    void TearDown() override {
        if (hasWindow) {
            graphics->shutdown();
            platform->shutdown();
        }
    }

    void measure(bool on) const {
        ASSERT_TRUE(vars->set("graphics_gpu_times", on).has_value());
        vars->commit();
    }

    [[nodiscard]] GpuTextureHandle_t target(uint32_t size) const {
        return graphics->createTexture({.width = size, .height = size, .format = EGpuFormat::kRgba8Unorm,
                                        .usage = EGpuTextureUsage::kSampled | EGpuTextureUsage::kColorTarget, .debugName = "target"}, {});
    }

    void clear(GpuTextureHandle_t texture, const char* name, float red) const {
        GpuRenderPassDesc_t pass{.colorCount = 1, .debugName = name};
        pass.colors[0] = {.texture = texture, .clearColor = {red, 0.0f, 0.0f, 1.0f}};
        graphics->beginRenderPass(pass);
        graphics->endRenderPass();
    }

    [[nodiscard]] std::vector<std::string> names() const {
        std::vector<std::string> list;
        for (const GpuPassTime_t& time : graphics->gpuTimes()) {
            list.push_back(time.kind == EGpuPassKind::kCopy ? "(copies)" : time.name);
        }
        return list;
    }

    IPlatform* platform = nullptr;
    IGraphics* graphics = nullptr;
    IVars* vars = nullptr;
    bool hasWindow = false;
};

using Names_t = std::vector<std::string>;

TEST_F(GpuTimes, OffIsOneCommandBuffer) {
    ASSERT_TRUE(vars->defined("graphics_gpu_times"));
    EXPECT_FALSE(vars->getBool("graphics_gpu_times"));
    const GpuTextureHandle_t a = target(16);
    const GpuTextureHandle_t b = target(16);
    const uint32_t before = graphics->stats().commandBuffers;
    graphics->pushDebugGroup("group");
    clear(a, "one", 1.0f);
    graphics->copyTexture({.texture = a}, {.texture = b});
    clear(a, "two", 0.5f);
    clear(a, "three", 0.0f);
    graphics->popDebugGroup();
    graphics->submit();
    EXPECT_EQ(graphics->stats().commandBuffers - before, 1u);
    EXPECT_TRUE(graphics->gpuTimes().empty());
}

TEST_F(GpuTimes, OnListsEveryPassInOrder) {
    measure(true);
    const GpuTextureHandle_t a = target(16);
    const GpuTextureHandle_t b = target(16);
    const std::vector<std::byte> white(16 * 16 * 4, std::byte{255});
    const uint32_t before = graphics->stats().commandBuffers;
    graphics->pushDebugGroup("group");
    clear(a, "one", 1.0f);
    clear(a, "", 1.0f);
    graphics->copyTexture({.texture = a}, {.texture = b});
    graphics->uploadTexture({.texture = a}, white);
    clear(b, "two", 0.0f);
    graphics->popDebugGroup();
    graphics->generateMips(a);  // one mip: nothing to do, nothing to send
    graphics->submit();
    EXPECT_EQ(names(), (Names_t{"one", "", "(copies)", "two"}));
    EXPECT_EQ(graphics->stats().commandBuffers - before, 4u);
    for (const GpuPassTime_t& time : graphics->gpuTimes()) {
        EXPECT_GT(time.upperBoundMs, 0.0f) << time.name;
    }

    graphics->submit();  // nothing recorded: the last list stays
    EXPECT_EQ(names().size(), 4u);

    // Copies before a read back are listed, the read back itself is not. A texture destroyed after its last use too.
    clear(b, "again", 1.0f);
    graphics->copyTexture({.texture = b}, {.texture = a});
    graphics->destroy(b);
    const std::vector<std::byte> pixels = graphics->readTexture(a);
    ASSERT_EQ(pixels.size(), white.size());
    EXPECT_EQ(pixels[0], std::byte{255});
    EXPECT_EQ(pixels[1], std::byte{0});
    EXPECT_EQ(names(), (Names_t{"again", "(copies)"}));
    EXPECT_EQ(graphics->stats().pendingDestroys, 0u);
    EXPECT_STREQ(graphics->lastError(), "");

    measure(false);
    clear(a, "off", 0.0f);
    EXPECT_TRUE(graphics->gpuTimes().empty());
    graphics->submit();
}

TEST_F(GpuTimes, AHeavyPassTakesLongerThanAnEmptyOne) {
    if (!graphics->capabilities().compute) {
        GTEST_SKIP() << "no compute on " << graphics->capabilities().backendName;
    }
    auto* compiler = e2e::interfaceOf<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
    ASSERT_NE(compiler, nullptr);
    const EGpuShaderFormat format = graphics->capabilities().shaderFormat;
    const ShaderCompileResult_t result = compiler->compile(
        {.name = "work", .source = kWork, .entry = "compute_work", .kind = EShaderKind::kCompute, .target = shaderTargetOf(format)}, nullptr, nullptr);
    ASSERT_TRUE(result.ok()) << result.log;
    const GpuShaderHandle_t shader =
        graphics->createShader(gpuShaderDescOf(result.bytecode, result.reflection, format, EShaderStage::kCompute, "compute_work"));
    const GpuComputePipelineHandle_t pipeline = graphics->createComputePipeline({.shader = shader, .debugName = "work"});
    ASSERT_TRUE(pipeline.valid()) << graphics->lastError();
    const GpuTextureHandle_t image = graphics->createTexture({.width = kSize, .height = kSize, .format = EGpuFormat::kRgba8Unorm,
                                                              .usage = EGpuTextureUsage::kSampled | EGpuTextureUsage::kStorageWrite, .debugName = "image"}, {});
    const auto work = [&](const char* name, uint32_t steps) {
        graphics->beginComputePass({.textures = {image}, .textureCount = 1, .debugName = name});
        if (steps > 0) {
            graphics->bindComputePipeline(pipeline);
            graphics->setUniforms(EShaderStage::kCompute, 0, Work_t{.steps = steps});
            graphics->dispatch(kSize / 8, kSize / 8, 1);
        }
        graphics->endComputePass();
    };

    constexpr uint32_t kHeavySteps = 4000;
    work("heavy", kHeavySteps);
    const std::vector<std::byte> picture = graphics->readTexture(image);
    ASSERT_EQ(picture.size(), kSize * kSize * 4u) << graphics->lastError();

    measure(true);
    float heavy = std::numeric_limits<float>::max();  // the smallest of several: a busy machine only adds
    float empty = heavy;
    for (int i = 0; i < 5; ++i) {
        work("heavy", kHeavySteps);
        work("empty", 0);  // right behind it: nothing of the heavy pass may count here
        graphics->submit();
        ASSERT_EQ(names(), (Names_t{"heavy", "empty"}));
        EXPECT_EQ(graphics->gpuTimes()[0].kind, EGpuPassKind::kCompute);
        heavy = std::min(heavy, graphics->gpuTimes()[0].upperBoundMs);
        empty = std::min(empty, graphics->gpuTimes()[1].upperBoundMs);
    }
    RecordProperty("heavy_ms", std::to_string(heavy));
    RecordProperty("empty_ms", std::to_string(empty));
    EXPECT_GT(heavy, 2.0f * empty);
    EXPECT_TRUE(graphics->readTexture(image) == picture);
    EXPECT_STREQ(graphics->lastError(), "");
}

// A swapchain image belongs to one command buffer: measured frames are drawn into a texture and copied at the end.
TEST_F(GpuTimes, MeasuresFramesOfAWindow) {
    graphics->shutdown();
    ASSERT_TRUE(graphics->initialize({.window = platform->nativeWindow(), .vars = vars})) << graphics->lastError();
    // One frame of two passes into the window; its picture is copied out before the frame ends.
    GpuTextureHandle_t copy;
    const auto frame = [&](auto&& between) {
        std::ignore = platform->pollEvents();
        const std::optional<GpuFrame_t> begun = graphics->beginFrame();
        if (!begun) {
            return false;  // some systems give a hidden window no image
        }
        if (!copy.valid()) {
            copy = graphics->createTexture({.width = begun->width, .height = begun->height, .format = begun->format,
                                            .usage = EGpuTextureUsage::kSampled | EGpuTextureUsage::kColorTarget, .debugName = "copy"}, {});
        }
        clear(begun->target, "first", 0.2f);
        between();
        clear(begun->target, "second", 1.0f);
        graphics->endFrame();
        return true;
    };
    const auto nothing = [] {};
    if (!frame(nothing)) {
#ifdef __APPLE__
        FAIL() << "Metal draws for a hidden window too";
#else
        GTEST_SKIP() << "no swapchain image for a hidden window";
#endif
    }
    EXPECT_EQ(graphics->stats().commandBuffers, 1u);
    EXPECT_TRUE(graphics->gpuTimes().empty());

    // Switched on inside a frame: that frame ends the way it began, the next one is measured.
    ASSERT_TRUE(frame([&] { measure(true); }));
    EXPECT_EQ(graphics->stats().commandBuffers, 1u);
    EXPECT_TRUE(graphics->gpuTimes().empty());
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(frame([&] { graphics->blitTexture({.texture = graphics->currentFrame()->target}, {.texture = copy}, EGpuFilter::kNearest); }));
        EXPECT_EQ(names(), (Names_t{"first", "(copies)", "second"}));
        EXPECT_EQ(graphics->stats().commandBuffers, 4u) << "and one that copies the picture to the window";
        EXPECT_EQ(graphics->stats().renderPasses, 2u);
        EXPECT_FALSE(graphics->currentFrame().has_value());
    }
    const std::vector<std::byte> pixels = graphics->readTexture(copy);
    ASSERT_GE(pixels.size(), 4u) << graphics->lastError();
    EXPECT_EQ(std::max(pixels[0], pixels[2]), std::byte{51}) << "what the first pass drew (red is byte 0 or 2)";

    ASSERT_TRUE(frame([&] { measure(false); }));
    EXPECT_EQ(names(), (Names_t{"first", "second"}));
    ASSERT_TRUE(frame(nothing));
    EXPECT_EQ(graphics->stats().commandBuffers, 1u);
    EXPECT_TRUE(graphics->gpuTimes().empty());
    EXPECT_STREQ(graphics->lastError(), "");

    // Shut down in the middle of a measured frame.
    measure(true);
    if (graphics->beginFrame()) {
        clear(graphics->currentFrame()->target, "last", 0.0f);
    }
    graphics->shutdown();
    EXPECT_TRUE(graphics->gpuTimes().empty());
}

}  // namespace
