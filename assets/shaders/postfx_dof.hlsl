// postfx.dll: depth of field from depth (gather): circle of confusion from linear depth -> half-size image with the
// CoC in alpha -> disc blur -> blend by CoC. Needs the frame's depth; without it the effect is skipped.
// [0] focus distance (world units), [1] focus range (distance from the focus at which the blur is full),
// [2] max radius (target pixels), [3].x disc taps (set by postfx.dll from postfx_quality).
#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT

// -1 (near, full blur) .. 0 (sharp) .. 1 (far, full blur).
float circleOfConfusion(float2 uv) {
    float z = linearDepth(sampleDepth(uv));
    return clamp((z - postParams[0].x) / max(postParams[1].x, 1e-3), -1.0, 1.0);
}

// Into the half-size target: t0 = the image, t1 = depth.
float4 fragment_prefilter(PostVertexOut_t input) : SV_Target0 {
    float2 h = postSource.zw * 0.5;
    float3 c = sampleInput(input.uv + float2(-h.x, -h.y)).rgb + sampleInput(input.uv + float2(h.x, -h.y)).rgb +
               sampleInput(input.uv + float2(-h.x, h.y)).rgb + sampleInput(input.uv + float2(h.x, h.y)).rgb;
    return float4(c * 0.25, circleOfConfusion(input.uv));
}

// Half size to half size: t0 = the prefiltered image. A sample counts when its own blur reaches this pixel; a far
// sample may not spread over a nearer, sharper centre.
float4 fragment_blur(PostVertexOut_t input) : SV_Target0 {
    float4 centre = sampleInput(input.uv);
    float maxRadius = postParams[2].x * 0.5;  // in half-size pixels
    int taps = max(int(postParams[3].x), 1);
    float3 sum = centre.rgb;
    float weightSum = 1.0;
    for (int i = 0; i < taps; ++i) {
        float r = sqrt((float(i) + 0.5) / float(taps)) * maxRadius;
        float angle = float(i) * 2.39996323;
        float2 offset = float2(cos(angle), sin(angle)) * r;
        float4 s = sampleInput(input.uv + offset * postSource.zw);
        float farCoc = max(min(centre.a, s.a), 0.0);
        float nearCoc = max(-s.a, 0.0);
        float reach = max(farCoc, nearCoc) * maxRadius;
        float weight = saturate(reach - r + 1.0);
        sum += s.rgb * weight;
        weightSum += weight;
    }
    return float4(sum / weightSum, centre.a);
}

// Full size: t0 = the image, t1 = depth, t2 = the blurred half-size image.
float4 fragment_composite(PostVertexOut_t input) : SV_Target0 {
    float4 c = sampleInput(input.uv);
    float4 blurred = postTexture0.SampleLevel(postTexture0Sampler, input.uv, 0.0);
    float coc = max(abs(circleOfConfusion(input.uv)), max(-blurred.a, 0.0));
    float amount = saturate(coc * postParams[2].x * 0.5);  // full blur from a 2 pixel radius up
    return postOutput(float4(lerp(c.rgb, blurred.rgb, amount), c.a));
}

#endif
