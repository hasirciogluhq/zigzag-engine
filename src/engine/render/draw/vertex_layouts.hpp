#pragma once

#include "engine/interface/graphics_types.hpp"
#include "engine/interface/render_types.hpp"

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

// Debug line vertex (render_debug.hlsl): float3 position + float4 colour.
struct LineVertex_t {
    glm::vec3 position{0.0f};
    glm::vec4 color{1.0f};
};
static_assert(sizeof(LineVertex_t) == 28);

// World-space text vertex (render_text.hlsl). world = anchor.xyz + (right * offset.x + up * offset.y) * anchor.w.
struct TextVertex_t {
    glm::vec4 anchor{0.0f};    // xyz: world position (billboard: the text's origin), w: 1 billboard / 0 fixed
    glm::vec4 offsetUv{0.0f};  // xy: offset along the camera axes (billboard), zw: atlas uv
    glm::vec4 color{1.0f};
};
static_assert(sizeof(TextVertex_t) == 48);

inline constexpr uint32_t kInstanceStride = 64;  // one mat4 per instance (vertex buffer slot 1, locations 8..11)

// Mesh layouts as the material slot convention lists them (i_materials.hpp). Buffer 0 per vertex; instanced adds
// buffer 1 per instance with the model matrix columns at locations 8..11, the motion pass buffer 2 with those of the last frame at
// 12..15.
[[nodiscard]] inline GpuVertexLayout_t meshVertexLayout(EVertexLayout layout, bool instanced, bool motion = false) {
    using enum EGpuVertexFormat;
    GpuVertexLayout_t result{.bufferCount = 1, .attributeCount = 3};
    result.buffers[0] = {.stride = vertexStride(layout)};
    result.attributes[0] = {.location = 0, .format = kFloat3, .offset = 0};
    result.attributes[1] = {.location = 1, .format = kFloat3, .offset = 12};
    result.attributes[2] = {.location = 2, .format = kFloat2, .offset = 24};
    if (layout == EVertexLayout::kPosNormalUvSkin) {
        result.attributes[3] = {.location = 3, .format = kUByte4Norm, .offset = 32};  // shader: round(x * 255) = joint
        result.attributes[4] = {.location = 4, .format = kFloat4, .offset = 36};
        result.attributeCount = 5;
    }
    if (instanced) {
        result.bufferCount = motion ? 3 : 2;
        for (uint32_t buffer = 1; buffer < result.bufferCount; ++buffer) {
            result.buffers[buffer] = {.stride = kInstanceStride, .perInstance = true};
            for (uint32_t column = 0; column < 4; ++column) {
                result.attributes[result.attributeCount++] = {.location = 4 + 4 * buffer + column, .buffer = buffer, .format = kFloat4,
                                                              .offset = column * 16};
            }
        }
    }
    return result;
}

[[nodiscard]] inline GpuVertexLayout_t lineVertexLayout() {
    GpuVertexLayout_t result{.bufferCount = 1, .attributeCount = 2};
    result.buffers[0] = {.stride = sizeof(LineVertex_t)};
    result.attributes[0] = {.location = 0, .format = EGpuVertexFormat::kFloat3, .offset = 0};
    result.attributes[1] = {.location = 1, .format = EGpuVertexFormat::kFloat4, .offset = 12};
    return result;
}

[[nodiscard]] inline GpuVertexLayout_t textVertexLayout() {
    GpuVertexLayout_t result{.bufferCount = 1, .attributeCount = 3};
    result.buffers[0] = {.stride = sizeof(TextVertex_t)};
    result.attributes[0] = {.location = 0, .format = EGpuVertexFormat::kFloat4, .offset = 0};
    result.attributes[1] = {.location = 1, .format = EGpuVertexFormat::kFloat4, .offset = 16};
    result.attributes[2] = {.location = 2, .format = EGpuVertexFormat::kFloat4, .offset = 32};
    return result;
}

}  // namespace zigzag
