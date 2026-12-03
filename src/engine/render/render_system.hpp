#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_renderer.hpp"
#include "engine/render/api.hpp"
#include "engine/render/draw_batches.hpp"
#include "engine/render/lines_text.hpp"
#include "engine/render/render_resources.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace zigzag {

// Renderer001: the 3D frame (docs/rendering.md). Per frame:
//   lighting->prepare per view -> one visibility cull for every camera and shadow view -> materials->prepare once
//   per material pass and variant -> sort + batch per view -> one upload (instances, lines, text) -> per view:
//   shadow views into lighting's atlas, lighting->upload, the colour pass into a pooled HDR + depth target, postfx
//   into the view's output.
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
        LightingFrame_t lighting;
        std::vector<Batch_t> color;
        std::vector<std::vector<Batch_t>> shadows;  // per lighting.shadowViews
    };

    enum class EPassKind : uint8_t { kColor, kShadow };

    bool fail(std::string message);
    [[nodiscard]] bool registerColorPasses();
    void ensureShadowPasses(EGpuFormat format, float biasConstant, float biasSlope);
    void addItem(const DrawItem_t& item);
    void resolveViews(const std::optional<GpuFrame_t>& frame);
    void prepareLighting();
    void cullViews();
    void prepareMaterials(EPassKind kind);
    void buildViewBatches();
    void recordView(View_t& view, size_t index);
    void recordShadows(View_t& view);
    void resolveOutput(View_t& view, GpuTextureHandle_t hdr, GpuTextureHandle_t depth);
    [[nodiscard]] LightingView_t lightingView(const View_t& view) const;
    [[nodiscard]] bool instancingEnabled() const;
    [[nodiscard]] std::array<const PreparedTable_t*, kDrawSlotCount> tablesOf(EPassKind kind) const;
    [[nodiscard]] bool visibleIn(const FrameItem_t& item, size_t cullView, uint32_t layerMask) const;

    // the host's modules (not owned)
    IGraphics* m_graphics = nullptr;
    IShaders* m_shaders = nullptr;
    IMaterials* m_materials = nullptr;
    ILighting* m_lighting = nullptr;
    IVisibilityWorld* m_visibility = nullptr;
    IPostFx* m_postfx = nullptr;
    IText* m_text = nullptr;
    IVars* m_vars = nullptr;

    CMeshes m_meshes;
    CTargetPool m_targets;
    CDynamicBuffer m_instanceBuffer;
    CDebugLines m_lines;
    CWorldText m_worldText;
    EGpuFormat m_depthFormat = EGpuFormat::kD32Float;

    // material passes by kind and slot (shadow passes have no full-screen slot)
    std::array<std::array<MaterialPassId_t, kDrawSlotCount>, 2> m_passes{};
    EGpuFormat m_shadowFormat = EGpuFormat::kUndefined;
    float m_shadowBiasConstant = 0.0f;
    float m_shadowBiasSlope = 0.0f;

    // this frame
    FrameDesc_t m_frame;
    std::vector<ViewDesc_t> m_viewDescs;
    std::vector<View_t> m_views;
    std::vector<FrameItem_t> m_items;
    std::vector<glm::mat4> m_bones;
    std::vector<glm::mat4> m_instances;
    std::array<std::array<PreparedTable_t, kDrawSlotCount>, 2> m_tables;
    std::vector<VisibilityView_t> m_cullViews;           // camera views, then every view's shadow views
    std::vector<std::vector<VisibleItem_t>> m_culled;    // per cull view
    std::vector<size_t> m_firstShadowCullView;           // per view: index of its first shadow view in m_cullViews
    std::vector<uint32_t> m_visibleScratch;
    size_t m_lastPreparedView = 0;

    RenderCaps_t m_caps;
    RenderStats_t m_stats;
    std::string m_lastError;
    bool m_initialized = false;
};

}  // namespace zigzag
