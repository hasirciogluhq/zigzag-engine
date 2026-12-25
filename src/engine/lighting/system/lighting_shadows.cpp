#include "engine/lighting/math/lighting_math.hpp"
#include "engine/lighting/system/lighting_system.hpp"

#include <algorithm>

namespace zigzag {
namespace {

// Shadow square edges by quality: sun cascade, spot, point face (0: that kind casts no shadow).
struct TileSizes_t {
    uint32_t cascade = 0;
    uint32_t spot = 0;
    uint32_t pointFace = 0;
};

TileSizes_t tileSizes(uint32_t quality, uint32_t atlas) {
    switch (quality) {
        case 1: return {atlas / 8, atlas / 16, 0};
        case 2: return {atlas / 4, atlas / 8, 0};
        case 3: return {atlas / 4, atlas / 8, atlas / 16};
        default: return {};
    }
}

}  // namespace

// Sun cascades first, then spot / point casters in light order; what does not fit loses its shadow.
void CLighting::planShadows(const LightingView_t& view, const LightingSettings_t& settings,
                            const std::vector<LightCandidate_t>& directional, const std::vector<LightCandidate_t>& local,
                            LightingFrame_t& frame) {
    const uint32_t atlasSize = m_desc.graphics != nullptr ? m_atlasSize : settings.atlasSize;
    const TileSizes_t sizes = tileSizes(settings.quality, atlasSize);
    std::vector<ShadowPlan_t> plans;
    uint32_t casters = 0;
    bool sunPlanned = false;
    for (uint32_t i = 0; i < directional.size(); ++i) {
        if (!directional[i].light.castsShadows) {
            continue;
        }
        ++casters;
        if (!sunPlanned && sizes.cascade > 0) {
            plans.push_back({.frameLight = i, .kind = EShadowViewKind::kCascade, .count = settings.cascades, .size = sizes.cascade});
            sunPlanned = true;
        }
    }
    const auto firstLocal = static_cast<uint32_t>(directional.size());
    for (uint32_t i = 0; i < local.size(); ++i) {
        if (!local[i].light.castsShadows) {
            continue;
        }
        ++casters;
        if (local[i].light.kind == ELightKind::kSpot && sizes.spot > 0) {
            plans.push_back({.frameLight = firstLocal + i, .kind = EShadowViewKind::kSpot, .count = 1, .size = sizes.spot});
        } else if (local[i].light.kind == ELightKind::kPoint && sizes.pointFace > 0) {
            plans.push_back({.frameLight = firstLocal + i, .kind = EShadowViewKind::kPointFace, .count = 6, .size = sizes.pointFace});
        }
    }

    lighting::AtlasSpace_t space = lighting::atlasSpace(atlasSize);
    uint32_t placed = 0;
    const float farPlane = std::max(view.farPlane, view.nearPlane * 2.0f);
    for (const ShadowPlan_t& plan : plans) {
        std::vector<ShadowRect_t> rects;
        if (frame.shadowViews.size() + plan.count > kLightingMaxShadows || !lighting::allocateGroup(space, plan.size, plan.count, rects)) {
            continue;
        }
        ++placed;
        VisibleLight_t& visible = frame.lights[plan.frameLight];
        visible.firstShadow = static_cast<int32_t>(frame.shadowViews.size());
        visible.shadowCount = plan.count;
        if (plan.kind == EShadowViewKind::kCascade) {
            frame.cascadeCount = plan.count;
            frame.cascadeSplits = lighting::cascadeSplits(view.nearPlane, std::min(settings.distance, farPlane), plan.count);
        }
        const LightSource_t& light =
            plan.frameLight < directional.size() ? directional[plan.frameLight].light : local[plan.frameLight - directional.size()].light;
        for (uint32_t v = 0; v < plan.count; ++v) {
            addShadowView(view, settings, plan, light, v, rects[v], atlasSize, frame);
        }
    }
    frame.droppedShadows = casters - placed;
}

void CLighting::addShadowView(const LightingView_t& view, const LightingSettings_t& settings, const ShadowPlan_t& plan,
                              const LightSource_t& light, uint32_t index, const ShadowRect_t& rect, uint32_t atlasSize,
                              LightingFrame_t& frame) {
    lighting::ShadowMatrix_t matrix;
    float farDistance = 0.0f;
    if (plan.kind == EShadowViewKind::kCascade) {
        const auto corners = lighting::frustumSliceCorners(view.view, view.projection, frame.cascadeSplits[index],
                                                           frame.cascadeSplits[index + 1]);
        matrix = lighting::cascadeMatrix(corners, light.direction, rect.width, std::max(settings.distance, 50.0f));
    } else if (plan.kind == EShadowViewKind::kSpot) {
        matrix = lighting::spotShadow(light, rect.width);
        farDistance = light.range;
    } else {
        matrix = lighting::pointFaceShadow(light.position, light.range, index, rect.width);
        farDistance = light.range;
    }
    const bool ortho = plan.kind == EShadowViewKind::kCascade;
    frame.shadowViews.push_back({.light = plan.frameLight, .kind = plan.kind, .index = index, .view = matrix.view,
                                 .projection = matrix.projection, .viewProjection = matrix.viewProjection, .eye = matrix.eye,
                                 .farDistance = farDistance, .orthographic = ortho, .rect = rect,
                                 .depthBiasConstant = 1.0f * settings.bias, .depthBiasSlope = 1.5f * settings.bias});

    const float size = static_cast<float>(atlasSize);
    GpuShadow_t& gpu = m_uniforms.shadows[frame.shadowViews.size() - 1];
    gpu.atlasMatrix = lighting::atlasMatrix(matrix.viewProjection, rect, atlasSize);
    gpu.rect = {static_cast<float>(rect.x) / size, static_cast<float>(rect.y) / size, static_cast<float>(rect.x + rect.width) / size,
                static_cast<float>(rect.y + rect.height) / size};
    if (ortho) {
        const float texelDepth = matrix.texelWorld / std::max(matrix.depthRange, 1e-3f);
        gpu.params = {0.5f * texelDepth * settings.bias, 1.5f * matrix.texelWorld * settings.bias, 0.0f, 1.0f * texelDepth * settings.bias};
    } else {
        gpu.params = {0.00005f * settings.bias, 1.5f * matrix.texelWorld * settings.bias, 1.0f, 0.0002f * settings.bias};
    }
}

// LightingFrame_t::sun, from the light block of this view.
void CLighting::fillSun(LightingFrame_t& frame) const {
    frame.sun = {};
    const auto isSun = [](const VisibleLight_t& light) { return light.kind == ELightKind::kDirectional; };
    const auto casts = [&](const VisibleLight_t& light) { return isSun(light) && light.firstShadow >= 0; };
    auto light = std::ranges::find_if(frame.lights, casts);
    if (light == frame.lights.end()) {
        light = std::ranges::find_if(frame.lights, isSun);
    }
    if (light == frame.lights.end()) {
        return;
    }
    const GpuLight_t& gpu = m_uniforms.directional[light->gpuIndex];
    frame.sun = {.present = true, .direction = gpu.directionType, .color = gpu.colorIntensity, .atlas = m_atlas, .atlasSize = m_atlasSize};
    if (light->firstShadow < 0) {
        return;
    }
    frame.sun.cascadeCount = light->shadowCount;
    for (uint32_t c = 0; c < light->shadowCount; ++c) {
        const GpuShadow_t& shadow = m_uniforms.shadows[static_cast<uint32_t>(light->firstShadow) + c];
        const auto i = static_cast<glm::length_t>(c);
        frame.sun.matrices[c] = shadow.atlasMatrix;
        frame.sun.rects[c] = shadow.rect;
        frame.sun.splits[i] = frame.cascadeSplits[c + 1];
        frame.sun.depthBias[i] = shadow.params.x + shadow.params.w;
    }
}

}  // namespace zigzag
