// For a compute pre-pass of a custom post effect, PostPassDesc_t::compute (docs/postfx.md). The entry writes every pixel of
//   postTarget         the image of the pass, or
//   postTargetVolume   the 3D image of a pass with a depth
// postSize, postParams and the functions without textures of "postfx_common.hlsli" work as in a fragment pass.
//
// Compute registers have no gaps, so the file declares what an entry reads and numbers it from 0:
//   POST_IMAGE(postInput, 0)
//   POST_VOLUME(postPass0Volume, 1)
// gives postInput and postInputSampler, postPass0Volume and postPass0VolumeSampler. The names are those of the fragment
// passes: postInput, postDepth, postTexture<n>, postPass<n>, postRead<n>, postKept<n>, with "Volume" at the end for the image
// of a pass with a depth. All that the file declares counts: put each compute entry in a file of its own,
// or between #ifdef POST_ENTRY_<entry> and #endif together with its images. A name that the pass does not have, or a gap, fails the shader (IPostFx::lastError()).
// Uniform blocks, all in space2: b0 and b1 of "postfx_common.hlsli" are always there. From b2 on without a gap: the matrices of
// "postfx_view.hlsli", and one block of the pass's own that its setup function fills.
#ifndef ZIGZAG_POSTFX_COMPUTE_HLSLI
#define ZIGZAG_POSTFX_COMPUTE_HLSLI

#include "postfx_common.hlsli"

#ifdef ZIGZAG_COMPUTE
#define POST_IMAGE(name, slot)                            \
    Texture2D<float4> name : register(t##slot, space0);   \
    SamplerState name##Sampler : register(s##slot, space0);
#define POST_VOLUME(name, slot)                           \
    Texture3D<float4> name : register(t##slot, space0);   \
    SamplerState name##Sampler : register(s##slot, space0);

#ifdef ZIGZAG_POST_TARGET_VOLUME
RWTexture3D<float4> postTargetVolume : register(u0, space1);
#else
RWTexture2D<float4> postTarget : register(u0, space1);
#endif
#endif

#endif
