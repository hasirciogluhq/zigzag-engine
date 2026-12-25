// The images of a custom post effect's pre-passes, PostEffectDesc_t::prePasses (docs/postfx.md). Include it after
// "postfx_common.hlsli". Image n is at t<7 + n> / s<7 + n> space2, linear filtering (none for 32 bit float formats), clamp.
// Image n is the n-th entry of the pass's `images`; a pass without that list sees the pre-passes before it, in their order.
// Only the images the pass has may be read: the slots after them are white, or hold the reads of postfx_inputs.hlsli.
// The image of a pass with a depth (PostPassDesc_t::depth) is the Texture3D postPass<n>Volume in place of postPass<n>.
#ifndef ZIGZAG_POSTFX_PASSES_HLSLI
#define ZIGZAG_POSTFX_PASSES_HLSLI

#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT
#ifdef ZIGZAG_POST_PASS0_VOLUME
Texture3D<float4> postPass0Volume : register(t7, space2);
SamplerState postPass0VolumeSampler : register(s7, space2);
#else
Texture2D<float4> postPass0 : register(t7, space2);
SamplerState postPass0Sampler : register(s7, space2);
#endif
#ifdef ZIGZAG_POST_PASS1_VOLUME
Texture3D<float4> postPass1Volume : register(t8, space2);
SamplerState postPass1VolumeSampler : register(s8, space2);
#else
Texture2D<float4> postPass1 : register(t8, space2);
SamplerState postPass1Sampler : register(s8, space2);
#endif
#ifdef ZIGZAG_POST_PASS2_VOLUME
Texture3D<float4> postPass2Volume : register(t9, space2);
SamplerState postPass2VolumeSampler : register(s9, space2);
#else
Texture2D<float4> postPass2 : register(t9, space2);
SamplerState postPass2Sampler : register(s9, space2);
#endif
#ifdef ZIGZAG_POST_PASS3_VOLUME
Texture3D<float4> postPass3Volume : register(t10, space2);
SamplerState postPass3VolumeSampler : register(s10, space2);
#else
Texture2D<float4> postPass3 : register(t10, space2);
SamplerState postPass3Sampler : register(s10, space2);
#endif
#ifdef ZIGZAG_POST_PASS4_VOLUME
Texture3D<float4> postPass4Volume : register(t11, space2);
SamplerState postPass4VolumeSampler : register(s11, space2);
#else
Texture2D<float4> postPass4 : register(t11, space2);
SamplerState postPass4Sampler : register(s11, space2);
#endif
#ifdef ZIGZAG_POST_PASS5_VOLUME
Texture3D<float4> postPass5Volume : register(t12, space2);
SamplerState postPass5VolumeSampler : register(s12, space2);
#else
Texture2D<float4> postPass5 : register(t12, space2);
SamplerState postPass5Sampler : register(s12, space2);
#endif
#ifdef ZIGZAG_POST_PASS6_VOLUME
Texture3D<float4> postPass6Volume : register(t13, space2);
SamplerState postPass6VolumeSampler : register(s13, space2);
#else
Texture2D<float4> postPass6 : register(t13, space2);
SamplerState postPass6Sampler : register(s13, space2);
#endif
#ifdef ZIGZAG_POST_PASS7_VOLUME
Texture3D<float4> postPass7Volume : register(t14, space2);
SamplerState postPass7VolumeSampler : register(s14, space2);
#else
Texture2D<float4> postPass7 : register(t14, space2);
SamplerState postPass7Sampler : register(s14, space2);
#endif
#endif

#endif
