// Test fixture (src/tests/e2e/window_test.cpp): passes of the stage kLight.
//   occlusion   parameter 0: ambient, 1: the sun, 2: 0 these two; 1 every second pixel dark, like a chess board;
//               2 what the surface pass left: ambient 0 where a surface was drawn, the sun its depth
//   count       last frame's count + 0.25
//   counted     that count as the ambient light
//   halve       what the effect before made, half of it
#include "postfx_common.hlsli"
#include "postfx_passes.hlsli"
#include "postfx_surface.hlsli"
#include "postfx_inputs.hlsli"

#ifdef ZIGZAG_FRAGMENT
float4 fragment_occlusion(PostVertexOut_t input) : SV_Target0 {
    int mode = (int)postParams[2].x;
    if (mode == 1) {
        int2 pixel = int2(input.position.xy);
        return float4(((pixel.x + pixel.y) & 1) == 0 ? 1.0 : 0.0, 1.0, 0.0, 0.0);
    }
#ifdef ZIGZAG_POST_SURFACE
    if (mode == 2) {
        return float4(sampleSurface(input.uv).drawn ? 0.0 : 1.0, postDepth.SampleLevel(postDepthSampler, input.uv, 0.0).r, 0.0, 0.0);
    }
#endif
    return float4(postParams[0].x, postParams[1].x, 0.0, 0.0);
}

float4 fragment_count(PostVertexOut_t input) : SV_Target0 {
#ifdef ZIGZAG_POST_KEPT0
    return postKept0.SampleLevel(postKept0Sampler, input.uv, 0.0) + 0.25;
#else
    return 0.0;
#endif
}

float4 fragment_counted(PostVertexOut_t input) : SV_Target0 {
    return float4(postPass0.SampleLevel(postPass0Sampler, input.uv, 0.0).r, 1.0, 0.0, 0.0);
}

float4 fragment_halve(PostVertexOut_t input) : SV_Target0 {
#ifdef ZIGZAG_POST_READ0
    return 0.5 * postRead0.SampleLevel(postRead0Sampler, input.uv, 0.0);
#else
    return 0.0;
#endif
}
#endif
