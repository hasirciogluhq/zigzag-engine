#pragma once

#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_shaders.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace zigzag {

// Draw2D001 on IGraphics. submit() copies lists into one frame buffer (transforms applied on the CPU, so commands with
// different transforms still merge); flush() uploads once, merges neighbouring commands with equal state and records
// one render pass into the target. Texture ids are never reused (a counter), so a stale id simply finds nothing.
class CDraw2D final : public IDraw2D {
public:
    bool initialize(const Draw2DDesc_t& desc) override;
    void shutdown() override;
    const std::string& lastError() const override { return m_lastError; }

    Draw2DTexture_t createTexture(const Draw2DTextureDesc_t& desc, std::span<const std::byte> pixels) override;
    bool updateTexture(Draw2DTexture_t texture, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                       std::span<const std::byte> pixels) override;
    void destroyTexture(Draw2DTexture_t texture) override;
    Draw2DTexture_t wrapTexture(uint64_t graphicsTexture, uint32_t width, uint32_t height) override;

    void submit(const Draw2DList_t& list) override;
    void flush(uint64_t graphicsTexture, uint32_t width, uint32_t height) override;

    Draw2DStats_t stats() const override { return m_stats; }

private:
    struct Texture_t {
        GpuTextureHandle_t handle;
        GpuSamplerHandle_t sampler;
        uint32_t width = 0;
        uint32_t height = 0;
        EDraw2DFormat format = EDraw2DFormat::kRgba8;
        bool wrapped = false;  // owned by IGraphics' user: never destroyed here
    };

    // A command as stored for the frame: indices are absolute in m_indices / m_vertices, the transform is applied.
    struct Batch_t {
        Draw2DTexture_t texture = kNoDraw2DTexture;
        EDraw2DMode mode = EDraw2DMode::kColor;
        EDraw2DBlend blend = EDraw2DBlend::kAlpha;
        Draw2DRect_t scissor;
        Draw2DRect_t clip;
        float clipRadius = 0.0f;
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
    };

    struct Pipeline_t {
        EGpuFormat format = EGpuFormat::kUndefined;
        EDraw2DBlend blend = EDraw2DBlend::kAlpha;
        GpuPipelineHandle_t handle;
    };

    struct Target_t {
        GpuTextureHandle_t texture;
        EGpuFormat format = EGpuFormat::kUndefined;
    };

    void addCommand(const Draw2DList_t& list, const Draw2DCommand_t& command, std::optional<uint32_t>& plainBase);
    [[nodiscard]] std::optional<Target_t> resolveTarget(uint64_t graphicsTexture);
    [[nodiscard]] bool shadersReady();
    [[nodiscard]] GpuShaderHandle_t createShader(ShaderId_t id, EShaderStage stage);
    [[nodiscard]] GpuPipelineHandle_t pipelineFor(EGpuFormat format, EDraw2DBlend blend);
    void destroyPipelines();
    [[nodiscard]] bool uploadGeometry();
    void mergeBatches();
    void record(const Target_t& target, uint32_t width, uint32_t height);
    [[nodiscard]] const Texture_t* findTexture(Draw2DTexture_t texture) const;
    void forgetFrame();

    IGraphics* m_graphics = nullptr;
    IShaders* m_shaders = nullptr;
    std::string m_lastError;

    ShaderId_t m_vertexId = 0;
    ShaderId_t m_fragmentId = 0;
    uint32_t m_vertexVersion = 0;  // the IShaders version the shader objects were made from
    uint32_t m_fragmentVersion = 0;
    GpuShaderHandle_t m_vertexShader;
    GpuShaderHandle_t m_fragmentShader;
    std::vector<Pipeline_t> m_pipelines;

    std::array<GpuSamplerHandle_t, 4> m_samplers{};  // [filter * 2 + wrap]
    Texture_t m_white;
    std::unordered_map<Draw2DTexture_t, Texture_t> m_textures;
    Draw2DTexture_t m_nextTexture = 1;

    GpuBufferHandle_t m_vertexBuffer;
    GpuBufferHandle_t m_indexBuffer;
    uint32_t m_vertexCapacity = 0;  // bytes
    uint32_t m_indexCapacity = 0;   // bytes

    // This frame, until flush.
    std::vector<Draw2DVertex_t> m_vertices;
    std::vector<uint32_t> m_indices;
    std::vector<Batch_t> m_batches;
    std::vector<Batch_t> m_merged;
    uint32_t m_lists = 0;
    uint32_t m_commands = 0;

    Draw2DStats_t m_stats;
};

}  // namespace zigzag
