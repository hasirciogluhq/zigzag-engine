// The matrices of the view being drawn, for a custom post effect registered with PostEffectDesc_t::viewMatrices = true
// (docs/postfx.md). Include it after "postfx_common.hlsli".
//   b3 space3  PostView_t (matches ViewUniforms_t in src/engine/postfx/render/post_render.cpp)
// Column vectors, right-handed, -Z forward, depth 0..1 (1 = far).
#ifndef ZIGZAG_POSTFX_VIEW_HLSLI
#define ZIGZAG_POSTFX_VIEW_HLSLI

#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT
cbuffer PostView_t : register(b3, space3) {
    float4x4 postView;               // world -> view
    float4x4 postProjection;         // view -> clip
    float4x4 postInverseView;        // view -> world; its last column is the eye
    float4x4 postInverseProjection;  // clip -> view
};
#endif

#endif
