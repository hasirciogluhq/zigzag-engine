#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/render_types.hpp"
#include "engine/render/render_resources.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace zigzag {

// One submitted draw, copied (its bones went into the frame's bone array).
struct FrameItem_t {
    MeshHandle_t mesh;
    MaterialId_t material;
    glm::mat4 transform{1.0f};
    VisibilityHandle_t visibility = 0;
    uint32_t boneOffset = 0;
    uint32_t boneCount = 0;
    uint8_t layer = 0;
    bool castShadow = true;
    bool fullscreen = false;
};

// The material variants one pass is prepared for; each is its own registered material pass (vertex layout).
enum class EDrawSlot : uint8_t { kStatic, kSkinned, kInstanced, kFullscreen };
inline constexpr std::size_t kDrawSlotCount = 4;

// prepare() results of one material pass for one frame: the materials sorted by id, with their results.
struct PreparedTable_t {
    std::vector<MaterialId_t> ids;
    std::vector<PreparedMaterial_t> prepared;

    [[nodiscard]] const PreparedMaterial_t* find(MaterialId_t id) const;
};

// Sorts ids and drops repeats.
void sortUnique(std::vector<MaterialId_t>& ids);

struct Batch_t {
    const PreparedMaterial_t* material = nullptr;
    const GpuMesh_t* mesh = nullptr;  // nullptr: a full-screen triangle
    uint32_t item = 0;                // FrameItem_t of a single draw (model, bones)
    uint32_t firstInstance = 0;       // into the frame's instance matrices
    uint32_t instanceCount = 0;       // 0: a single draw
    EMaterialQueue queue = EMaterialQueue::kOpaque;
    bool skinned = false;
};

struct BatchInput_t {
    std::span<const FrameItem_t> items;
    const CMeshes* meshes = nullptr;
    std::array<const PreparedTable_t*, kDrawSlotCount> tables{};  // of the pass; nullptr: slot not prepared
    glm::vec3 eye{0.0f};
    bool instancing = true;
};

struct BatchCounts_t {
    uint32_t fallbacks = 0;  // drawn with a fallback / error material
    uint32_t notDrawn = 0;   // no pipeline (skipped, stale, not ready)
};

// Sorts the visible items of one view (or shadow view) by the materials' sort keys (transparent: back to front)
// and turns equal (pipeline, material, mesh) runs into instanced batches when the material's instanced variant is
// ready. Instance matrices are appended to `instances`.
BatchCounts_t buildBatches(const BatchInput_t& input, std::span<const uint32_t> visibleItems, std::vector<Batch_t>& out,
                           std::vector<glm::mat4>& instances);

struct RecordContext_t {
    IGraphics* graphics = nullptr;
    std::span<const FrameItem_t> items;
    std::span<const glm::mat4> bones;
    GpuBufferHandle_t instanceBuffer;
    std::span<const LightingBinding_t> lighting;  // bound after every pipeline change (colour passes)
    RenderStats_t* stats = nullptr;
    bool shadow = false;
};

// Records batches into the open render pass (view block already pushed).
void recordBatches(const RecordContext_t& context, std::span<const Batch_t> batches);

}  // namespace zigzag
