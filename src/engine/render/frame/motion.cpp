#include "engine/render/frame/motion.hpp"

#include "engine/render/resources/target_pool.hpp"

#include <algorithm>
#include <utility>

#include <glm/matrix.hpp>
#include <glm/vec4.hpp>

namespace zigzag {
namespace {

// render_motion.hlsl, fragment b0
struct CameraMotion_t {
    glm::mat4 toPrevious{1.0f};
    glm::mat4 skyToPrevious{1.0f};
    glm::vec4 jitterUv{0.0f};
};

[[nodiscard]] glm::dmat4 turnOnly(const glm::mat4& view) {
    return glm::dmat4{glm::dmat3{view}};
}

// Clip position of this frame, as drawn -> of the last one without its jitter. In double: far from the origin of the world the
// two views nearly cancel.
[[nodiscard]] CameraMotion_t cameraMotion(const ViewHistory_t& now, const ViewHistory_t& last) {
    const glm::dmat4 drawnInverse = glm::inverse(glm::dmat4{now.projection});
    const glm::dmat4 previous{last.steadyProjection};
    return {.toPrevious = glm::mat4{previous * glm::dmat4{last.view} * glm::inverse(glm::dmat4{now.view}) * drawnInverse},
            .skyToPrevious = glm::mat4{previous * turnOnly(last.view) * glm::inverse(turnOnly(now.view)) * drawnInverse},
            .jitterUv = glm::vec4{now.jitter / glm::vec2{now.size}, 0.0f, 0.0f}};
}

}  // namespace

// ---------------------------------------------------------------------------
// CDrawHistory
// ---------------------------------------------------------------------------

void CDrawHistory::beginFrame() {
    if (m_now.draws.empty()) {
        *this = {};
        return;
    }
    std::swap(m_last, m_now);
    m_now.draws.clear();
    m_now.bones.clear();
}

PreviousDraw_t CDrawHistory::find(const Draw_t* last, const FrameItem_t& item, std::span<const glm::mat4> bones) const {
    // Another mesh under the same id is another thing.
    if (last == nullptr || last->mesh != item.mesh || last->boneCount != item.boneCount) {
        return {};
    }
    const std::span<const glm::mat4> before = std::span{m_last.bones}.subspan(last->boneOffset, last->boneCount);
    if (last->transform == item.transform && std::ranges::equal(before, bones.subspan(item.boneOffset, item.boneCount))) {
        return {};
    }
    return {.transform = &last->transform, .bones = before.data()};
}

std::optional<uint64_t> CDrawHistory::store(std::span<const FrameItem_t> items, std::span<const glm::mat4> bones,
                                            std::vector<PreviousDraw_t>& previous) {
    previous.assign(items.size(), {});
    m_keys.clear();
    for (uint32_t i = 0; i < items.size(); ++i) {
        if (items[i].motionId != 0 && !items[i].fullscreen) {
            m_keys.push_back({.id = items[i].motionId, .item = i});
        }
    }
    std::ranges::sort(m_keys);

    std::optional<uint64_t> shared;
    const std::size_t stored = m_now.draws.size();  // by an earlier endFrame() of the same frame
    auto last = m_last.draws.begin();
    for (std::size_t i = 0; i < m_keys.size(); ++i) {
        const Key_t key = m_keys[i];
        if (i > 0 && m_keys[i - 1].id == key.id) {
            shared = key.id;
            continue;
        }
        const FrameItem_t& item = items[key.item];
        last = std::find_if(last, m_last.draws.end(), [&](const Draw_t& draw) { return draw.id >= key.id; });
        previous[key.item] = find(last != m_last.draws.end() && last->id == key.id ? &*last : nullptr, item, bones);
        if (std::ranges::binary_search(m_now.draws.begin(), m_now.draws.begin() + static_cast<std::ptrdiff_t>(stored), key.id, {}, &Draw_t::id)) {
            continue;
        }
        m_now.draws.push_back({.id = key.id, .transform = item.transform, .mesh = item.mesh,
                               .boneOffset = static_cast<uint32_t>(m_now.bones.size()), .boneCount = item.boneCount});
        const auto itemBones = bones.subspan(item.boneOffset, item.boneCount);
        m_now.bones.insert(m_now.bones.end(), itemBones.begin(), itemBones.end());
    }
    std::ranges::inplace_merge(m_now.draws, m_now.draws.begin() + static_cast<std::ptrdiff_t>(stored), {}, &Draw_t::id);
    return shared;
}

std::size_t CDrawHistory::bytes() const {
    const auto of = [](const Frame_t& frame) {
        return frame.draws.capacity() * sizeof(Draw_t) + frame.bones.capacity() * sizeof(glm::mat4);
    };
    return of(m_last) + of(m_now) + m_keys.capacity() * sizeof(Key_t);
}

// ---------------------------------------------------------------------------
// CCameraMotion
// ---------------------------------------------------------------------------

void CCameraMotion::destroy(IGraphics& graphics) {
    graphics.destroy(std::exchange(m_pipeline, {}));
    graphics.destroy(std::exchange(m_sampler, {}));
    m_shaders.destroy(graphics);
    m_loaded = false;
}

bool CCameraMotion::ready(IGraphics& graphics, IShaders& shaders, std::string& error) {
    if (!m_loaded) {
        m_shaders.load(shaders, "render_motion");
        m_sampler = graphics.createSampler({.minFilter = EGpuFilter::kNearest,
                                            .magFilter = EGpuFilter::kNearest,
                                            .mipFilter = EGpuFilter::kNearest,
                                            .debugName = "render-motion"});
        m_loaded = true;
    }
    bool changed = false;
    if (!m_shaders.update(graphics, shaders, changed, error)) {
        return false;
    }
    if (changed || !m_pipeline.valid()) {
        graphics.destroy(std::exchange(m_pipeline, {}));
        GpuPipelineDesc_t desc{.vertexShader = m_shaders.vertex(),
                               .fragmentShader = m_shaders.fragment(),
                               .depth = {.test = false, .write = false},
                               .colorTargetCount = 1,
                               .debugName = "render-motion"};
        desc.colorTargets[0] = {.format = kMotionFormat};
        m_pipeline = graphics.createPipeline(desc);
        if (!m_pipeline.valid()) {
            error = std::string{"render: motion pipeline: "} + graphics.lastError();
        }
    }
    return m_pipeline.valid();
}

void CCameraMotion::draw(IGraphics& graphics, GpuTextureHandle_t depth, const ViewHistory_t& now, const ViewHistory_t& last) const {
    graphics.bindPipeline(m_pipeline);
    graphics.bindTexture(EShaderStage::kFragment, 0, depth, m_sampler);
    graphics.setUniforms(EShaderStage::kFragment, 0, cameraMotion(now, last));
    graphics.draw(3, 1, 0);
}

}  // namespace zigzag
