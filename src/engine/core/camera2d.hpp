#pragma once

#include "engine/core/api.hpp"
#include "engine/core/math2d.hpp"

#include <cstdint>
#include <optional>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>

namespace zigzag {

// A 2D camera: what part of the world a viewport shows. Pure math, no state outside the object.
//
// position is the world point at the centre of the viewport. One world unit covers pixelsPerUnit * zoom pixels.
// rotation (radians) turns the camera counter-clockwise in a +y-up world, so the world turns clockwise on screen.
// The world is +y up by default; setYDown(true) for worlds that grow downward (Tiled maps, UI-like games).
// Screen coordinates are pixels with the origin at the viewport's top-left and y down, like mouse positions.
//
// What is drawn uses the "eye": position + shake offset, snapped to whole pixels when pixel snap is on.
class CORE_API CCamera2D {
public:
    // --- view ---
    void setViewport(glm::vec2 sizeInPixels);
    void setPixelsPerUnit(float pixelsPerUnit);  // > 0
    void setPosition(glm::vec2 position);        // clamped to the bounds
    void setZoom(float zoom);                    // > 0; 2 = everything twice as big
    void setRotation(float radians);
    void setYDown(bool yDown);

    [[nodiscard]] glm::vec2 viewport() const;
    [[nodiscard]] float pixelsPerUnit() const;
    [[nodiscard]] glm::vec2 position() const;
    [[nodiscard]] float zoom() const;
    [[nodiscard]] float rotation() const;
    [[nodiscard]] bool yDown() const;

    // --- conversions ---
    [[nodiscard]] glm::vec2 worldToScreen(glm::vec2 world) const;
    [[nodiscard]] glm::vec2 screenToWorld(glm::vec2 screen) const;
    // World -> clip space (x, y in -1..1, +y up in clip space, z passes through: keep it in 0..1). A glm::mat4 so
    // 2D and 3D shaders share one convention.
    [[nodiscard]] glm::mat4 viewProjection() const;
    // The world area on screen; with rotation, the axis-aligned box around it.
    [[nodiscard]] math2d::Rect_t visibleRect() const;

    // --- bounds: the visible area stays inside (a view larger than the bounds is centred on them) ---
    // Rotation is ignored by the clamp: it uses the unrotated half view.
    void setBounds(const math2d::Rect_t& bounds);
    void clearBounds();
    [[nodiscard]] std::optional<math2d::Rect_t> bounds() const;

    // --- follow ---
    // halfSize in world units around position: a target inside does not move the camera (0 = always centred).
    void setDeadZone(glm::vec2 halfSize);
    // 0 = jump at once; otherwise the gap to the goal shrinks by a factor e every `seconds` (frame-rate independent).
    void setFollowSmoothing(float seconds);
    // Moves toward the target so it sits inside the dead zone. Call once per frame.
    void follow(glm::vec2 target, float dt);

    // --- shake: a decaying offset, deterministic for a seed (no global random) ---
    // amplitude in world units, gone after duration seconds; frequency = oscillations per second.
    void shake(float amplitude, float duration, uint32_t seed, float frequency = 20.0f);
    void update(float dt);  // advances the shake
    [[nodiscard]] glm::vec2 shakeOffset() const;

    // --- pixel-perfect ---
    // On: the eye is snapped to whole screen pixels and the zoom used for drawing is a whole number (at least 1).
    void setPixelSnap(bool on);
    [[nodiscard]] bool pixelSnap() const;
    // The zoom actually used: zoom(), or rounded to a whole number >= 1 with pixel snap.
    [[nodiscard]] float effectiveZoom() const;
    // The nearest world point that lands on a whole screen pixel (for sprite positions in pixel-art games).
    [[nodiscard]] glm::vec2 snapToPixel(glm::vec2 world) const;
    // The world point at the viewport centre as drawn (position + shake, snapped with pixel snap).
    [[nodiscard]] glm::vec2 eye() const;

private:
    [[nodiscard]] float pixelsPerWorldUnit() const;
    void clampToBounds();

    glm::vec2 m_viewport{1280.0f, 720.0f};
    float m_pixelsPerUnit = 1.0f;
    glm::vec2 m_position{0.0f};
    float m_zoom = 1.0f;
    float m_rotation = 0.0f;
    bool m_yDown = false;
    bool m_pixelSnap = false;

    std::optional<math2d::Rect_t> m_bounds;
    glm::vec2 m_deadZone{0.0f};
    float m_followSmoothing = 0.0f;

    float m_shakeAmplitude = 0.0f;
    float m_shakeDuration = 0.0f;
    float m_shakeFrequency = 0.0f;
    float m_shakeTime = 0.0f;
    glm::vec2 m_shakePhase{0.0f};
};

}  // namespace zigzag
