#include "engine/render/frame/view_history.hpp"

#include <algorithm>
#include <cmath>

namespace zigzag {
namespace {

constexpr uint64_t kIdleFrames = 3;

// The digits of `index` in `base`, mirrored behind the point (Halton sequence).
[[nodiscard]] float radicalInverse(uint32_t index, uint32_t base) {
    float result = 0.0f;
    float place = 1.0f;
    for (; index > 0; index /= base) {
        place /= static_cast<float>(base);
        result += place * static_cast<float>(index % base);
    }
    return result;
}

[[nodiscard]] glm::vec2 haltonPoint(uint32_t index) {
    return {radicalInverse(index, 2), radicalInverse(index, 3)};
}

}  // namespace

bool CViewHistories::advance(float timeSeconds, float deltaSeconds) {
    if (timeSeconds == m_time) {
        return false;
    }
    m_time = timeSeconds;
    ++m_frame;
    std::erase_if(m_histories, [this](const ViewHistory_t& history) { return m_frame - history.frame > kIdleFrames; });
    for (ViewHistory_t& history : m_histories) {
        history.elapsed += deltaSeconds;
    }
    return true;
}

const ViewHistory_t* CViewHistories::find(uint32_t id) const {
    const auto found = std::ranges::find(m_histories, id, &ViewHistory_t::id);
    return found != m_histories.end() ? &*found : nullptr;
}

bool CViewHistories::drawnThisFrame(uint32_t id) const {
    const ViewHistory_t* history = find(id);
    return history != nullptr && history->frame == m_frame;
}

void CViewHistories::store(ViewHistory_t history) {
    history.frame = m_frame;
    history.elapsed = 0.0f;
    const auto found = std::ranges::find(m_histories, history.id, &ViewHistory_t::id);
    if (found != m_histories.end()) {
        *found = history;
    } else {
        m_histories.push_back(history);
    }
}

glm::vec2 jitterOffset(uint32_t frame, uint32_t samples) {
    if (samples == 0) {
        return glm::vec2{0.0f};
    }
    // The points of a short pattern do not have their mean at 0.5: subtracting it keeps the resolved picture in place.
    glm::vec2 sum{0.0f};
    for (uint32_t i = 1; i <= samples; ++i) {
        sum += haltonPoint(i);
    }
    return haltonPoint(frame % samples + 1) - sum / static_cast<float>(samples);
}

uint32_t jitterSamplesAt(uint32_t samples, const glm::uvec2& size, const glm::uvec2& outputSize) {
    constexpr float kMostSamples = 255.0f;
    const glm::vec2 enlarged = glm::vec2{outputSize} / glm::vec2{size};
    if (enlarged.x * enlarged.y <= 1.0f) {
        return samples;
    }
    return std::max(samples, static_cast<uint32_t>(std::min(std::round(static_cast<float>(samples) * enlarged.x * enlarged.y), kMostSamples)));
}

glm::mat4 jitterProjection(const glm::mat4& projection, const glm::vec2& jitter, const glm::uvec2& size) {
    const glm::vec2 ndc{2.0f * jitter.x / static_cast<float>(size.x), -2.0f * jitter.y / static_cast<float>(size.y)};
    glm::mat4 result = projection;
    for (int column = 0; column < 4; ++column) {  // clip.xy += ndc * clip.w: perspective and orthographic
        result[column][0] += ndc.x * projection[column][3];
        result[column][1] += ndc.y * projection[column][3];
    }
    return result;
}

}  // namespace zigzag
