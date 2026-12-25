// Test fixture (src/tests/e2e/postfx_test.cpp): compute passes of a custom postfx effect.
//   volume  a 3D image, slice z holds the picture's red + z + last frame's slice
//   flat    its last slice, the block of the setup function, the eye's x
//   main    the flat image; alpha: the last slice again, read as a 3D image by a fragment shader
#include "postfx_compute.hlsli"
#include "postfx_passes.hlsli"

#ifdef POST_ENTRY_compute_volume
POST_IMAGE(postInput, 0)
POST_VOLUME(postKept0Volume, 1)

[numthreads(4, 2, 2)]
void compute_volume(uint3 id : SV_DispatchThreadID) {
    float2 uv = (float2(id.xy) + 0.5) * postSize.zw;
    float before = postKept0Volume.SampleLevel(postKept0VolumeSampler, float3(uv, (float(id.z) + 0.5) / 3.0), 0.0).r;
    postTargetVolume[id] = float4(postInput.SampleLevel(postInputSampler, uv, 0.0).r + float(id.z) + before, 0.0, 0.0, 1.0);
}
#endif

#ifdef POST_ENTRY_compute_flat
#define POST_VIEW_SLOT b3
#include "postfx_view.hlsli"
POST_VOLUME(postPass0Volume, 0)

cbuffer TestOwn_t : register(b2, space2) {
    float4 testOwn;
};

[numthreads(8, 8, 1)]
void compute_flat(uint3 id : SV_DispatchThreadID) {
    float2 uv = (float2(id.xy) + 0.5) * postSize.zw;
    float slice = postPass0Volume.SampleLevel(postPass0VolumeSampler, float3(uv, 2.5 / 3.0), 0.0).r;
    postTarget[id.xy] = float4(slice, testOwn.x, mul(postInverseView, float4(0.0, 0.0, 0.0, 1.0)).x, 1.0);
}
#endif

// Reads an image that its pass does not have.
#ifdef POST_ENTRY_compute_unknown
POST_IMAGE(postPass0, 0)

[numthreads(8, 8, 1)]
void compute_unknown(uint3 id : SV_DispatchThreadID) {
    postTarget[id.xy] = postPass0.Load(int3(id.xy, 0)) * postSize.x;
}
#endif

#ifdef POST_ENTRY_fragment_main
float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    float4 image = postPass1.SampleLevel(postPass1Sampler, input.uv, 0.0);
    return float4(image.rgb, postPass0Volume.SampleLevel(postPass0VolumeSampler, float3(input.uv, 2.5 / 3.0), 0.0).r);
}
#endif

// Reads a 3D image as a 2D one.
#ifdef POST_ENTRY_fragment_wrong
float4 fragment_wrong(PostVertexOut_t input) : SV_Target0 {
    return postPass0.SampleLevel(postPass0Sampler, input.uv, 0.0);
}
#endif
