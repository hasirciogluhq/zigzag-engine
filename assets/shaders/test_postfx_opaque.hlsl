// Test fixture (src/tests/e2e/window_test.cpp): shows the picture before the transparent draws.
//   parameter 0   0: as a fragment pass reads it    1: as the compute pre-pass did, at the size of the output    2: the picture
#include "postfx_compute.hlsli"
#include "postfx_opaque.hlsli"
#include "postfx_passes.hlsli"

#ifdef POST_ENTRY_compute_opaque
POST_IMAGE(postOpaque, 0)

[numthreads(8, 8, 1)]
void compute_opaque(uint3 id : SV_DispatchThreadID) {
    postTarget[id.xy] = postOpaque.SampleLevel(postOpaqueSampler, (float2(id.xy) + 0.5) * postSize.zw, 0.0);
}
#endif

#ifdef ZIGZAG_FRAGMENT
float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    int mode = (int)postParams[0].x;
    if (mode == 1) {
        return postOutput(postPass0.Load(int3(input.position.xy, 0)));
    }
    return postOutput(mode == 0 ? sampleOpaque(input.uv) : sampleInput(input.uv));
}
#endif
