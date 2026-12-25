#pragma once

// Graphics001 types: the GPU device layer (graphics.dll). Backend-independent; no SDL type appears here.
// Every drawing module (render, materials, lighting, postfx, draw2d, render2d) talks to the GPU only through these.
//
// Conventions:
//   - Depth range 0..1 (GpuCaps_t::depthZeroToOne), texture and framebuffer origin top-left (row 0 is the top row).
//   - Pixel data is tightly packed rows (width * bytesPerPixel(format)), mip 0 first.
//   - Handles are index + generation. generation == 0 is invalid (default-constructed = invalid). A destroyed handle
//     never resolves again: every call that receives one ignores it (records an error where it is a mistake).

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include <glm/vec4.hpp>

namespace zigzag {

class IVars;

template <typename Tag>
struct GpuHandle_t {
    uint32_t index = 0;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    [[nodiscard]] constexpr explicit operator bool() const { return valid(); }
    friend constexpr bool operator==(const GpuHandle_t&, const GpuHandle_t&) = default;
};

struct GpuBufferTag_t;
struct GpuTextureTag_t;
struct GpuSamplerTag_t;
struct GpuShaderTag_t;
struct GpuPipelineTag_t;
struct GpuComputePipelineTag_t;
using GpuBufferHandle_t = GpuHandle_t<GpuBufferTag_t>;
using GpuTextureHandle_t = GpuHandle_t<GpuTextureTag_t>;
using GpuSamplerHandle_t = GpuHandle_t<GpuSamplerTag_t>;
using GpuShaderHandle_t = GpuHandle_t<GpuShaderTag_t>;
using GpuPipelineHandle_t = GpuHandle_t<GpuPipelineTag_t>;
using GpuComputePipelineHandle_t = GpuHandle_t<GpuComputePipelineTag_t>;

inline constexpr uint32_t kGpuMaxColorTargets = 4;
inline constexpr uint32_t kGpuMaxVertexBuffers = 4;
inline constexpr uint32_t kGpuMaxVertexAttributes = 16;
inline constexpr uint32_t kGpuMaxUniformSlots = 4;      // per stage
inline constexpr uint32_t kGpuMaxTextureSlots = 16;     // per stage (texture + sampler pairs)
inline constexpr uint32_t kGpuMaxStorageSlots = 8;      // per stage (read-only storage buffers)
inline constexpr uint32_t kGpuMaxUniformBytes = 16384;  // per slot and draw
inline constexpr uint32_t kGpuMaxWriteTextures = 4;     // per compute pass
inline constexpr uint32_t kGpuMaxWriteBuffers = 4;      // per compute pass

// ---------------------------------------------------------------------------
// Backend
// ---------------------------------------------------------------------------
enum class EGraphicsBackend : uint8_t {
    kAuto,    // the platform's default (macOS: Metal, Windows and Linux: Vulkan)
    kMetal,
    kVulkan,
    kD3D12,
};

// The bytecode a backend accepts in GpuShaderDesc_t::code (GpuCaps_t::shaderFormat).
enum class EGpuShaderFormat : uint8_t {
    kSpirv,  // Vulkan
    kMsl,    // Metal Shading Language source text (UTF-8, not null-terminated)
    kDxil,   // D3D12
};

// ---------------------------------------------------------------------------
// Formats
// ---------------------------------------------------------------------------
enum class EGpuFormat : uint8_t {
    kUndefined,
    kR8Unorm,
    kRg8Unorm,
    kRgba8Unorm,
    kRgba8UnormSrgb,
    kBgra8Unorm,
    kBgra8UnormSrgb,
    kRgb10A2Unorm,
    kR16Float,
    kRgba16Float,
    kR32Float,
    kRgba32Float,
    kD16Unorm,
    kD32Float,
    kRg16Float,
};

[[nodiscard]] constexpr bool isDepthFormat(EGpuFormat format) {
    return format == EGpuFormat::kD16Unorm || format == EGpuFormat::kD32Float;
}

[[nodiscard]] constexpr bool isSrgbFormat(EGpuFormat format) {
    return format == EGpuFormat::kRgba8UnormSrgb || format == EGpuFormat::kBgra8UnormSrgb;
}

[[nodiscard]] constexpr uint32_t bytesPerPixel(EGpuFormat format) {
    switch (format) {
        case EGpuFormat::kUndefined: return 0;
        case EGpuFormat::kR8Unorm: return 1;
        case EGpuFormat::kRg8Unorm:
        case EGpuFormat::kR16Float:
        case EGpuFormat::kD16Unorm: return 2;
        case EGpuFormat::kRgba16Float: return 8;
        case EGpuFormat::kRgba32Float: return 16;
        default: return 4;
    }
}

enum class EGpuVertexFormat : uint8_t {
    kFloat,
    kFloat2,
    kFloat3,
    kFloat4,
    kUByte4,      // 4 bytes -> uint4 (joint indices)
    kUByte4Norm,  // 4 bytes -> float4 0..1 (colours, weights)
    kUInt,
};

[[nodiscard]] constexpr uint32_t vertexFormatSize(EGpuVertexFormat format) {
    switch (format) {
        case EGpuVertexFormat::kFloat: return 4;
        case EGpuVertexFormat::kFloat2: return 8;
        case EGpuVertexFormat::kFloat3: return 12;
        case EGpuVertexFormat::kFloat4: return 16;
        case EGpuVertexFormat::kUByte4: return 4;
        case EGpuVertexFormat::kUByte4Norm: return 4;
        case EGpuVertexFormat::kUInt: return 4;
    }
    return 0;
}

enum class EGpuIndexType : uint8_t { kUint16, kUint32 };

// ---------------------------------------------------------------------------
// Usage flags
// ---------------------------------------------------------------------------
enum class EGpuBufferUsage : uint8_t {
    kVertex = 1,
    kIndex = 2,
    kStorage = 4,  // read-only storage buffer in any shader stage (bindStorageBuffer)
    kStorageWrite = 8,  // written by compute shaders (GpuComputePassDesc_t::buffers)
};

// Uniform data has no buffer: it is pushed per draw with IGraphics::setUniformBytes.
[[nodiscard]] constexpr EGpuBufferUsage operator|(EGpuBufferUsage a, EGpuBufferUsage b) {
    return static_cast<EGpuBufferUsage>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

[[nodiscard]] constexpr bool hasFlag(EGpuBufferUsage value, EGpuBufferUsage flag) {
    return (static_cast<uint8_t>(value) & static_cast<uint8_t>(flag)) != 0;
}

enum class EGpuTextureUsage : uint8_t {
    kSampled = 1,
    kColorTarget = 2,
    kDepthTarget = 4,
    kStorageWrite = 8,  // written by compute shaders (GpuComputePassDesc_t::textures); ask supportsStorageWrite(format)
};

[[nodiscard]] constexpr EGpuTextureUsage operator|(EGpuTextureUsage a, EGpuTextureUsage b) {
    return static_cast<EGpuTextureUsage>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

[[nodiscard]] constexpr bool hasFlag(EGpuTextureUsage value, EGpuTextureUsage flag) {
    return (static_cast<uint8_t>(value) & static_cast<uint8_t>(flag)) != 0;
}

// ---------------------------------------------------------------------------
// States
// ---------------------------------------------------------------------------
enum class EShaderStage : uint8_t { kVertex, kFragment, kCompute };
// kAuto: a 2D texture, or a 2D array when layers > 1. k3d: a volume, GpuTextureDesc_t::depth slices deep.
enum class EGpuTextureType : uint8_t { kAuto, k3d };
enum class EGpuFilter : uint8_t { kNearest, kLinear };
enum class EGpuAddressMode : uint8_t { kRepeat, kClamp, kMirror };
enum class EGpuTopology : uint8_t { kTriangleList, kTriangleStrip, kLineList, kLineStrip, kPointList };
enum class EGpuCullMode : uint8_t { kNone, kBack, kFront };
enum class EGpuCompare : uint8_t { kNever, kLess, kEqual, kLessEqual, kGreater, kNotEqual, kGreaterEqual, kAlways };
enum class EGpuLoadOp : uint8_t { kLoad, kClear, kDontCare };
enum class EGpuStoreOp : uint8_t { kStore, kDontCare };

// Colour blending of one target. src = shader output, dst = target.
enum class EGpuBlend : uint8_t {
    kNone,           // dst = src
    kAlpha,          // dst = src.rgb * src.a + dst.rgb * (1 - src.a)
    kPremultiplied,  // dst = src.rgb + dst.rgb * (1 - src.a)   (src already multiplied by its alpha)
    kAdditive,       // dst = src.rgb * src.a + dst.rgb
    kMultiply,       // dst = src.rgb * dst.rgb
};

// kPreserve: old contents are kept. kDiscard: the whole old contents may be thrown away (dynamic data rewritten
// every frame; if the GPU still reads the old copy, the backend renames the buffer instead of waiting).
enum class EGpuUpdateMode : uint8_t { kPreserve, kDiscard };

// ---------------------------------------------------------------------------
// Device
// ---------------------------------------------------------------------------
struct GraphicsDesc_t {
    // The window to present to: IPlatform::nativeWindow(). nullptr: an off-screen device without a swapchain
    // (beginFrame returns nothing; draw into render targets and submit() / readTexture()).
    void* window = nullptr;
    EGraphicsBackend backend = EGraphicsBackend::kAuto;
    bool vsync = true;
    bool debugLayer = false;  // backend validation layer (slow)
    IVars* vars = nullptr;    // graphics_gpu_times (bool, off): see IGraphics::gpuTimes(). Must outlive the device
};

struct GpuCaps_t {
    EGraphicsBackend backend = EGraphicsBackend::kAuto;  // the one actually running, never kAuto after initialize
    const char* backendName = "";                        // "SDL_GPU/Metal", "SDL_GPU/Vulkan", "SDL_GPU/D3D12"
    EGpuShaderFormat shaderFormat = EGpuShaderFormat::kSpirv;
    EGpuFormat swapchainFormat = EGpuFormat::kUndefined;  // kUndefined for an off-screen device
    EGpuFormat depthFormat = EGpuFormat::kD32Float;       // the depth format to use for depth targets
    uint32_t maxTextureSize = 0;
    uint32_t maxColorTargets = kGpuMaxColorTargets;
    uint32_t maxUniformBytes = kGpuMaxUniformBytes;
    uint32_t maxTextureSlots = kGpuMaxTextureSlots;
    bool depthZeroToOne = true;
    bool storageBuffers = true;
    bool textureArrays = true;
    bool compute = false;           // compute passes, storage writes; false: createShader(kCompute) and the rest fail
    uint32_t maxTexture3dSize = 0;  // width, height and depth of a k3d texture; 0: no 3D textures
};

// drawCalls .. uploadedBytes: counted since the last beginFrame (reset there). The rest: objects alive now.
struct GpuStats_t {
    uint32_t drawCalls = 0;
    uint32_t renderPasses = 0;
    uint32_t pipelineBinds = 0;
    uint64_t uploadedBytes = 0;
    uint32_t buffers = 0;
    uint32_t textures = 0;
    uint32_t samplers = 0;
    uint32_t shaders = 0;
    uint32_t pipelines = 0;
    uint32_t pendingDestroys = 0;  // destroyed, waiting for the commands that may use them to be submitted
    uint32_t computePasses = 0;    // since the last beginFrame, like drawCalls
    uint32_t dispatches = 0;       // since the last beginFrame, like drawCalls
    uint32_t computePipelines = 0;  // alive now
    uint32_t commandBuffers = 0;    // sent since the last beginFrame: endFrame, submit, a read back and a create* with data send one each
};

enum class EGpuPassKind : uint8_t {
    kRender,
    kCompute,
    kCopy,  // the uploads, copies, blits and mips recorded since the pass before, as one entry without a name
};

// One pass as measured with graphics_gpu_times 1.
struct GpuPassTime_t {
    std::string name;  // debugName of the pass
    EGpuPassKind kind = EGpuPassKind::kRender;
    float upperBoundMs = 0.0f;  // from sending the pass alone to an idle GPU until the CPU sees it done
};

// ---------------------------------------------------------------------------
// Resource descriptions
// ---------------------------------------------------------------------------
struct GpuBufferDesc_t {
    uint32_t sizeBytes = 0;
    EGpuBufferUsage usage = EGpuBufferUsage::kVertex;
    const char* debugName = "";
};

struct GpuTextureDesc_t {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t layers = 1;     // > 1: a 2D array texture
    uint32_t mipLevels = 1;  // 0: the full chain down to 1x1
    EGpuFormat format = EGpuFormat::kRgba8Unorm;
    EGpuTextureUsage usage = EGpuTextureUsage::kSampled;
    bool generateMips = false;  // after the initial pixels are uploaded, mips 1.. are generated from mip 0
    const char* debugName = "";
    // k3d: one mip, one layer, colour formats, usage kSampled and kStorageWrite. The initial pixels hold every slice.
    EGpuTextureType type = EGpuTextureType::kAuto;
    uint32_t depth = 1;  // k3d only: the number of slices
};

// What a texture handle is (all zero for an invalid or destroyed handle).
struct GpuTextureInfo_t {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t layers = 0;
    uint32_t mipLevels = 0;
    EGpuFormat format = EGpuFormat::kUndefined;
    EGpuTextureType type = EGpuTextureType::kAuto;
    uint32_t depth = 0;  // slices of a k3d texture, 1 for every other texture
};

struct GpuSamplerDesc_t {
    EGpuFilter minFilter = EGpuFilter::kLinear;
    EGpuFilter magFilter = EGpuFilter::kLinear;
    EGpuFilter mipFilter = EGpuFilter::kLinear;
    EGpuAddressMode addressU = EGpuAddressMode::kClamp;
    EGpuAddressMode addressV = EGpuAddressMode::kClamp;
    EGpuAddressMode addressW = EGpuAddressMode::kClamp;
    float maxAnisotropy = 1.0f;  // > 1: anisotropic filtering
    bool compare = false;        // depth comparison sampler (shadow maps)
    EGpuCompare compareOp = EGpuCompare::kLessEqual;
    const char* debugName = "";
};

// The counts are the resources the shader declares (from the shader's reflection). Slots are numbered 0.. per kind.
// gpuShaderDescOf() in gpu_shader.hpp fills them.
struct GpuShaderDesc_t {
    EShaderStage stage = EShaderStage::kVertex;
    EGpuShaderFormat format = EGpuShaderFormat::kSpirv;
    std::span<const std::byte> code;  // copied by createShader
    const char* entryPoint = "main";
    uint32_t uniformBufferCount = 0;
    uint32_t samplerCount = 0;
    uint32_t storageBufferCount = 0;  // read-only ones
    const char* debugName = "";
    // Compute shaders only.
    uint32_t writeTextureCount = 0;
    uint32_t writeBufferCount = 0;
    std::array<uint32_t, 3> threadCount{};  // [numthreads(x, y, z)]
};

struct GpuVertexBufferLayout_t {
    uint32_t stride = 0;
    bool perInstance = false;  // advances once per instance instead of once per vertex
};

struct GpuVertexAttribute_t {
    uint32_t location = 0;
    uint32_t buffer = 0;  // index into GpuVertexLayout_t::buffers (= the bindVertexBuffer slot)
    EGpuVertexFormat format = EGpuVertexFormat::kFloat3;
    uint32_t offset = 0;
};

// bufferCount == 0: no vertex input (a fullscreen triangle generated from the vertex index).
struct GpuVertexLayout_t {
    uint32_t bufferCount = 0;
    std::array<GpuVertexBufferLayout_t, kGpuMaxVertexBuffers> buffers{};
    uint32_t attributeCount = 0;
    std::array<GpuVertexAttribute_t, kGpuMaxVertexAttributes> attributes{};
};

struct GpuDepthState_t {
    bool test = false;
    bool write = false;
    EGpuCompare compare = EGpuCompare::kLess;
};

struct GpuColorTargetDesc_t {
    EGpuFormat format = EGpuFormat::kUndefined;
    EGpuBlend blend = EGpuBlend::kNone;
};

// The target formats must match the render pass the pipeline is used in.
struct GpuPipelineDesc_t {
    GpuShaderHandle_t vertexShader;
    GpuShaderHandle_t fragmentShader;
    GpuVertexLayout_t vertexLayout;
    EGpuTopology topology = EGpuTopology::kTriangleList;
    EGpuCullMode cull = EGpuCullMode::kNone;
    bool frontCounterClockwise = true;
    bool wireframe = false;
    GpuDepthState_t depth;
    uint32_t colorTargetCount = 0;
    std::array<GpuColorTargetDesc_t, kGpuMaxColorTargets> colorTargets{};
    EGpuFormat depthFormat = EGpuFormat::kUndefined;  // kUndefined: no depth target
    float depthBiasConstant = 0.0f;                   // shadow maps; both 0: no bias
    float depthBiasSlope = 0.0f;
    float depthBiasClamp = 0.0f;
    const char* debugName = "";
};

// The shader may be destroyed afterwards.
struct GpuComputePipelineDesc_t {
    GpuShaderHandle_t shader;  // stage kCompute
    const char* debugName = "";
};

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
struct GpuColorTarget_t {
    GpuTextureHandle_t texture;
    uint32_t mip = 0;
    uint32_t layer = 0;
    EGpuLoadOp load = EGpuLoadOp::kClear;
    EGpuStoreOp store = EGpuStoreOp::kStore;
    glm::vec4 clearColor{0.0f, 0.0f, 0.0f, 1.0f};
};

struct GpuDepthTarget_t {
    GpuTextureHandle_t texture;  // invalid: no depth target
    EGpuLoadOp load = EGpuLoadOp::kClear;
    EGpuStoreOp store = EGpuStoreOp::kDontCare;
    float clearDepth = 1.0f;
};

struct GpuRenderPassDesc_t {
    uint32_t colorCount = 0;
    std::array<GpuColorTarget_t, kGpuMaxColorTargets> colors{};
    GpuDepthTarget_t depth;
    const char* debugName = "";  // non-empty: the pass is wrapped in a debug group of that name
};

// Everything the pass writes, in the order of the registers: the textures are u0.. of space1, the buffers follow them.
// A texture is written at mip 0, layer 0 (every slice of a k3d texture). What a pass writes can be read only after it:
// two dispatches where the second needs the result of the first are two passes.
struct GpuComputePassDesc_t {
    std::array<GpuTextureHandle_t, kGpuMaxWriteTextures> textures{};  // EGpuTextureUsage::kStorageWrite
    std::array<GpuBufferHandle_t, kGpuMaxWriteBuffers> buffers{};     // EGpuBufferUsage::kStorageWrite
    uint32_t textureCount = 0;
    uint32_t bufferCount = 0;
    const char* debugName = "";  // non-empty: the pass is wrapped in a debug group of that name
};

struct GpuViewport_t {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    float minDepth = 0.0f;
    float maxDepth = 1.0f;
};

struct GpuScissor_t {
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

// A rectangle of one mip level of one layer (of one slice for a k3d texture). width == 0 or height == 0: the whole mip level (x, y ignored).
struct GpuTextureRegion_t {
    GpuTextureHandle_t texture;
    uint32_t mip = 0;
    uint32_t layer = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

// The swapchain image of this frame, from beginFrame. target is valid only until endFrame.
struct GpuFrame_t {
    GpuTextureHandle_t target;
    uint32_t width = 0;
    uint32_t height = 0;
    EGpuFormat format = EGpuFormat::kUndefined;
};

}  // namespace zigzag
