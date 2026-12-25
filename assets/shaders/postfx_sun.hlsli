// The sun and its shadow cascades for a custom post effect registered with PostEffectDesc_t::sunShadow = true
// (docs/postfx.md). Include it after "postfx_common.hlsli". It adds to the effect's own bindings:
//   b2 space3       PostSun_t (matches SunUniforms_t in src/engine/postfx/render/post_render.cpp)
//   t6 / s6 space2  the shadow atlas as plain depth (point filtering); white without a shadow
// The data belongs to the view being drawn.
#ifndef ZIGZAG_POSTFX_SUN_HLSLI
#define ZIGZAG_POSTFX_SUN_HLSLI

#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT
cbuffer PostSun_t : register(b2, space3) {
    float4x4 postSunInverseViewProjection;  // clip -> world of this view
    float4x4 postSunView;                   // world -> view of this view
    float4x4 postSunMatrices[4];            // world -> atlas u, v and depth, per cascade
    float4 postSunRects[4];                 // atlas uv: min xy, max zw
    float4 postSunSplits;                   // far view depth of each cascade
    float4 postSunBias;                     // depth bias of each cascade
    float4 postSunDirection;                // xyz: the direction the light travels, w: cascades (0: no shadow)
    float4 postSunColor;                    // rgb: linear, times intensity (0 without a sun), w: 1 / atlas size
};

Texture2D<float4> postSunAtlas : register(t6, space2);
SamplerState postSunAtlasSampler : register(s6, space2);

// World position of a depth buffer value; sampleDepth(uv) gives the surface at uv, a smaller depth a point before it.
float3 postWorldPosition(float2 uv, float depth) {
    float4 world = mul(postSunInverseViewProjection, float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0));
    return world.xyz / world.w;
}

// The depth stored in the atlas at an atlas uv (1: nothing drawn there).
float postSunStoredDepth(float2 atlasUv) {
    return postSunAtlas.SampleLevel(postSunAtlasSampler, atlasUv, 0.0).r;
}

// 1: the sun reaches the world position, 0: in shadow. One tap, no filtering; past the last cascade everything is lit.
float postSunLit(float3 position) {
    int count = (int)postSunDirection.w;
    float viewDepth = -mul(postSunView, float4(position, 1.0)).z;
    for (int c = 0; c < count; ++c) {
        if (viewDepth <= postSunSplits[c]) {
            float4 projected = mul(postSunMatrices[c], float4(position, 1.0));
            float3 uvz = projected.xyz / projected.w;
            float4 rect = postSunRects[c];
            if (uvz.x < rect.x || uvz.y < rect.y || uvz.x >= rect.z || uvz.y >= rect.w || uvz.z < 0.0 || uvz.z > 1.0) {
                return 1.0;
            }
            return uvz.z - postSunBias[c] <= postSunStoredDepth(uvz.xy) ? 1.0 : 0.0;
        }
    }
    return 1.0;
}
#endif

#endif
