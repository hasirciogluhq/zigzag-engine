#include "engine/render/draw/draw_batches.hpp"

#include "engine/render/draw/vertex_layouts.hpp"

#include <algorithm>
#include <functional>
#include <tuple>

#include <glm/geometric.hpp>

namespace zigzag {
namespace {

[[nodiscard]] bool lessId(MaterialId_t a, MaterialId_t b) {
    return std::tie(a.index, a.generation) < std::tie(b.index, b.generation);
}

// A visible item with its prepared material, before batching.
struct Entry_t {
    const PreparedMaterial_t* material = nullptr;
    const GpuMesh_t* mesh = nullptr;
    uint32_t item = 0;
    float distance = 0.0f;  // squared, from the eye to the mesh centre
    bool skinned = false;
};

[[nodiscard]] bool drawsSomething(const PreparedMaterial_t* material) {
    return material != nullptr && material->pipeline.valid() && material->status != EMaterialStatus::kSkipped &&
           material->status != EMaterialStatus::kInvalid;
}

// Queue first; transparent back to front; the rest by sort key, then material, mesh and front to back.
[[nodiscard]] bool drawsBefore(const Entry_t& a, const Entry_t& b, std::span<const FrameItem_t> items) {
    if (a.material->queue != b.material->queue) {
        return a.material->queue < b.material->queue;
    }
    if (a.material->queue == EMaterialQueue::kTransparent) {
        return a.distance > b.distance;
    }
    if (a.material->sortKey != b.material->sortKey) {
        return a.material->sortKey < b.material->sortKey;
    }
    const MaterialId_t materialA = items[a.item].material;
    const MaterialId_t materialB = items[b.item].material;
    if (materialA != materialB) {
        return lessId(materialA, materialB);
    }
    if (a.mesh != b.mesh) {
        return std::less<>{}(a.mesh, b.mesh);
    }
    if (a.skinned != b.skinned) {
        return b.skinned;
    }
    return a.distance < b.distance;
}

// Two entries that one instanced draw can carry.
[[nodiscard]] bool sameRun(const Entry_t& a, const Entry_t& b, std::span<const FrameItem_t> items) {
    return a.mesh != nullptr && a.mesh == b.mesh && !a.skinned && !b.skinned && a.material == b.material &&
           items[a.item].material == items[b.item].material;
}

void pushBones(IGraphics& graphics, std::span<const glm::mat4> bones, MaterialBoneBlock_t& block) {
    block.bones.fill(glm::mat4{1.0f});
    std::ranges::copy(bones, block.bones.begin());
    graphics.setUniforms(EShaderStage::kVertex, kMaterialBoneSlot, block);
}

// The last frame of a single draw (vertex b3).
void pushPrevious(const RecordContext_t& context, const FrameItem_t& item, const PreviousDraw_t& previous, bool skinned) {
    MaterialMotionBlock_t& block = *context.motion;
    block.previousModel = previous.transform != nullptr ? *previous.transform : item.transform;
    if (skinned) {
        const glm::mat4* bones = previous.transform != nullptr ? previous.bones : context.bones.data() + item.boneOffset;
        block.previousBones.bones.fill(glm::mat4{1.0f});
        std::copy_n(bones, item.boneCount, block.previousBones.bones.begin());
    }
    context.graphics->setUniformBytes(EShaderStage::kVertex, kMaterialMotionSlot,
                                      std::as_bytes(std::span{&block, 1}).first(skinned ? sizeof(block) : kMaterialMotionBytes));
}

}  // namespace

const PreparedMaterial_t* PreparedTable_t::find(MaterialId_t id) const {
    const auto found = std::ranges::lower_bound(ids, id, lessId);
    if (found == ids.end() || *found != id) {
        return nullptr;
    }
    return &prepared[static_cast<size_t>(found - ids.begin())];
}

void sortUnique(std::vector<MaterialId_t>& ids) {
    std::ranges::sort(ids, lessId);
    const auto repeats = std::ranges::unique(ids);
    ids.erase(repeats.begin(), repeats.end());
}

BatchCounts_t buildBatches(const BatchInput_t& input, std::span<const ViewItem_t> visibleItems, std::vector<Batch_t>& out,
                           std::vector<glm::mat4>& instances) {
    BatchCounts_t counts;
    std::vector<Entry_t> entries;
    entries.reserve(visibleItems.size());
    for (const ViewItem_t& visible : visibleItems) {
        const FrameItem_t& item = input.items[visible.item];
        const GpuMesh_t* mesh = visible.mesh;
        if (!item.fullscreen && mesh == nullptr) {
            continue;  // stale mesh: not drawn, not counted
        }
        if (mesh != nullptr && mesh->indexCount == 0) {
            continue;  // a dynamic mesh that is empty now
        }
        const bool skinned = mesh != nullptr && mesh->layout == EVertexLayout::kPosNormalUvSkin;
        const EDrawSlot slot = item.fullscreen ? EDrawSlot::kFullscreen : skinned ? EDrawSlot::kSkinned : EDrawSlot::kStatic;
        const PreparedTable_t* table = input.tables[static_cast<size_t>(slot)];
        const PreparedMaterial_t* material = table != nullptr ? table->find(item.material) : nullptr;
        if (!drawsSomething(material)) {
            ++counts.notDrawn;
            continue;
        }
        if (!input.previous.empty() && !material->ownMotion && input.previous[visible.item].transform == nullptr) {
            continue;  // stands still
        }
        if (!material->ready) {
            ++counts.fallbacks;
        }
        if (visible.lod > 0) {
            ++counts.lodDraws;
        }
        float distance = 0.0f;
        if (mesh != nullptr) {
            const glm::vec3 offset = glm::vec3{item.transform * glm::vec4{mesh->center, 1.0f}} - input.eye;
            distance = glm::dot(offset, offset);
        }
        entries.push_back({.material = material, .mesh = mesh, .item = visible.item, .distance = distance, .skinned = skinned});
    }
    std::ranges::sort(entries, [&](const Entry_t& a, const Entry_t& b) { return drawsBefore(a, b, input.items); });

    const PreparedTable_t* instancedTable = input.tables[static_cast<size_t>(EDrawSlot::kInstanced)];
    for (size_t first = 0; first < entries.size();) {
        const Entry_t& entry = entries[first];
        size_t end = first + 1;
        while (end < entries.size() && sameRun(entry, entries[end], input.items)) {
            ++end;
        }
        const PreparedMaterial_t* instanced = nullptr;
        if (input.instancing && end - first > 1 && entry.material->ready && entry.material->queue != EMaterialQueue::kTransparent &&
            instancedTable != nullptr) {
            instanced = instancedTable->find(input.items[entry.item].material);
        }
        if (instanced != nullptr && instanced->ready && instanced->pipeline.valid()) {
            out.push_back({.material = instanced,
                           .mesh = entry.mesh,
                           .item = entry.item,
                           .firstInstance = static_cast<uint32_t>(instances.size()),
                           .instanceCount = static_cast<uint32_t>(end - first),
                           .queue = entry.material->queue});
            for (size_t i = first; i < end; ++i) {
                instances.push_back(input.items[entries[i].item].transform);
            }
            for (size_t i = first; i < end && !input.previous.empty(); ++i) {
                const glm::mat4* previous = input.previous[entries[i].item].transform;
                instances.push_back(previous != nullptr ? *previous : input.items[entries[i].item].transform);
            }
        } else {
            for (size_t i = first; i < end; ++i) {
                out.push_back({.material = entries[i].material, .mesh = entries[i].mesh, .item = entries[i].item,
                               .queue = entries[i].material->queue, .skinned = entries[i].skinned});
            }
        }
        first = end;
    }
    return counts;
}

void recordBatches(const RecordContext_t& context, std::span<const Batch_t> batches) {
    IGraphics& graphics = *context.graphics;
    RenderStats_t& stats = *context.stats;
    GpuPipelineHandle_t boundPipeline;
    const PreparedMaterial_t* boundMaterial = nullptr;
    const GpuMesh_t* boundMesh = nullptr;
    MaterialBoneBlock_t boneBlock;

    for (const Batch_t& batch : batches) {
        const PreparedMaterial_t& material = *batch.material;
        if (material.pipeline != boundPipeline) {
            graphics.bindPipeline(material.pipeline);
            boundPipeline = material.pipeline;
            boundMaterial = nullptr;
            bindLighting(graphics, context.lighting);
        }
        if (batch.material != boundMaterial) {
            if (material.parameterSize > 0) {
                graphics.setUniformBytes(material.parameterStage, material.parameterSlot,
                                         std::span{material.parameters, material.parameterSize});
            }
            for (const MaterialTextureBinding_t& texture : material.textures) {
                graphics.bindTexture(texture.stage, texture.slot, texture.texture, texture.sampler);
            }
            if (material.sceneDepth && context.sceneDepth.valid()) {
                graphics.bindTexture(EShaderStage::kFragment, kMaterialSceneDepthSlot, context.sceneDepth, context.sceneDepthSampler);
            }
            boundMaterial = batch.material;
        }

        const FrameItem_t& item = context.items[batch.item];
        uint32_t triangles = 0;
        if (batch.mesh == nullptr) {
            graphics.draw(3, 1, 0);
            triangles = 1;
        } else {
            if (batch.mesh != boundMesh) {
                graphics.bindVertexBuffer(0, batch.mesh->vertexBuffer, 0);
                graphics.bindIndexBuffer(batch.mesh->indexBuffer, toGpuIndexType(batch.mesh->indexType), 0);
                boundMesh = batch.mesh;
            }
            const uint32_t instanceCount = std::max(batch.instanceCount, 1u);
            if (batch.instanceCount > 0) {
                graphics.bindVertexBuffer(1, context.instanceBuffer, batch.firstInstance * kInstanceStride);
                if (context.motion != nullptr) {
                    graphics.bindVertexBuffer(2, context.instanceBuffer, (batch.firstInstance + batch.instanceCount) * kInstanceStride);
                }
            } else {
                graphics.setUniforms(EShaderStage::kVertex, kMaterialObjectSlot, MaterialObjectBlock_t{.model = item.transform});
                if (batch.skinned) {
                    pushBones(graphics, context.bones.subspan(item.boneOffset, item.boneCount), boneBlock);
                }
                if (context.motion != nullptr) {
                    pushPrevious(context, item, context.previous[batch.item], batch.skinned);
                }
            }
            graphics.drawIndexed(batch.mesh->indexCount, instanceCount, 0, 0);
            triangles = batch.mesh->indexCount / 3 * instanceCount;
        }
        ++stats.drawCalls;
        stats.triangles += triangles;
        if (context.draws != nullptr) {
            ++*context.draws;
        } else {
            ++stats.batches;
            stats.instances += batch.instanceCount;
        }
    }
}

}  // namespace zigzag
