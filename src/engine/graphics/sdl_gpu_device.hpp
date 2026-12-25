#pragma once

// Graphics001 on SDL_GPU (Metal / Vulkan / D3D12, chosen at initialize). graphics.dll is the only module that
// includes SDL_GPU headers; SDL does not leak out of this file (struct forward declarations only).

#include "engine/graphics/api.hpp"
#include "engine/core/handle_pool.hpp"
#include "engine/interface/i_graphics.hpp"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct SDL_GPUBuffer;
struct SDL_GPUCommandBuffer;
struct SDL_GPUComputePass;
struct SDL_GPUComputePipeline;
struct SDL_GPUDevice;
struct SDL_GPUGraphicsPipeline;
struct SDL_GPURenderPass;
struct SDL_GPUSampler;
struct SDL_GPUShader;
struct SDL_GPUTexture;
struct SDL_Window;

namespace zigzag {

struct VarChange_t;

struct SdlBuffer_t {
    SDL_GPUBuffer* buffer = nullptr;
    uint32_t size = 0;
    EGpuBufferUsage usage = EGpuBufferUsage::kVertex;
};

struct SdlTexture_t {
    SDL_GPUTexture* texture = nullptr;
    GpuTextureInfo_t info;
    bool external = false;  // the swapchain image: SDL owns it
    EGpuTextureUsage usage = EGpuTextureUsage::kColorTarget;
};

struct SdlSampler_t {
    SDL_GPUSampler* sampler = nullptr;
};

// What a compute shader declares: checked against what is bound before every dispatch.
struct ComputeLayout_t {
    uint32_t samplers = 0;
    uint32_t storageBuffers = 0;
    uint32_t uniforms = 0;
    uint32_t writeTextures = 0;
    uint32_t writeBuffers = 0;
    std::array<uint32_t, 3> threads{};
};

// SDL has no object for a compute shader alone: its code waits here for createComputePipeline.
struct ComputeCode_t {
    std::vector<std::byte> bytes;
    std::string entry;
    EGpuShaderFormat format = EGpuShaderFormat::kSpirv;
    ComputeLayout_t layout;
};

struct SdlShader_t {
    SDL_GPUShader* shader = nullptr;  // nullptr: a compute shader
    uint32_t uniformBufferCount = 0;
    std::unique_ptr<ComputeCode_t> compute;
};

struct SdlPipeline_t {
    SDL_GPUGraphicsPipeline* pipeline = nullptr;
    std::array<uint32_t, 2> uniformCounts{};  // per stage
};

struct SdlComputePipeline_t {
    SDL_GPUComputePipeline* pipeline = nullptr;
    ComputeLayout_t layout;
    std::string name;
};

// A GPU object whose handle is gone, released once the commands recorded before its destroy are submitted.
struct SdlPendingRelease_t {
    enum class EKind : uint8_t { kBuffer, kTexture, kSampler, kShader, kPipeline, kComputePipeline };
    EKind kind = EKind::kBuffer;
    void* object = nullptr;
};

class GRAPHICS_API CSdlGpuDevice final : public IGraphics {
public:
    CSdlGpuDevice() = default;
    CSdlGpuDevice(const CSdlGpuDevice&) = delete;
    CSdlGpuDevice& operator=(const CSdlGpuDevice&) = delete;
    ~CSdlGpuDevice() override;

    [[nodiscard]] bool initialize(const GraphicsDesc_t& desc) override;
    void shutdown() override;
    [[nodiscard]] const char* lastError() const override { return m_lastError.c_str(); }
    [[nodiscard]] const GpuCaps_t& capabilities() const override { return m_caps; }
    [[nodiscard]] bool supportsFormat(EGpuFormat format, EGpuTextureUsage usage) const override;
    [[nodiscard]] const GpuStats_t& stats() const override;
    void setVsync(bool enabled) override;
    void resize(uint32_t width, uint32_t height) override;

    [[nodiscard]] GpuBufferHandle_t createBuffer(const GpuBufferDesc_t& desc, std::span<const std::byte> initialData) override;
    [[nodiscard]] GpuTextureHandle_t createTexture(const GpuTextureDesc_t& desc, std::span<const std::byte> initialPixels) override;
    [[nodiscard]] GpuSamplerHandle_t createSampler(const GpuSamplerDesc_t& desc) override;
    [[nodiscard]] GpuShaderHandle_t createShader(const GpuShaderDesc_t& desc) override;
    [[nodiscard]] GpuPipelineHandle_t createPipeline(const GpuPipelineDesc_t& desc) override;
    [[nodiscard]] GpuTextureInfo_t textureInfo(GpuTextureHandle_t texture) const override;

    void destroy(GpuBufferHandle_t handle) override;
    void destroy(GpuTextureHandle_t handle) override;
    void destroy(GpuSamplerHandle_t handle) override;
    void destroy(GpuShaderHandle_t handle) override;
    void destroy(GpuPipelineHandle_t handle) override;

    [[nodiscard]] std::optional<GpuFrame_t> beginFrame() override;
    [[nodiscard]] std::optional<GpuFrame_t> currentFrame() const override;
    void endFrame() override;
    void submit() override;
    void waitIdle() override;

    void beginRenderPass(const GpuRenderPassDesc_t& pass) override;
    void endRenderPass() override;
    void bindPipeline(GpuPipelineHandle_t pipeline) override;
    void bindVertexBuffer(uint32_t slot, GpuBufferHandle_t buffer, uint32_t offsetBytes) override;
    void bindIndexBuffer(GpuBufferHandle_t buffer, EGpuIndexType type, uint32_t offsetBytes) override;
    void bindTexture(EShaderStage stage, uint32_t slot, GpuTextureHandle_t texture, GpuSamplerHandle_t sampler) override;
    void bindStorageBuffer(EShaderStage stage, uint32_t slot, GpuBufferHandle_t buffer) override;
    void setUniformBytes(EShaderStage stage, uint32_t slot, std::span<const std::byte> data) override;
    void setViewport(const GpuViewport_t& viewport) override;
    void setScissor(const GpuScissor_t& scissor) override;
    void draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex) override;
    void drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex) override;

    void updateBuffer(GpuBufferHandle_t buffer, uint32_t offsetBytes, std::span<const std::byte> data, EGpuUpdateMode mode) override;
    void uploadTexture(const GpuTextureRegion_t& region, std::span<const std::byte> pixels) override;
    void copyTexture(const GpuTextureRegion_t& from, const GpuTextureRegion_t& to) override;
    void blitTexture(const GpuTextureRegion_t& from, const GpuTextureRegion_t& to, EGpuFilter filter) override;
    void generateMips(GpuTextureHandle_t texture) override;

    void pushDebugGroup(const char* name) override;
    void popDebugGroup() override;

    using IGraphics::readTexture;
    [[nodiscard]] std::vector<std::byte> readTexture(const GpuTextureRegion_t& region) override;
    [[nodiscard]] std::vector<std::byte> readBuffer(GpuBufferHandle_t buffer, uint32_t offsetBytes, uint32_t sizeBytes) override;

    [[nodiscard]] bool supportsStorageWrite(EGpuFormat format) const override;
    [[nodiscard]] GpuComputePipelineHandle_t createComputePipeline(const GpuComputePipelineDesc_t& desc) override;
    void destroy(GpuComputePipelineHandle_t handle) override;
    void beginComputePass(const GpuComputePassDesc_t& pass) override;
    void endComputePass() override;
    void bindComputePipeline(GpuComputePipelineHandle_t pipeline) override;
    void dispatch(uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ) override;

    [[nodiscard]] std::span<const GpuPassTime_t> gpuTimes() const override { return m_times; }

private:
    struct UniformSlot_t {
        std::array<std::byte, kGpuMaxUniformBytes> data{};
        uint32_t size = 0;
        bool dirty = false;
    };
    struct TextureSlot_t {
        SDL_GPUTexture* texture = nullptr;
        SDL_GPUSampler* sampler = nullptr;
        bool dirty = false;
    };
    struct StorageSlot_t {
        SDL_GPUBuffer* buffer = nullptr;
        bool dirty = false;
    };
    static constexpr size_t kDrawStageCount = 2;  // vertex, fragment
    static constexpr size_t kStageCount = 3;
    static constexpr size_t kComputeStage = static_cast<size_t>(EShaderStage::kCompute);

    void fail(std::string message);
    [[nodiscard]] bool applyPresentMode(bool vsync);
    // The command buffer everything is recorded into, acquired on first use. nullptr when there is no device.
    [[nodiscard]] SDL_GPUCommandBuffer* commands();
    // Outside any pass with a command buffer; otherwise records `what` as the error and returns nullptr.
    [[nodiscard]] SDL_GPUCommandBuffer* copyCommands(const char* what);
    void submitCommands();
    // graphics_gpu_times: each pass, and the copies between two passes, in a command buffer of its own.
    void bindVars(IVars* vars);
    static void onVarChange(const VarChange_t& change, void* user);
    void applyMeasuring();
    void sendMeasured(std::string name, EGpuPassKind kind);
    void sendCopies();  // what was recorded since the last pass; does nothing when not measuring or inside a pass
    [[nodiscard]] SDL_GPUTexture* standInFor(uint32_t width, uint32_t height);
    void present();
    void releaseNow(const SdlPendingRelease_t& item);
    void release(SdlPendingRelease_t item);
    void releasePending();
    void markStageDirty(size_t stage);
    void clearStageBindings(size_t stage);
    [[nodiscard]] bool prepareDraw();
    void endOpenPass();
    [[nodiscard]] GpuShaderHandle_t createComputeShader(const GpuShaderDesc_t& desc);
    // What stops a dispatch: something the pipeline declares is not bound, or the pass writes it. "" when nothing does.
    [[nodiscard]] std::string missingForDispatch() const;
    // Fills width/height of an empty region from the texture's mip size. nullptr if the texture is gone or the
    // region is outside it.
    [[nodiscard]] const SdlTexture_t* resolve(GpuTextureRegion_t& region) const;

    GpuCaps_t m_caps;
    mutable GpuStats_t m_stats;
    std::string m_lastError;
    std::string m_backendName;

    SDL_Window* m_window = nullptr;
    SDL_GPUDevice* m_device = nullptr;
    SDL_GPUCommandBuffer* m_commands = nullptr;
    SDL_GPURenderPass* m_pass = nullptr;
    bool m_passDebugGroup = false;

    IVars* m_vars = nullptr;
    bool m_measuringWanted = false;  // the variable
    bool m_measuring = false;        // what the commands being recorded follow: changes only between frames
    uint32_t m_measuredGroups = 0;   // open pushDebugGroup calls while measuring
    std::string m_passName;          // of the open pass while measuring
    std::vector<GpuPassTime_t> m_newTimes;
    std::vector<GpuPassTime_t> m_times;
    // A swapchain image belongs to the one command buffer that acquired it. While measuring that one is kept for the
    // end of the frame, and the passes draw into a texture of the same size and format.
    SDL_GPUCommandBuffer* m_presentCommands = nullptr;
    SDL_GPUTexture* m_swapchainImage = nullptr;
    SDL_GPUTexture* m_standIn = nullptr;
    uint32_t m_standInWidth = 0;
    uint32_t m_standInHeight = 0;
    SDL_GPUComputePass* m_computePass = nullptr;
    uint32_t m_writtenTextureCount = 0;  // what the open compute pass writes
    uint32_t m_writtenBufferCount = 0;
    std::array<SDL_GPUTexture*, kGpuMaxWriteTextures> m_writtenTextures{};
    std::array<SDL_GPUBuffer*, kGpuMaxWriteBuffers> m_writtenBuffers{};
    std::optional<ComputeLayout_t> m_computeLayout;  // of the bound compute pipeline
    GpuTextureHandle_t m_swapchainHandle;
    bool m_frameActive = false;
    std::vector<SdlPendingRelease_t> m_pending;

    bool m_pipelineBound = false;
    std::array<uint32_t, kDrawStageCount> m_uniformCounts{};
    std::array<std::array<UniformSlot_t, kGpuMaxUniformSlots>, kStageCount> m_uniforms;
    std::array<std::array<TextureSlot_t, kGpuMaxTextureSlots>, kStageCount> m_textureSlots;
    std::array<std::array<StorageSlot_t, kGpuMaxStorageSlots>, kStageCount> m_storageSlots;

    CHandlePool<GpuBufferHandle_t, SdlBuffer_t> m_buffers;
    CHandlePool<GpuTextureHandle_t, SdlTexture_t> m_textures;
    CHandlePool<GpuSamplerHandle_t, SdlSampler_t> m_samplers;
    CHandlePool<GpuShaderHandle_t, SdlShader_t> m_shaders;
    CHandlePool<GpuPipelineHandle_t, SdlPipeline_t> m_pipelines;
    CHandlePool<GpuComputePipelineHandle_t, SdlComputePipeline_t> m_computePipelines;
};

}  // namespace zigzag
