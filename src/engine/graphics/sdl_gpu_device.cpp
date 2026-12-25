#include "engine/graphics/sdl_gpu_device.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_profiler.hpp"
#include "engine/interface/i_vars.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <string_view>
#include <utility>

namespace zigzag {
namespace {

constexpr char kVarGpuTimes[] = "graphics_gpu_times";

// ---------------------------------------------------------------------------
// Conversions
// ---------------------------------------------------------------------------

SDL_GPUTextureFormat toSdl(EGpuFormat format) {
    switch (format) {
        case EGpuFormat::kR8Unorm: return SDL_GPU_TEXTUREFORMAT_R8_UNORM;
        case EGpuFormat::kRg8Unorm: return SDL_GPU_TEXTUREFORMAT_R8G8_UNORM;
        case EGpuFormat::kRgba8Unorm: return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        case EGpuFormat::kRgba8UnormSrgb: return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB;
        case EGpuFormat::kBgra8Unorm: return SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
        case EGpuFormat::kBgra8UnormSrgb: return SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
        case EGpuFormat::kRgb10A2Unorm: return SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM;
        case EGpuFormat::kR16Float: return SDL_GPU_TEXTUREFORMAT_R16_FLOAT;
        case EGpuFormat::kRgba16Float: return SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
        case EGpuFormat::kR32Float: return SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
        case EGpuFormat::kRgba32Float: return SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT;
        case EGpuFormat::kD16Unorm: return SDL_GPU_TEXTUREFORMAT_D16_UNORM;
        case EGpuFormat::kD32Float: return SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
        case EGpuFormat::kRg16Float: return SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT;
        case EGpuFormat::kUndefined: break;
    }
    return SDL_GPU_TEXTUREFORMAT_INVALID;
}

EGpuFormat fromSdl(SDL_GPUTextureFormat format) {
    switch (format) {
        case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM: return EGpuFormat::kRgba8Unorm;
        case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB: return EGpuFormat::kRgba8UnormSrgb;
        case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM: return EGpuFormat::kBgra8Unorm;
        case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB: return EGpuFormat::kBgra8UnormSrgb;
        case SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM: return EGpuFormat::kRgb10A2Unorm;
        case SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT: return EGpuFormat::kRgba16Float;
        default: return EGpuFormat::kUndefined;
    }
}

SDL_GPUTextureUsageFlags toSdl(EGpuTextureUsage usage) {
    SDL_GPUTextureUsageFlags flags = 0;
    if (hasFlag(usage, EGpuTextureUsage::kSampled)) flags |= SDL_GPU_TEXTUREUSAGE_SAMPLER;
    if (hasFlag(usage, EGpuTextureUsage::kColorTarget)) flags |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    if (hasFlag(usage, EGpuTextureUsage::kDepthTarget)) flags |= SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    if (hasFlag(usage, EGpuTextureUsage::kStorageWrite)) flags |= SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE;
    return flags;
}

SDL_GPUShaderFormat toSdl(EGpuShaderFormat format) {
    switch (format) {
        case EGpuShaderFormat::kSpirv: return SDL_GPU_SHADERFORMAT_SPIRV;
        case EGpuShaderFormat::kMsl: return SDL_GPU_SHADERFORMAT_MSL;
        case EGpuShaderFormat::kDxil: return SDL_GPU_SHADERFORMAT_DXIL;
    }
    return SDL_GPU_SHADERFORMAT_INVALID;
}

SDL_GPUShaderStage toSdl(EShaderStage stage) {
    return stage == EShaderStage::kVertex ? SDL_GPU_SHADERSTAGE_VERTEX : SDL_GPU_SHADERSTAGE_FRAGMENT;
}

SDL_GPUFilter toSdl(EGpuFilter filter) {
    return filter == EGpuFilter::kNearest ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
}

SDL_GPUSamplerMipmapMode toSdlMip(EGpuFilter filter) {
    return filter == EGpuFilter::kNearest ? SDL_GPU_SAMPLERMIPMAPMODE_NEAREST : SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
}

SDL_GPUSamplerAddressMode toSdl(EGpuAddressMode mode) {
    switch (mode) {
        case EGpuAddressMode::kRepeat: return SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        case EGpuAddressMode::kClamp: return SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        case EGpuAddressMode::kMirror: return SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT;
    }
    return SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
}

SDL_GPUVertexElementFormat toSdl(EGpuVertexFormat format) {
    switch (format) {
        case EGpuVertexFormat::kFloat: return SDL_GPU_VERTEXELEMENTFORMAT_FLOAT;
        case EGpuVertexFormat::kFloat2: return SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
        case EGpuVertexFormat::kFloat3: return SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
        case EGpuVertexFormat::kFloat4: return SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4;
        case EGpuVertexFormat::kUByte4: return SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4;
        case EGpuVertexFormat::kUByte4Norm: return SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM;
        case EGpuVertexFormat::kUInt: return SDL_GPU_VERTEXELEMENTFORMAT_UINT;
    }
    return SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
}

SDL_GPUCompareOp toSdl(EGpuCompare compare) {
    switch (compare) {
        case EGpuCompare::kNever: return SDL_GPU_COMPAREOP_NEVER;
        case EGpuCompare::kLess: return SDL_GPU_COMPAREOP_LESS;
        case EGpuCompare::kEqual: return SDL_GPU_COMPAREOP_EQUAL;
        case EGpuCompare::kLessEqual: return SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        case EGpuCompare::kGreater: return SDL_GPU_COMPAREOP_GREATER;
        case EGpuCompare::kNotEqual: return SDL_GPU_COMPAREOP_NOT_EQUAL;
        case EGpuCompare::kGreaterEqual: return SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
        case EGpuCompare::kAlways: return SDL_GPU_COMPAREOP_ALWAYS;
    }
    return SDL_GPU_COMPAREOP_LESS;
}

SDL_GPUCullMode toSdl(EGpuCullMode cull) {
    switch (cull) {
        case EGpuCullMode::kNone: return SDL_GPU_CULLMODE_NONE;
        case EGpuCullMode::kBack: return SDL_GPU_CULLMODE_BACK;
        case EGpuCullMode::kFront: return SDL_GPU_CULLMODE_FRONT;
    }
    return SDL_GPU_CULLMODE_NONE;
}

SDL_GPUPrimitiveType toSdl(EGpuTopology topology) {
    switch (topology) {
        case EGpuTopology::kTriangleList: return SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        case EGpuTopology::kTriangleStrip: return SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
        case EGpuTopology::kLineList: return SDL_GPU_PRIMITIVETYPE_LINELIST;
        case EGpuTopology::kLineStrip: return SDL_GPU_PRIMITIVETYPE_LINESTRIP;
        case EGpuTopology::kPointList: return SDL_GPU_PRIMITIVETYPE_POINTLIST;
    }
    return SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
}

SDL_GPULoadOp toSdl(EGpuLoadOp op) {
    switch (op) {
        case EGpuLoadOp::kLoad: return SDL_GPU_LOADOP_LOAD;
        case EGpuLoadOp::kClear: return SDL_GPU_LOADOP_CLEAR;
        case EGpuLoadOp::kDontCare: return SDL_GPU_LOADOP_DONT_CARE;
    }
    return SDL_GPU_LOADOP_CLEAR;
}

SDL_GPUStoreOp toSdl(EGpuStoreOp op) {
    return op == EGpuStoreOp::kStore ? SDL_GPU_STOREOP_STORE : SDL_GPU_STOREOP_DONT_CARE;
}

SDL_GPUColorTargetBlendState makeBlendState(EGpuBlend blend) {
    SDL_GPUColorTargetBlendState state{};
    if (blend == EGpuBlend::kNone) {
        return state;
    }
    state.enable_blend = true;
    state.color_blend_op = SDL_GPU_BLENDOP_ADD;
    state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    switch (blend) {
        case EGpuBlend::kAlpha:
            state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case EGpuBlend::kPremultiplied:
            state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case EGpuBlend::kAdditive:
            state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            break;
        case EGpuBlend::kMultiply:
            state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
            state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            break;
        case EGpuBlend::kNone: break;
    }
    return state;
}

// ---------------------------------------------------------------------------
// Backend selection
// ---------------------------------------------------------------------------

struct BackendChoice_t {
    SDL_GPUShaderFormat formats = 0;
    const char* driver = nullptr;  // nullptr: SDL picks the platform's best
};

BackendChoice_t chooseBackend(EGraphicsBackend backend) {
    switch (backend) {
        case EGraphicsBackend::kMetal: return {.formats = SDL_GPU_SHADERFORMAT_MSL, .driver = "metal"};
        case EGraphicsBackend::kVulkan: return {.formats = SDL_GPU_SHADERFORMAT_SPIRV, .driver = "vulkan"};
        case EGraphicsBackend::kD3D12: return {.formats = SDL_GPU_SHADERFORMAT_DXIL, .driver = "direct3d12"};
        case EGraphicsBackend::kAuto: break;
    }
    // Without DXIL, which shadercompiler.dll cannot make: SDL would pick D3D12 on Windows, where nothing could be drawn.
    return {.formats = SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL, .driver = nullptr};
}

// Fills backend, name and shader format from the driver SDL actually created.
void describeDriver(const char* driver, GpuCaps_t& caps, std::string& name) {
    const std::string_view view = driver != nullptr ? driver : "";
    if (view == "metal") {
        caps.backend = EGraphicsBackend::kMetal;
        caps.shaderFormat = EGpuShaderFormat::kMsl;
        name = "SDL_GPU/Metal";
    } else if (view == "direct3d12") {
        caps.backend = EGraphicsBackend::kD3D12;
        caps.shaderFormat = EGpuShaderFormat::kDxil;
        name = "SDL_GPU/D3D12";
    } else {
        caps.backend = EGraphicsBackend::kVulkan;
        caps.shaderFormat = EGpuShaderFormat::kSpirv;
        name = "SDL_GPU/Vulkan";
    }
    caps.backendName = name.c_str();
}

constexpr uint32_t kMaxTexture3dSize = 2048;  // SDL_GPU's limit for every backend

// Where slice or layer `index` is, for SDL calls that name both. A 3D texture has one layer and depth planes.
struct SlicePlace_t {
    Uint32 layer = 0;
    Uint32 z = 0;
};

SlicePlace_t placeOf(EGpuTextureType type, uint32_t index) {
    return type == EGpuTextureType::k3d ? SlicePlace_t{.z = index} : SlicePlace_t{.layer = index};
}

uint32_t mipCount(uint32_t width, uint32_t height) {
    return static_cast<uint32_t>(std::bit_width(std::max(width, height)));
}

// Properties carrying a debug name for SDL_Create*; 0 when there is no name. Destroy with SDL_DestroyProperties.
SDL_PropertiesID nameProperties(const char* key, const char* name) {
    if (name == nullptr || name[0] == '\0') {
        return 0;
    }
    const SDL_PropertiesID properties = SDL_CreateProperties();
    SDL_SetStringProperty(properties, key, name);
    return properties;
}

void destroyProperties(SDL_PropertiesID properties) {
    if (properties != 0) {
        SDL_DestroyProperties(properties);
    }
}

// Copies data into a new CPU-visible upload transfer buffer. The caller releases it (SDL keeps it alive until the
// commands that use it are done).
SDL_GPUTransferBuffer* makeUploadTransfer(SDL_GPUDevice* device, std::span<const std::byte> data) {
    const SDL_GPUTransferBufferCreateInfo info{.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = static_cast<Uint32>(data.size())};
    SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device, &info);
    if (transfer == nullptr) {
        return nullptr;
    }
    void* mapped = SDL_MapGPUTransferBuffer(device, transfer, false);
    if (mapped == nullptr) {
        SDL_ReleaseGPUTransferBuffer(device, transfer);
        return nullptr;
    }
    std::memcpy(mapped, data.data(), data.size());
    SDL_UnmapGPUTransferBuffer(device, transfer);
    return transfer;
}

bool recordBufferUpload(SDL_GPUDevice* device, SDL_GPUCommandBuffer* commands, SDL_GPUBuffer* destination, uint32_t offsetBytes,
                        std::span<const std::byte> data, bool cycle) {
    SDL_GPUTransferBuffer* transfer = makeUploadTransfer(device, data);
    if (transfer == nullptr) {
        return false;
    }
    SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(commands);
    const SDL_GPUTransferBufferLocation source{.transfer_buffer = transfer, .offset = 0};
    const SDL_GPUBufferRegion region{.buffer = destination, .offset = offsetBytes, .size = static_cast<Uint32>(data.size())};
    SDL_UploadToGPUBuffer(pass, &source, &region, cycle);
    SDL_EndGPUCopyPass(pass);
    SDL_ReleaseGPUTransferBuffer(device, transfer);
    return true;
}

bool recordTextureUpload(SDL_GPUDevice* device, SDL_GPUCommandBuffer* commands, SDL_GPUTexture* destination, EGpuTextureType type,
                         const GpuTextureRegion_t& region, std::span<const std::byte> pixels) {
    SDL_GPUTransferBuffer* transfer = makeUploadTransfer(device, pixels);
    if (transfer == nullptr) {
        return false;
    }
    SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(commands);
    const SDL_GPUTextureTransferInfo source{.transfer_buffer = transfer, .offset = 0, .pixels_per_row = region.width, .rows_per_layer = region.height};
    const SlicePlace_t place = placeOf(type, region.layer);
    const SDL_GPUTextureRegion target{.texture = destination,
                                      .mip_level = region.mip,
                                      .layer = place.layer,
                                      .x = region.x,
                                      .y = region.y,
                                      .z = place.z,
                                      .w = region.width,
                                      .h = region.height,
                                      .d = 1};
    SDL_UploadToGPUTexture(pass, &source, &target, false);
    SDL_EndGPUCopyPass(pass);
    SDL_ReleaseGPUTransferBuffer(device, transfer);
    return true;
}

// Submits the command buffer and waits for it; then copies `size` bytes out of the download transfer buffer.
std::vector<std::byte> finishDownload(SDL_GPUDevice* device, SDL_GPUCommandBuffer* commands, SDL_GPUTransferBuffer* transfer, size_t size) {
    std::vector<std::byte> result;
    SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
    if (fence != nullptr && SDL_WaitForGPUFences(device, true, &fence, 1)) {
        if (const void* mapped = SDL_MapGPUTransferBuffer(device, transfer, false)) {
            result.resize(size);
            std::memcpy(result.data(), mapped, size);
            SDL_UnmapGPUTransferBuffer(device, transfer);
        }
    }
    if (fence != nullptr) {
        SDL_ReleaseGPUFence(device, fence);
    }
    SDL_ReleaseGPUTransferBuffer(device, transfer);
    return result;
}

// The rules of 3D textures. nullptr: the description is fine.
const char* whyNotTexture(const GpuTextureDesc_t& desc, uint32_t maxSize3d) {
    if (desc.type != EGpuTextureType::k3d) {
        return desc.depth > 1 ? "depth is for 3D textures only: set type = EGpuTextureType::k3d" : nullptr;
    }
    if (maxSize3d == 0) return "this device has no 3D textures (GpuCaps_t::maxTexture3dSize)";
    if (desc.depth == 0) return "a 3D texture needs a depth of at least 1";
    if (std::max({desc.width, desc.height, desc.depth}) > maxSize3d) return "larger than GpuCaps_t::maxTexture3dSize";
    if (desc.layers > 1) return "a 3D texture has no layers: use depth";
    if (desc.mipLevels != 1) return "a 3D texture has one mip level";
    if (hasFlag(desc.usage, EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kDepthTarget)) return "a 3D texture cannot be a render target";
    if (isDepthFormat(desc.format)) return "a 3D texture cannot have a depth format";
    return nullptr;
}

SDL_GPUTransferBuffer* makeDownloadTransfer(SDL_GPUDevice* device, size_t size) {
    const SDL_GPUTransferBufferCreateInfo info{.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = static_cast<Uint32>(size)};
    return SDL_CreateGPUTransferBuffer(device, &info);
}

}  // namespace

// ===========================================================================
// lifecycle
// ===========================================================================

CSdlGpuDevice::~CSdlGpuDevice() {
    shutdown();
}

void CSdlGpuDevice::fail(std::string message) {
    m_lastError = std::move(message);
    ZIGZAG_LOG_ERROR("graphics", "{}", m_lastError);
}

bool CSdlGpuDevice::initialize(const GraphicsDesc_t& desc) {
    if (m_device != nullptr) {
        fail("graphics is already initialized");
        return false;
    }
    // SDL_GPU needs SDL's video subsystem. With a window platform.dll has started it; an off-screen device (tools,
    // tests, a server that bakes pictures) may be the first user. SDL counts these calls, so this never disturbs
    // the platform's own start and stop.
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        fail(std::string{"SDL video could not be started: "} + SDL_GetError());
        return false;
    }
    const BackendChoice_t choice = chooseBackend(desc.backend);
    m_device = SDL_CreateGPUDevice(choice.formats, desc.debugLayer, choice.driver);
    if (m_device == nullptr) {
        fail(std::string{"SDL_CreateGPUDevice failed: "} + SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return false;
    }

    m_caps = {};
    describeDriver(SDL_GetGPUDeviceDriver(m_device), m_caps, m_backendName);
    m_caps.maxTextureSize = 8192;  // the lowest limit of the SDL_GPU backends
    m_caps.depthFormat = supportsFormat(EGpuFormat::kD32Float, EGpuTextureUsage::kDepthTarget | EGpuTextureUsage::kSampled)
                             ? EGpuFormat::kD32Float
                             : EGpuFormat::kD16Unorm;
    m_caps.compute = supportsStorageWrite(EGpuFormat::kRgba8Unorm);  // SDL promises it for every device it creates
    const bool has3d = SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTURETYPE_3D, SDL_GPU_TEXTUREUSAGE_SAMPLER);
    m_caps.maxTexture3dSize = has3d ? kMaxTexture3dSize : 0;

    if (desc.window != nullptr) {
        m_window = static_cast<SDL_Window*>(desc.window);
        if (!SDL_ClaimWindowForGPUDevice(m_device, m_window)) {
            fail(std::string{"could not attach the window to the GPU: "} + SDL_GetError());
            m_window = nullptr;
            shutdown();
            return false;
        }
        if (!applyPresentMode(desc.vsync)) {
            const std::string error = m_lastError;
            shutdown();
            fail(error);
            return false;
        }
        m_caps.swapchainFormat = fromSdl(SDL_GetGPUSwapchainTextureFormat(m_device, m_window));
    }
    bindVars(desc.vars);
    m_lastError.clear();
    ZIGZAG_LOG_INFO("graphics", "{} ({})", m_backendName, m_window != nullptr ? "window" : "off-screen");
    return true;
}

bool CSdlGpuDevice::applyPresentMode(bool vsync) {
    SDL_GPUPresentMode mode = SDL_GPU_PRESENTMODE_VSYNC;
    if (!vsync) {
        if (SDL_WindowSupportsGPUPresentMode(m_device, m_window, SDL_GPU_PRESENTMODE_IMMEDIATE)) {
            mode = SDL_GPU_PRESENTMODE_IMMEDIATE;
        } else if (SDL_WindowSupportsGPUPresentMode(m_device, m_window, SDL_GPU_PRESENTMODE_MAILBOX)) {
            mode = SDL_GPU_PRESENTMODE_MAILBOX;
        }
    }
    if (!SDL_SetGPUSwapchainParameters(m_device, m_window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode)) {
        fail(std::string{"could not set swapchain parameters: "} + SDL_GetError());
        return false;
    }
    return true;
}

void CSdlGpuDevice::setVsync(bool enabled) {
    if (m_device != nullptr && m_window != nullptr) {
        (void)applyPresentMode(enabled);
    }
}

void CSdlGpuDevice::resize(uint32_t width, uint32_t height) {
    // SDL_GPU resizes the swapchain itself when it is acquired; nothing to rebuild here.
    (void)width;
    (void)height;
}

void CSdlGpuDevice::shutdown() {
    if (m_device == nullptr) {
        return;
    }
    submitCommands();
    if (m_presentCommands != nullptr) {
        present();
    }
    bindVars(nullptr);
    SDL_WaitForGPUIdle(m_device);
    releasePending();
    m_computePipelines.drain([this](SdlComputePipeline_t& item) { SDL_ReleaseGPUComputePipeline(m_device, item.pipeline); });
    m_pipelines.drain([this](SdlPipeline_t& item) { SDL_ReleaseGPUGraphicsPipeline(m_device, item.pipeline); });
    m_shaders.drain([this](SdlShader_t& item) {
        if (item.shader != nullptr) {
            SDL_ReleaseGPUShader(m_device, item.shader);
        }
    });
    m_samplers.drain([this](SdlSampler_t& item) { SDL_ReleaseGPUSampler(m_device, item.sampler); });
    m_textures.drain([this](SdlTexture_t& item) {
        if (!item.external) {
            SDL_ReleaseGPUTexture(m_device, item.texture);
        }
    });
    m_buffers.drain([this](SdlBuffer_t& item) { SDL_ReleaseGPUBuffer(m_device, item.buffer); });
    if (m_standIn != nullptr) {
        SDL_ReleaseGPUTexture(m_device, std::exchange(m_standIn, nullptr));
    }
    if (m_window != nullptr) {
        SDL_ReleaseWindowFromGPUDevice(m_device, m_window);
    }
    SDL_DestroyGPUDevice(m_device);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);  // pairs with initialize()
    m_device = nullptr;
    m_window = nullptr;
    m_frameActive = false;
    m_passDebugGroup = false;
    m_measuring = false;
    m_measuredGroups = 0;
    m_newTimes.clear();
    m_times.clear();
    m_swapchainHandle = {};
    m_pipelineBound = false;
    m_uniforms = {};
    m_textureSlots = {};
    m_storageSlots = {};
    m_caps = {};
    m_stats = {};
}

void CSdlGpuDevice::waitIdle() {
    if (m_device != nullptr) {
        SDL_WaitForGPUIdle(m_device);
    }
}

bool CSdlGpuDevice::supportsFormat(EGpuFormat format, EGpuTextureUsage usage) const {
    return m_device != nullptr && format != EGpuFormat::kUndefined &&
           SDL_GPUTextureSupportsFormat(m_device, toSdl(format), SDL_GPU_TEXTURETYPE_2D, toSdl(usage));
}

const GpuStats_t& CSdlGpuDevice::stats() const {
    m_stats.buffers = m_buffers.count();
    m_stats.textures = m_textures.count() - (m_swapchainHandle.valid() ? 1u : 0u);
    m_stats.samplers = m_samplers.count();
    m_stats.shaders = m_shaders.count();
    m_stats.pipelines = m_pipelines.count();
    m_stats.computePipelines = m_computePipelines.count();
    m_stats.pendingDestroys = static_cast<uint32_t>(m_pending.size());
    return m_stats;
}

// ===========================================================================
// command buffer
// ===========================================================================

SDL_GPUCommandBuffer* CSdlGpuDevice::commands() {
    if (m_commands == nullptr && m_device != nullptr) {
        applyMeasuring();
        m_commands = SDL_AcquireGPUCommandBuffer(m_device);
        if (m_commands == nullptr) {
            fail(std::string{"could not acquire a command buffer: "} + SDL_GetError());
        }
    }
    return m_commands;
}

SDL_GPUCommandBuffer* CSdlGpuDevice::copyCommands(const char* what) {
    if (m_pass != nullptr) {
        fail(std::string{what} + ": called inside a render pass");
        return nullptr;
    }
    if (m_computePass != nullptr) {
        fail(std::string{what} + ": called inside a compute pass");
        return nullptr;
    }
    return commands();
}

void CSdlGpuDevice::submitCommands() {
    endOpenPass();
    if (m_measuring) {
        sendCopies();
        if (!m_newTimes.empty()) {
            m_times = std::exchange(m_newTimes, {});
        }
    }
    if (m_commands != nullptr) {
        SDL_SubmitGPUCommandBuffer(std::exchange(m_commands, nullptr));
        ++m_stats.commandBuffers;
    }
    releasePending();
}

// ---------------------------------------------------------------------------
// GPU times. SDL_GPU has no timestamps, so a pass is timed from outside: sent alone, waited for.
// ---------------------------------------------------------------------------

void CSdlGpuDevice::bindVars(IVars* vars) {
    if (m_vars != nullptr) {
        m_vars->removeOnChange(&CSdlGpuDevice::onVarChange, this);
    }
    m_vars = vars;
    m_measuringWanted = false;
    if (vars == nullptr) {
        return;
    }
    vars->define({.name = kVarGpuTimes, .description = "time every GPU pass by sending it alone and waiting; very slow", .defaultValue = false});
    vars->onChange(kVarGpuTimes, &CSdlGpuDevice::onVarChange, this);
    m_measuringWanted = vars->getBool(kVarGpuTimes);
}

void CSdlGpuDevice::onVarChange(const VarChange_t& change, void* user) {
    static_cast<CSdlGpuDevice*>(user)->m_measuringWanted = std::get<bool>(*change.value);
}

// Called while nothing is recorded. An open frame or debug group ends the way it began.
void CSdlGpuDevice::applyMeasuring() {
    if (m_measuring == m_measuringWanted || m_frameActive || m_measuredGroups > 0) {
        return;
    }
    m_measuring = m_measuringWanted;
    m_newTimes.clear();
    m_times.clear();
}

void CSdlGpuDevice::sendMeasured(std::string name, EGpuPassKind kind) {
    SDL_WaitForGPUIdle(m_device);  // otherwise work sent before would count too
    const uint64_t start = SDL_GetTicksNS();
    SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(std::exchange(m_commands, nullptr));
    const bool done = fence != nullptr && SDL_WaitForGPUFences(m_device, true, &fence, 1);
    const uint64_t end = SDL_GetTicksNS();
    ++m_stats.commandBuffers;
    if (fence != nullptr) {
        SDL_ReleaseGPUFence(m_device, fence);
    }
    if (done) {
        m_newTimes.push_back({.name = std::move(name), .kind = kind, .upperBoundMs = static_cast<float>(end - start) / 1.0e6f});
    } else {
        fail("graphics_gpu_times: could not wait for pass \"" + name + "\": " + SDL_GetError());
    }
    releasePending();
}

void CSdlGpuDevice::sendCopies() {
    if (m_measuring && m_commands != nullptr && m_pass == nullptr && m_computePass == nullptr) {
        sendMeasured({}, EGpuPassKind::kCopy);
    }
}

SDL_GPUTexture* CSdlGpuDevice::standInFor(uint32_t width, uint32_t height) {
    if (m_standIn != nullptr && m_standInWidth == width && m_standInHeight == height) {
        return m_standIn;
    }
    if (m_standIn != nullptr) {
        SDL_ReleaseGPUTexture(m_device, m_standIn);
    }
    const SDL_GPUTextureCreateInfo info{.type = SDL_GPU_TEXTURETYPE_2D,
                                        .format = SDL_GetGPUSwapchainTextureFormat(m_device, m_window),
                                        .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                        .width = width,
                                        .height = height,
                                        .layer_count_or_depth = 1,
                                        .num_levels = 1};
    m_standIn = SDL_CreateGPUTexture(m_device, &info);
    m_standInWidth = width;
    m_standInHeight = height;
    return m_standIn;
}

// Not timed: a frame that is not measured has no such copy.
void CSdlGpuDevice::present() {
    SDL_GPUBlitInfo info{};
    info.source = {.texture = m_standIn, .w = m_standInWidth, .h = m_standInHeight};
    info.destination = {.texture = std::exchange(m_swapchainImage, nullptr), .w = m_standInWidth, .h = m_standInHeight};
    info.load_op = SDL_GPU_LOADOP_DONT_CARE;
    info.filter = SDL_GPU_FILTER_NEAREST;
    SDL_BlitGPUTexture(m_presentCommands, &info);
    SDL_SubmitGPUCommandBuffer(std::exchange(m_presentCommands, nullptr));
    ++m_stats.commandBuffers;
}

void CSdlGpuDevice::releaseNow(const SdlPendingRelease_t& item) {
    switch (item.kind) {
        case SdlPendingRelease_t::EKind::kBuffer: SDL_ReleaseGPUBuffer(m_device, static_cast<SDL_GPUBuffer*>(item.object)); break;
        case SdlPendingRelease_t::EKind::kTexture: SDL_ReleaseGPUTexture(m_device, static_cast<SDL_GPUTexture*>(item.object)); break;
        case SdlPendingRelease_t::EKind::kSampler: SDL_ReleaseGPUSampler(m_device, static_cast<SDL_GPUSampler*>(item.object)); break;
        case SdlPendingRelease_t::EKind::kShader: SDL_ReleaseGPUShader(m_device, static_cast<SDL_GPUShader*>(item.object)); break;
        case SdlPendingRelease_t::EKind::kPipeline:
            SDL_ReleaseGPUGraphicsPipeline(m_device, static_cast<SDL_GPUGraphicsPipeline*>(item.object));
            break;
        case SdlPendingRelease_t::EKind::kComputePipeline:
            SDL_ReleaseGPUComputePipeline(m_device, static_cast<SDL_GPUComputePipeline*>(item.object));
            break;
    }
}

// SDL keeps an object alive while submitted work uses it; only commands still being recorded need the wait.
void CSdlGpuDevice::release(SdlPendingRelease_t item) {
    if (item.object == nullptr || m_device == nullptr) {
        return;
    }
    if (m_commands != nullptr) {
        m_pending.push_back(item);
    } else {
        releaseNow(item);
    }
}

void CSdlGpuDevice::releasePending() {
    for (const SdlPendingRelease_t& item : m_pending) {
        releaseNow(item);
    }
    m_pending.clear();
}

// ===========================================================================
// resources
// ===========================================================================

GpuBufferHandle_t CSdlGpuDevice::createBuffer(const GpuBufferDesc_t& desc, std::span<const std::byte> initialData) {
    if (m_device == nullptr || desc.sizeBytes == 0 || initialData.size() > desc.sizeBytes) {
        fail(std::string{"createBuffer: invalid parameter ("} + desc.debugName + ")");
        return {};
    }
    SDL_GPUBufferCreateInfo info{};
    info.usage = (hasFlag(desc.usage, EGpuBufferUsage::kVertex) ? SDL_GPU_BUFFERUSAGE_VERTEX : 0) |
                 (hasFlag(desc.usage, EGpuBufferUsage::kIndex) ? SDL_GPU_BUFFERUSAGE_INDEX : 0) |
                 (hasFlag(desc.usage, EGpuBufferUsage::kStorage) ? SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ : 0) |
                 (hasFlag(desc.usage, EGpuBufferUsage::kStorageWrite) ? SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE : 0);
    info.size = desc.sizeBytes;
    SDL_GPUBuffer* buffer = SDL_CreateGPUBuffer(m_device, &info);
    if (buffer == nullptr) {
        fail(std::string{"createBuffer failed ("} + desc.debugName + "): " + SDL_GetError());
        return {};
    }
    if (desc.debugName != nullptr && desc.debugName[0] != '\0') {
        SDL_SetGPUBufferName(m_device, buffer, desc.debugName);
    }
    if (!initialData.empty()) {
        // Own command buffer, submitted at once: the data is there before anything recorded after this call.
        SDL_GPUCommandBuffer* upload = SDL_AcquireGPUCommandBuffer(m_device);
        const bool ok = upload != nullptr && recordBufferUpload(m_device, upload, buffer, 0, initialData, false);
        if (upload != nullptr) {
            SDL_SubmitGPUCommandBuffer(upload);
            ++m_stats.commandBuffers;
        }
        if (!ok) {
            SDL_ReleaseGPUBuffer(m_device, buffer);
            fail(std::string{"createBuffer: upload failed: "} + SDL_GetError());
            return {};
        }
        m_stats.uploadedBytes += initialData.size();
    }
    return m_buffers.create({.buffer = buffer, .size = desc.sizeBytes, .usage = desc.usage});
}

GpuTextureHandle_t CSdlGpuDevice::createTexture(const GpuTextureDesc_t& desc, std::span<const std::byte> initialPixels) {
    const uint32_t pixelBytes = bytesPerPixel(desc.format);
    const bool is3d = desc.type == EGpuTextureType::k3d;
    const uint32_t layers = is3d ? desc.depth : std::max(desc.layers, 1u);  // slices of a 3D texture
    const size_t layerBytes = static_cast<size_t>(desc.width) * desc.height * pixelBytes;
    if (m_device == nullptr || desc.width == 0 || desc.height == 0 || pixelBytes == 0 ||
        (!initialPixels.empty() && initialPixels.size() < layerBytes * layers)) {
        fail(std::string{"createTexture: invalid parameter ("} + desc.debugName + ")");
        return {};
    }
    if (const char* reason = whyNotTexture(desc, m_caps.maxTexture3dSize); reason != nullptr) {
        fail(std::string{"createTexture: "} + reason + " (" + desc.debugName + ")");
        return {};
    }
    if (hasFlag(desc.usage, EGpuTextureUsage::kStorageWrite) && !supportsStorageWrite(desc.format)) {
        fail(std::string{"createTexture: compute shaders cannot write this format here, ask supportsStorageWrite() first ("} + desc.debugName + ")");
        return {};
    }
    const uint32_t mips = desc.mipLevels == 0 ? mipCount(desc.width, desc.height) : std::min(desc.mipLevels, mipCount(desc.width, desc.height));

    SDL_GPUTextureCreateInfo info{};
    info.type = is3d ? SDL_GPU_TEXTURETYPE_3D : (layers > 1 ? SDL_GPU_TEXTURETYPE_2D_ARRAY : SDL_GPU_TEXTURETYPE_2D);
    info.format = toSdl(desc.format);
    info.usage = toSdl(desc.usage);
    if (mips > 1 && !isDepthFormat(desc.format)) {
        info.usage |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;  // SDL generates mips by rendering into them
    }
    info.width = desc.width;
    info.height = desc.height;
    info.layer_count_or_depth = layers;
    info.num_levels = mips;
    info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    info.props = nameProperties(SDL_PROP_GPU_TEXTURE_CREATE_NAME_STRING, desc.debugName);
    SDL_GPUTexture* texture = SDL_CreateGPUTexture(m_device, &info);
    destroyProperties(info.props);
    if (texture == nullptr) {
        fail(std::string{"createTexture failed ("} + desc.debugName + "): " + SDL_GetError());
        return {};
    }

    if (!initialPixels.empty()) {
        SDL_GPUCommandBuffer* upload = SDL_AcquireGPUCommandBuffer(m_device);
        bool ok = upload != nullptr;
        for (uint32_t layer = 0; ok && layer < layers; ++layer) {
            const GpuTextureRegion_t region{.layer = layer, .width = desc.width, .height = desc.height};
            ok = recordTextureUpload(m_device, upload, texture, desc.type, region, initialPixels.subspan(layer * layerBytes, layerBytes));
        }
        if (ok && desc.generateMips && mips > 1) {
            SDL_GenerateMipmapsForGPUTexture(upload, texture);
        }
        if (upload != nullptr) {
            SDL_SubmitGPUCommandBuffer(upload);
            ++m_stats.commandBuffers;
        }
        if (!ok) {
            SDL_ReleaseGPUTexture(m_device, texture);
            fail(std::string{"createTexture: upload failed: "} + SDL_GetError());
            return {};
        }
        m_stats.uploadedBytes += layerBytes * layers;
    }
    const GpuTextureInfo_t textureInfo{.width = desc.width,
                                       .height = desc.height,
                                       .layers = is3d ? 1 : layers,
                                       .mipLevels = mips,
                                       .format = desc.format,
                                       .type = desc.type,
                                       .depth = is3d ? desc.depth : 1};
    return m_textures.create({.texture = texture, .info = textureInfo, .usage = desc.usage});
}

GpuSamplerHandle_t CSdlGpuDevice::createSampler(const GpuSamplerDesc_t& desc) {
    if (m_device == nullptr) {
        fail("createSampler: not initialized");
        return {};
    }
    SDL_GPUSamplerCreateInfo info{};
    info.min_filter = toSdl(desc.minFilter);
    info.mag_filter = toSdl(desc.magFilter);
    info.mipmap_mode = toSdlMip(desc.mipFilter);
    info.address_mode_u = toSdl(desc.addressU);
    info.address_mode_v = toSdl(desc.addressV);
    info.address_mode_w = toSdl(desc.addressW);
    info.max_anisotropy = desc.maxAnisotropy;
    info.enable_anisotropy = desc.maxAnisotropy > 1.0f;
    info.enable_compare = desc.compare;
    info.compare_op = toSdl(desc.compareOp);
    info.max_lod = 1000.0f;
    info.props = nameProperties(SDL_PROP_GPU_SAMPLER_CREATE_NAME_STRING, desc.debugName);
    SDL_GPUSampler* sampler = SDL_CreateGPUSampler(m_device, &info);
    destroyProperties(info.props);
    if (sampler == nullptr) {
        fail(std::string{"createSampler failed: "} + SDL_GetError());
        return {};
    }
    return m_samplers.create({.sampler = sampler});
}

GpuShaderHandle_t CSdlGpuDevice::createShader(const GpuShaderDesc_t& desc) {
    if (m_device == nullptr || desc.code.empty()) {
        fail(std::string{"createShader: no device or no code ("} + desc.debugName + ")");
        return {};
    }
    if ((SDL_GetGPUShaderFormats(m_device) & toSdl(desc.format)) == 0) {
        fail(std::string{"createShader: the backend does not take this shader format ("} + desc.debugName + ")");
        return {};
    }
    if (desc.stage == EShaderStage::kCompute) {
        return createComputeShader(desc);
    }
    SDL_GPUShaderCreateInfo info{};
    info.code_size = desc.code.size();
    info.code = reinterpret_cast<const Uint8*>(desc.code.data());
    info.entrypoint = desc.entryPoint;
    info.format = toSdl(desc.format);
    info.stage = toSdl(desc.stage);
    info.num_samplers = desc.samplerCount;
    info.num_storage_buffers = desc.storageBufferCount;
    info.num_uniform_buffers = desc.uniformBufferCount;
    info.props = nameProperties(SDL_PROP_GPU_SHADER_CREATE_NAME_STRING, desc.debugName);
    SDL_GPUShader* shader = SDL_CreateGPUShader(m_device, &info);
    destroyProperties(info.props);
    if (shader == nullptr) {
        fail(std::string{"shader could not be created ("} + desc.debugName + ", " + desc.entryPoint + "): " + SDL_GetError());
        return {};
    }
    return m_shaders.create({.shader = shader, .uniformBufferCount = desc.uniformBufferCount});
}

GpuPipelineHandle_t CSdlGpuDevice::createPipeline(const GpuPipelineDesc_t& desc) {
    const SdlShader_t* vertex = m_shaders.get(desc.vertexShader);
    const SdlShader_t* fragment = m_shaders.get(desc.fragmentShader);
    if (m_device == nullptr || vertex == nullptr || fragment == nullptr) {
        fail(std::string{"createPipeline: invalid shader ("} + desc.debugName + ")");
        return {};
    }
    if (vertex->compute != nullptr || fragment->compute != nullptr) {
        fail(std::string{"createPipeline: a compute shader needs createComputePipeline ("} + desc.debugName + ")");
        return {};
    }

    const GpuVertexLayout_t& layout = desc.vertexLayout;
    std::array<SDL_GPUVertexBufferDescription, kGpuMaxVertexBuffers> buffers{};
    const uint32_t bufferCount = std::min(layout.bufferCount, kGpuMaxVertexBuffers);
    for (uint32_t i = 0; i < bufferCount; ++i) {
        buffers[i] = {.slot = i,
                      .pitch = layout.buffers[i].stride,
                      .input_rate = layout.buffers[i].perInstance ? SDL_GPU_VERTEXINPUTRATE_INSTANCE : SDL_GPU_VERTEXINPUTRATE_VERTEX,
                      .instance_step_rate = 0};
    }
    std::array<SDL_GPUVertexAttribute, kGpuMaxVertexAttributes> attributes{};
    const uint32_t attributeCount = std::min(layout.attributeCount, kGpuMaxVertexAttributes);
    for (uint32_t i = 0; i < attributeCount; ++i) {
        const GpuVertexAttribute_t& attribute = layout.attributes[i];
        attributes[i] = {.location = attribute.location, .buffer_slot = attribute.buffer, .format = toSdl(attribute.format), .offset = attribute.offset};
    }

    std::array<SDL_GPUColorTargetDescription, kGpuMaxColorTargets> targets{};
    const uint32_t targetCount = std::min(desc.colorTargetCount, kGpuMaxColorTargets);
    for (uint32_t i = 0; i < targetCount; ++i) {
        targets[i].format = toSdl(desc.colorTargets[i].format);
        targets[i].blend_state = makeBlendState(desc.colorTargets[i].blend);
    }

    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.vertex_shader = vertex->shader;
    info.fragment_shader = fragment->shader;
    if (bufferCount > 0) {
        info.vertex_input_state.vertex_buffer_descriptions = buffers.data();
        info.vertex_input_state.num_vertex_buffers = bufferCount;
        info.vertex_input_state.vertex_attributes = attributes.data();
        info.vertex_input_state.num_vertex_attributes = attributeCount;
    }
    info.primitive_type = toSdl(desc.topology);
    info.rasterizer_state.fill_mode = desc.wireframe ? SDL_GPU_FILLMODE_LINE : SDL_GPU_FILLMODE_FILL;
    info.rasterizer_state.cull_mode = toSdl(desc.cull);
    info.rasterizer_state.front_face = desc.frontCounterClockwise ? SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE : SDL_GPU_FRONTFACE_CLOCKWISE;
    info.rasterizer_state.depth_bias_constant_factor = desc.depthBiasConstant;
    info.rasterizer_state.depth_bias_slope_factor = desc.depthBiasSlope;
    info.rasterizer_state.depth_bias_clamp = desc.depthBiasClamp;
    info.rasterizer_state.enable_depth_bias = desc.depthBiasConstant != 0.0f || desc.depthBiasSlope != 0.0f;
    info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    info.depth_stencil_state.compare_op = toSdl(desc.depth.compare);
    info.depth_stencil_state.enable_depth_test = desc.depth.test;
    info.depth_stencil_state.enable_depth_write = desc.depth.write;
    info.target_info.color_target_descriptions = targetCount > 0 ? targets.data() : nullptr;
    info.target_info.num_color_targets = targetCount;
    info.target_info.depth_stencil_format = toSdl(desc.depthFormat);
    info.target_info.has_depth_stencil_target = desc.depthFormat != EGpuFormat::kUndefined;
    info.props = nameProperties(SDL_PROP_GPU_GRAPHICSPIPELINE_CREATE_NAME_STRING, desc.debugName);

    SDL_GPUGraphicsPipeline* pipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);
    destroyProperties(info.props);
    if (pipeline == nullptr) {
        fail(std::string{"could not create pipeline ("} + desc.debugName + "): " + SDL_GetError());
        return {};
    }
    return m_pipelines.create({.pipeline = pipeline, .uniformCounts = {vertex->uniformBufferCount, fragment->uniformBufferCount}});
}

GpuTextureInfo_t CSdlGpuDevice::textureInfo(GpuTextureHandle_t texture) const {
    const SdlTexture_t* record = m_textures.get(texture);
    return record != nullptr ? record->info : GpuTextureInfo_t{};
}

void CSdlGpuDevice::destroy(GpuBufferHandle_t handle) {
    if (auto item = m_buffers.destroy(handle)) release({.kind = SdlPendingRelease_t::EKind::kBuffer, .object = item->buffer});
}

void CSdlGpuDevice::destroy(GpuTextureHandle_t handle) {
    if (handle == m_swapchainHandle) {
        return;  // the swapchain image belongs to the frame
    }
    if (auto item = m_textures.destroy(handle); item && !item->external) {
        release({.kind = SdlPendingRelease_t::EKind::kTexture, .object = item->texture});
    }
}

void CSdlGpuDevice::destroy(GpuSamplerHandle_t handle) {
    if (auto item = m_samplers.destroy(handle)) release({.kind = SdlPendingRelease_t::EKind::kSampler, .object = item->sampler});
}

void CSdlGpuDevice::destroy(GpuShaderHandle_t handle) {
    if (auto item = m_shaders.destroy(handle)) release({.kind = SdlPendingRelease_t::EKind::kShader, .object = item->shader});
}

void CSdlGpuDevice::destroy(GpuPipelineHandle_t handle) {
    if (auto item = m_pipelines.destroy(handle)) release({.kind = SdlPendingRelease_t::EKind::kPipeline, .object = item->pipeline});
}

// ===========================================================================
// frame
// ===========================================================================

std::optional<GpuFrame_t> CSdlGpuDevice::beginFrame() {
    ZIGZAG_PROFILE_SCOPE("gpu begin frame");  // with vsync most of it is waiting for the display
    if (m_device == nullptr || m_frameActive) {
        return std::nullopt;
    }
    m_stats.drawCalls = 0;
    m_stats.renderPasses = 0;
    m_stats.pipelineBinds = 0;
    m_stats.uploadedBytes = 0;
    m_stats.computePasses = 0;
    m_stats.dispatches = 0;
    m_stats.commandBuffers = 0;
    if (m_window == nullptr) {
        submitCommands();  // off-screen: no swapchain, what was recorded still runs
        return std::nullopt;
    }
    endOpenPass();
    sendCopies();
    if (commands() == nullptr) {
        return std::nullopt;
    }
    Uint32 width = 0;
    Uint32 height = 0;
    SDL_GPUTexture* swapchain = nullptr;
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(m_commands, m_window, &swapchain, &width, &height) || swapchain == nullptr) {
        submitCommands();  // the window may be minimized; what was recorded still runs
        return std::nullopt;
    }
    if (m_measuring) {
        m_swapchainImage = swapchain;
        m_presentCommands = std::exchange(m_commands, nullptr);
        swapchain = standInFor(width, height);
        if (swapchain == nullptr) {
            fail(std::string{"graphics_gpu_times: no texture to draw the frame into: "} + SDL_GetError());
            SDL_SubmitGPUCommandBuffer(std::exchange(m_presentCommands, nullptr));
            return std::nullopt;
        }
    }
    const GpuTextureInfo_t info{.width = width, .height = height, .layers = 1, .mipLevels = 1, .format = m_caps.swapchainFormat, .depth = 1};
    m_swapchainHandle = m_textures.create({.texture = swapchain, .info = info, .external = true});
    m_frameActive = true;
    return GpuFrame_t{.target = m_swapchainHandle, .width = width, .height = height, .format = m_caps.swapchainFormat};
}

std::optional<GpuFrame_t> CSdlGpuDevice::currentFrame() const {
    const SdlTexture_t* record = m_frameActive ? m_textures.get(m_swapchainHandle) : nullptr;
    if (record == nullptr) {
        return std::nullopt;
    }
    return GpuFrame_t{.target = m_swapchainHandle, .width = record->info.width, .height = record->info.height, .format = record->info.format};
}

void CSdlGpuDevice::endFrame() {
    if (!m_frameActive) {
        return;
    }
    ZIGZAG_PROFILE_SCOPE("gpu end frame");
    ZIGZAG_PROFILE_COUNTER("gpu draw calls", m_stats.drawCalls);
    ZIGZAG_PROFILE_COUNTER("gpu uploaded bytes", m_stats.uploadedBytes);
    submitCommands();
    if (m_presentCommands != nullptr) {
        present();
    }
    (void)m_textures.destroy(std::exchange(m_swapchainHandle, GpuTextureHandle_t{}));
    m_frameActive = false;
}

void CSdlGpuDevice::submit() {
    if (m_frameActive) {
        fail("submit: a frame is open (endFrame submits it)");
        return;
    }
    submitCommands();
}

// ===========================================================================
// render pass
// ===========================================================================

void CSdlGpuDevice::markStageDirty(size_t stage) {
    for (UniformSlot_t& slot : m_uniforms[stage]) {
        slot.dirty = slot.size > 0;
    }
    for (TextureSlot_t& slot : m_textureSlots[stage]) {
        slot.dirty = slot.texture != nullptr && slot.sampler != nullptr;
    }
    for (StorageSlot_t& slot : m_storageSlots[stage]) {
        slot.dirty = slot.buffer != nullptr;
    }
}

// Texture and storage bindings end with the pass (their objects may be released after the next submit); uniforms are
// copies and stay.
void CSdlGpuDevice::clearStageBindings(size_t stage) {
    m_textureSlots[stage] = {};
    m_storageSlots[stage] = {};
}

void CSdlGpuDevice::endOpenPass() {
    endRenderPass();
    endComputePass();
}

void CSdlGpuDevice::beginRenderPass(const GpuRenderPassDesc_t& pass) {
    if (m_computePass != nullptr) {
        fail("beginRenderPass: a compute pass is open, call endComputePass() first");
        return;
    }
    endRenderPass();
    sendCopies();
    if (commands() == nullptr) {
        return;
    }

    std::array<SDL_GPUColorTargetInfo, kGpuMaxColorTargets> colors{};
    const uint32_t colorCount = std::min(pass.colorCount, kGpuMaxColorTargets);
    for (uint32_t i = 0; i < colorCount; ++i) {
        const GpuColorTarget_t& target = pass.colors[i];
        const SdlTexture_t* texture = m_textures.get(target.texture);
        if (texture == nullptr) {
            fail("beginRenderPass: invalid colour target");
            return;
        }
        colors[i].texture = texture->texture;
        colors[i].mip_level = target.mip;
        colors[i].layer_or_depth_plane = target.layer;
        colors[i].clear_color = SDL_FColor{target.clearColor.r, target.clearColor.g, target.clearColor.b, target.clearColor.a};
        colors[i].load_op = toSdl(target.load);
        colors[i].store_op = toSdl(target.store);
    }

    SDL_GPUDepthStencilTargetInfo depth{};
    const bool hasDepth = pass.depth.texture.valid();
    if (hasDepth) {
        const SdlTexture_t* texture = m_textures.get(pass.depth.texture);
        if (texture == nullptr) {
            fail("beginRenderPass: invalid depth target");
            return;
        }
        depth.texture = texture->texture;
        depth.clear_depth = pass.depth.clearDepth;
        depth.load_op = toSdl(pass.depth.load);
        depth.store_op = toSdl(pass.depth.store);
        depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    }

    m_passDebugGroup = pass.debugName != nullptr && pass.debugName[0] != '\0';
    if (m_passDebugGroup) {
        SDL_PushGPUDebugGroup(m_commands, pass.debugName);
    }
    if (m_measuring) {
        m_passName = m_passDebugGroup ? pass.debugName : "";
    }
    m_pass = SDL_BeginGPURenderPass(m_commands, colorCount > 0 ? colors.data() : nullptr, colorCount, hasDepth ? &depth : nullptr);
    m_pipelineBound = false;
    ++m_stats.renderPasses;
    for (size_t stage = 0; stage < kDrawStageCount; ++stage) {
        markStageDirty(stage);
    }
}

void CSdlGpuDevice::endRenderPass() {
    if (m_pass == nullptr) {
        return;
    }
    SDL_EndGPURenderPass(m_pass);
    m_pass = nullptr;
    m_pipelineBound = false;
    for (size_t stage = 0; stage < kDrawStageCount; ++stage) {
        clearStageBindings(stage);
    }
    if (m_passDebugGroup) {
        SDL_PopGPUDebugGroup(m_commands);
        m_passDebugGroup = false;
    }
    if (m_measuring) {
        sendMeasured(std::move(m_passName), EGpuPassKind::kRender);
    }
}

void CSdlGpuDevice::bindPipeline(GpuPipelineHandle_t pipeline) {
    const SdlPipeline_t* record = m_pipelines.get(pipeline);
    if (m_pass == nullptr || record == nullptr) {
        return;
    }
    SDL_BindGPUGraphicsPipeline(m_pass, record->pipeline);
    m_uniformCounts = record->uniformCounts;
    m_pipelineBound = true;
    ++m_stats.pipelineBinds;
    // A backend may drop its bindings when the pipeline changes: send the persistent state again.
    for (size_t stage = 0; stage < kDrawStageCount; ++stage) {
        markStageDirty(stage);
    }
}

void CSdlGpuDevice::bindVertexBuffer(uint32_t slot, GpuBufferHandle_t buffer, uint32_t offsetBytes) {
    const SdlBuffer_t* record = m_buffers.get(buffer);
    if (m_pass == nullptr || record == nullptr || slot >= kGpuMaxVertexBuffers) {
        return;
    }
    const SDL_GPUBufferBinding binding{.buffer = record->buffer, .offset = offsetBytes};
    SDL_BindGPUVertexBuffers(m_pass, slot, &binding, 1);
}

void CSdlGpuDevice::bindIndexBuffer(GpuBufferHandle_t buffer, EGpuIndexType type, uint32_t offsetBytes) {
    const SdlBuffer_t* record = m_buffers.get(buffer);
    if (m_pass == nullptr || record == nullptr) {
        return;
    }
    const SDL_GPUBufferBinding binding{.buffer = record->buffer, .offset = offsetBytes};
    SDL_BindGPUIndexBuffer(m_pass, &binding, type == EGpuIndexType::kUint16 ? SDL_GPU_INDEXELEMENTSIZE_16BIT : SDL_GPU_INDEXELEMENTSIZE_32BIT);
}

void CSdlGpuDevice::bindTexture(EShaderStage stage, uint32_t slot, GpuTextureHandle_t texture, GpuSamplerHandle_t sampler) {
    const SdlTexture_t* textureRecord = m_textures.get(texture);
    const SdlSampler_t* samplerRecord = m_samplers.get(sampler);
    if (slot >= kGpuMaxTextureSlots) {
        fail("bindTexture: slot out of range");
        return;
    }
    if (textureRecord == nullptr || samplerRecord == nullptr) {
        return;  // stale or invalid handle: ignored
    }
    m_textureSlots[static_cast<size_t>(stage)][slot] = {.texture = textureRecord->texture, .sampler = samplerRecord->sampler, .dirty = true};
}

void CSdlGpuDevice::bindStorageBuffer(EShaderStage stage, uint32_t slot, GpuBufferHandle_t buffer) {
    const SdlBuffer_t* record = m_buffers.get(buffer);
    if (slot >= kGpuMaxStorageSlots) {
        fail("bindStorageBuffer: slot out of range");
        return;
    }
    if (record == nullptr) {
        return;
    }
    m_storageSlots[static_cast<size_t>(stage)][slot] = {.buffer = record->buffer, .dirty = true};
}

void CSdlGpuDevice::setUniformBytes(EShaderStage stage, uint32_t slot, std::span<const std::byte> data) {
    if (slot >= kGpuMaxUniformSlots || data.size() > kGpuMaxUniformBytes) {
        fail("setUniformBytes: slot or size limit exceeded");
        return;
    }
    UniformSlot_t& target = m_uniforms[static_cast<size_t>(stage)][slot];
    std::memcpy(target.data.data(), data.data(), data.size());
    target.size = static_cast<uint32_t>(data.size());
    target.dirty = true;
}

void CSdlGpuDevice::setViewport(const GpuViewport_t& viewport) {
    if (m_pass == nullptr) {
        return;
    }
    const SDL_GPUViewport sdlViewport{viewport.x, viewport.y, viewport.width, viewport.height, viewport.minDepth, viewport.maxDepth};
    SDL_SetGPUViewport(m_pass, &sdlViewport);
}

void CSdlGpuDevice::setScissor(const GpuScissor_t& scissor) {
    if (m_pass == nullptr) {
        return;
    }
    const SDL_Rect rect{scissor.x, scissor.y, static_cast<int>(scissor.width), static_cast<int>(scissor.height)};
    SDL_SetGPUScissor(m_pass, &rect);
}

bool CSdlGpuDevice::prepareDraw() {
    if (m_pass == nullptr || !m_pipelineBound) {
        return false;
    }
    for (size_t stage = 0; stage < kDrawStageCount; ++stage) {
        const bool vertex = stage == static_cast<size_t>(EShaderStage::kVertex);
        const uint32_t uniformCount = std::min(m_uniformCounts[stage], kGpuMaxUniformSlots);
        for (uint32_t slot = 0; slot < uniformCount; ++slot) {
            UniformSlot_t& uniform = m_uniforms[stage][slot];
            if (!uniform.dirty || uniform.size == 0) {
                continue;
            }
            if (vertex) {
                SDL_PushGPUVertexUniformData(m_commands, slot, uniform.data.data(), uniform.size);
            } else {
                SDL_PushGPUFragmentUniformData(m_commands, slot, uniform.data.data(), uniform.size);
            }
            uniform.dirty = false;
        }
        for (uint32_t slot = 0; slot < kGpuMaxTextureSlots; ++slot) {
            TextureSlot_t& texture = m_textureSlots[stage][slot];
            if (!texture.dirty) {
                continue;
            }
            const SDL_GPUTextureSamplerBinding binding{.texture = texture.texture, .sampler = texture.sampler};
            if (vertex) {
                SDL_BindGPUVertexSamplers(m_pass, slot, &binding, 1);
            } else {
                SDL_BindGPUFragmentSamplers(m_pass, slot, &binding, 1);
            }
            texture.dirty = false;
        }
        for (uint32_t slot = 0; slot < kGpuMaxStorageSlots; ++slot) {
            StorageSlot_t& storage = m_storageSlots[stage][slot];
            if (!storage.dirty) {
                continue;
            }
            if (vertex) {
                SDL_BindGPUVertexStorageBuffers(m_pass, slot, &storage.buffer, 1);
            } else {
                SDL_BindGPUFragmentStorageBuffers(m_pass, slot, &storage.buffer, 1);
            }
            storage.dirty = false;
        }
    }
    ++m_stats.drawCalls;
    return true;
}

void CSdlGpuDevice::draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex) {
    if (prepareDraw()) {
        SDL_DrawGPUPrimitives(m_pass, vertexCount, instanceCount, firstVertex, 0);
    }
}

void CSdlGpuDevice::drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex) {
    if (prepareDraw()) {
        SDL_DrawGPUIndexedPrimitives(m_pass, indexCount, instanceCount, firstIndex, baseVertex, 0);
    }
}

// ===========================================================================
// compute
// ===========================================================================

bool CSdlGpuDevice::supportsStorageWrite(EGpuFormat format) const {
    if (m_device == nullptr || format == EGpuFormat::kUndefined || isDepthFormat(format) || isSrgbFormat(format)) {
        return false;
    }
    constexpr SDL_GPUTextureUsageFlags kWrite = SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE;
    return SDL_GPUTextureSupportsFormat(m_device, toSdl(format), SDL_GPU_TEXTURETYPE_2D, kWrite) &&
           SDL_GPUTextureSupportsFormat(m_device, toSdl(format), SDL_GPU_TEXTURETYPE_3D, kWrite);
}

GpuShaderHandle_t CSdlGpuDevice::createComputeShader(const GpuShaderDesc_t& desc) {
    const ComputeLayout_t layout{.samplers = desc.samplerCount,
                                 .storageBuffers = desc.storageBufferCount,
                                 .uniforms = desc.uniformBufferCount,
                                 .writeTextures = desc.writeTextureCount,
                                 .writeBuffers = desc.writeBufferCount,
                                 .threads = desc.threadCount};
    if (layout.samplers > kGpuMaxTextureSlots || layout.storageBuffers > kGpuMaxStorageSlots || layout.uniforms > kGpuMaxUniformSlots ||
        layout.writeTextures > kGpuMaxWriteTextures || layout.writeBuffers > kGpuMaxWriteBuffers) {
        fail(std::string{"createShader: more resources than a compute shader may have, the limits are kGpuMax* ("} + desc.debugName + ")");
        return {};
    }
    if (layout.writeTextures + layout.writeBuffers == 0 || layout.threads[0] * layout.threads[1] * layout.threads[2] == 0) {
        fail(std::string{"createShader: a compute shader needs threadCount and something it writes ("} + desc.debugName + ")");
        return {};
    }
    auto code = std::make_unique<ComputeCode_t>();
    code->bytes.assign(desc.code.begin(), desc.code.end());
    code->entry = desc.entryPoint;
    code->format = desc.format;
    code->layout = layout;
    return m_shaders.create({.uniformBufferCount = desc.uniformBufferCount, .compute = std::move(code)});
}

GpuComputePipelineHandle_t CSdlGpuDevice::createComputePipeline(const GpuComputePipelineDesc_t& desc) {
    const SdlShader_t* shader = m_shaders.get(desc.shader);
    if (m_device == nullptr || shader == nullptr || shader->compute == nullptr) {
        fail(std::string{"createComputePipeline: not a compute shader ("} + desc.debugName + ")");
        return {};
    }
    const ComputeCode_t& code = *shader->compute;
    SDL_GPUComputePipelineCreateInfo info{};
    info.code_size = code.bytes.size();
    info.code = reinterpret_cast<const Uint8*>(code.bytes.data());
    info.entrypoint = code.entry.c_str();
    info.format = toSdl(code.format);
    info.num_samplers = code.layout.samplers;
    info.num_readonly_storage_buffers = code.layout.storageBuffers;
    info.num_readwrite_storage_textures = code.layout.writeTextures;
    info.num_readwrite_storage_buffers = code.layout.writeBuffers;
    info.num_uniform_buffers = code.layout.uniforms;
    info.threadcount_x = code.layout.threads[0];
    info.threadcount_y = code.layout.threads[1];
    info.threadcount_z = code.layout.threads[2];
    info.props = nameProperties(SDL_PROP_GPU_COMPUTEPIPELINE_CREATE_NAME_STRING, desc.debugName);
    SDL_GPUComputePipeline* pipeline = SDL_CreateGPUComputePipeline(m_device, &info);
    destroyProperties(info.props);
    if (pipeline == nullptr) {
        fail(std::string{"could not create compute pipeline ("} + desc.debugName + ", " + code.entry + "): " + SDL_GetError());
        return {};
    }
    return m_computePipelines.create({.pipeline = pipeline, .layout = code.layout, .name = desc.debugName});
}

void CSdlGpuDevice::destroy(GpuComputePipelineHandle_t handle) {
    if (auto item = m_computePipelines.destroy(handle)) {
        release({.kind = SdlPendingRelease_t::EKind::kComputePipeline, .object = item->pipeline});
    }
}

void CSdlGpuDevice::beginComputePass(const GpuComputePassDesc_t& pass) {
    const std::string name = pass.debugName != nullptr ? pass.debugName : "";
    const auto reject = [&](const char* why) { fail(std::string{"beginComputePass: "} + why + " (" + name + ")"); };
    if (pass.textureCount > kGpuMaxWriteTextures || pass.bufferCount > kGpuMaxWriteBuffers) {
        reject("more than kGpuMaxWriteTextures textures or kGpuMaxWriteBuffers buffers");
        return;
    }
    std::array<SDL_GPUStorageTextureReadWriteBinding, kGpuMaxWriteTextures> textures{};
    std::array<SDL_GPUStorageBufferReadWriteBinding, kGpuMaxWriteBuffers> buffers{};
    for (uint32_t i = 0; i < pass.textureCount; ++i) {
        const SdlTexture_t* record = m_textures.get(pass.textures[i]);
        if (record == nullptr) {
            reject("invalid texture");
            return;
        }
        if (!hasFlag(record->usage, EGpuTextureUsage::kStorageWrite)) {
            reject("a texture was created without EGpuTextureUsage::kStorageWrite");
            return;
        }
        if (std::ranges::contains(pass.textures.begin(), pass.textures.begin() + i, pass.textures[i])) {
            reject("the same texture twice");
            return;
        }
        textures[i].texture = record->texture;
    }
    for (uint32_t i = 0; i < pass.bufferCount; ++i) {
        const SdlBuffer_t* record = m_buffers.get(pass.buffers[i]);
        if (record == nullptr) {
            reject("invalid buffer");
            return;
        }
        if (!hasFlag(record->usage, EGpuBufferUsage::kStorageWrite)) {
            reject("a buffer was created without EGpuBufferUsage::kStorageWrite");
            return;
        }
        if (std::ranges::contains(pass.buffers.begin(), pass.buffers.begin() + i, pass.buffers[i])) {
            reject("the same buffer twice");
            return;
        }
        buffers[i].buffer = record->buffer;
    }
    sendCopies();
    SDL_GPUCommandBuffer* target = copyCommands("beginComputePass");
    if (target == nullptr) {
        return;
    }
    m_passDebugGroup = !name.empty();
    if (m_passDebugGroup) {
        SDL_PushGPUDebugGroup(target, pass.debugName);
    }
    if (m_measuring) {
        m_passName = name;
    }
    m_computePass = SDL_BeginGPUComputePass(target, textures.data(), pass.textureCount, buffers.data(), pass.bufferCount);
    for (uint32_t i = 0; i < kGpuMaxWriteTextures; ++i) {
        m_writtenTextures[i] = textures[i].texture;
    }
    for (uint32_t i = 0; i < kGpuMaxWriteBuffers; ++i) {
        m_writtenBuffers[i] = buffers[i].buffer;
    }
    m_writtenTextureCount = pass.textureCount;
    m_writtenBufferCount = pass.bufferCount;
    m_computeLayout.reset();
    ++m_stats.computePasses;
    markStageDirty(kComputeStage);
}

void CSdlGpuDevice::endComputePass() {
    if (m_computePass == nullptr) {
        return;
    }
    SDL_EndGPUComputePass(m_computePass);
    m_computePass = nullptr;
    m_computeLayout.reset();
    clearStageBindings(kComputeStage);
    if (m_passDebugGroup) {
        SDL_PopGPUDebugGroup(m_commands);
        m_passDebugGroup = false;
    }
    if (m_measuring) {
        sendMeasured(std::move(m_passName), EGpuPassKind::kCompute);
    }
}

void CSdlGpuDevice::bindComputePipeline(GpuComputePipelineHandle_t pipeline) {
    const SdlComputePipeline_t* record = m_computePipelines.get(pipeline);
    if (m_computePass == nullptr || record == nullptr) {
        return;
    }
    if (record->layout.writeTextures > m_writtenTextureCount || record->layout.writeBuffers > m_writtenBufferCount) {
        fail("bindComputePipeline: " + record->name + " writes " + std::to_string(record->layout.writeTextures) + " textures and " +
             std::to_string(record->layout.writeBuffers) + " buffers, the pass has " + std::to_string(m_writtenTextureCount) + " and " +
             std::to_string(m_writtenBufferCount));
        m_computeLayout.reset();
        return;
    }
    SDL_BindGPUComputePipeline(m_computePass, record->pipeline);
    m_computeLayout = record->layout;
    ++m_stats.pipelineBinds;
    markStageDirty(kComputeStage);
}

std::string CSdlGpuDevice::missingForDispatch() const {
    if (m_computePass == nullptr) {
        return "no compute pass is open";
    }
    if (!m_computeLayout) {
        return "no pipeline is bound";
    }
    for (uint32_t slot = 0; slot < m_computeLayout->samplers; ++slot) {
        SDL_GPUTexture* texture = m_textureSlots[kComputeStage][slot].texture;
        if (texture == nullptr) {
            return "texture slot " + std::to_string(slot) + " is not bound";
        }
        if (std::ranges::contains(m_writtenTextures, texture)) {
            return "the pass writes the texture of slot " + std::to_string(slot) + ": read it in the next pass";
        }
    }
    for (uint32_t slot = 0; slot < m_computeLayout->storageBuffers; ++slot) {
        SDL_GPUBuffer* buffer = m_storageSlots[kComputeStage][slot].buffer;
        if (buffer == nullptr) {
            return "storage buffer slot " + std::to_string(slot) + " is not bound";
        }
        if (std::ranges::contains(m_writtenBuffers, buffer)) {
            return "the pass writes the buffer of slot " + std::to_string(slot) + ": read it in the next pass";
        }
    }
    for (uint32_t slot = 0; slot < m_computeLayout->uniforms; ++slot) {
        if (m_uniforms[kComputeStage][slot].size == 0) {
            return "uniform slot " + std::to_string(slot) + " is not set";
        }
    }
    return {};
}

void CSdlGpuDevice::dispatch(uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ) {
    if (std::string missing = missingForDispatch(); !missing.empty()) {
        fail("dispatch: " + missing);
        return;
    }
    // Only the slots the shader has: a backend may refuse the others.
    for (uint32_t slot = 0; slot < m_computeLayout->uniforms; ++slot) {
        UniformSlot_t& uniform = m_uniforms[kComputeStage][slot];
        if (std::exchange(uniform.dirty, false)) {
            SDL_PushGPUComputeUniformData(m_commands, slot, uniform.data.data(), uniform.size);
        }
    }
    for (uint32_t slot = 0; slot < m_computeLayout->samplers; ++slot) {
        TextureSlot_t& texture = m_textureSlots[kComputeStage][slot];
        if (std::exchange(texture.dirty, false)) {
            const SDL_GPUTextureSamplerBinding binding{.texture = texture.texture, .sampler = texture.sampler};
            SDL_BindGPUComputeSamplers(m_computePass, slot, &binding, 1);
        }
    }
    for (uint32_t slot = 0; slot < m_computeLayout->storageBuffers; ++slot) {
        StorageSlot_t& storage = m_storageSlots[kComputeStage][slot];
        if (std::exchange(storage.dirty, false)) {
            SDL_BindGPUComputeStorageBuffers(m_computePass, slot, &storage.buffer, 1);
        }
    }
    SDL_DispatchGPUCompute(m_computePass, groupsX, groupsY, groupsZ);
    ++m_stats.dispatches;
}

// ===========================================================================
// copies
// ===========================================================================

const SdlTexture_t* CSdlGpuDevice::resolve(GpuTextureRegion_t& region) const {
    const SdlTexture_t* record = m_textures.get(region.texture);
    if (record == nullptr || region.mip >= record->info.mipLevels || region.layer >= record->info.layers * record->info.depth) {
        return nullptr;
    }
    const uint32_t mipWidth = std::max(record->info.width >> region.mip, 1u);
    const uint32_t mipHeight = std::max(record->info.height >> region.mip, 1u);
    if (region.width == 0 || region.height == 0) {
        region.x = 0;
        region.y = 0;
        region.width = mipWidth;
        region.height = mipHeight;
    }
    if (region.x + region.width > mipWidth || region.y + region.height > mipHeight) {
        return nullptr;
    }
    return record;
}

void CSdlGpuDevice::updateBuffer(GpuBufferHandle_t buffer, uint32_t offsetBytes, std::span<const std::byte> data, EGpuUpdateMode mode) {
    const SdlBuffer_t* record = m_buffers.get(buffer);
    if (record == nullptr) {
        return;
    }
    if (data.empty() || offsetBytes + data.size() > record->size) {
        fail("updateBuffer: range out of bounds");
        return;
    }
    SDL_GPUCommandBuffer* target = copyCommands("updateBuffer");
    if (target == nullptr) {
        return;
    }
    if (!recordBufferUpload(m_device, target, record->buffer, offsetBytes, data, mode == EGpuUpdateMode::kDiscard)) {
        fail(std::string{"updateBuffer: transfer failed: "} + SDL_GetError());
        return;
    }
    m_stats.uploadedBytes += data.size();
}

void CSdlGpuDevice::uploadTexture(const GpuTextureRegion_t& region, std::span<const std::byte> pixels) {
    GpuTextureRegion_t resolved = region;
    const SdlTexture_t* record = resolve(resolved);
    if (record == nullptr) {
        if (m_textures.get(region.texture) != nullptr) {
            fail("uploadTexture: region outside the texture");
        }
        return;
    }
    const size_t bytes = static_cast<size_t>(resolved.width) * resolved.height * bytesPerPixel(record->info.format);
    if (pixels.size() < bytes) {
        fail("uploadTexture: not enough pixels for the region");
        return;
    }
    SDL_GPUCommandBuffer* target = copyCommands("uploadTexture");
    if (target == nullptr) {
        return;
    }
    if (!recordTextureUpload(m_device, target, record->texture, record->info.type, resolved, pixels.first(bytes))) {
        fail(std::string{"uploadTexture: transfer failed: "} + SDL_GetError());
        return;
    }
    m_stats.uploadedBytes += bytes;
}

void CSdlGpuDevice::copyTexture(const GpuTextureRegion_t& from, const GpuTextureRegion_t& to) {
    GpuTextureRegion_t source = from;
    GpuTextureRegion_t destination = to;
    const SdlTexture_t* sourceRecord = resolve(source);
    const SdlTexture_t* destinationRecord = m_textures.get(to.texture);
    if (sourceRecord == nullptr || destinationRecord == nullptr) {
        return;
    }
    destination.width = source.width;
    destination.height = source.height;
    if (resolve(destination) == nullptr || sourceRecord->info.format != destinationRecord->info.format) {
        fail("copyTexture: region outside the texture or formats differ");
        return;
    }
    SDL_GPUCommandBuffer* target = copyCommands("copyTexture");
    if (target == nullptr) {
        return;
    }
    SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(target);
    const SlicePlace_t from3d = placeOf(sourceRecord->info.type, source.layer);
    const SlicePlace_t to3d = placeOf(destinationRecord->info.type, destination.layer);
    const SDL_GPUTextureLocation a{
        .texture = sourceRecord->texture, .mip_level = source.mip, .layer = from3d.layer, .x = source.x, .y = source.y, .z = from3d.z};
    const SDL_GPUTextureLocation b{.texture = destinationRecord->texture,
                                   .mip_level = destination.mip,
                                   .layer = to3d.layer,
                                   .x = destination.x,
                                   .y = destination.y,
                                   .z = to3d.z};
    SDL_CopyGPUTextureToTexture(pass, &a, &b, source.width, source.height, 1, false);
    SDL_EndGPUCopyPass(pass);
}

void CSdlGpuDevice::blitTexture(const GpuTextureRegion_t& from, const GpuTextureRegion_t& to, EGpuFilter filter) {
    GpuTextureRegion_t source = from;
    GpuTextureRegion_t destination = to;
    const SdlTexture_t* sourceRecord = resolve(source);
    const SdlTexture_t* destinationRecord = resolve(destination);
    if (sourceRecord == nullptr || destinationRecord == nullptr) {
        return;
    }
    if (destinationRecord->info.type == EGpuTextureType::k3d) {
        fail("blitTexture: the destination cannot be a 3D texture");
        return;
    }
    SDL_GPUCommandBuffer* target = copyCommands("blitTexture");
    if (target == nullptr) {
        return;
    }
    SDL_GPUBlitInfo info{};
    info.source = {.texture = sourceRecord->texture,
                   .mip_level = source.mip,
                   .layer_or_depth_plane = source.layer,
                   .x = source.x,
                   .y = source.y,
                   .w = source.width,
                   .h = source.height};
    info.destination = {.texture = destinationRecord->texture,
                        .mip_level = destination.mip,
                        .layer_or_depth_plane = destination.layer,
                        .x = destination.x,
                        .y = destination.y,
                        .w = destination.width,
                        .h = destination.height};
    info.load_op = SDL_GPU_LOADOP_LOAD;
    info.flip_mode = SDL_FLIP_NONE;
    info.filter = toSdl(filter);
    SDL_BlitGPUTexture(target, &info);
}

void CSdlGpuDevice::generateMips(GpuTextureHandle_t texture) {
    const SdlTexture_t* record = m_textures.get(texture);
    if (record == nullptr || record->info.mipLevels < 2) {
        return;
    }
    if (SDL_GPUCommandBuffer* target = copyCommands("generateMips")) {
        SDL_GenerateMipmapsForGPUTexture(target, record->texture);
    }
}

// A group must end in the command buffer it began in, so measuring leaves groups out.
void CSdlGpuDevice::pushDebugGroup(const char* name) {
    if (m_commands == nullptr) {
        applyMeasuring();
    }
    if (m_measuring) {
        ++m_measuredGroups;
        return;
    }
    if (SDL_GPUCommandBuffer* target = commands()) {
        SDL_PushGPUDebugGroup(target, name);
    }
}

void CSdlGpuDevice::popDebugGroup() {
    if (m_measuring) {
        m_measuredGroups -= m_measuredGroups > 0 ? 1 : 0;
        return;
    }
    if (SDL_GPUCommandBuffer* target = commands()) {
        SDL_PopGPUDebugGroup(target);
    }
}

// ===========================================================================
// read back (waits for the GPU)
// ===========================================================================

std::vector<std::byte> CSdlGpuDevice::readTexture(const GpuTextureRegion_t& region) {
    GpuTextureRegion_t resolved = region;
    const SdlTexture_t* record = resolve(resolved);
    if (record == nullptr || record->external || isDepthFormat(record->info.format)) {
        fail("readTexture: invalid texture or region (the swapchain image and depth textures cannot be read)");
        return {};
    }
    if (m_frameActive) {
        fail("readTexture: a frame is open");
        return {};
    }
    if (m_measuring && m_pass == nullptr && m_computePass == nullptr) {
        submitCommands();  // so that the copies before it are timed without the read back
    }
    SDL_GPUCommandBuffer* target = copyCommands("readTexture");
    if (target == nullptr) {
        return {};
    }
    const size_t bytes = static_cast<size_t>(resolved.width) * resolved.height * bytesPerPixel(record->info.format);
    SDL_GPUTransferBuffer* transfer = makeDownloadTransfer(m_device, bytes);
    if (transfer == nullptr) {
        fail(std::string{"readTexture: no transfer buffer: "} + SDL_GetError());
        return {};
    }
    SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(target);
    const SlicePlace_t place = placeOf(record->info.type, resolved.layer);
    const SDL_GPUTextureRegion source{.texture = record->texture,
                                      .mip_level = resolved.mip,
                                      .layer = place.layer,
                                      .x = resolved.x,
                                      .y = resolved.y,
                                      .z = place.z,
                                      .w = resolved.width,
                                      .h = resolved.height,
                                      .d = 1};
    const SDL_GPUTextureTransferInfo destination{.transfer_buffer = transfer, .offset = 0, .pixels_per_row = resolved.width, .rows_per_layer = resolved.height};
    SDL_DownloadFromGPUTexture(pass, &source, &destination);
    SDL_EndGPUCopyPass(pass);
    m_commands = nullptr;  // finishDownload submits it
    std::vector<std::byte> pixels = finishDownload(m_device, target, transfer, bytes);
    ++m_stats.commandBuffers;
    releasePending();
    if (pixels.empty()) {
        fail(std::string{"readTexture: download failed: "} + SDL_GetError());
    }
    return pixels;
}

std::vector<std::byte> CSdlGpuDevice::readBuffer(GpuBufferHandle_t buffer, uint32_t offsetBytes, uint32_t sizeBytes) {
    const SdlBuffer_t* record = m_buffers.get(buffer);
    if (record == nullptr || sizeBytes == 0 || offsetBytes + sizeBytes > record->size) {
        fail("readBuffer: invalid buffer or range");
        return {};
    }
    if (m_frameActive) {
        fail("readBuffer: a frame is open");
        return {};
    }
    if (m_measuring && m_pass == nullptr && m_computePass == nullptr) {
        submitCommands();  // so that the copies before it are timed without the read back
    }
    SDL_GPUCommandBuffer* target = copyCommands("readBuffer");
    if (target == nullptr) {
        return {};
    }
    SDL_GPUTransferBuffer* transfer = makeDownloadTransfer(m_device, sizeBytes);
    if (transfer == nullptr) {
        fail(std::string{"readBuffer: no transfer buffer: "} + SDL_GetError());
        return {};
    }
    SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(target);
    const SDL_GPUBufferRegion source{.buffer = record->buffer, .offset = offsetBytes, .size = sizeBytes};
    const SDL_GPUTransferBufferLocation destination{.transfer_buffer = transfer, .offset = 0};
    SDL_DownloadFromGPUBuffer(pass, &source, &destination);
    SDL_EndGPUCopyPass(pass);
    m_commands = nullptr;  // finishDownload submits it
    std::vector<std::byte> bytes = finishDownload(m_device, target, transfer, sizeBytes);
    ++m_stats.commandBuffers;
    releasePending();
    if (bytes.empty()) {
        fail(std::string{"readBuffer: download failed: "} + SDL_GetError());
    }
    return bytes;
}

}  // namespace zigzag
