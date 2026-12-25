#include "engine/interface/gpu_shader.hpp"
#include "engine/interface/i_platform.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/gtc/packing.hpp>
#include <glm/vec4.hpp>

namespace {

using namespace zigzag;

// Compute passes, 3D textures and write usages of Graphics001: HLSL through shadercompiler.dll, run on an off-screen
// device, results read back and compared exactly.

constexpr uint32_t kWidth = 8;
constexpr uint32_t kHeight = 4;
constexpr uint32_t kDepth = 3;

// Every kind of resource at once, two of each read-only kind that shares its registers with another kind: a slot
// that is off by one on any backend gives wrong values, not almost right ones.
constexpr char kWriteAll[] = R"(
Texture2D<float4> first : register(t0, space0);
SamplerState firstSampler : register(s0, space0);
Texture2D<float4> second : register(t1, space0);
SamplerState secondSampler : register(s1, space0);
StructuredBuffer<uint> tens : register(t2, space0);
StructuredBuffer<uint> ones : register(t3, space0);
RWTexture2D<float4> image : register(u0, space1);
RWTexture3D<float4> volume : register(u1, space1);
RWStructuredBuffer<uint> sums : register(u2, space1);
RWStructuredBuffer<uint> places : register(u3, space1);
cbuffer Size : register(b0, space2) { uint4 size; };
cbuffer Offset : register(b1, space2) { uint4 offset; };

[numthreads(4, 2, 1)]
void compute_all(uint3 id : SV_DispatchThreadID) {
    const float2 uv = (float2(id.xy) + 0.5) / float2(size.xy);
    const float4 a = first.SampleLevel(firstSampler, uv, 0);
    const float4 b = second.SampleLevel(secondSampler, uv, 0);
    image[id.xy] = float4(a.r, b.g, a.b, 1.0);
    for (uint z = 0; z < size.z; ++z) {
        volume[uint3(id.xy, z)] = float4(id.x, id.y, z, a.r * 255.0);
    }
    const uint index = id.y * size.x + id.x;
    sums[index] = tens[index] * 10 + ones[index] + offset.x;
    places[index] = index;
}
)";

// Reads a volume the pass before wrote: halfway between two slices, so the third axis is filtered too.
constexpr char kReadVolume[] = R"(
Texture3D<float4> volume : register(t0, space0);
SamplerState volumeSampler : register(s0, space0);
RWTexture2D<float2> image : register(u0, space1);
RWStructuredBuffer<float4> samples : register(u1, space1);

[numthreads(1, 1, 1)]
void compute_volume(uint3 id : SV_DispatchThreadID) {
    const float3 size = float3(8.0, 4.0, 3.0);
    samples[0] = volume.SampleLevel(volumeSampler, float3(5.5, 2.5, 0.5) / size, 0);
    samples[1] = volume.SampleLevel(volumeSampler, float3(5.5, 2.5, 2.0) / size, 0);
    image[id.xy] = float2(0.25, -3.5);
}
)";

struct ComputeShader_t {
    GpuShaderHandle_t shader;
    GpuComputePipelineHandle_t pipeline;
};

class Compute : public testing::Test {
protected:
    void SetUp() override {
        platform = e2e::interfaceOf<IPlatform>("platform", kPlatformInterface);
        graphics = e2e::interfaceOf<IGraphics>("graphics", kGraphicsInterface);
        compiler = e2e::interfaceOf<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
        ASSERT_NE(platform, nullptr);
        ASSERT_NE(graphics, nullptr);
        ASSERT_NE(compiler, nullptr);
        if (!platform->createWindow({.title = "zigzag compute e2e", .width = 320, .height = 240, .hidden = true})) {
            GTEST_SKIP() << "no display: window could not be created";
        }
        hasWindow = true;
        if (!graphics->initialize({})) {
            GTEST_SKIP() << "no GPU device: " << graphics->lastError();
        }
        if (!graphics->capabilities().compute) {
            GTEST_SKIP() << "no compute on " << graphics->capabilities().backendName;
        }
        nearest = graphics->createSampler({.minFilter = EGpuFilter::kNearest, .magFilter = EGpuFilter::kNearest, .mipFilter = EGpuFilter::kNearest});
        linear = graphics->createSampler({});
    }

    void TearDown() override {
        if (hasWindow) {
            graphics->shutdown();
            platform->shutdown();
        }
    }

    [[nodiscard]] ComputeShader_t pipelineOf(const char* source, const char* entry) const {
        const EGpuShaderFormat format = graphics->capabilities().shaderFormat;
        const EShaderTarget target = shaderTargetOf(format);
        const ShaderCompileResult_t result =
            compiler->compile({.name = entry, .source = source, .entry = entry, .kind = EShaderKind::kCompute, .target = target}, nullptr, nullptr);
        if (!result.ok()) {
            ADD_FAILURE() << (result.errors.empty() ? result.log : result.errors.front().message);
            return {};
        }
        ComputeShader_t made;
        made.shader = graphics->createShader(gpuShaderDescOf(result.bytecode, result.reflection, format, EShaderStage::kCompute, entry));
        made.pipeline = graphics->createComputePipeline({.shader = made.shader, .debugName = entry});
        return made;
    }

    [[nodiscard]] GpuTextureHandle_t volume(EGpuTextureUsage usage) const {
        return graphics->createTexture({.width = kWidth, .height = kHeight, .format = EGpuFormat::kRgba16Float, .usage = usage,
                                        .debugName = "volume", .type = EGpuTextureType::k3d, .depth = kDepth}, {});
    }

    [[nodiscard]] GpuTextureHandle_t image(EGpuFormat format) const {
        return graphics->createTexture({.width = kWidth, .height = kHeight, .format = format,
                                        .usage = EGpuTextureUsage::kSampled | EGpuTextureUsage::kStorageWrite, .debugName = "image"}, {});
    }

    [[nodiscard]] GpuBufferHandle_t written(uint32_t bytes) const {
        return graphics->createBuffer({.sizeBytes = bytes, .usage = EGpuBufferUsage::kStorageWrite, .debugName = "written"}, {});
    }

    template <typename T>
    [[nodiscard]] std::vector<T> valuesOf(GpuBufferHandle_t buffer, uint32_t count) const {
        const std::vector<std::byte> bytes = graphics->readBuffer(buffer, 0, count * sizeof(T));
        std::vector<T> values(bytes.size() / sizeof(T));
        std::memcpy(values.data(), bytes.data(), bytes.size());
        return values;
    }

    // One texel of an RGBA16F volume.
    [[nodiscard]] glm::vec4 texel(GpuTextureHandle_t texture, uint32_t x, uint32_t y, uint32_t z) const {
        const std::vector<std::byte> bytes = graphics->readTexture({.texture = texture, .layer = z, .x = x, .y = y, .width = 1, .height = 1});
        std::array<uint16_t, 4> half{};
        if (bytes.size() == sizeof(half)) {
            std::memcpy(half.data(), bytes.data(), sizeof(half));
        }
        return {glm::unpackHalf1x16(half[0]), glm::unpackHalf1x16(half[1]), glm::unpackHalf1x16(half[2]), glm::unpackHalf1x16(half[3])};
    }

    // The last call was a misuse and its message contains `part`.
    void expectError(std::string_view part) const {
        EXPECT_NE(std::string_view{graphics->lastError()}.find(part), std::string_view::npos) << graphics->lastError();
    }

    IPlatform* platform = nullptr;
    IGraphics* graphics = nullptr;
    IShaderCompiler* compiler = nullptr;
    GpuSamplerHandle_t nearest;
    GpuSamplerHandle_t linear;
    bool hasWindow = false;
};

constexpr uint32_t kPixels = kWidth * kHeight;

TEST_F(Compute, WritesAnImageAVolumeAndBuffersFromTexturesAndBuffers) {
    std::vector<std::byte> firstPixels(kPixels * 4);
    std::vector<std::byte> secondPixels(kPixels * 4);
    std::array<uint32_t, kPixels> tens{};
    std::array<uint32_t, kPixels> ones{};
    for (uint32_t i = 0; i < kPixels; ++i) {
        for (uint32_t channel = 0; channel < 4; ++channel) {
            firstPixels[i * 4 + channel] = std::byte{static_cast<uint8_t>(i * 4 + channel)};
            secondPixels[i * 4 + channel] = std::byte{static_cast<uint8_t>(255 - i * 4 - channel)};
        }
        tens[i] = i + 1;
        ones[i] = i % 10;
    }
    const GpuTextureHandle_t first = graphics->createTexture({.width = kWidth, .height = kHeight}, firstPixels);
    const GpuTextureHandle_t second = graphics->createTexture({.width = kWidth, .height = kHeight}, secondPixels);
    const GpuBufferHandle_t tensBuffer = graphics->createBuffer({.sizeBytes = sizeof(tens), .usage = EGpuBufferUsage::kStorage}, std::as_bytes(std::span{tens}));
    const GpuBufferHandle_t onesBuffer = graphics->createBuffer({.sizeBytes = sizeof(ones), .usage = EGpuBufferUsage::kStorage}, std::as_bytes(std::span{ones}));
    const GpuTextureHandle_t image2d = image(EGpuFormat::kRgba8Unorm);
    const GpuTextureHandle_t image3d = volume(EGpuTextureUsage::kSampled | EGpuTextureUsage::kStorageWrite);
    const GpuBufferHandle_t sums = written(kPixels * 4);
    const GpuBufferHandle_t places = written(kPixels * 4);
    const ComputeShader_t compute = pipelineOf(kWriteAll, "compute_all");
    ASSERT_TRUE(image2d && image3d && sums && places && compute.pipeline) << graphics->lastError();
    graphics->destroy(compute.shader);  // the pipeline does not need it any more

    graphics->beginComputePass({.textures = {image2d, image3d}, .buffers = {sums, places}, .textureCount = 2, .bufferCount = 2, .debugName = "write all"});
    graphics->bindComputePipeline(compute.pipeline);
    graphics->bindTexture(EShaderStage::kCompute, 0, first, nearest);
    graphics->bindTexture(EShaderStage::kCompute, 1, second, nearest);
    graphics->bindStorageBuffer(EShaderStage::kCompute, 0, tensBuffer);
    graphics->bindStorageBuffer(EShaderStage::kCompute, 1, onesBuffer);
    graphics->setUniforms(EShaderStage::kCompute, 0, std::array<uint32_t, 4>{kWidth, kHeight, kDepth, 0});
    graphics->setUniforms(EShaderStage::kCompute, 1, std::array<uint32_t, 4>{1000, 0, 0, 0});
    graphics->dispatch(kWidth / 4, kHeight / 2, 1);
    graphics->endComputePass();
    EXPECT_EQ(graphics->stats().computePasses, 1u);
    EXPECT_EQ(graphics->stats().dispatches, 1u);
    EXPECT_EQ(graphics->stats().renderPasses, 0u);
    EXPECT_STREQ(graphics->lastError(), "");

    std::vector<std::byte> expected(kPixels * 4);
    for (uint32_t i = 0; i < kPixels; ++i) {
        expected[i * 4] = firstPixels[i * 4];
        expected[i * 4 + 1] = secondPixels[i * 4 + 1];
        expected[i * 4 + 2] = firstPixels[i * 4 + 2];
        expected[i * 4 + 3] = std::byte{255};
    }
    EXPECT_EQ(graphics->readTexture(image2d), expected);
    const std::vector<uint32_t> sumValues = valuesOf<uint32_t>(sums, kPixels);
    const std::vector<uint32_t> placeValues = valuesOf<uint32_t>(places, kPixels);
    ASSERT_EQ(sumValues.size(), kPixels);
    ASSERT_EQ(placeValues.size(), kPixels);
    for (uint32_t i = 0; i < kPixels; ++i) {
        EXPECT_EQ(sumValues[i], tens[i] * 10 + ones[i] + 1000) << i;
        EXPECT_EQ(placeValues[i], i);
    }
    for (uint32_t z = 0; z < kDepth; ++z) {
        const std::vector<std::byte> slice = graphics->readTexture({.texture = image3d, .layer = z});
        ASSERT_EQ(slice.size(), kPixels * 8u);
        for (uint32_t i = 0; i < kPixels; ++i) {
            std::array<uint16_t, 4> half{};
            std::memcpy(half.data(), slice.data() + i * sizeof(half), sizeof(half));
            EXPECT_EQ(glm::unpackHalf1x16(half[0]), static_cast<float>(i % kWidth));
            EXPECT_EQ(glm::unpackHalf1x16(half[1]), static_cast<float>(i / kWidth));
            EXPECT_EQ(glm::unpackHalf1x16(half[2]), static_cast<float>(z));
            EXPECT_NEAR(glm::unpackHalf1x16(half[3]), static_cast<float>(i * 4), 0.1f);  // 8 bit -> float -> times 255
        }
    }
}

TEST_F(Compute, TheNextPassReadsAVolumeFilteredOnAllThreeAxes) {
    if (!graphics->supportsStorageWrite(EGpuFormat::kRg16Float)) {
        GTEST_SKIP() << "RG16F cannot be written by compute shaders here";
    }
    std::vector<uint16_t> texels;
    for (uint32_t i = 0; i < kPixels * kDepth; ++i) {
        const auto value = [](uint32_t number) { return glm::packHalf1x16(static_cast<float>(number)); };
        texels.insert(texels.end(), {value(i % kWidth), value(i / kWidth % kHeight), value(i / kPixels), value(1)});
    }
    const GpuTextureHandle_t source =
        graphics->createTexture({.width = kWidth, .height = kHeight, .format = EGpuFormat::kRgba16Float, .type = EGpuTextureType::k3d, .depth = kDepth},
                                std::as_bytes(std::span{texels}));
    const GpuTextureHandle_t motion = image(EGpuFormat::kRg16Float);
    const GpuBufferHandle_t samples = written(2 * sizeof(glm::vec4));
    const ComputeShader_t compute = pipelineOf(kReadVolume, "compute_volume");
    ASSERT_TRUE(source && motion && samples && compute.pipeline) << graphics->lastError();
    EXPECT_EQ(texel(source, 5, 2, 0), glm::vec4(5.0f, 2.0f, 0.0f, 1.0f));
    EXPECT_EQ(texel(source, 7, 3, 2), glm::vec4(7.0f, 3.0f, 2.0f, 1.0f));

    graphics->beginComputePass({.textures = {motion}, .buffers = {samples}, .textureCount = 1, .bufferCount = 1});
    graphics->bindComputePipeline(compute.pipeline);
    graphics->bindTexture(EShaderStage::kCompute, 0, source, linear);
    graphics->dispatch(1, 1, 1);
    graphics->endComputePass();
    const std::vector<glm::vec4> values = valuesOf<glm::vec4>(samples, 2);
    ASSERT_EQ(values.size(), 2u);
    EXPECT_EQ(values[0], glm::vec4(5.0f, 2.0f, 0.0f, 1.0f));
    EXPECT_EQ(values[1], glm::vec4(5.0f, 2.0f, 1.5f, 1.0f));
    const std::vector<std::byte> pixel = graphics->readTexture({.texture = motion, .width = 1, .height = 1});
    ASSERT_EQ(pixel.size(), 4u);
    std::array<uint16_t, 2> half{};
    std::memcpy(half.data(), pixel.data(), sizeof(half));
    EXPECT_EQ(half, (std::array<uint16_t, 2>{glm::packHalf1x16(0.25f), glm::packHalf1x16(-3.5f)}));
}

TEST_F(Compute, AVolumeKnowsItsSliceAndTakesASliceUpload) {
    const GpuTextureHandle_t texture = volume(EGpuTextureUsage::kSampled);
    ASSERT_TRUE(texture.valid()) << graphics->lastError();
    const GpuTextureInfo_t info = graphics->textureInfo(texture);
    EXPECT_EQ(info.type, EGpuTextureType::k3d);
    EXPECT_EQ(info.depth, kDepth);
    EXPECT_EQ(info.layers, 1u);

    std::vector<uint16_t> slice(kPixels * 4, glm::packHalf1x16(2.0f));
    graphics->uploadTexture({.texture = texture, .layer = 0}, std::as_bytes(std::span{slice}));
    std::ranges::fill(slice, glm::packHalf1x16(4.0f));
    graphics->uploadTexture({.texture = texture, .layer = 2}, std::as_bytes(std::span{slice}));
    graphics->copyTexture({.texture = texture, .layer = 2}, {.texture = texture, .layer = 1});
    EXPECT_EQ(texel(texture, 1, 1, 0), glm::vec4(2.0f));
    EXPECT_EQ(texel(texture, 1, 1, 1), glm::vec4(4.0f));
    EXPECT_EQ(texel(texture, 1, 1, 2), glm::vec4(4.0f));
    EXPECT_TRUE(graphics->readTexture({.texture = texture, .layer = kDepth}).empty());  // no such slice
}

TEST_F(Compute, TheCapabilitiesTellWhatCanBeWritten) {
    const GpuCaps_t& caps = graphics->capabilities();
    EXPECT_GE(caps.maxTexture3dSize, 256u);
    for (const EGpuFormat format : {EGpuFormat::kRgba8Unorm, EGpuFormat::kRgba16Float, EGpuFormat::kR32Float, EGpuFormat::kRgba32Float}) {
        EXPECT_TRUE(graphics->supportsStorageWrite(format)) << static_cast<int>(format);
    }
    EXPECT_FALSE(graphics->supportsStorageWrite(EGpuFormat::kUndefined));
    EXPECT_FALSE(graphics->supportsStorageWrite(EGpuFormat::kD32Float));
    EXPECT_FALSE(graphics->supportsStorageWrite(EGpuFormat::kRgba8UnormSrgb));
    EXPECT_TRUE(graphics->supportsFormat(EGpuFormat::kRg16Float, EGpuTextureUsage::kSampled | EGpuTextureUsage::kColorTarget));
    static_assert(bytesPerPixel(EGpuFormat::kRg16Float) == 4);
}

TEST_F(Compute, ATextureThatCannotBeMadeSaysWhy) {
    const auto rejected = [this](const GpuTextureDesc_t& desc, std::string_view part) {
        EXPECT_FALSE(graphics->createTexture(desc, {}).valid());
        expectError(part);
    };
    rejected({.width = 4, .height = 4, .debugName = "deep", .depth = 2}, "k3d");
    rejected({.width = 4, .height = 4, .layers = 2, .type = EGpuTextureType::k3d, .depth = 2}, "layers");
    rejected({.width = 4, .height = 4, .mipLevels = 0, .type = EGpuTextureType::k3d, .depth = 2}, "mip");
    rejected({.width = 4, .height = 4, .type = EGpuTextureType::k3d, .depth = 0}, "depth");
    rejected({.width = 4, .height = 4, .usage = EGpuTextureUsage::kColorTarget, .type = EGpuTextureType::k3d, .depth = 2}, "target");
    rejected({.width = graphics->capabilities().maxTexture3dSize + 1, .height = 4, .type = EGpuTextureType::k3d, .depth = 2}, "maxTexture3dSize");
    rejected({.width = 4, .height = 4, .format = EGpuFormat::kRgba8UnormSrgb, .usage = EGpuTextureUsage::kStorageWrite}, "supportsStorageWrite");
}

TEST_F(Compute, AMisuseRecordsAnErrorAndDispatchesNothing) {
    const GpuTextureHandle_t source = graphics->createTexture({.width = 1, .height = 1, .type = EGpuTextureType::k3d}, std::vector<std::byte>(4));
    const GpuTextureHandle_t motion = image(EGpuFormat::kRgba16Float);
    const GpuBufferHandle_t samples = written(2 * sizeof(glm::vec4));
    const GpuBufferHandle_t readOnly = graphics->createBuffer({.sizeBytes = 32, .usage = EGpuBufferUsage::kStorage, .debugName = "table"}, {});
    const ComputeShader_t compute = pipelineOf(kReadVolume, "compute_volume");
    const ComputeShader_t all = pipelineOf(kWriteAll, "compute_all");
    ASSERT_TRUE(source && motion && samples && readOnly && compute.pipeline && all.pipeline) << graphics->lastError();
    const GpuComputePassDesc_t pass{.textures = {motion}, .buffers = {samples}, .textureCount = 1, .bufferCount = 1};

    graphics->dispatch(1, 1, 1);
    expectError("no compute pass");
    graphics->beginComputePass({.textures = {source}, .textureCount = 1});
    expectError("kStorageWrite");
    graphics->beginComputePass({.buffers = {readOnly}, .bufferCount = 1});
    expectError("kStorageWrite");
    graphics->beginComputePass({.textures = {GpuTextureHandle_t{}}, .textureCount = 1});
    expectError("invalid");
    graphics->beginComputePass({.textures = {motion, motion}, .textureCount = 2});
    expectError("twice");

    graphics->beginComputePass(pass);
    graphics->dispatch(1, 1, 1);
    expectError("no pipeline");
    graphics->bindComputePipeline(all.pipeline);  // writes two textures and two buffers, the pass has one of each
    expectError("compute_all");
    graphics->bindComputePipeline(compute.pipeline);
    graphics->dispatch(1, 1, 1);
    expectError("texture slot 0");
    graphics->bindTexture(EShaderStage::kCompute, 0, motion, nearest);
    graphics->dispatch(1, 1, 1);
    expectError("writes");
    graphics->uploadTexture({.texture = source}, std::vector<std::byte>(4));
    expectError("inside a");
    graphics->beginRenderPass({.colorCount = 1, .colors = {{{.texture = motion}}}});
    expectError("compute pass");
    graphics->endComputePass();
    EXPECT_EQ(graphics->stats().dispatches, 0u);

    EXPECT_FALSE(graphics->createPipeline({.vertexShader = compute.shader, .fragmentShader = compute.shader}).valid());
    expectError("compute shader");
    graphics->destroy(compute.pipeline);
    graphics->beginComputePass(pass);
    graphics->bindComputePipeline(compute.pipeline);  // stale: ignored
    graphics->endComputePass();
    EXPECT_EQ(graphics->stats().computePipelines, 1u);
}

TEST_F(Compute, AMissingBufferOrUniformRecordsAnError) {
    const GpuTextureHandle_t source = graphics->createTexture({.width = 1, .height = 1}, std::vector<std::byte>(4));
    const GpuTextureHandle_t image2d = image(EGpuFormat::kRgba8Unorm);
    const GpuTextureHandle_t image3d = volume(EGpuTextureUsage::kStorageWrite);
    const GpuBufferHandle_t sums = written(kPixels * 4);
    const GpuBufferHandle_t places = written(kPixels * 4);
    const GpuBufferHandle_t table = graphics->createBuffer({.sizeBytes = kPixels * 4, .usage = EGpuBufferUsage::kStorage}, {});
    const ComputeShader_t all = pipelineOf(kWriteAll, "compute_all");
    ASSERT_TRUE(source && image2d && image3d && sums && places && table && all.pipeline) << graphics->lastError();
    graphics->beginComputePass({.textures = {image2d, image3d}, .buffers = {sums, places}, .textureCount = 2, .bufferCount = 2});
    graphics->bindComputePipeline(all.pipeline);
    graphics->bindTexture(EShaderStage::kCompute, 0, source, nearest);
    graphics->bindTexture(EShaderStage::kCompute, 1, source, nearest);
    graphics->bindStorageBuffer(EShaderStage::kCompute, 0, table);
    graphics->dispatch(1, 1, 1);
    expectError("storage buffer slot 1");
    graphics->bindStorageBuffer(EShaderStage::kCompute, 1, table);
    graphics->dispatch(1, 1, 1);
    expectError("uniform slot 0");
    graphics->endComputePass();
    EXPECT_EQ(graphics->stats().dispatches, 0u);
}

}  // namespace
