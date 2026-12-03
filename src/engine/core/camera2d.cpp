#include "engine/core/camera2d.hpp"

#include <algorithm>
#include <cmath>

#include <glm/common.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace zigzag {

namespace {

constexpr float kTwoPi = 6.28318530717958647692f;

[[nodiscard]] glm::vec2 rotate(glm::vec2 v, float radians) {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return {c * v.x - s * v.y, s * v.x + c * v.y};
}

// splitmix32: a seed spread over all bits, so neighbouring seeds shake differently.
[[nodiscard]] uint32_t mix(uint32_t x) {
    x += 0x9E3779B9u;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    return x ^ (x >> 16);
}

[[nodiscard]] float unitFloat(uint32_t bits) {
    return static_cast<float>(bits >> 8) / static_cast<float>(1u << 24);  // [0, 1)
}

// Keeps value in [lo + half, hi - half]; centred when the range is too small.
[[nodiscard]] float clampAxis(float value, float lo, float hi, float half) {
    if (hi - lo <= 2.0f * half) {
        return (lo + hi) * 0.5f;
    }
    return std::clamp(value, lo + half, hi - half);
}

}  // namespace

void CCamera2D::setViewport(glm::vec2 sizeInPixels) {
    m_viewport = glm::max(sizeInPixels, glm::vec2{1.0f});
    clampToBounds();
}

void CCamera2D::setPixelsPerUnit(float pixelsPerUnit) {
    m_pixelsPerUnit = std::max(pixelsPerUnit, 1e-6f);
    clampToBounds();
}

void CCamera2D::setPosition(glm::vec2 position) {
    m_position = position;
    clampToBounds();
}

void CCamera2D::setZoom(float zoom) {
    m_zoom = std::max(zoom, 1e-6f);
    clampToBounds();
}

void CCamera2D::setRotation(float radians) {
    m_rotation = radians;
}

void CCamera2D::setYDown(bool yDown) {
    m_yDown = yDown;
}

glm::vec2 CCamera2D::viewport() const {
    return m_viewport;
}

float CCamera2D::pixelsPerUnit() const {
    return m_pixelsPerUnit;
}

glm::vec2 CCamera2D::position() const {
    return m_position;
}

float CCamera2D::zoom() const {
    return m_zoom;
}

float CCamera2D::rotation() const {
    return m_rotation;
}

bool CCamera2D::yDown() const {
    return m_yDown;
}

glm::vec2 CCamera2D::worldToScreen(glm::vec2 world) const {
    glm::vec2 pixels = rotate(world - eye(), -m_rotation) * pixelsPerWorldUnit();
    if (!m_yDown) {
        pixels.y = -pixels.y;  // screen y grows downward
    }
    return m_viewport * 0.5f + pixels;
}

glm::vec2 CCamera2D::screenToWorld(glm::vec2 screen) const {
    glm::vec2 pixels = screen - m_viewport * 0.5f;
    if (!m_yDown) {
        pixels.y = -pixels.y;
    }
    return eye() + rotate(pixels / pixelsPerWorldUnit(), m_rotation);
}

glm::mat4 CCamera2D::viewProjection() const {
    const float scale = pixelsPerWorldUnit();
    const float flip = m_yDown ? -1.0f : 1.0f;  // clip space is +y up
    const glm::vec2 e = eye();
    glm::mat4 m = glm::scale(glm::mat4{1.0f}, glm::vec3{2.0f * scale / m_viewport.x, flip * 2.0f * scale / m_viewport.y, 1.0f});
    m = glm::rotate(m, -m_rotation, glm::vec3{0.0f, 0.0f, 1.0f});
    return glm::translate(m, glm::vec3{-e.x, -e.y, 0.0f});
}

math2d::Rect_t CCamera2D::visibleRect() const {
    const glm::vec2 a = screenToWorld({0.0f, 0.0f});
    const glm::vec2 b = screenToWorld({m_viewport.x, 0.0f});
    const glm::vec2 c = screenToWorld({0.0f, m_viewport.y});
    const glm::vec2 d = screenToWorld(m_viewport);
    return {.min = glm::min(glm::min(a, b), glm::min(c, d)), .max = glm::max(glm::max(a, b), glm::max(c, d))};
}

void CCamera2D::setBounds(const math2d::Rect_t& bounds) {
    m_bounds = bounds;
    clampToBounds();
}

void CCamera2D::clearBounds() {
    m_bounds.reset();
}

std::optional<math2d::Rect_t> CCamera2D::bounds() const {
    return m_bounds;
}

void CCamera2D::setDeadZone(glm::vec2 halfSize) {
    m_deadZone = glm::max(halfSize, glm::vec2{0.0f});
}

void CCamera2D::setFollowSmoothing(float seconds) {
    m_followSmoothing = std::max(seconds, 0.0f);
}

void CCamera2D::follow(glm::vec2 target, float dt) {
    // The goal: the nearest position that has the target inside the dead zone.
    const glm::vec2 goal = glm::clamp(m_position, target - m_deadZone, target + m_deadZone);
    if (m_followSmoothing <= 0.0f) {
        setPosition(goal);
        return;
    }
    const float t = 1.0f - std::exp(-std::max(dt, 0.0f) / m_followSmoothing);
    setPosition(m_position + (goal - m_position) * t);
}

void CCamera2D::shake(float amplitude, float duration, uint32_t seed, float frequency) {
    m_shakeAmplitude = std::max(amplitude, 0.0f);
    m_shakeDuration = std::max(duration, 0.0f);
    m_shakeFrequency = frequency;
    m_shakeTime = 0.0f;
    const uint32_t first = mix(seed);
    m_shakePhase = glm::vec2{unitFloat(first), unitFloat(mix(first))} * kTwoPi;
}

void CCamera2D::update(float dt) {
    m_shakeTime = std::min(m_shakeTime + std::max(dt, 0.0f), m_shakeDuration);
}

glm::vec2 CCamera2D::shakeOffset() const {
    if (m_shakeDuration <= 0.0f || m_shakeTime >= m_shakeDuration) {
        return glm::vec2{0.0f};
    }
    const float left = 1.0f - m_shakeTime / m_shakeDuration;
    const float strength = m_shakeAmplitude * left * left;
    const float angle = kTwoPi * m_shakeFrequency * m_shakeTime;
    // Two incommensurate waves per axis, so the motion does not look like a circle.
    const float x = 0.5f * (std::sin(angle + m_shakePhase.x) + std::sin(1.618f * angle + m_shakePhase.y));
    const float y = 0.5f * (std::sin(1.3f * angle + m_shakePhase.y) + std::sin(0.77f * angle + m_shakePhase.x));
    return glm::vec2{x, y} * strength;
}

void CCamera2D::setPixelSnap(bool on) {
    m_pixelSnap = on;
    clampToBounds();
}

bool CCamera2D::pixelSnap() const {
    return m_pixelSnap;
}

float CCamera2D::effectiveZoom() const {
    return m_pixelSnap ? std::max(1.0f, std::round(m_zoom)) : m_zoom;
}

glm::vec2 CCamera2D::snapToPixel(glm::vec2 world) const {
    const float scale = pixelsPerWorldUnit();
    return glm::round(world * scale) / scale;
}

glm::vec2 CCamera2D::eye() const {
    const glm::vec2 e = m_position + shakeOffset();
    return m_pixelSnap ? snapToPixel(e) : e;
}

float CCamera2D::pixelsPerWorldUnit() const {
    return m_pixelsPerUnit * effectiveZoom();
}

void CCamera2D::clampToBounds() {
    if (!m_bounds) {
        return;
    }
    const glm::vec2 half = m_viewport * 0.5f / pixelsPerWorldUnit();
    m_position.x = clampAxis(m_position.x, m_bounds->min.x, m_bounds->max.x, half.x);
    m_position.y = clampAxis(m_position.y, m_bounds->min.y, m_bounds->max.y, half.y);
}

}  // namespace zigzag
