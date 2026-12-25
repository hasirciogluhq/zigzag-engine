#include "engine/interface/i_threads.hpp"
#include "engine/lighting/math/lighting_math.hpp"
#include "engine/lighting/system/lighting_system.hpp"

#include <algorithm>
#include <cmath>

namespace zigzag {

// Each depth slice is a job (threads.dll): it tests the lights whose depth range reaches it against the box of
// each of its clusters. A slice writes only its own clusters, so the jobs share nothing.
void CLighting::buildClusters(const LightingView_t& view, const std::vector<LightCandidate_t>& local, LightingFrame_t& frame) {
    ClusterGrid_t grid;
    grid.tilesX = kLightingMaxTiles;
    grid.tilesY = 9;
    if (view.width > 0 && view.height > 0) {
        const float rows = std::round(static_cast<float>(kLightingMaxTiles) * static_cast<float>(view.height) / static_cast<float>(view.width));
        grid.tilesY = static_cast<uint32_t>(std::clamp(rows, 1.0f, static_cast<float>(kLightingMaxTiles)));
    }
    grid.slices = kLightingSlices;
    grid.nearPlane = std::max(view.nearPlane, 1e-3f);
    grid.farPlane = std::max(view.farPlane, grid.nearPlane * 2.0f);
    frame.grid = grid;

    m_ranges.assign(grid.count(), {});
    m_indices.clear();
    if (!m_clustered) {
        return;
    }
    std::vector<glm::vec4> spheres;  // view space centre + radius
    spheres.reserve(local.size());
    for (const LightCandidate_t& candidate : local) {
        spheres.emplace_back(glm::vec3{view.view * glm::vec4{candidate.light.position, 1.0f}}, candidate.light.range);
    }
    m_clusterLists.resize(grid.count());
    const glm::mat4& projection = view.projection;
    threading::forEach(grid.slices, [&](uint32_t slice) {
        const float zNear = lighting::sliceDepth(grid, slice);
        const float zFar = lighting::sliceDepth(grid, slice + 1);
        const uint32_t first = grid.tilesX * grid.tilesY * slice;
        std::vector<lighting::Box_t> boxes;
        boxes.reserve(grid.tilesX * grid.tilesY);
        for (uint32_t y = 0; y < grid.tilesY; ++y) {
            for (uint32_t x = 0; x < grid.tilesX; ++x) {
                m_clusterLists[first + x + grid.tilesX * y].clear();
                boxes.push_back(lighting::clusterBounds(grid, projection, x, y, slice));
            }
        }
        for (uint32_t i = 0; i < spheres.size(); ++i) {
            const glm::vec3 center{spheres[i]};
            const float radius = spheres[i].w;
            const float depth = -center.z;
            const float margin = radius * 0.001f + 1e-4f;  // loose: the box test below decides
            if (depth + radius + margin < zNear || depth - radius - margin > zFar) {
                continue;
            }
            for (uint32_t tile = 0; tile < boxes.size(); ++tile) {
                if (lighting::sphereTouchesBox(center, radius, boxes[tile])) {
                    m_clusterLists[first + tile].push_back(i);
                }
            }
        }
    });
    for (uint32_t cluster = 0; cluster < grid.count(); ++cluster) {
        const std::vector<uint32_t>& list = m_clusterLists[cluster];
        const auto room = static_cast<uint32_t>(kLightingMaxIndices - m_indices.size());
        const auto count = std::min(static_cast<uint32_t>(list.size()), room);
        m_ranges[cluster] = {static_cast<uint32_t>(m_indices.size()), count};
        m_indices.insert(m_indices.end(), list.begin(), list.begin() + count);
        m_frameStats.clusterOverflow += static_cast<uint32_t>(list.size()) - count;
    }
}

}  // namespace zigzag
