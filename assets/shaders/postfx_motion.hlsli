// Where each pixel was one frame ago, for a custom post effect registered with PostEffectDesc_t::needs = EPostNeed::kMotion
// (docs/postfx.md). Include it after "postfx_common.hlsli". The image has the size of the scene picture:
//   rg  uv now minus uv one frame ago, both without the jitter: the same point was at uv - sampleMotion(uv) in the last picture
// 0 everywhere in a frame of the view without a last one (the first, a camera cut, a new size), and for a render() without
// PostRenderDesc_t::motion.
//
// The texture is postMotion, point filtering (a mean of two things that move apart is the motion of neither). postfx.dll passes
// its slot as ZIGZAG_POST_MOTION. A compute pass declares it with POST_IMAGE(postMotion, n).
#ifndef ZIGZAG_POSTFX_MOTION_HLSLI
#define ZIGZAG_POSTFX_MOTION_HLSLI

#include "postfx_common.hlsli"

#if defined(ZIGZAG_FRAGMENT) && defined(ZIGZAG_POST_MOTION)
#define POST_MOTION_AT(kind, slot) register(kind##slot, space2)
#define POST_MOTION_REGISTER(kind, slot) POST_MOTION_AT(kind, slot)
Texture2D<float4> postMotion : POST_MOTION_REGISTER(t, ZIGZAG_POST_MOTION);
SamplerState postMotionSampler : POST_MOTION_REGISTER(s, ZIGZAG_POST_MOTION);

float2 sampleMotion(float2 uv) {
    return postMotion.SampleLevel(postMotionSampler, uv, 0.0).rg;
}
#endif

#endif
