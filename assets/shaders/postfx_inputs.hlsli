// The images of other effects that a custom post effect reads, PostEffectDesc_t::reads (docs/postfx.md). Include it after
// "postfx_common.hlsli". Read n is postRead<n>: the image published under that name, or a 1x1 image of the fallback value.
// Linear filtering (none for 32 bit float formats), clamp; GetDimensions gives the size.
//
// The slot follows the pass's own images (postfx_passes.hlsli), so it differs from pass to pass: postfx.dll passes it as
// ZIGZAG_POST_READ<n>. A read that the effect does not list is not declared.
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
#endif

#endif
