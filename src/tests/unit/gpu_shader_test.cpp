#include "engine/interface/gpu_shader.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace zigzag;

// Records what createShader() was given; everything else does nothing.
class CFakeGraphics final : public IGraphics {
public:
    GpuCaps_t caps{.shaderFormat = EGpuShaderFormat::kMsl};
    GpuShaderHandle_t result{.index = 7, .generation = 1};
    const char* error = "";
    int createCalls = 0;
    GpuShaderDesc_t desc;
    std::vector<std::byte> code;
    std::string entry;
    std::string name;

    GpuShaderHandle_t createShader(const GpuShaderDesc_t& given) override {
        ++createCalls;
        desc = given;
        code.assign(given.code.begin(), given.code.end());
        entry = given.entryPoint;
        name = given.debugName;
        return result;
    }
    const char* lastError() const override { return error; }
    const GpuCaps_t& capabilities() const override { return caps; }

    bool initialize(const GraphicsDesc_t&) override { return true; }
    void shutdown() override {}
    bool supportsFormat(EGpuFormat, EGpuTextureUsage) const override { return false; }
    const GpuStats_t& stats() const override { return m_stats; }
    void setVsync(bool) override {}
    void resize(uint32_t, uint32_t) override {}
    GpuBufferHandle_t createBuffer(const GpuBufferDesc_t&, std::span<const std::byte>) override { return {}; }
    GpuTextureHandle_t createTexture(const GpuTextureDesc_t&, std::span<const std::byte>) override { return {}; }
    GpuSamplerHandle_t createSampler(const GpuSamplerDesc_t&) override { return {}; }
    GpuPipelineHandle_t createPipeline(const GpuPipelineDesc_t&) override { return {}; }
    GpuTextureInfo_t textureInfo(GpuTextureHandle_t) const override { return {}; }
    void destroy(GpuBufferHandle_t) override {}
    void destroy(GpuTextureHandle_t) override {}
    void destroy(GpuSamplerHandle_t) override {}
    void destroy(GpuShaderHandle_t) override {}
    void destroy(GpuPipelineHandle_t) override {}
    std::optional<GpuFrame_t> beginFrame() override { return std::nullopt; }
    std::optional<GpuFrame_t> currentFrame() const override { return std::nullopt; }
    void endFrame() override {}
    void submit() override {}
    void waitIdle() override {}
    void beginRenderPass(const GpuRenderPassDesc_t&) override {}
    void endRenderPass() override {}
    void bindPipeline(GpuPipelineHandle_t) override {}
    void bindVertexBuffer(uint32_t, GpuBufferHandle_t, uint32_t) override {}
    void bindIndexBuffer(GpuBufferHandle_t, EGpuIndexType, uint32_t) override {}
    void bindTexture(EShaderStage, uint32_t, GpuTextureHandle_t, GpuSamplerHandle_t) override {}
    void bindStorageBuffer(EShaderStage, uint32_t, GpuBufferHandle_t) override {}
    void setUniformBytes(EShaderStage, uint32_t, std::span<const std::byte>) override {}
    void setViewport(const GpuViewport_t&) override {}
    void setScissor(const GpuScissor_t&) override {}
    void draw(uint32_t, uint32_t, uint32_t) override {}
    void drawIndexed(uint32_t, uint32_t, uint32_t, int32_t) override {}
    void updateBuffer(GpuBufferHandle_t, uint32_t, std::span<const std::byte>, EGpuUpdateMode) override {}
    void uploadTexture(const GpuTextureRegion_t&, std::span<const std::byte>) override {}
    void copyTexture(const GpuTextureRegion_t&, const GpuTextureRegion_t&) override {}
    void blitTexture(const GpuTextureRegion_t&, const GpuTextureRegion_t&, EGpuFilter) override {}
    void generateMips(GpuTextureHandle_t) override {}
    void pushDebugGroup(const char*) override {}
    void popDebugGroup() override {}
    std::vector<std::byte> readTexture(const GpuTextureRegion_t&) override { return {}; }
    std::vector<std::byte> readBuffer(GpuBufferHandle_t, uint32_t, uint32_t) override { return {}; }
    bool supportsStorageWrite(EGpuFormat) const override { return false; }
    GpuComputePipelineHandle_t createComputePipeline(const GpuComputePipelineDesc_t&) override { return {}; }
    void destroy(GpuComputePipelineHandle_t) override {}
    void beginComputePass(const GpuComputePassDesc_t&) override {}
    void endComputePass() override {}
    void bindComputePipeline(GpuComputePipelineHandle_t) override {}
    void dispatch(uint32_t, uint32_t, uint32_t) override {}
    std::span<const GpuPassTime_t> gpuTimes() const override { return {}; }

private:
    GpuStats_t m_stats;
};

constexpr ShaderId_t kShader = 3;

// Holds one shader (kShader), made for the target of its bytecode.
class CFakeShaders final : public IShaders {
public:
    std::optional<ShaderBytecode_t> code;
    std::optional<ShaderReflection_t> info_;

    const ShaderBytecode_t* bytecode(ShaderId_t id, EShaderTarget target) const override {
        return id == kShader && code && code->target == target ? &*code : nullptr;
    }
    const ShaderReflection_t* reflection(ShaderId_t id) const override { return id == kShader && info_ ? &*info_ : nullptr; }

    void initialize(const ShadersDesc_t&) override {}
    void setCompiler(IShaderCompiler*) override {}
    ShaderId_t load(std::string_view, const ShaderOptions_t&) override { return 0; }
    std::vector<ShaderId_t> compileAll(std::span<const ShaderRequest_t>) override { return {}; }
    uint64_t variantKey(std::string_view, const ShaderOptions_t&) const override { return 0; }
    ShaderState_t state(ShaderId_t) const override { return {}; }
    ShaderInfo_t info(ShaderId_t) const override { return {}; }
    void onChanged(ShaderChangedFn, void*) override {}
    void removeOnChanged(ShaderChangedFn, void*) override {}
    void pump() override {}
    uint32_t pending() const override { return 0; }
    ShadersStats_t stats() const override { return {}; }
};

class GpuShader : public testing::Test {
protected:
    void SetUp() override {
        shaders.code = ShaderBytecode_t{.target = EShaderTarget::kMsl, .bytes = {1, 2, 3}, .entry = "fragment_main0"};
        shaders.info_ = ShaderReflection_t{.kind = EShaderKind::kFragment,
                                           .uniformBlocks = {{.name = "view", .slot = 0}, {.name = "material", .slot = 2}},
                                           .textures = {{.name = "albedo", .slot = 3}},
                                           .storageBuffers = {{.name = "lights", .slot = 4}, {.name = "clusters", .slot = 5}}};
    }

    CFakeGraphics graphics;
    CFakeShaders shaders;
    std::string error;
};

TEST(ShaderTargetOf, MapsEveryFormat) {
    static_assert(shaderTargetOf(EGpuShaderFormat::kSpirv) == EShaderTarget::kSpirv);
    EXPECT_EQ(shaderTargetOf(EGpuShaderFormat::kSpirv), EShaderTarget::kSpirv);
    EXPECT_EQ(shaderTargetOf(EGpuShaderFormat::kMsl), EShaderTarget::kMsl);
    EXPECT_EQ(shaderTargetOf(EGpuShaderFormat::kDxil), EShaderTarget::kDxil);
}

TEST_F(GpuShader, PassesBytecodeAndReflectionOn) {
    const GpuShaderHandle_t shader = makeGpuShader(graphics, shaders, kShader, EShaderStage::kFragment, "test shader", error);

    EXPECT_EQ(shader, graphics.result);
    EXPECT_EQ(error, "");
    EXPECT_EQ(graphics.createCalls, 1);
    EXPECT_EQ(graphics.desc.stage, EShaderStage::kFragment);
    EXPECT_EQ(graphics.desc.format, EGpuShaderFormat::kMsl);
    EXPECT_TRUE(std::ranges::equal(graphics.code, std::vector{std::byte{1}, std::byte{2}, std::byte{3}}));
    EXPECT_EQ(graphics.entry, "fragment_main0") << "the entry of the bytecode, not the HLSL name";
    EXPECT_EQ(graphics.name, "test shader");
    EXPECT_EQ(graphics.desc.uniformBufferCount, 3u) << "highest slot + 1";
    EXPECT_EQ(graphics.desc.samplerCount, 4u) << "highest slot + 1";
    EXPECT_EQ(graphics.desc.storageBufferCount, 2u);
}

TEST_F(GpuShader, SplitsWhatAComputeShaderReadsAndWrites) {
    shaders.info_ = ShaderReflection_t{.kind = EShaderKind::kCompute,
                                       .textures = {{.name = "source", .slot = 0}},
                                       .storageTextures = {{.name = "image", .set = 1, .slot = 0, .readOnly = false}},
                                       .storageBuffers = {{.name = "table", .slot = 1},
                                                          {.name = "counts", .set = 1, .slot = 1, .readOnly = false},
                                                          {.name = "sums", .set = 1, .slot = 2, .readOnly = false}},
                                       .threadCount = {8, 4, 1}};
    EXPECT_TRUE(makeGpuShader(graphics, shaders, kShader, EShaderStage::kCompute, "test shader", error).valid());
    EXPECT_EQ(graphics.desc.stage, EShaderStage::kCompute);
    EXPECT_EQ(graphics.desc.samplerCount, 1u);
    EXPECT_EQ(graphics.desc.storageBufferCount, 1u) << "the read-only one";
    EXPECT_EQ(graphics.desc.writeTextureCount, 1u);
    EXPECT_EQ(graphics.desc.writeBufferCount, 2u);
    EXPECT_EQ(graphics.desc.threadCount, (std::array<uint32_t, 3>{8, 4, 1}));
}

TEST_F(GpuShader, FailsWithoutBytecodeForTheDevice) {
    graphics.caps.shaderFormat = EGpuShaderFormat::kSpirv;  // the shader holds MSL only
    EXPECT_FALSE(makeGpuShader(graphics, shaders, kShader, EShaderStage::kFragment, "test shader", error).valid());
    EXPECT_NE(error, "");
    EXPECT_EQ(graphics.createCalls, 0);
}

TEST_F(GpuShader, FailsWithoutReflection) {
    shaders.info_.reset();
    EXPECT_FALSE(makeGpuShader(graphics, shaders, kShader, EShaderStage::kFragment, "test shader", error).valid());
    EXPECT_NE(error, "");
    EXPECT_EQ(graphics.createCalls, 0);
}

TEST_F(GpuShader, ReportsTheDeviceError) {
    graphics.result = {};
    graphics.error = "device lost";
    EXPECT_FALSE(makeGpuShader(graphics, shaders, kShader, EShaderStage::kVertex, "test shader", error).valid());
    EXPECT_EQ(error, "device lost");
}

}  // namespace
