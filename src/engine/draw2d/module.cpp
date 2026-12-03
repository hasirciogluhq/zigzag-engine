#include "engine/draw2d/draw2d.hpp"
#include "engine/interface/create_interface.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

namespace {

constexpr const char* kShaderName = "draw2d";  // assets/shaders/draw2d.hlsl
constexpr uint32_t kMinBufferBytes = 64 * 1024;

// Match the cbuffers of draw2d.hlsl (float4 only).
struct VertexUniforms_t {
    glm::vec4 targetSize{0.0f};
};

struct FragmentUniforms_t {
    glm::vec4 clipRect{0.0f};
    glm::vec4 params{0.0f};  // clip radius, mode, rounded clip on, unused
};

[[nodiscard]] EShaderTarget shaderTarget(EGpuShaderFormat format) {
    switch (format) {
        case EGpuShaderFormat::kSpirv: return EShaderTarget::kSpirv;
        case EGpuShaderFormat::kMsl: return EShaderTarget::kMsl;
        case EGpuShaderFormat::kDxil: return EShaderTarget::kDxil;
    }
    return EShaderTarget::kSpirv;
}

[[nodiscard]] EGpuBlend gpuBlend(EDraw2DBlend blend) {
    switch (blend) {
        case EDraw2DBlend::kAlpha: return EGpuBlend::kAlpha;
        case EDraw2DBlend::kAdditive: return EGpuBlend::kAdditive;
        case EDraw2DBlend::kOpaque: return EGpuBlend::kNone;
        case EDraw2DBlend::kMultiply: return EGpuBlend::kMultiply;
    }
    return EGpuBlend::kAlpha;
}

[[nodiscard]] uint32_t pixelBytes(EDraw2DFormat format) { return format == EDraw2DFormat::kR8 ? 1 : 4; }

[[nodiscard]] uint32_t samplerIndex(EDraw2DFilter filter, EDraw2DWrap wrap) {
    return static_cast<uint32_t>(filter) * 2 + static_cast<uint32_t>(wrap);
}

[[nodiscard]] bool sameRect(const Draw2DRect_t& a, const Draw2DRect_t& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

// The scissor of a command in whole target pixels (edges rounded to the nearest pixel), cut to the target.
[[nodiscard]] GpuScissor_t toScissor(const Draw2DRect_t& rect, uint32_t width, uint32_t height) {
    if (rect.width <= 0.0f) {
        return {.x = 0, .y = 0, .width = width, .height = height};
    }
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);
    const float x0 = std::clamp(std::round(rect.x), 0.0f, w);
    const float y0 = std::clamp(std::round(rect.y), 0.0f, h);
    const float x1 = std::clamp(std::round(rect.x + rect.width), 0.0f, w);
    const float y1 = std::clamp(std::round(rect.y + rect.height), 0.0f, h);
    if (x1 <= x0 || y1 <= y0) {
        return {};
    }
    return {.x = static_cast<int32_t>(x0), .y = static_cast<int32_t>(y0), .width = static_cast<uint32_t>(x1 - x0),
            .height = static_cast<uint32_t>(y1 - y0)};
}

}  // namespace

// --- lifecycle ---

bool CDraw2D::initialize(const Draw2DDesc_t& desc) {
    shutdown();
    if (desc.graphics == nullptr || desc.shaders == nullptr) {
        m_lastError = "draw2d: initialize needs graphics and shaders";
        return false;
    }
    m_graphics = desc.graphics;
    m_shaders = desc.shaders;
    m_lastError.clear();

    for (const EDraw2DFilter filter : {EDraw2DFilter::kLinear, EDraw2DFilter::kNearest}) {
        for (const EDraw2DWrap wrap : {EDraw2DWrap::kClamp, EDraw2DWrap::kRepeat}) {
            const EGpuFilter gpuFilter = filter == EDraw2DFilter::kNearest ? EGpuFilter::kNearest : EGpuFilter::kLinear;
            const EGpuAddressMode address = wrap == EDraw2DWrap::kRepeat ? EGpuAddressMode::kRepeat : EGpuAddressMode::kClamp;
            const GpuSamplerHandle_t sampler = m_graphics->createSampler({.minFilter = gpuFilter,
                                                                          .magFilter = gpuFilter,
                                                                          .mipFilter = gpuFilter,
                                                                          .addressU = address,
                                                                          .addressV = address,
                                                                          .addressW = address,
                                                                          .debugName = "draw2d"});
            if (!sampler) {
                m_lastError = std::string("draw2d: sampler: ") + m_graphics->lastError();
                shutdown();
                return false;
            }
            m_samplers[samplerIndex(filter, wrap)] = sampler;
        }
    }

    const std::array<std::byte, 4> white{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
    m_white.handle = m_graphics->createTexture({.width = 1, .height = 1, .format = EGpuFormat::kRgba8Unorm, .debugName = "draw2d white"}, white);
    if (!m_white.handle) {
        m_lastError = std::string("draw2d: white texture: ") + m_graphics->lastError();
        shutdown();
        return false;
    }
    m_white.sampler = m_samplers[samplerIndex(EDraw2DFilter::kNearest, EDraw2DWrap::kClamp)];
    m_white.width = 1;
    m_white.height = 1;

    // The bytecode arrives in a later IShaders::pump(); flush draws nothing until then.
    m_vertexId = m_shaders->load(kShaderName, {.kind = EShaderKind::kVertex, .entry = "vertexMain"});
    m_fragmentId = m_shaders->load(kShaderName, {.kind = EShaderKind::kFragment, .entry = "fragmentMain"});
    return true;
}

void CDraw2D::shutdown() {
    if (m_graphics != nullptr) {
        destroyPipelines();
        m_graphics->destroy(m_vertexShader);
        m_graphics->destroy(m_fragmentShader);
        for (const auto& [id, texture] : m_textures) {
            if (!texture.wrapped) {
                m_graphics->destroy(texture.handle);
            }
        }
        m_graphics->destroy(m_white.handle);
        for (const GpuSamplerHandle_t sampler : m_samplers) {
            m_graphics->destroy(sampler);
        }
        m_graphics->destroy(m_vertexBuffer);
        m_graphics->destroy(m_indexBuffer);
    }
    m_graphics = nullptr;
    m_shaders = nullptr;
    m_vertexId = 0;
    m_fragmentId = 0;
    m_vertexVersion = 0;
    m_fragmentVersion = 0;
    m_vertexShader = {};
    m_fragmentShader = {};
    m_pipelines.clear();
    m_samplers = {};
    m_white = {};
    m_textures.clear();
    m_vertexBuffer = {};
    m_indexBuffer = {};
    m_vertexCapacity = 0;
    m_indexCapacity = 0;
    forgetFrame();
    m_stats = {};
}

// --- textures ---

Draw2DTexture_t CDraw2D::createTexture(const Draw2DTextureDesc_t& desc, std::span<const std::byte> pixels) {
    if (m_graphics == nullptr) {
        m_lastError = "draw2d: createTexture before initialize";
        return kNoDraw2DTexture;
    }
    if (desc.width == 0 || desc.height == 0) {
        m_lastError = "draw2d: createTexture with an empty size";
        return kNoDraw2DTexture;
    }
    const uint64_t expected = static_cast<uint64_t>(desc.width) * desc.height * pixelBytes(desc.format);
    if (!pixels.empty() && pixels.size() != expected) {
        m_lastError = "draw2d: createTexture: pixels do not match width * height * bytes per pixel";
        return kNoDraw2DTexture;
    }
    const GpuTextureDesc_t gpuDesc{.width = desc.width,
                                   .height = desc.height,
                                   .format = desc.format == EDraw2DFormat::kR8 ? EGpuFormat::kR8Unorm : EGpuFormat::kRgba8Unorm,
                                   .usage = EGpuTextureUsage::kSampled,
                                   .debugName = desc.name.c_str()};
    const GpuTextureHandle_t handle = m_graphics->createTexture(gpuDesc, pixels);
    if (!handle) {
        m_lastError = std::string("draw2d: createTexture: ") + m_graphics->lastError();
        return kNoDraw2DTexture;
    }
    const Draw2DTexture_t id = m_nextTexture++;
    m_textures.emplace(id, Texture_t{.handle = handle,
                                     .sampler = m_samplers[samplerIndex(desc.filter, desc.wrap)],
                                     .width = desc.width,
                                     .height = desc.height,
                                     .format = desc.format});
    return id;
}

bool CDraw2D::updateTexture(Draw2DTexture_t texture, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                            std::span<const std::byte> pixels) {
    const auto found = m_textures.find(texture);
    if (found == m_textures.end()) {
        return false;  // unknown or destroyed: ignored
    }
    const Texture_t& entry = found->second;
    if (entry.wrapped) {
        m_lastError = "draw2d: updateTexture on a wrapped texture (update it through IGraphics)";
        return false;
    }
    if (width == 0 || height == 0 || static_cast<uint64_t>(x) + width > entry.width ||
        static_cast<uint64_t>(y) + height > entry.height) {
        m_lastError = "draw2d: updateTexture rectangle outside the texture";
        return false;
    }
    if (pixels.size() != static_cast<uint64_t>(width) * height * pixelBytes(entry.format)) {
        m_lastError = "draw2d: updateTexture: pixels do not match width * height * bytes per pixel";
        return false;
    }
    m_graphics->uploadTexture({.texture = entry.handle, .x = x, .y = y, .width = width, .height = height}, pixels);
    return true;
}

void CDraw2D::destroyTexture(Draw2DTexture_t texture) {
    const auto found = m_textures.find(texture);
    if (found == m_textures.end()) {
        return;
    }
    if (!found->second.wrapped) {
        m_graphics->destroy(found->second.handle);
    }
    m_textures.erase(found);
}

Draw2DTexture_t CDraw2D::wrapTexture(uint64_t graphicsTexture, uint32_t width, uint32_t height) {
    if (m_graphics == nullptr) {
        m_lastError = "draw2d: wrapTexture before initialize";
        return kNoDraw2DTexture;
    }
    const GpuTextureHandle_t handle = unpackGraphicsTexture(graphicsTexture);
    if (!handle || m_graphics->textureInfo(handle).format == EGpuFormat::kUndefined) {
        m_lastError = "draw2d: wrapTexture: not a live IGraphics texture";
        return kNoDraw2DTexture;
    }
    const Draw2DTexture_t id = m_nextTexture++;
    m_textures.emplace(id, Texture_t{.handle = handle,
                                     .sampler = m_samplers[samplerIndex(EDraw2DFilter::kLinear, EDraw2DWrap::kClamp)],
                                     .width = width,
                                     .height = height,
                                     .wrapped = true});
    return id;
}

const CDraw2D::Texture_t* CDraw2D::findTexture(Draw2DTexture_t texture) const {
    if (texture == kNoDraw2DTexture) {
        return &m_white;
    }
    const auto found = m_textures.find(texture);
    return found == m_textures.end() ? nullptr : &found->second;
}

// --- submit ---

void CDraw2D::submit(const Draw2DList_t& list) {
    ++m_lists;
    std::optional<uint32_t> plainBase;  // where the untransformed vertices of this list start, once copied
    for (const Draw2DCommand_t& command : list.commands) {
        ++m_commands;
        addCommand(list, command, plainBase);
    }
}

void CDraw2D::addCommand(const Draw2DList_t& list, const Draw2DCommand_t& command, std::optional<uint32_t>& plainBase) {
    if (command.indexCount == 0) {
        return;
    }
    if (static_cast<uint64_t>(command.firstIndex) + command.indexCount > list.indices.size()) {
        m_lastError = "draw2d: a command reads past the list's indices (dropped)";
        return;
    }
    const std::span<const uint32_t> indices = list.indices.subspan(command.firstIndex, command.indexCount);
    uint64_t lowest = std::numeric_limits<uint64_t>::max();
    uint64_t highest = 0;
    for (const uint32_t index : indices) {
        const uint64_t vertex = static_cast<uint64_t>(index) + command.baseVertex;
        lowest = std::min(lowest, vertex);
        highest = std::max(highest, vertex);
    }
    if (highest >= list.vertices.size()) {
        m_lastError = "draw2d: a command reads past the list's vertices (dropped)";
        return;
    }

    m_batches.push_back(Batch_t{.texture = command.texture,
                                .mode = command.mode,
                                .blend = command.blend,
                                .scissor = command.scissor,
                                .clip = command.clip,
                                .clipRadius = command.clipRadius,
                                .firstIndex = static_cast<uint32_t>(m_indices.size()),
                                .indexCount = command.indexCount});

    if (command.transform == glm::mat3x2(1.0f)) {
        // Identity: the list's vertices are copied once and shared by all its identity commands.
        if (!plainBase) {
            plainBase = static_cast<uint32_t>(m_vertices.size());
            m_vertices.insert(m_vertices.end(), list.vertices.begin(), list.vertices.end());
        }
        for (const uint32_t index : indices) {
            m_indices.push_back(*plainBase + index + command.baseVertex);
        }
        return;
    }
    // Transformed: a copy of the vertex range this command uses, moved on the CPU, so the GPU state stays the same
    // and commands with different transforms still merge.
    const uint32_t base = static_cast<uint32_t>(m_vertices.size());
    for (uint64_t vertex = lowest; vertex <= highest; ++vertex) {
        Draw2DVertex_t moved = list.vertices[vertex];
        moved.position = command.transform * glm::vec3(moved.position, 1.0f);
        m_vertices.push_back(moved);
    }
    for (const uint32_t index : indices) {
        m_indices.push_back(base + static_cast<uint32_t>(static_cast<uint64_t>(index) + command.baseVertex - lowest));
    }
}

// --- flush ---

void CDraw2D::flush(uint64_t graphicsTexture, uint32_t width, uint32_t height) {
    m_stats = Draw2DStats_t{.lists = m_lists,
                            .commands = m_commands,
                            .textures = static_cast<uint32_t>(m_textures.size())};
    if (m_batches.empty() || m_graphics == nullptr || width == 0 || height == 0) {
        forgetFrame();
        return;
    }
    const std::optional<Target_t> target = resolveTarget(graphicsTexture);
    if (target && shadersReady() && uploadGeometry()) {
        m_stats.vertices = static_cast<uint32_t>(m_vertices.size());
        m_stats.indices = static_cast<uint32_t>(m_indices.size());
        mergeBatches();
        record(*target, width, height);
    }
    forgetFrame();
}

std::optional<CDraw2D::Target_t> CDraw2D::resolveTarget(uint64_t graphicsTexture) {
    if (graphicsTexture == 0) {
        const std::optional<GpuFrame_t> frame = m_graphics->currentFrame();
        if (!frame) {
            m_lastError = "draw2d: flush(0) without a swapchain image (outside beginFrame / endFrame, or off-screen)";
            return std::nullopt;
        }
        return Target_t{.texture = frame->target, .format = frame->format};
    }
    const GpuTextureHandle_t texture = unpackGraphicsTexture(graphicsTexture);
    const GpuTextureInfo_t info = m_graphics->textureInfo(texture);
    if (info.format == EGpuFormat::kUndefined) {
        m_lastError = "draw2d: flush target is not a live IGraphics texture";
        return std::nullopt;
    }
    return Target_t{.texture = texture, .format = info.format};
}

// True when shader objects exist. Never waits: while the first compile runs it says so in lastError(); after a hot
// reload the new bytecode replaces the old objects (and every pipeline) at the next flush.
bool CDraw2D::shadersReady() {
    const ShaderState_t vertex = m_shaders->state(m_vertexId);
    const ShaderState_t fragment = m_shaders->state(m_fragmentId);
    const bool haveShaders = m_vertexShader.valid() && m_fragmentShader.valid();
    if (haveShaders && vertex.version == m_vertexVersion && fragment.version == m_fragmentVersion) {
        return true;
    }
    if (vertex.state != EShaderState::kReady || fragment.state != EShaderState::kReady) {
        if (vertex.state == EShaderState::kFailed) {
            m_lastError = "draw2d: vertex shader failed: " + vertex.error;
        } else if (fragment.state == EShaderState::kFailed) {
            m_lastError = "draw2d: fragment shader failed: " + fragment.error;
        } else {
            m_lastError = "draw2d: shaders are compiling; nothing drawn";
        }
        return haveShaders;
    }
    const GpuShaderHandle_t newVertex = createShader(m_vertexId, EShaderStage::kVertex);
    const GpuShaderHandle_t newFragment = createShader(m_fragmentId, EShaderStage::kFragment);
    if (!newVertex || !newFragment) {
        m_graphics->destroy(newVertex);
        m_graphics->destroy(newFragment);
        return haveShaders;  // error set by createShader; keep the old objects if there are any
    }
    destroyPipelines();
    m_graphics->destroy(m_vertexShader);
    m_graphics->destroy(m_fragmentShader);
    m_vertexShader = newVertex;
    m_fragmentShader = newFragment;
    m_vertexVersion = vertex.version;
    m_fragmentVersion = fragment.version;
    return true;
}

GpuShaderHandle_t CDraw2D::createShader(ShaderId_t id, EShaderStage stage) {
    const EGpuShaderFormat format = m_graphics->capabilities().shaderFormat;
    const ShaderBytecode_t* code = m_shaders->bytecode(id, shaderTarget(format));
    const ShaderReflection_t* reflection = m_shaders->reflection(id);
    if (code == nullptr || reflection == nullptr) {
        m_lastError = "draw2d: no bytecode for this device's shader format";
        return {};
    }
    const GpuShaderHandle_t shader = m_graphics->createShader({.stage = stage,
                                                               .format = format,
                                                               .code = std::as_bytes(std::span(code->bytes)),
                                                               .entryPoint = code->entry.c_str(),
                                                               .uniformBufferCount = reflection->uniformBufferCount(),
                                                               .samplerCount = reflection->samplerCount(),
                                                               .storageBufferCount = reflection->storageBufferCount(),
                                                               .debugName = "draw2d"});
    if (!shader) {
        m_lastError = std::string("draw2d: createShader: ") + m_graphics->lastError();
    }
    return shader;
}

// One pipeline per target format and blend mode, made the first time a flush needs it.
GpuPipelineHandle_t CDraw2D::pipelineFor(EGpuFormat format, EDraw2DBlend blend) {
    for (const Pipeline_t& pipeline : m_pipelines) {
        if (pipeline.format == format && pipeline.blend == blend) {
            return pipeline.handle;
        }
    }
    GpuPipelineDesc_t desc{.vertexShader = m_vertexShader, .fragmentShader = m_fragmentShader, .colorTargetCount = 1, .debugName = "draw2d"};
    desc.vertexLayout.bufferCount = 1;
    desc.vertexLayout.buffers[0] = {.stride = sizeof(Draw2DVertex_t)};
    desc.vertexLayout.attributeCount = 3;
    desc.vertexLayout.attributes[0] = {.location = 0, .format = EGpuVertexFormat::kFloat2, .offset = offsetof(Draw2DVertex_t, position)};
    desc.vertexLayout.attributes[1] = {.location = 1, .format = EGpuVertexFormat::kFloat2, .offset = offsetof(Draw2DVertex_t, uv)};
    desc.vertexLayout.attributes[2] = {.location = 2, .format = EGpuVertexFormat::kUByte4Norm, .offset = offsetof(Draw2DVertex_t, color)};
    desc.colorTargets[0] = {.format = format, .blend = gpuBlend(blend)};
    const GpuPipelineHandle_t handle = m_graphics->createPipeline(desc);
    if (!handle) {
        m_lastError = std::string("draw2d: createPipeline: ") + m_graphics->lastError();
        return {};
    }
    m_pipelines.push_back({.format = format, .blend = blend, .handle = handle});
    return handle;
}

void CDraw2D::destroyPipelines() {
    for (const Pipeline_t& pipeline : m_pipelines) {
        m_graphics->destroy(pipeline.handle);
    }
    m_pipelines.clear();
}

bool CDraw2D::uploadGeometry() {
    const auto ensure = [this](GpuBufferHandle_t& buffer, uint32_t& capacity, uint64_t needed, EGpuBufferUsage usage) {
        if (buffer.valid() && needed <= capacity) {
            return true;
        }
        const uint64_t size = std::max<uint64_t>({needed, static_cast<uint64_t>(capacity) * 2, kMinBufferBytes});
        if (size > std::numeric_limits<uint32_t>::max()) {
            m_lastError = "draw2d: frame too large";
            return false;
        }
        m_graphics->destroy(buffer);
        buffer = m_graphics->createBuffer({.sizeBytes = static_cast<uint32_t>(size), .usage = usage, .debugName = "draw2d"}, {});
        capacity = buffer.valid() ? static_cast<uint32_t>(size) : 0;
        if (!buffer) {
            m_lastError = std::string("draw2d: createBuffer: ") + m_graphics->lastError();
        }
        return buffer.valid();
    };
    const std::span<const std::byte> vertices = std::as_bytes(std::span(m_vertices));
    const std::span<const std::byte> indices = std::as_bytes(std::span(m_indices));
    if (!ensure(m_vertexBuffer, m_vertexCapacity, vertices.size(), EGpuBufferUsage::kVertex) ||
        !ensure(m_indexBuffer, m_indexCapacity, indices.size(), EGpuBufferUsage::kIndex)) {
        return false;
    }
    // kDiscard: a second flush in the same frame gets a fresh buffer while the GPU still reads the first one.
    m_graphics->updateBuffer(m_vertexBuffer, 0, vertices, EGpuUpdateMode::kDiscard);
    m_graphics->updateBuffer(m_indexBuffer, 0, indices, EGpuUpdateMode::kDiscard);
    return true;
}

// Neighbours with equal state become one draw (their indices are contiguous: submit appends in order).
void CDraw2D::mergeBatches() {
    m_merged.clear();
    for (const Batch_t& batch : m_batches) {
        if (!m_merged.empty()) {
            Batch_t& last = m_merged.back();
            const bool same = last.texture == batch.texture && last.mode == batch.mode && last.blend == batch.blend &&
                              sameRect(last.scissor, batch.scissor) && sameRect(last.clip, batch.clip) &&
                              last.clipRadius == batch.clipRadius && last.firstIndex + last.indexCount == batch.firstIndex;
            if (same) {
                last.indexCount += batch.indexCount;
                continue;
            }
        }
        m_merged.push_back(batch);
    }
}

void CDraw2D::record(const Target_t& target, uint32_t width, uint32_t height) {
    GpuRenderPassDesc_t pass{.colorCount = 1, .debugName = "draw2d"};
    pass.colors[0] = {.texture = target.texture, .load = EGpuLoadOp::kLoad, .store = EGpuStoreOp::kStore};
    m_graphics->beginRenderPass(pass);
    m_graphics->setViewport({.width = static_cast<float>(width), .height = static_cast<float>(height)});
    m_graphics->bindVertexBuffer(0, m_vertexBuffer, 0);
    m_graphics->bindIndexBuffer(m_indexBuffer, EGpuIndexType::kUint32, 0);

    GpuPipelineHandle_t boundPipeline;
    const Texture_t* boundTexture = nullptr;
    for (const Batch_t& batch : m_merged) {
        const Texture_t* texture = findTexture(batch.texture);
        const GpuScissor_t scissor = toScissor(batch.scissor, width, height);
        if (texture == nullptr || scissor.width == 0 || scissor.height == 0) {
            continue;  // a destroyed / unknown texture, or cut away entirely
        }
        const GpuPipelineHandle_t pipeline = pipelineFor(target.format, batch.blend);
        if (!pipeline) {
            continue;
        }
        if (pipeline != boundPipeline) {
            m_graphics->bindPipeline(pipeline);
            // Pushed after the first pipeline bind; uniforms stay for the rest of the pass.
            if (!boundPipeline) {
                m_graphics->setUniforms(EShaderStage::kVertex, 0,
                                        VertexUniforms_t{.targetSize = {static_cast<float>(width), static_cast<float>(height), 0.0f, 0.0f}});
            }
            boundPipeline = pipeline;
        }
        if (texture != boundTexture) {
            m_graphics->bindTexture(EShaderStage::kFragment, 0, texture->handle, texture->sampler);
            if (boundTexture != nullptr) {
                ++m_stats.textureSwitches;
            }
            boundTexture = texture;
        }
        const bool rounded = batch.clip.width > 0.0f && batch.clip.height > 0.0f;
        m_graphics->setScissor(scissor);
        m_graphics->setUniforms(EShaderStage::kFragment, 0,
                                FragmentUniforms_t{.clipRect = {batch.clip.x, batch.clip.y, batch.clip.width, batch.clip.height},
                                                   .params = {batch.clipRadius, static_cast<float>(batch.mode), rounded ? 1.0f : 0.0f, 0.0f}});
        m_graphics->drawIndexed(batch.indexCount, 1, batch.firstIndex, 0);
        ++m_stats.drawCalls;
    }
    m_graphics->endRenderPass();
}

void CDraw2D::forgetFrame() {
    m_vertices.clear();
    m_indices.clear();
    m_batches.clear();
    m_merged.clear();
    m_lists = 0;
    m_commands = 0;
}

// Draw2D001: one drawer per process; the host hands it the IGraphics and IShaders it uses.
ZIGZAG_EXPOSE_INTERFACE(CDraw2D, IDraw2D, kDraw2DInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
