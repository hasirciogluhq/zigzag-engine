// Test fixture (src/tests/e2e/window_test.cpp): shows what an effect reads of the surface pass and of the last frame.
//   parameter 0   0: normal, and 1 where a surface was drawn    1: the same, read by the compute pre-pass
//                 2: roughness, reflectance
//                 3: this distance and this scale of the projection in the last frame, the jitter along x, now and before
//                 4: the picture as it is
#include "postfx_compute.hlsli"
#include "postfx_passes.hlsli"
#include "postfx_surface.hlsli"
#include "postfx_view.hlsli"

#ifdef POST_ENTRY_compute_surface
POST_IMAGE(postSurface, 0)

[numthreads(8, 8, 1)]
void compute_surface(uint3 id : SV_DispatchThreadID) {
    PostSurface_t surface = decodeSurface(postSurface.Load(int3(id.xy, 0)));
    postTarget[id.xy] = float4(surface.normal, surface.drawn ? 1.0 : 0.0) + 0.0 * postSurface.SampleLevel(postSurfaceSampler, postSize.zw, 0.0);
}
#endif

#ifdef ZIGZAG_FRAGMENT
float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    PostSurface_t surface = sampleSurface(input.uv);
    int mode = (int)postParams[0].x;
    if (mode == 0) {
        return postOutput(float4(surface.normal, surface.drawn ? 1.0 : 0.0));
    }
    if (mode == 1) {
        return postOutput(postPass0.Load(int3(input.position.xy, 0)));
    }
    if (mode == 2) {
        return postOutput(float4(surface.roughness, surface.reflectance, 0.0, 1.0));
    }
    if (mode == 3) {
        return postOutput(float4(postPreviousView[2][3], postPreviousProjection[1][1], postJitter.x, postJitter.z));
    }
    return postOutput(sampleInput(input.uv));
}
#endif
