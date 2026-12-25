// The matrices of the view being drawn, for a custom post effect registered with PostEffectDesc_t::viewMatrices = true
// (docs/postfx.md). Include it after "postfx_common.hlsli".
//   b3 space3  PostView_t (matches ViewUniforms_t in src/engine/postfx/render/post_render.cpp)
// In a compute pass (no flag needed): b2 space2, or the register that the file defines as POST_VIEW_SLOT before the include
// (b3 when the pass has a block of its own at b2).
// Column vectors, right-handed, -Z forward, depth 0..1 (1 = far).
#ifndef ZIGZAG_POSTFX_VIEW_HLSLI
#define ZIGZAG_POSTFX_VIEW_HLSLI

#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT
#undef POST_VIEW_SLOT
#define POST_VIEW_SLOT b3
#elif !defined(POST_VIEW_SLOT)
#define POST_VIEW_SLOT b2
#endif

#if defined(ZIGZAG_FRAGMENT) || defined(ZIGZAG_COMPUTE)
cbuffer PostView_t : register(POST_VIEW_SLOT, POST_UNIFORM_SPACE) {
    float4x4 postView;               // world -> view
    float4x4 postProjection;         // view -> clip
    float4x4 postInverseView;        // view -> world; its last column is the eye
    float4x4 postInverseProjection;  // clip -> view
    // Of the last frame of this view; those of this frame while postHistoryValid() is false. Both projections contain the jitter
    // of their own frame.
    float4x4 postPreviousView;
    float4x4 postPreviousProjection;
    float4 postJitter;               // how far the picture was moved, xy: this frame, zw: the last. Pixels, +x right, +y down
};
#endif

#endif
