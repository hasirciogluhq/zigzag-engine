#pragma once

#include "engine/interface/graphics_types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

namespace zigzag {

// ---------------------------------------------------------------------------
// Graphics001: the GPU device (graphics.dll). The only module that touches SDL_GPU; every drawing module receives
// an IGraphics* from the host and records through it. Types are in interface/graphics_types.hpp.
//
// Order of use:
//   initialize -> create* (any time) -> every frame: beginFrame -> record commands -> endFrame -> shutdown
// Off-screen (no window, or work outside a frame): record commands into render targets, then submit() or
// readTexture(). Commands recorded outside a frame are also sent with the next endFrame.
//
// One command stream, called from the main thread only. Modules record into it one after another in frame order
// (render, postfx, draw2d ...): every pass a module begins it also ends. State set inside a render pass (pipeline,
// uniforms, textures) stays until the pass ends; binding another pipeline keeps uniforms and textures.
// Copies and uploads (updateBuffer, uploadTexture, copyTexture, blitTexture, generateMips) are recorded outside a
// render or compute pass and run in recording order with the passes.
// Invalid or destroyed handles are ignored (the call does nothing; a misuse records lastError()).
// ---------------------------------------------------------------------------
class IGraphics {
public:
    virtual ~IGraphics() = default;

    // --- lifecycle ---
    [[nodiscard]] virtual bool initialize(const GraphicsDesc_t& desc) = 0;
    virtual void shutdown() = 0;  // waits for the GPU, frees everything still alive
    [[nodiscard]] virtual const char* lastError() const = 0;
    [[nodiscard]] virtual const GpuCaps_t& capabilities() const = 0;
    [[nodiscard]] virtual bool supportsFormat(EGpuFormat format, EGpuTextureUsage usage) const = 0;
    [[nodiscard]] virtual const GpuStats_t& stats() const = 0;
    virtual void setVsync(bool enabled) = 0;
    // The window changed size (platform resize event). SDL_GPU follows the window on its own at the next beginFrame;
    // the call is kept for backends that must rebuild the swapchain. The size of a frame is in GpuFrame_t.
    virtual void resize(uint32_t width, uint32_t height) = 0;

    // --- resources. Initial data may be empty. On error an invalid handle and lastError() ---
    // createTexture: initialPixels is mip 0 of every layer (slice of a 3D texture), one after another.
    [[nodiscard]] virtual GpuBufferHandle_t createBuffer(const GpuBufferDesc_t& desc, std::span<const std::byte> initialData) = 0;
    [[nodiscard]] virtual GpuTextureHandle_t createTexture(const GpuTextureDesc_t& desc, std::span<const std::byte> initialPixels) = 0;
    [[nodiscard]] virtual GpuSamplerHandle_t createSampler(const GpuSamplerDesc_t& desc) = 0;
    [[nodiscard]] virtual GpuShaderHandle_t createShader(const GpuShaderDesc_t& desc) = 0;
    [[nodiscard]] virtual GpuPipelineHandle_t createPipeline(const GpuPipelineDesc_t& desc) = 0;
    [[nodiscard]] virtual GpuTextureInfo_t textureInfo(GpuTextureHandle_t texture) const = 0;

    // Deferred: the handle stops resolving at once, the GPU object is released after the commands recorded so far
    // are submitted (a resource used by the frame in flight outlives it). Destroying twice or a stale handle: no-op.
    virtual void destroy(GpuBufferHandle_t handle) = 0;
    virtual void destroy(GpuTextureHandle_t handle) = 0;
    virtual void destroy(GpuSamplerHandle_t handle) = 0;
    virtual void destroy(GpuShaderHandle_t handle) = 0;
    virtual void destroy(GpuPipelineHandle_t handle) = 0;

    // --- frame ---
    // Acquires this frame's swapchain image. Nothing when there is none (off-screen device, minimized or too small
    // window): then skip drawing to the screen and do not call endFrame; already recorded commands are submitted.
    [[nodiscard]] virtual std::optional<GpuFrame_t> beginFrame() = 0;
    [[nodiscard]] virtual std::optional<GpuFrame_t> currentFrame() const = 0;  // the frame begun by beginFrame; nothing outside a frame or off-screen
    virtual void endFrame() = 0;  // submits everything recorded and presents
    virtual void submit() = 0;    // submits everything recorded so far without presenting (off-screen work)
    virtual void waitIdle() = 0;  // blocks until the GPU is done; loading screens and shutdown only

    // --- render pass ---
    virtual void beginRenderPass(const GpuRenderPassDesc_t& pass) = 0;  // viewport and scissor = the whole first target
    virtual void endRenderPass() = 0;
    virtual void bindPipeline(GpuPipelineHandle_t pipeline) = 0;
    virtual void bindVertexBuffer(uint32_t slot, GpuBufferHandle_t buffer, uint32_t offsetBytes) = 0;
    virtual void bindIndexBuffer(GpuBufferHandle_t buffer, EGpuIndexType type, uint32_t offsetBytes) = 0;
    virtual void bindTexture(EShaderStage stage, uint32_t slot, GpuTextureHandle_t texture, GpuSamplerHandle_t sampler) = 0;
    virtual void bindStorageBuffer(EShaderStage stage, uint32_t slot, GpuBufferHandle_t buffer) = 0;
    // At most kGpuMaxUniformBytes; copied at once, sent with the next draw.
    virtual void setUniformBytes(EShaderStage stage, uint32_t slot, std::span<const std::byte> data) = 0;
    virtual void setViewport(const GpuViewport_t& viewport) = 0;
    virtual void setScissor(const GpuScissor_t& scissor) = 0;  // always on; a pass starts with the whole target
    virtual void draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex) = 0;
    virtual void drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex) = 0;

    template <typename T>
    void setUniforms(EShaderStage stage, uint32_t slot, const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        setUniformBytes(stage, slot, std::as_bytes(std::span{&value, 1}));
    }

    // --- copies (outside a render pass) ---
    virtual void updateBuffer(GpuBufferHandle_t buffer, uint32_t offsetBytes, std::span<const std::byte> data, EGpuUpdateMode mode) = 0;
    // pixels: tightly packed rows of the region (or of the whole mip when the region is empty).
    virtual void uploadTexture(const GpuTextureRegion_t& region, std::span<const std::byte> pixels) = 0;
    // Same format, same size (the size of `from`).
    virtual void copyTexture(const GpuTextureRegion_t& from, const GpuTextureRegion_t& to) = 0;
    // Scaled and filtered; formats may differ (an HDR target into the swapchain).
    virtual void blitTexture(const GpuTextureRegion_t& from, const GpuTextureRegion_t& to, EGpuFilter filter) = 0;
    virtual void generateMips(GpuTextureHandle_t texture) = 0;

    // --- debug (GPU captures, Xcode / RenderDoc) ---
    virtual void pushDebugGroup(const char* name) = 0;
    virtual void popDebugGroup() = 0;

    // --- read back. These submit what was recorded and WAIT for the GPU: tests and tools only, never per frame. ---
    // Tightly packed pixels of the region in the texture's format (colour formats only, not the swapchain image).
    // Empty on error.
    [[nodiscard]] virtual std::vector<std::byte> readTexture(const GpuTextureRegion_t& region) = 0;
    [[nodiscard]] virtual std::vector<std::byte> readBuffer(GpuBufferHandle_t buffer, uint32_t offsetBytes, uint32_t sizeBytes) = 0;

    // --- compute (GpuCaps_t::compute). A pass names what it writes; the shader reads through bindTexture,
    // bindStorageBuffer and setUniforms with the stage kCompute. Those bindings last until the pass ends, uniforms
    // stay. Never inside a render pass. ---
    // Whether compute shaders can write textures of this format, 2D and 3D. Promised by every device with compute:
    // kRgba8Unorm, kRgba16Float, kR32Float, kRgba32Float.
    [[nodiscard]] virtual bool supportsStorageWrite(EGpuFormat format) const = 0;
    [[nodiscard]] virtual GpuComputePipelineHandle_t createComputePipeline(const GpuComputePipelineDesc_t& desc) = 0;
    virtual void destroy(GpuComputePipelineHandle_t handle) = 0;
    virtual void beginComputePass(const GpuComputePassDesc_t& pass) = 0;
    virtual void endComputePass() = 0;
    virtual void bindComputePipeline(GpuComputePipelineHandle_t pipeline) = 0;
    // Thread groups, not threads: a [numthreads(8, 8, 1)] shader covers w x h pixels with (w + 7) / 8, (h + 7) / 8, 1.
    // Something the shader declares is not bound, or the pass also writes it: lastError() and nothing runs.
    virtual void dispatch(uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ) = 0;

    // --- GPU times, for finding out what a pass costs. Off unless the variable graphics_gpu_times is 1
    // (GraphicsDesc_t::vars); then every pass is sent alone and waited for, so the frame rate means nothing. ---
    // The passes of the last endFrame, submit or read back that sent any, in order. Empty while off. Each time is an
    // upper bound: compare two versions of a pass, do not add them up to a frame. Valid until the next of those calls.
    [[nodiscard]] virtual std::span<const GpuPassTime_t> gpuTimes() const = 0;

    [[nodiscard]] std::vector<std::byte> readTexture(GpuTextureHandle_t texture) { return readTexture(GpuTextureRegion_t{.texture = texture}); }
};

inline constexpr char kGraphicsInterface[] = "Graphics001";

}  // namespace zigzag
