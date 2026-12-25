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

// Why a dynamic mesh cannot take this content; nullptr: it can.
const char* refusal(std::span<const std::byte> vertices, std::span<const std::byte> indices, uint32_t stride, uint32_t indexBytes,
                    uint32_t maxVertices, uint32_t maxIndices) {
    if (vertices.size() % stride != 0 || indices.size() % indexBytes != 0) {
        return "the data is not a whole number of vertices / indices";
    }
    if (vertices.size() / stride > maxVertices || indices.size() / indexBytes > maxIndices) {
        return "more vertices or indices than the mesh has room for";
    }
    if (vertices.empty() && !indices.empty()) {
        return "indices without vertices";
    }
    return nullptr;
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
    if (desc.maxVertices != 0 || desc.maxIndices != 0) {
        return createDynamic(desc, error);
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

MeshHandle_t CMeshes::createDynamic(const MeshDesc_t& desc, std::string& error) {
    const uint32_t stride = vertexStride(desc.layout);
    const uint32_t indexBytes = indexSize(desc.indexType);
    const char* name = desc.debugName != nullptr ? desc.debugName : "";
    constexpr uint64_t kMaxBytes = std::numeric_limits<uint32_t>::max();
    const char* reason = nullptr;
    if (stride == 0 || desc.maxVertices == 0 || desc.maxIndices == 0) {
        reason = "a dynamic mesh needs both maxVertices and maxIndices";
    } else if (uint64_t{desc.maxVertices} * stride > kMaxBytes || uint64_t{desc.maxIndices} * indexBytes > kMaxBytes) {
        reason = "a buffer above 4 GB";
    } else {
        reason = refusal(desc.vertexData, desc.indexData, stride, indexBytes, desc.maxVertices, desc.maxIndices);
    }
    if (reason != nullptr) {
        error = std::string{"createMesh: "} + reason + " (" + name + ")";
        return {};
    }
    GpuMesh_t mesh{.indexType = desc.indexType, .layout = desc.layout, .maxVertices = desc.maxVertices, .maxIndices = desc.maxIndices};
    mesh.vertexBuffer = m_graphics->createBuffer(
        {.sizeBytes = desc.maxVertices * stride, .usage = EGpuBufferUsage::kVertex, .debugName = name}, {});
    mesh.indexBuffer = m_graphics->createBuffer(
        {.sizeBytes = desc.maxIndices * indexBytes, .usage = EGpuBufferUsage::kIndex, .debugName = name}, {});
    if (!mesh.vertexBuffer.valid() || !mesh.indexBuffer.valid()) {
        error = std::string{"createMesh: "} + m_graphics->lastError() + " (" + name + ")";
        m_graphics->destroy(mesh.vertexBuffer);
        m_graphics->destroy(mesh.indexBuffer);
        return {};
    }
    write(mesh, desc.vertexData, desc.indexData);
    return m_pool.create(mesh);
}

bool CMeshes::update(MeshHandle_t handle, std::span<const std::byte> vertices, std::span<const std::byte> indices, std::string& error) {
    GpuMesh_t* mesh = m_pool.get(handle);
    if (mesh == nullptr || mesh->maxVertices == 0) {
        error = mesh == nullptr ? "updateMesh: no such mesh" : "updateMesh: the mesh is static (MeshDesc_t::maxVertices)";
        return false;
    }
    if (const char* reason = refusal(vertices, indices, vertexStride(mesh->layout), indexSize(mesh->indexType), mesh->maxVertices,
                                     mesh->maxIndices)) {
        error = std::string{"updateMesh: "} + reason;
        return false;
    }
    write(*mesh, vertices, indices);
    return true;
}

// kDiscard: a buffer the GPU still reads is replaced behind its handle, not overwritten.
void CMeshes::write(GpuMesh_t& mesh, std::span<const std::byte> vertices, std::span<const std::byte> indices) {
    mesh.indexCount = static_cast<uint32_t>(indices.size() / indexSize(mesh.indexType));
    if (mesh.indexCount == 0) {
        return;  // draws nothing, so nothing to upload
    }
    mesh.center = boundsCenter(vertices, vertexStride(mesh.layout));
    m_graphics->updateBuffer(mesh.vertexBuffer, 0, vertices, EGpuUpdateMode::kDiscard);
    m_graphics->updateBuffer(mesh.indexBuffer, 0, indices, EGpuUpdateMode::kDiscard);
}

void CMeshes::destroy(MeshHandle_t handle) {
    if (auto mesh = m_pool.destroy(handle)) {
        m_graphics->destroy(mesh->vertexBuffer);
        m_graphics->destroy(mesh->indexBuffer);
    }
}

}  // namespace zigzag
