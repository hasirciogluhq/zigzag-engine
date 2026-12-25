#pragma once

#include "engine/core/handle_pool.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/render_types.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include <glm/vec3.hpp>

namespace zigzag {

struct GpuMesh_t {
    GpuBufferHandle_t vertexBuffer;
    GpuBufferHandle_t indexBuffer;
    uint32_t indexCount = 0;
    EIndexType indexType = EIndexType::kUint32;
    EVertexLayout layout = EVertexLayout::kPosNormalUv;
    glm::vec3 center{0.0f};  // of the bounds in model space (transparent sorting)
    uint32_t maxVertices = 0;  // dynamic meshes; 0: static
    uint32_t maxIndices = 0;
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
    // A dynamic mesh's new content. false: refused, the mesh is unchanged.
    bool update(MeshHandle_t handle, std::span<const std::byte> vertices, std::span<const std::byte> indices, std::string& error);
    [[nodiscard]] const GpuMesh_t* find(MeshHandle_t handle) const { return m_pool.get(handle); }
    [[nodiscard]] uint32_t count() const { return m_pool.count(); }

private:
    [[nodiscard]] MeshHandle_t createDynamic(const MeshDesc_t& desc, std::string& error);
    void write(GpuMesh_t& mesh, std::span<const std::byte> vertices, std::span<const std::byte> indices);

    IGraphics* m_graphics = nullptr;
    CHandlePool<MeshHandle_t, GpuMesh_t> m_pool;
};

}  // namespace zigzag
