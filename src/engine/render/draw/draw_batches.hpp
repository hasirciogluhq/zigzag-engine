#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/render_types.hpp"
#include "engine/render/resources/meshes.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace zigzag {

// One submitted draw, copied (its bones and LOD meshes went into the frame's arrays).
struct FrameItem_t {
    MeshHandle_t mesh;
    MaterialId_t material;
    glm::mat4 transform{1.0f};
    VisibilityHandle_t visibility = 0;
    uint32_t boneOffset = 0;
    uint32_t boneCount = 0;
    uint32_t lodOffset = 0;  // meshes of LOD 1, 2, ...
    uint32_t lodCount = 0;
    uint8_t layer = 0;
    bool castShadow = true;
    bool fullscreen = false;
    uint64_t motionId = 0;
};

// Where an item that moved itself was one frame ago. transform nullptr: where it is now.
struct PreviousDraw_t {
    const glm::mat4* transform = nullptr;
    const glm::mat4* bones = nullptr;  // FrameItem_t::boneCount of them
};

// An item one view (or shadow view) shows, with the mesh it draws there.
struct ViewItem_t {
    const GpuMesh_t* mesh = nullptr;  // nullptr: a full-screen triangle, or a stale mesh (not drawn)
    uint32_t item = 0;                // FrameItem_t index
    uint32_t lod = 0;                 // of `mesh`
};

// The material variants one pass is prepared for; each is its own registered material pass (vertex layout).
enum class EDrawSlot : uint8_t { kStatic, kSkinned, kInstanced, kFullscreen };
inline constexpr std::size_t kDrawSlotCount = 4;

[[nodiscard]] constexpr std::size_t slotIndex(EDrawSlot slot) {
    return static_cast<std::size_t>(slot);
}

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
    std::array<const PreparedTable_t*, kDrawSlotCount> tables{};  // of the pass; nullptr: slot not prepared
    glm::vec3 eye{0.0f};
    bool instancing = true;
    // Not empty (one per item): the motion pass. Only the items that moved and those whose material moves the vertices itself.
    std::span<const PreviousDraw_t> previous;
};

struct BatchCounts_t {
    uint32_t fallbacks = 0;  // drawn with a fallback / error material
    uint32_t notDrawn = 0;   // no pipeline (skipped, stale, not ready)
    uint32_t lodDraws = 0;   // drawn with a LOD above 0
};

// Sorts the visible items of one view (or shadow view) by the materials' sort keys (transparent: back to front)
// and turns runs of equal (pipeline, material, mesh drawn: the LOD's) into instanced batches when the material's
// instanced variant is ready. Instance matrices are appended to `instances`, in the motion pass followed by those of the
// last frame.
BatchCounts_t buildBatches(const BatchInput_t& input, std::span<const ViewItem_t> visibleItems, std::vector<Batch_t>& out,
                           std::vector<glm::mat4>& instances);

struct RecordContext_t {
    IGraphics* graphics = nullptr;
    std::span<const FrameItem_t> items;
    std::span<const glm::mat4> bones;
    GpuBufferHandle_t instanceBuffer;
    std::span<const LightingBinding_t> lighting;  // bound after every pipeline change (colour passes; empty in others)
    RenderStats_t* stats = nullptr;
    // Counts the draws of a pass that is not a colour pass (a member of *stats). nullptr: batches and instances count them.
    uint32_t* draws = nullptr;
    GpuTextureHandle_t sceneDepth;  // for materials that read it; invalid: they keep "very far"
    GpuSamplerHandle_t sceneDepthSampler;
    // The motion pass: BatchInput_t::previous, and the block with its view part filled.
    std::span<const PreviousDraw_t> previous;
    MaterialMotionBlock_t* motion = nullptr;
};

// Records batches into the open render pass (view block already pushed).
void recordBatches(const RecordContext_t& context, std::span<const Batch_t> batches);

}  // namespace zigzag
