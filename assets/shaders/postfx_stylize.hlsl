// postfx.dll: the 2D-oriented effects (pixelate, palette, CRT, outline). Parameter order (postParams[n]) matches the
// effect tables in src/engine/postfx/system/post_fx.cpp.
#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT

// --- pixelate: [0] cell size (target pixels). Every cell shows the source pixel at its centre.
float4 fragment_pixelate(PostVertexOut_t input) : SV_Target0 {
    float cell = max(floor(postParams[0].x), 1.0);
    float2 centre = floor(input.position.xy / cell) * cell + floor(cell * 0.5) + 0.5;
    return postOutput(sampleInput(centre * postSize.zw));
}

// --- palette: [0] count (1..16), [1..16] the colours. Every pixel becomes the nearest palette colour.
float4 fragment_palette(PostVertexOut_t input) : SV_Target0 {
    float4 c = sampleInput(input.uv);
    int count = clamp(int(postParams[0].x + 0.5), 1, 16);
    float3 best = postParams[1].rgb;
    float bestDistance = 1e30;
    for (int i = 0; i < count; ++i) {
        float3 candidate = postParams[1 + i].rgb;
        float3 delta = c.rgb - candidate;
        float distance = dot(delta, delta);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = candidate;
        }
    }
    return postOutput(float4(best, c.a));
}

// --- CRT: [0] curvature (0 = flat), [1] scanline strength (0..1), [2] scanline period (target pixels).
//     Outside the curved screen: black.
float4 fragment_crt(PostVertexOut_t input) : SV_Target0 {
    float2 centred = input.uv * 2.0 - 1.0;
    centred *= 1.0 + postParams[0].x * centred.yx * centred.yx;
    float2 uv = centred * 0.5 + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0)) {
        return postOutput(float4(0.0, 0.0, 0.0, 1.0));
    }
    float4 c = sampleInput(uv);
    float period = max(postParams[2].x, 1.0);
    float wave = 0.5 - 0.5 * cos(uv.y * postSize.y / period * 6.2831853);
    float scan = 1.0 - saturate(postParams[1].x) * wave;
    return postOutput(float4(c.rgb * scan, c.a));
}

// --- outline: [0] colour (alpha = strength), [1] thickness (pixels), [2] depth threshold (relative difference of
//     linear depth), [3] colour threshold (luminance difference, used when the frame has no depth)
float edgeAt(float2 uv, float2 offset, float centreValue, bool useDepth) {
    if (useDepth) {
        float z = linearDepth(sampleDepth(uv + offset));
        return abs(z - centreValue) > postParams[2].x * centreValue ? 1.0 : 0.0;
    }
    float l = luminance(sampleInput(uv + offset).rgb);
    return abs(l - centreValue) > postParams[3].x ? 1.0 : 0.0;
}

float4 fragment_outline(PostVertexOut_t input) : SV_Target0 {
    float4 c = sampleInput(input.uv);
    bool useDepth = hasDepth();
    float centreValue = useDepth ? linearDepth(sampleDepth(input.uv)) : luminance(c.rgb);
    float2 pixelStep = max(postParams[1].x, 1.0) * postSize.zw;
    float edge = edgeAt(input.uv, float2(pixelStep.x, 0.0), centreValue, useDepth);
    edge = max(edge, edgeAt(input.uv, float2(-pixelStep.x, 0.0), centreValue, useDepth));
    edge = max(edge, edgeAt(input.uv, float2(0.0, pixelStep.y), centreValue, useDepth));
    edge = max(edge, edgeAt(input.uv, float2(0.0, -pixelStep.y), centreValue, useDepth));
    float4 outline = postParams[0];
    return postOutput(float4(lerp(c.rgb, outline.rgb, edge * saturate(outline.a)), c.a));
}

#endif
