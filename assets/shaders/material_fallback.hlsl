// The stand-in materials of materials.dll: `fragment_fallback` (flat grey: the material's shader is still
// compiling) and `fragment_error` (magenta: it failed). They read no material block and no texture, only the view
// block, so they draw in any pass whose vertex layout has a float3 position at location 0.
// vertex_main: mesh inputs (+ ZIGZAG_SKINNED / ZIGZAG_INSTANCED). vertex_fullscreen: passes without vertex input.
// fragment_depth: depth and shadow passes.
// fragment_surface: the surface pass, also of every material without a surface shader of its own.
// vertex_motion: the motion pass of every material without a motion shader of its own. fragment_motion: of every material.
#include "material_common.hlsli"

struct FallbackOut_t {
    float4 position : SV_Position;
};

#ifdef ZIGZAG_VERTEX
struct FallbackIn_t {
    [[vk::location(0)]] float3 position : TEXCOORD0;
#ifdef ZIGZAG_SKINNED
    [[vk::location(3)]] float4 joints : TEXCOORD3;
    [[vk::location(4)]] float4 weights : TEXCOORD4;
#endif
#ifdef ZIGZAG_INSTANCED
    [[vk::location(8)]] float4 model0 : TEXCOORD8;
    [[vk::location(9)]] float4 model1 : TEXCOORD9;
    [[vk::location(10)]] float4 model2 : TEXCOORD10;
    [[vk::location(11)]] float4 model3 : TEXCOORD11;
#endif
};

#ifndef ZIGZAG_PASS_MOTION
FallbackOut_t vertex_main(FallbackIn_t input) {
    float3 position = input.position;
#ifdef ZIGZAG_SKINNED
    uint4 j = uint4(input.joints * 255.0 + 0.5);
    float4x4 skin = bones[j.x] * input.weights.x + bones[j.y] * input.weights.y + bones[j.z] * input.weights.z +
                    bones[j.w] * input.weights.w;
    position = mul(skin, float4(position, 1.0)).xyz;
#endif
#ifdef ZIGZAG_INSTANCED
    float4x4 m = transpose(float4x4(input.model0, input.model1, input.model2, input.model3));
#else
    float4x4 m = model;
#endif
    FallbackOut_t output;
    output.position = mul(viewProjection, mul(m, float4(position, 1.0)));
    return output;
}
#else
FallbackOut_t vertex_by_transform(MeshVertexIn_t input) {
    float3 position;
    float3 normal;
    meshPositionNormal(input, position, normal);
    FallbackOut_t output;
    output.position = mul(viewProjection, mul(modelMatrix(input), float4(position, 1.0)));
    return output;
}

ZIGZAG_MOTION_VERTEX(vertex_by_transform, MeshVertexIn_t, FallbackOut_t)
#endif

FallbackOut_t vertex_fullscreen(uint vertexId : SV_VertexID) {
    float2 p = float2(float((vertexId << 1) & 2u), float(vertexId & 2u));
    FallbackOut_t output;
    output.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
    return output;
}
#endif

#ifdef ZIGZAG_FRAGMENT
float4 fragment_fallback(FallbackOut_t input) : SV_Target0 {
    return float4(0.5, 0.5, 0.5, 1.0);
}

float4 fragment_error(FallbackOut_t input) : SV_Target0 {
    return float4(1.0, 0.0, 1.0, 1.0);
}

void fragment_depth(FallbackOut_t input) {
}

// Drawn with the colour vertex shader of the material, so it reads nothing but the position on the screen. The normal is that
// of the plane of the triangle, towards the camera. On a plane 1 / w (perspective) or the depth (orthographic, w = 1) is linear
// on the screen: a * x + b * y + c with x and y in clip units. Put into the rows of viewProjection this gives the plane in the
// world, without subtracting positions that are nearly equal. Before a Metal and Vulkan rasterizer SV_Position.w is 1 / w.
float4 fragment_surface(FallbackOut_t input) : SV_Target0 {
    bool perspective = any(viewProjection[3].xyz != 0.0);
    float value = perspective ? input.position.w : input.position.z;
    float2 slope = float2(ddx(value), ddy(value)) * viewport.xy * float2(0.5, -0.5);
    float2 at = float2(input.position.x * viewport.z * 2.0 - 1.0, 1.0 - input.position.y * viewport.w * 2.0);
    float3 plane = slope.x * viewProjection[0].xyz + slope.y * viewProjection[1].xyz;
    if (perspective) {
        plane += (value - dot(slope, at)) * viewProjection[3].xyz;
    } else {
        plane -= viewProjection[2].xyz;
    }
    // The camera is on the negative side of the perspective plane (there w = 0, and the plane says 1 = ...).
    return surfaceOutput(perspective ? -plane : plane, 1.0);
}
#endif

#if defined(ZIGZAG_FRAGMENT) && defined(ZIGZAG_PASS_MOTION)
#include "motion_common.hlsli"

// The depth image of the view, finished (the renderer binds it).
Texture2D<float4> drawnDepth : ZIGZAG_MATERIAL_TEXTURE(0);
SamplerState drawnDepthSampler : ZIGZAG_MATERIAL_SAMPLER(0);

// Only where the depth image holds this very surface. That leaves out what is hidden, the holes of alpha-tested materials, and
// a mesh that its material put somewhere else than its transform says: there the motion of the camera stays.
float4 fragment_motion(MotionOut_t input) : SV_Target0 {
    float depth = drawnDepth.SampleLevel(drawnDepthSampler, input.position.xy * viewport.zw, 0.0).r;
    // 0.2 % of the distance (1 - z is about near / distance), and the slope within a part of a pixel.
    float tolerance = 1e-6 + 0.002 * saturate(1.0 - depth) + 0.1 * fwidth(input.position.z);
    clip(tolerance - abs(input.position.z - depth));
    return float4(motionOf(motionUv(input.now), input.previous), 0.0, 1.0);
}
#endif
