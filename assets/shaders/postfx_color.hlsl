// postfx.dll: one-pass colour effects. Parameter order (postParams[n]) matches the effect tables in
// src/engine/postfx/system/post_fx.cpp.
#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT

// --- exposure: [0] exposure (multiplier)
float4 fragment_exposure(PostVertexOut_t input) : SV_Target0 {
    float4 c = sampleInput(input.uv);
    return postOutput(float4(c.rgb * postParams[0].x, c.a));
}

// --- tonemap: [0] mode (0 ACES, 1 Reinhard, 2 neutral, 3 clamp)
float3 tonemapAces(float3 x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

// Khronos PBR Neutral.
float3 tonemapNeutral(float3 color) {
    const float startCompression = 0.8 - 0.04;
    const float desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression) {
        return color;
    }
    const float d = 1.0 - startCompression;
    float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return lerp(color, newPeak.xxx, g);
}

float4 fragment_tonemap(PostVertexOut_t input) : SV_Target0 {
    float4 c = sampleInput(input.uv);
    float3 color = max(c.rgb, 0.0);
    float mode = postParams[0].x;
    if (mode < 0.5) {
        color = tonemapAces(color);
    } else if (mode < 1.5) {
        color = color / (1.0 + color);
    } else if (mode < 2.5) {
        color = tonemapNeutral(color);
    } else {
        color = saturate(color);
    }
    return postOutput(float4(color, c.a));
}

// --- grading: [0] lift, [1] gamma, [2] gain (colours), [3] saturation, [4] contrast, [5] lut contribution;
//     texture 0: lut (a strip N*N wide, N high: N slices of blue, red along x, green along y). No lut: skipped.
float3 applyLut(float3 c) {
    uint width;
    uint height;
    postTexture0.GetDimensions(width, height);
    float n = float(height);
    if (n < 2.0 || width != height * height) {
        return c;
    }
    c = saturate(c);
    float blue = c.b * (n - 1.0);
    float slice0 = floor(blue);
    float slice1 = min(slice0 + 1.0, n - 1.0);
    float2 base = float2((c.r * (n - 1.0) + 0.5) / (n * n), (c.g * (n - 1.0) + 0.5) / n);
    float3 a = postTexture0.SampleLevel(postTexture0Sampler, base + float2(slice0 / n, 0.0), 0.0).rgb;
    float3 b = postTexture0.SampleLevel(postTexture0Sampler, base + float2(slice1 / n, 0.0), 0.0).rgb;
    return lerp(a, b, blue - slice0);
}

float4 fragment_grading(PostVertexOut_t input) : SV_Target0 {
    float4 c = sampleInput(input.uv);
    float3 color = max(c.rgb, 0.0);
    float3 lift = postParams[0].rgb;
    float3 gamma = max(postParams[1].rgb, 1e-3);
    float3 gain = postParams[2].rgb;
    color = gain * (color + lift * (1.0 - color));
    color = pow(max(color, 0.0), 1.0 / gamma);
    color = 0.18 * pow(max(color / 0.18, 0.0), postParams[4].x);  // contrast around middle grey
    color = lerp(luminance(color).xxx, color, postParams[3].x);
    color = max(color, 0.0);
    float lutAmount = postParams[5].x;
    if (lutAmount > 0.0) {
        color = lerp(color, applyLut(color), saturate(lutAmount));
    }
    return postOutput(float4(color, c.a));
}

// --- vignette: [0] intensity, [1] inner, [2] outer (distance from the centre in uv), [3] colour
float4 fragment_vignette(PostVertexOut_t input) : SV_Target0 {
    float4 c = sampleInput(input.uv);
    float d = length(input.uv - 0.5);
    float amount = saturate(postParams[0].x * smoothstep(postParams[1].x, postParams[2].x, d));
    return postOutput(float4(lerp(c.rgb, postParams[3].rgb, amount), c.a));
}

// --- chromatic aberration: [0] amount (pixels of red / blue shift at the corners, 0 in the centre)
float4 fragment_chromatic(PostVertexOut_t input) : SV_Target0 {
    float2 direction = (input.uv - 0.5) * 2.0;
    float2 offset = direction * postParams[0].x * postSize.zw;
    float4 c = sampleInput(input.uv);
    float r = sampleInput(input.uv - offset).r;
    float b = sampleInput(input.uv + offset).b;
    return postOutput(float4(r, c.g, b, c.a));
}

// --- film grain: [0] intensity, [1] size (pixels per grain). Changes 24 times per second of the caller's time.
float4 fragment_grain(PostVertexOut_t input) : SV_Target0 {
    float4 c = sampleInput(input.uv);
    float2 cell = floor(input.position.xy / max(postParams[1].x, 1.0));
    float noise = postHash(float3(cell, floor(postTime.x * 24.0))) - 0.5;
    return postOutput(float4(max(c.rgb + noise * postParams[0].x, 0.0), c.a));
}

#endif
