#include "engine/render/resources/meshes.hpp"

#include <cstring>
#include <limits>
#include <span>

#include <glm/common.hpp>

namespace zigzag {
namespace {

// Position is the float3 at the start of the vertex in every layout.
glm::vec3 boundsCenter(std::span<const std::byte> vertices, uint32_t stride) {
    glm::vec3 low{std::numeric_limits<float>::max()};
    glm::vec3 high{std::numeric_limits<float>::lowest()};
    for (size_t offset = 0; offset + stride <= vertices.size(); offset += stride) {
        glm::vec3 position;
        std::memcpy(&position, vertices.data() + offset, sizeof(position));
        low = glm::min(low, position);
        high = glm::max(high, position);
    }
    return (low + high) * 0.5f;
}

}  // namespace

void CMeshes::destroyAll() {
    if (m_graphics == nullptr) {
        return;
    }
    m_pool.drain([this](GpuMesh_t& mesh) {
        m_graphics->destroy(mesh.vertexBuffer);
        m_graphics->destroy(mesh.indexBuffer);
    });
}

MeshHandle_t CMeshes::create(const MeshDesc_t& desc, std::string& error) {
    const uint32_t stride = vertexStride(desc.layout);
    const uint32_t indexBytes = indexSize(desc.indexType);
    const char* name = desc.debugName != nullptr ? desc.debugName : "";
    if (m_graphics == nullptr) {
        error = "createMesh: the renderer is not initialized";
        return {};
    }
    if (stride == 0 || desc.vertexData.empty() || desc.vertexData.size() % stride != 0 || desc.indexData.empty() ||
        desc.indexData.size() % indexBytes != 0) {
        error = std::string{"createMesh: invalid vertex / index data ("} + name + ")";
        return {};
    }
    GpuMesh_t mesh{.indexCount = static_cast<uint32_t>(desc.indexData.size() / indexBytes),
                   .indexType = desc.indexType,
                   .layout = desc.layout,
                   .center = boundsCenter(desc.vertexData, stride)};
    mesh.vertexBuffer = m_graphics->createBuffer({.sizeBytes = static_cast<uint32_t>(desc.vertexData.size()),
                                                  .usage = EGpuBufferUsage::kVertex, .debugName = name}, desc.vertexData);
    mesh.indexBuffer = m_graphics->createBuffer({.sizeBytes = static_cast<uint32_t>(desc.indexData.size()),
                                                 .usage = EGpuBufferUsage::kIndex, .debugName = name}, desc.indexData);
    if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
        m_graphics->destroy(mesh.vertexBuffer);
        m_graphics->destroy(mesh.indexBuffer);
        error = std::string{"createMesh: "} + m_graphics->lastError() + " (" + name + ")";
        return {};
    }
    return m_pool.create(mesh);
}

void CMeshes::destroy(MeshHandle_t handle) {
    if (auto mesh = m_pool.destroy(handle)) {
        m_graphics->destroy(mesh->vertexBuffer);
        m_graphics->destroy(mesh->indexBuffer);
    }
}

}  // namespace zigzag
