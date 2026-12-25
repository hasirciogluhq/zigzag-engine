#pragma once

#include "engine/interface/graphics_types.hpp"

#include <array>
#include <cstdint>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

inline constexpr uint32_t kSunMaxCascades = 4;

// The sun of one view and its shadow cascades. lighting.dll fills it (LightingFrame_t::sun), the renderer hands it to
// postfx.dll (PostRenderDesc_t::sun). The atlas is shared by all views: it holds this view's shadows only until the
// next view's are drawn. The sun is the directional light with the cascades, else the first directional light.
struct SunShadow_t {
    bool present = false;                    // false: no directional light in this view
    glm::vec3 direction{0.0f, -1.0f, 0.0f};  // the direction the light travels (normalized)
    glm::vec3 color{0.0f};                   // linear, times the intensity
    uint32_t cascadeCount = 0;               // 0: the sun casts no shadow
    GpuTextureHandle_t atlas;                // a sampled depth texture
    uint32_t atlasSize = 0;                  // edge in pixels
    std::array<glm::mat4, kSunMaxCascades> matrices{};  // world -> atlas u, v and depth (after the divide by w)
    std::array<glm::vec4, kSunMaxCascades> rects{};     // atlas uv of the cascade: min xy, max zw
    glm::vec4 splits{0.0f};                  // far view depth of each cascade
    glm::vec4 depthBias{0.0f};               // take it off a point's depth before comparing, per cascade
};

}  // namespace zigzag
