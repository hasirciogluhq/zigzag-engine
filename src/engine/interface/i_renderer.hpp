#pragma once

#include "engine/interface/render_types.hpp"

#include <span>

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

// ---------------------------------------------------------------------------
// Renderer001 (render.dll): the 3D frame. Types are in interface/render_types.hpp; docs/rendering.md.
//
// It asks visibility.dll what to draw, materials.dll how, lighting.dll with what light, and hands the image to
// postfx.dll. It owns meshes, views, pass order, sorting, batching / instancing and debug lines; no look, no policy.
//
// Order of use (main thread only):
//   host: graphics, shaders (+ compiler), materials, lighting, postfx, visibility world, text -> initialize(...)
//   -> createMesh (any time)
//   -> every frame (after the host's files / threads / shaders / materials / postfx pumps, and after the game has
//      called lighting->beginFrame() + submit(lights)):
//      beginFrame -> setView (one or more) -> submit / submitText / submitDebugLine -> endFrame
//   -> shutdown (before the modules it was given)
// Everything is recorded until endFrame and drawn there. Invalid or stale handles are skipped quietly.
// A draw whose material is not ready draws what IMaterials::prepare() returns (fallback / error); nothing waits.
// ---------------------------------------------------------------------------
class IRenderer {
public:
    virtual ~IRenderer() = default;

    // --- lifecycle ---
    // false: a required interface is missing or a GPU resource could not be made (lastError()).
    [[nodiscard]] virtual bool initialize(const RendererDesc_t& desc) = 0;
    virtual void shutdown() = 0;  // frees what the renderer made; the modules it was given stay
    [[nodiscard]] virtual const char* lastError() const = 0;
    [[nodiscard]] virtual const RenderCaps_t& capabilities() const = 0;

    // --- meshes (an invalid handle = error, see lastError()) ---
    [[nodiscard]] virtual MeshHandle_t createMesh(const MeshDesc_t& desc) = 0;
    virtual void destroyMesh(MeshHandle_t mesh) = 0;
    // Replaces the whole content of a dynamic mesh (MeshDesc_t::maxVertices), as often as every frame, outside a
    // render pass. The data is copied; what the GPU still draws from is never overwritten. The sizes are the new
    // counts, no indices: the mesh draws nothing. Draws are recorded in endFrame(), so every draw of a frame shows the
    // last update before it. false, and the mesh unchanged: a stale handle, a static mesh, more than the mesh has room
    // for, a size that is no whole number of vertices / indices, or indices without vertices (lastError()).
    virtual bool updateMesh(MeshHandle_t mesh, std::span<const std::byte> vertexData, std::span<const std::byte> indexData) = 0;

    // Who picks the LOD of draws with DrawItem_t::lods. nullptr (the default): visibility.dll by distance. Not owned:
    // set nullptr before the picker goes away; shutdown() forgets it.
    virtual void setLodPicker(ILodPicker* picker) = 0;

    // --- frame ---
    virtual void beginFrame(const FrameDesc_t& frame) = 0;  // drops the views and draws of the last frame
    // Adds a view (at most kMaxViews per frame); views are drawn in the order they were set, each into its own
    // rectangle of its target, every submitted draw in every view whose layer mask shows it.
    virtual void setView(const ViewDesc_t& view) = 0;
    virtual void submit(std::span<const DrawItem_t> items) = 0;
    virtual void submit(const DrawItem_t& item) = 0;
    virtual void submitText(const WorldText_t& text) = 0;
    // Depth-tested world-space line, drawn in every view. colour: linear HDR.
    virtual void submitDebugLine(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color) = 0;

    // Draws every view. If the host already began a graphics frame (IGraphics::currentFrame()), the renderer draws
    // into it and leaves it open (others draw on top, the host presents); otherwise it begins and ends the graphics
    // frame itself when a view targets the swapchain, and submits off-screen work.
    virtual void endFrame() = 0;

    [[nodiscard]] virtual const RenderStats_t& stats() const = 0;
};

inline constexpr char kRendererInterface[] = "Renderer001";

}  // namespace zigzag
