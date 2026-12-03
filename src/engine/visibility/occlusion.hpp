#pragma once

#include "engine/interface/i_visibility.hpp"

#include <vector>

// Software occlusion: a small CPU depth buffer per view, filled from occluder boxes and tested with object boxes.
// Conservative by construction (it may keep a hidden object, it never drops a visible one):
//   - an occluder marks only pixels whose whole square lies inside its silhouette (the convex hull of its projected
//     corners), and writes the depth of its FARTHEST corner;
//   - an object is hidden only when every pixel its screen rectangle touches holds a depth nearer than its NEAREST
//     corner;
//   - anything with a corner behind the eye (or projecting very far off-screen, for occluders) is skipped / kept.
namespace zigzag::visibility {

inline constexpr int kOcclusionWidth = 128;
inline constexpr int kOcclusionHeight = 64;

struct OcclusionBuffer_t {
    glm::mat4 viewProjection{1.0f};
    std::vector<double> depth;  // kOcclusionWidth * kOcclusionHeight, +inf where no occluder
};

void clearOcclusion(OcclusionBuffer_t& buffer, const glm::mat4& viewProjection);
void drawOccluder(OcclusionBuffer_t& buffer, const Bounds_t& box);
[[nodiscard]] bool isOccluded(const OcclusionBuffer_t& buffer, const Bounds_t& box);

}  // namespace zigzag::visibility
