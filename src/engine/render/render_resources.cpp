#include "engine/render/render_resources.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

#include <glm/common.hpp>

namespace zigzag {
namespace {

constexpr uint64_t kTargetKeepFrames = 3;  // a pooled texture unused this many frames is freed
constexpr uint32_t kMinBufferBytes = 64 * 1024;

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

EShaderTarget shaderTarget(EGpuShaderFormat format) {
    switch (format) {
        case EGpuShaderFormat::kSpirv: return EShaderTarget::kSpirv;
        case EGpuShaderFormat::kMsl: return EShaderTarget::kMsl;
        case EGpuShaderFormat::kDxil: return EShaderTarget::kDxil;
    }
    return EShaderTarget::kSpirv;
}

GpuShaderHandle_t createShader(IGraphics& graphics, IShaders& shaders, ShaderId_t id, EShaderStage stage, const std::string& name,
                               std::string& error) {
    const EGpuShaderFormat format = graphics.capabilities().shaderFormat;
    const ShaderBytecode_t* code = shaders.bytecode(id, shaderTarget(format));
    const ShaderReflection_t* reflection = shaders.reflection(id);
    if (code == nullptr || reflection == nullptr) {
        error = "render: " + name + ": no bytecode for this device's shader format";
        return {};
    }
    const GpuShaderHandle_t shader = graphics.createShader({.stage = stage,
                                                            .format = format,
                                                            .code = std::as_bytes(std::span{code->bytes}),
                                                            .entryPoint = code->entry.c_str(),
                                                            .uniformBufferCount = reflection->uniformBufferCount(),
                                                            .samplerCount = reflection->samplerCount(),
                                                            .storageBufferCount = reflection->storageBufferCount(),
                                                            .debugName = name.c_str()});
    if (!shader.valid()) {
        error = "render: " + name + ": " + graphics.lastError();
    }
    return shader;
}

}  // namespace

// ---------------------------------------------------------------------------
// meshes
// ---------------------------------------------------------------------------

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

// ---------------------------------------------------------------------------
// dynamic buffer
// ---------------------------------------------------------------------------

bool CDynamicBuffer::upload(IGraphics& graphics, std::span<const std::byte> bytes, const char* debugName) {
    if (bytes.empty()) {
        return true;
    }
    if (!m_buffer.valid() || m_capacity < bytes.size()) {
        uint32_t capacity = std::max(m_capacity, kMinBufferBytes);
        while (capacity < bytes.size()) {
            capacity *= 2;
        }
        graphics.destroy(std::exchange(m_buffer, {}));
        m_buffer = graphics.createBuffer({.sizeBytes = capacity, .usage = EGpuBufferUsage::kVertex, .debugName = debugName}, {});
        m_capacity = m_buffer.valid() ? capacity : 0;
        if (!m_buffer.valid()) {
            return false;
        }
    }
    graphics.updateBuffer(m_buffer, 0, bytes, EGpuUpdateMode::kDiscard);
    return true;
}

void CDynamicBuffer::destroy(IGraphics& graphics) {
    graphics.destroy(std::exchange(m_buffer, {}));
    m_capacity = 0;
}

// ---------------------------------------------------------------------------
// target pool
// ---------------------------------------------------------------------------

GpuTextureHandle_t CTargetPool::acquire(IGraphics& graphics, ETargetUse use, uint32_t width, uint32_t height, EGpuFormat format) {
    for (Entry_t& entry : m_entries) {
        if (entry.use == use && entry.width == width && entry.height == height && entry.format == format) {
            entry.lastFrame = m_frame;
            return entry.texture;
        }
    }
    const bool depth = use == ETargetUse::kDepth;
    const EGpuTextureUsage usage = (depth ? EGpuTextureUsage::kDepthTarget : EGpuTextureUsage::kColorTarget) | EGpuTextureUsage::kSampled;
    const char* name = use == ETargetUse::kHdr ? "render-hdr" : depth ? "render-depth" : "render-output";
    const GpuTextureHandle_t texture =
        graphics.createTexture({.width = width, .height = height, .format = format, .usage = usage, .debugName = name}, {});
    if (texture.valid()) {
        m_entries.push_back({.texture = texture, .use = use, .width = width, .height = height, .format = format, .lastFrame = m_frame});
    }
    return texture;
}

void CTargetPool::endFrame(IGraphics& graphics) {
    std::erase_if(m_entries, [&](const Entry_t& entry) {
        if (m_frame - entry.lastFrame < kTargetKeepFrames) {
            return false;
        }
        graphics.destroy(entry.texture);
        return true;
    });
    ++m_frame;
}

void CTargetPool::destroyAll(IGraphics& graphics) {
    for (const Entry_t& entry : m_entries) {
        graphics.destroy(entry.texture);
    }
    m_entries.clear();
}

// ---------------------------------------------------------------------------
// own shaders
// ---------------------------------------------------------------------------

void CShaderPair::load(IShaders& shaders, std::string_view name) {
    m_name = name;
    m_vertexId = shaders.load(name, {.kind = EShaderKind::kVertex, .entry = "vertex_main"});
    m_fragmentId = shaders.load(name, {.kind = EShaderKind::kFragment, .entry = "fragment_main"});
}

bool CShaderPair::update(IGraphics& graphics, IShaders& shaders, bool& changed, std::string& error) {
    changed = false;
    const ShaderState_t vertex = shaders.state(m_vertexId);
    const ShaderState_t fragment = shaders.state(m_fragmentId);
    const bool have = m_vertex.valid() && m_fragment.valid();
    // Versions start at 1 with the first bytecode: equal non-zero versions mean "already made (or already failed)".
    if (m_vertexVersion != 0 && vertex.version == m_vertexVersion && fragment.version == m_fragmentVersion) {
        return have;
    }
    if (vertex.state != EShaderState::kReady || fragment.state != EShaderState::kReady) {
        if (vertex.state == EShaderState::kFailed || fragment.state == EShaderState::kFailed) {
            error = "render: " + m_name + ": " + (vertex.state == EShaderState::kFailed ? vertex.error : fragment.error);
        }
        return have;  // still compiling (or failed): keep what there is, never wait
    }
    const GpuShaderHandle_t newVertex = createShader(graphics, shaders, m_vertexId, EShaderStage::kVertex, m_name, error);
    const GpuShaderHandle_t newFragment = createShader(graphics, shaders, m_fragmentId, EShaderStage::kFragment, m_name, error);
    if (!newVertex.valid() || !newFragment.valid()) {
        graphics.destroy(newVertex);
        graphics.destroy(newFragment);
        m_vertexVersion = vertex.version;  // not retried every frame; the next hot reload tries again
        m_fragmentVersion = fragment.version;
        return have;
    }
    graphics.destroy(std::exchange(m_vertex, newVertex));
    graphics.destroy(std::exchange(m_fragment, newFragment));
    m_vertexVersion = vertex.version;
    m_fragmentVersion = fragment.version;
    changed = true;
    return true;
}

void CShaderPair::destroy(IGraphics& graphics) {
    graphics.destroy(std::exchange(m_vertex, {}));
    graphics.destroy(std::exchange(m_fragment, {}));
    m_vertexVersion = m_fragmentVersion = 0;
}

}  // namespace zigzag
