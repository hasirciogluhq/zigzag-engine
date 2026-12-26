// The scene picture before its transparent draws, world-space text, debug lines and the overlay queue, for a custom post effect
// registered with PostEffectDesc_t::needs = EPostNeed::kOpaque (docs/postfx.md). Include it after "postfx_common.hlsli".
// Where it differs from the scene picture, something is drawn that is neither in the depth nor in the motion image.
//
// The texture is postOpaque, point filtering, of the size of the scene picture. postfx.dll passes its slot as
// ZIGZAG_POST_OPAQUE. A compute pass declares it with POST_IMAGE(postOpaque, n).
#ifndef ZIGZAG_POSTFX_OPAQUE_HLSLI
#define ZIGZAG_POSTFX_OPAQUE_HLSLI

#include "postfx_common.hlsli"

#if defined(ZIGZAG_FRAGMENT) && defined(ZIGZAG_POST_OPAQUE)
#define POST_OPAQUE_AT(kind, slot) register(kind##slot, space2)
#define POST_OPAQUE_REGISTER(kind, slot) POST_OPAQUE_AT(kind, slot)
Texture2D<float4> postOpaque : POST_OPAQUE_REGISTER(t, ZIGZAG_POST_OPAQUE);
SamplerState postOpaqueSampler : POST_OPAQUE_REGISTER(s, ZIGZAG_POST_OPAQUE);

float4 sampleOpaque(float2 uv) {
    return postOpaque.SampleLevel(postOpaqueSampler, uv, 0.0);
}
#endif

#endif
