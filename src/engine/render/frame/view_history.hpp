#pragma once

#include <cstdint>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>

namespace zigzag {

// How a view (ViewDesc_t::historyId) was drawn the last time.
struct ViewHistory_t {
    uint32_t id = 0;
    glm::uvec2 size{0};        // of the scene picture
    glm::uvec2 outputSize{0};  // of the view's rectangle
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};  // as drawn: with the jitter
    glm::mat4 steadyProjection{1.0f};  // without it
    glm::vec2 jitter{0.0f};
    float time = 0.0f;      // FrameDesc_t::timeSeconds
    uint32_t frames = 0;    // drawn so far: the place in the jitter pattern
    uint64_t frame = 0;     // set by CViewHistories::store()
    float elapsed = 0.0f;   // seconds since then
};

class CViewHistories {
public:
    // Per endFrame(), before find(): forgets the views that were not drawn for more than 3 frames, as postfx.dll does with
    // their kept images. The same time again is no new frame (false): a host may call endFrame() several times per frame.
    bool advance(float timeSeconds, float deltaSeconds);
    // nullptr: a view without history. Valid until store().
    [[nodiscard]] const ViewHistory_t* find(uint32_t id) const;
    [[nodiscard]] bool drawnThisFrame(uint32_t id) const;  // stored since the last new frame
    void store(ViewHistory_t history);  // of this frame, in place of the last one
    void clear() { m_histories.clear(); }

private:
    std::vector<ViewHistory_t> m_histories;
    uint64_t m_frame = 0;
    float m_time = 0.0f;
};

// Place `frame` of a pattern that repeats after `samples` frames: pixels, each axis within -0.5..0.5 of the pixel's centre.
// The places are spread evenly and add up to 0.
[[nodiscard]] glm::vec2 jitterOffset(uint32_t frame, uint32_t samples);

// The length of the pattern for a picture of `size` that is shown at `outputSize`: `samples` for each pixel of the output.
[[nodiscard]] uint32_t jitterSamplesAt(uint32_t samples, const glm::uvec2& size, const glm::uvec2& outputSize);

// The projection with the picture moved by `jitter` pixels (+x right, +y down). size: of the picture.
[[nodiscard]] glm::mat4 jitterProjection(const glm::mat4& projection, const glm::vec2& jitter, const glm::uvec2& size);

}  // namespace zigzag
