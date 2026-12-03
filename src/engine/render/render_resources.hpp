#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/render_types.hpp"
#include "engine/core/handle_pool.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

namespace zigzag {

inline constexpr EGpuFormat kHdrFormat = EGpuFormat::kRgba16Float;

struct GpuMesh_t {
    GpuBufferHandle_t vertexBuffer;
    GpuBufferHandle_t indexBuffer;
    uint32_t indexCount = 0;
    EIndexType indexType = EIndexType::kUint32;
    EVertexLayout layout = EVertexLayout::kPosNormalUv;
    glm::vec3 center{0.0f};  // of the bounds in model space (transparent sorting)
};

[[nodiscard]] constexpr EGpuIndexType toGpuIndexType(EIndexType type) {
    return type == EIndexType::kUint16 ? EGpuIndexType::kUint16 : EGpuIndexType::kUint32;
}

// Meshes by handle. find() pointers stay valid until the next createMesh().
class CMeshes {
public:
    void bind(IGraphics* graphics) { m_graphics = graphics; }
    void destroyAll();
    [[nodiscard]] MeshHandle_t create(const MeshDesc_t& desc, std::string& error);
    void destroy(MeshHandle_t handle);
    [[nodiscard]] const GpuMesh_t* find(MeshHandle_t handle) const { return m_pool.get(handle); }
    [[nodiscard]] uint32_t count() const { return m_pool.count(); }

private:
    IGraphics* m_graphics = nullptr;
    CHandlePool<MeshHandle_t, GpuMesh_t> m_pool;
};

// A vertex buffer rewritten every frame; grows by doubling.
class CDynamicBuffer {
public:
    // Outside a render pass. false: the buffer could not be made (nothing uploaded).
    bool upload(IGraphics& graphics, std::span<const std::byte> bytes, const char* debugName);
    void destroy(IGraphics& graphics);
    [[nodiscard]] GpuBufferHandle_t buffer() const { return m_buffer; }

private:
    GpuBufferHandle_t m_buffer;
    uint32_t m_capacity = 0;
};

enum class ETargetUse : uint8_t { kHdr, kDepth, kOutput };

// Textures by use, size and format, kept while they are used: the HDR colour and depth of each view, the
// intermediate image of a view that covers part of its target. Views are recorded one after another, so views of
// one size share their textures. A texture unused for a few frames is freed.
class CTargetPool {
public:
    [[nodiscard]] GpuTextureHandle_t acquire(IGraphics& graphics, ETargetUse use, uint32_t width, uint32_t height,
                                             EGpuFormat format);
    void endFrame(IGraphics& graphics);  // frees what was not used recently
    void destroyAll(IGraphics& graphics);

private:
    struct Entry_t {
        GpuTextureHandle_t texture;
        ETargetUse use = ETargetUse::kHdr;
        uint32_t width = 0;
        uint32_t height = 0;
        EGpuFormat format = EGpuFormat::kUndefined;
        uint64_t lastFrame = 0;
    };
    std::vector<Entry_t> m_entries;
    uint64_t m_frame = 1;
};

// A vertex + fragment shader of the renderer's own (assets/shaders/render_*.hlsl) turned into GPU shaders once
// IShaders has the bytecode, and again after a hot reload. Never waits.
class CShaderPair {
public:
    void load(IShaders& shaders, std::string_view name);
    // true when GPU shaders exist; `changed` is set when they were (re)made in this call (pipelines must follow).
    bool update(IGraphics& graphics, IShaders& shaders, bool& changed, std::string& error);
    void destroy(IGraphics& graphics);
    [[nodiscard]] GpuShaderHandle_t vertex() const { return m_vertex; }
    [[nodiscard]] GpuShaderHandle_t fragment() const { return m_fragment; }

private:
    std::string m_name;
    ShaderId_t m_vertexId = 0;
    ShaderId_t m_fragmentId = 0;
    uint32_t m_vertexVersion = 0;
    uint32_t m_fragmentVersion = 0;
    GpuShaderHandle_t m_vertex;
    GpuShaderHandle_t m_fragment;
};

}  // namespace zigzag
