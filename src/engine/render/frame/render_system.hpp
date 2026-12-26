#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_renderer.hpp"
#include "engine/render/api.hpp"
#include "engine/render/draw/draw_batches.hpp"
#include "engine/render/frame/motion.hpp"
#include "engine/render/frame/scene_depth.hpp"
#include "engine/render/frame/view_history.hpp"
#include "engine/render/overlay/debug_lines.hpp"
#include "engine/render/overlay/world_text.hpp"
#include "engine/render/resources/dynamic_buffer.hpp"
#include "engine/render/resources/meshes.hpp"
#include "engine/render/resources/target_pool.hpp"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace zigzag {

// Renderer001: the 3D frame (docs/rendering.md). Per frame:
//   lighting->prepare per view -> one visibility cull for every camera and shadow view -> the items and LOD meshes of
//   each view -> materials->prepare once per material pass and variant -> sort + batch per view -> one upload
//   (instances, lines, text) -> per view:
//   shadow views into lighting's atlas, lighting->upload, the surface pass when a post effect wants it, the colour pass
//   into a pooled HDR + depth target, the motion pass when a post effect wants it, postfx into the view's output.
// render_system.cpp: lifecycle, meshes, submission. frame_prepare.cpp: the CPU side of endFrame (views, lights,
// culling, materials, batches). frame_record.cpp: endFrame and the passes it records.
class RENDER_API CRenderSystem final : public IRenderer {
public:
    CRenderSystem() = default;
    CRenderSystem(const CRenderSystem&) = delete;
    CRenderSystem& operator=(const CRenderSystem&) = delete;
    ~CRenderSystem() override;

    [[nodiscard]] bool initialize(const RendererDesc_t& desc) override;
    void shutdown() override;
    [[nodiscard]] const char* lastError() const override { return m_lastError.c_str(); }
    [[nodiscard]] const RenderCaps_t& capabilities() const override { return m_caps; }

    [[nodiscard]] MeshHandle_t createMesh(const MeshDesc_t& desc) override;
    void destroyMesh(MeshHandle_t mesh) override;
    bool updateMesh(MeshHandle_t mesh, std::span<const std::byte> vertexData, std::span<const std::byte> indexData) override;

    void setLodPicker(ILodPicker* picker) override { m_lodPicker = picker; }

    void beginFrame(const FrameDesc_t& frame) override;
    void setView(const ViewDesc_t& view) override;
    void submit(std::span<const DrawItem_t> items) override;
    void submit(const DrawItem_t& item) override;
    void submitText(const WorldText_t& text) override;
    void submitDebugLine(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color) override;
    void endFrame() override;

    [[nodiscard]] const RenderStats_t& stats() const override { return m_stats; }

private:
    // A view of this frame, resolved against its target.
    struct View_t {
        ViewDesc_t desc;
        GpuTextureHandle_t target;  // the swapchain image or desc.target
        EGpuFormat targetFormat = EGpuFormat::kUndefined;
        bool swapchain = false;
        bool wholeTarget = false;  // the rectangle is the whole target
        GpuTextureRegion_t rect;   // in the target
        uint32_t hdrWidth = 0;
        uint32_t hdrHeight = 0;
        glm::mat4 viewInverse{1.0f};
        glm::vec3 eye{0.0f};
        float nearPlane = 0.1f;
        float farPlane = 100.0f;
        bool orthographic = false;
        // What is drawn with: desc.projection, moved by the jitter when an effect wants it. Culling, LODs, lights and
        // shadows use desc.projection, so nothing flickers with the jitter.
        glm::mat4 projection{1.0f};
        ViewHistory_t now;
        ViewHistory_t last;  // `now` when there is no history
        bool historyValid = false;
        float deltaSeconds = 0.0f;  // since the last frame of the view
        LightingFrame_t lighting;
        std::vector<Batch_t> color;
        std::vector<std::vector<Batch_t>> shadows;  // per lighting.shadowViews
        bool wantsSurface = false;                  // an effect of its stack has EPostNeed::kSurface, or wantsLight
        bool wantsLight = false;                    // an effect of its stack is of the stage kLight, and lighting reads its image
        std::vector<Batch_t> surface;
        bool wantsMotion = false;  // an effect of its stack has EPostNeed::kMotion, and there is a last frame
        std::vector<Batch_t> motion;
        bool wantsOpaque = false;  // an effect of its stack has EPostNeed::kOpaque
    };

    // What recordView drew, for the post effects. Invalid: not wanted, or it failed.
    struct SceneImages_t {
        GpuTextureHandle_t hdr;
        GpuTextureHandle_t depth;
        GpuTextureHandle_t surface;
        GpuTextureHandle_t motion;
        GpuTextureHandle_t opaque;
    };

    enum class EPassKind : uint8_t { kColor, kShadow, kSurface, kMotion };
    static constexpr size_t kPassKindCount = 4;
    static constexpr size_t kColor = static_cast<size_t>(EPassKind::kColor);
    static constexpr size_t kShadow = static_cast<size_t>(EPassKind::kShadow);
    static constexpr size_t kSurface = static_cast<size_t>(EPassKind::kSurface);
    static constexpr size_t kMotion = static_cast<size_t>(EPassKind::kMotion);

    static constexpr char kVarScale[] = "render_scale";
    static constexpr char kVarInstancing[] = "render_instancing";

    // The part of m_viewItems one cull view owns.
    struct ItemRange_t {
        size_t first = 0;
        size_t count = 0;
    };

    bool fail(std::string message);
    [[nodiscard]] bool registerColorPasses();
    void ensureShadowPasses(EGpuFormat format, float biasConstant, float biasSlope);
    void ensureSurfacePasses();
    void ensureMotionPasses();
    void addItem(const DrawItem_t& item);
    void resolveViews(const std::optional<GpuFrame_t>& frame);
    void resolveHistory(View_t& view, const PostNeeds_t& needs);
    void storeDraws();
    void prepareLighting();
    void cullViews();
    void selectViewItems();
    void pickLods(size_t viewIndex);
    void selectColorItems(size_t viewIndex);
    void selectShadowItems(size_t viewIndex, size_t cullView);
    void prepareMaterials(EPassKind kind);
    void addInstancedMaterials(EPassKind kind, std::vector<MaterialId_t>& ids);
    void buildViewBatches();
    void recordView(View_t& view, size_t index);
    void recordShadows(View_t& view);
    // The view's surface image; `depth` holds the depth of the opaque scene after it when the light effects want it, otherwise
    // nothing. Invalid: not wanted, or failed.
    [[nodiscard]] GpuTextureHandle_t recordSurface(View_t& view, const MaterialViewBlock_t& block, GpuTextureHandle_t depth);
    // Where each pixel was one frame ago, from the finished depth. Invalid: not wanted, no last frame, or failed.
    [[nodiscard]] GpuTextureHandle_t recordMotion(View_t& view, const MaterialViewBlock_t& block, GpuTextureHandle_t depth);
    [[nodiscard]] GpuTextureHandle_t recordOpaque(const View_t& view, GpuTextureHandle_t hdr);
    void recordLight(const View_t& view, const SceneImages_t& images);
    [[nodiscard]] PostRenderDesc_t postDesc(const View_t& view, const SceneImages_t& images) const;
    void resolveOutput(View_t& view, const SceneImages_t& images);
    [[nodiscard]] LightingView_t lightingView(const View_t& view) const;
    [[nodiscard]] bool instancingEnabled() const;
    [[nodiscard]] std::array<const PreparedTable_t*, kDrawSlotCount> tablesOf(EPassKind kind) const;
    // The LOD visibility.dll picked for the item in that view; nullopt: culled.
    [[nodiscard]] std::optional<uint32_t> lodIn(const FrameItem_t& item, size_t cullView) const;
    // The item with the picker's LOD for the current camera view, otherwise with `culledLod` of lodIn().
    [[nodiscard]] ViewItem_t viewItem(uint32_t index, uint32_t culledLod) const;
    [[nodiscard]] std::span<const ViewItem_t> itemsOf(size_t cullView) const;

    // the host's modules (not owned)
    IGraphics* m_graphics = nullptr;
    IShaders* m_shaders = nullptr;
    IMaterials* m_materials = nullptr;
    ILighting* m_lighting = nullptr;
    IVisibilityWorld* m_visibility = nullptr;
    IPostFx* m_postfx = nullptr;
    IText* m_text = nullptr;
    IVars* m_vars = nullptr;
    ILodPicker* m_lodPicker = nullptr;

    CMeshes m_meshes;
    CTargetPool m_targets;
    CSceneDepth m_sceneDepth;
    CCameraMotion m_cameraMotion;
    CDynamicBuffer m_instanceBuffer;
    CDebugLines m_lines;
    CWorldText m_worldText;
    EGpuFormat m_depthFormat = EGpuFormat::kD32Float;

    // material passes by kind and slot (shadow, surface and motion passes have no full-screen slot)
    std::array<std::array<MaterialPassId_t, kDrawSlotCount>, kPassKindCount> m_passes{};
    EGpuFormat m_shadowFormat = EGpuFormat::kUndefined;
    float m_shadowBiasConstant = 0.0f;
    float m_shadowBiasSlope = 0.0f;

    // this frame
    FrameDesc_t m_frame;
    std::vector<ViewDesc_t> m_viewDescs;
    std::vector<View_t> m_views;
    std::vector<FrameItem_t> m_items;
    std::vector<glm::mat4> m_bones;
    std::vector<MeshHandle_t> m_lodMeshes;  // FrameItem_t::lodOffset, lodCount
    std::vector<glm::mat4> m_instances;
    std::array<std::array<PreparedTable_t, kDrawSlotCount>, kPassKindCount> m_tables;
    std::vector<VisibilityView_t> m_cullViews;           // camera views, then every view's shadow views
    std::vector<std::vector<VisibleItem_t>> m_culled;    // per cull view
    std::vector<size_t> m_firstShadowCullView;           // per view: index of its first shadow view in m_cullViews
    std::vector<ViewItem_t> m_viewItems;                 // what every cull view shows, one view after another
    std::vector<ItemRange_t> m_viewItemRanges;           // per cull view
    std::vector<uint32_t> m_cameraItems;                 // scratch, per item: its entry in the camera view's range
    std::vector<LodRequest_t> m_lodRequests;             // scratch, for m_lodPicker
    std::vector<uint32_t> m_pickedLods;                  // per item, for the current camera view; empty: no picker
    std::vector<std::pair<MaterialId_t, const GpuMesh_t*>> m_staticDraws;  // scratch
    size_t m_lastPreparedView = 0;
    CViewHistories m_histories;
    CDrawHistory m_drawHistory;
    bool m_storesDraws = false;  // a view of this frame wants motion
    std::vector<PreviousDraw_t> m_previous;  // per item; empty: no view wants motion
    bool m_sharedMotionReported = false;   // two draws with one motionId are reported once
    bool m_sharedHistoryReported = false;  // two views with one historyId are reported once
    bool m_lightStageReported = false;     // a kLight effect without light_screen_occlusion is reported once

    RenderCaps_t m_caps;
    RenderStats_t m_stats;
    std::string m_lastError;
    bool m_initialized = false;
};

}  // namespace zigzag
