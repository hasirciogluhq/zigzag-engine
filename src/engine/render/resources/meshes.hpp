#pragma once

#include "engine/core/handle_pool.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/render_types.hpp"

#include <cstdint>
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

}  // namespace zigzag
