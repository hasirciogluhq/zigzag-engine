// The images of other effects that a custom post effect reads, PostEffectDesc_t::reads (docs/postfx.md). Include it after
// "postfx_common.hlsli". Read n is postRead<n>: the image published under that name, or a 1x1 image of the fallback value.
// Linear filtering (none for 32 bit float formats), clamp; GetDimensions gives the size.
//
// The slot follows the pass's own images (postfx_passes.hlsli), so it differs from pass to pass: postfx.dll passes it as
// ZIGZAG_POST_READ<n>. A read that the effect does not list is not declared.
//
// The kept images of the effect (PostPassDesc_t::keep) as the last frame of this view left them: postKept<n> is the one of
// the n-th kept pass. When postHistoryValid() is false they are 1x1 images of 0. postKept<n>Volume
// when that pass has a depth.
#ifndef ZIGZAG_POSTFX_INPUTS_HLSLI
#define ZIGZAG_POSTFX_INPUTS_HLSLI

#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT
#define POST_READ_REGISTER(kind, slot) register(kind##slot, space2)
#define POST_READ_AT(index, slot)                                          \
    Texture2D<float4> postRead##index : POST_READ_REGISTER(t, slot);       \
    SamplerState postRead##index##Sampler : POST_READ_REGISTER(s, slot);

#ifdef ZIGZAG_POST_READ0
POST_READ_AT(0, ZIGZAG_POST_READ0)
#endif
#ifdef ZIGZAG_POST_READ1
POST_READ_AT(1, ZIGZAG_POST_READ1)
#endif
#ifdef ZIGZAG_POST_READ2
POST_READ_AT(2, ZIGZAG_POST_READ2)
#endif
#ifdef ZIGZAG_POST_READ3
POST_READ_AT(3, ZIGZAG_POST_READ3)
#endif
#ifdef ZIGZAG_POST_READ4
POST_READ_AT(4, ZIGZAG_POST_READ4)
#endif
#ifdef ZIGZAG_POST_READ5
POST_READ_AT(5, ZIGZAG_POST_READ5)
#endif
#ifdef ZIGZAG_POST_READ6
POST_READ_AT(6, ZIGZAG_POST_READ6)
#endif
#ifdef ZIGZAG_POST_READ7
POST_READ_AT(7, ZIGZAG_POST_READ7)
#endif
#ifdef ZIGZAG_POST_READ8
POST_READ_AT(8, ZIGZAG_POST_READ8)
#endif

#define POST_KEPT_AT(index, slot)                                       \
    Texture2D<float4> postKept##index : POST_READ_REGISTER(t, slot);    \
    SamplerState postKept##index##Sampler : POST_READ_REGISTER(s, slot);
#define POST_KEPT_VOLUME_AT(index, slot)                                      \
    Texture3D<float4> postKept##index##Volume : POST_READ_REGISTER(t, slot);  \
    SamplerState postKept##index##VolumeSampler : POST_READ_REGISTER(s, slot);

#ifdef ZIGZAG_POST_KEPT0
POST_KEPT_AT(0, ZIGZAG_POST_KEPT0)
#endif
#ifdef ZIGZAG_POST_KEPT0_VOLUME
POST_KEPT_VOLUME_AT(0, ZIGZAG_POST_KEPT0_VOLUME)
#endif
#ifdef ZIGZAG_POST_KEPT1
POST_KEPT_AT(1, ZIGZAG_POST_KEPT1)
#endif
#ifdef ZIGZAG_POST_KEPT1_VOLUME
POST_KEPT_VOLUME_AT(1, ZIGZAG_POST_KEPT1_VOLUME)
#endif
#ifdef ZIGZAG_POST_KEPT2
POST_KEPT_AT(2, ZIGZAG_POST_KEPT2)
#endif
#ifdef ZIGZAG_POST_KEPT2_VOLUME
POST_KEPT_VOLUME_AT(2, ZIGZAG_POST_KEPT2_VOLUME)
#endif
#ifdef ZIGZAG_POST_KEPT3
POST_KEPT_AT(3, ZIGZAG_POST_KEPT3)
#endif
#ifdef ZIGZAG_POST_KEPT3_VOLUME
POST_KEPT_VOLUME_AT(3, ZIGZAG_POST_KEPT3_VOLUME)
#endif
#ifdef ZIGZAG_POST_KEPT4
POST_KEPT_AT(4, ZIGZAG_POST_KEPT4)
#endif
#ifdef ZIGZAG_POST_KEPT4_VOLUME
POST_KEPT_VOLUME_AT(4, ZIGZAG_POST_KEPT4_VOLUME)
#endif
#ifdef ZIGZAG_POST_KEPT5
POST_KEPT_AT(5, ZIGZAG_POST_KEPT5)
#endif
#ifdef ZIGZAG_POST_KEPT5_VOLUME
POST_KEPT_VOLUME_AT(5, ZIGZAG_POST_KEPT5_VOLUME)
#endif
#ifdef ZIGZAG_POST_KEPT6
POST_KEPT_AT(6, ZIGZAG_POST_KEPT6)
#endif
#ifdef ZIGZAG_POST_KEPT6_VOLUME
POST_KEPT_VOLUME_AT(6, ZIGZAG_POST_KEPT6_VOLUME)
#endif
#ifdef ZIGZAG_POST_KEPT7
POST_KEPT_AT(7, ZIGZAG_POST_KEPT7)
#endif
#ifdef ZIGZAG_POST_KEPT7_VOLUME
POST_KEPT_VOLUME_AT(7, ZIGZAG_POST_KEPT7_VOLUME)
#endif
#ifdef ZIGZAG_POST_KEPT8
POST_KEPT_AT(8, ZIGZAG_POST_KEPT8)
#endif
#ifdef ZIGZAG_POST_KEPT8_VOLUME
POST_KEPT_VOLUME_AT(8, ZIGZAG_POST_KEPT8_VOLUME)
#endif
#endif

#endif
