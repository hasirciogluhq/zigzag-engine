// postfx.dll: FXAA (after Timothy Lottes' FXAA 3.11, quality variant: edge direction, search along the edge, blend
// across it, plus sub-pixel smoothing).
// [0] sub-pixel amount (0..1), [1] edge threshold, [2] minimum edge threshold, [3].x search steps (set by postfx.dll
// from postfx_quality).
#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT

float fxaaLuma(float2 uv) {
    return sqrt(luminance(saturate(sampleInput(uv).rgb)));
}

float fxaaStepScale(int i) {
    return i < 5 ? 1.5 : (i < 8 ? 2.0 : 4.0);
}

float4 fragment_fxaa(PostVertexOut_t input) : SV_Target0 {
    float2 uv = input.uv;
    float2 px = postSource.zw;
    float4 centreColor = sampleInput(uv);
    float lumaC = sqrt(luminance(saturate(centreColor.rgb)));
    float lumaN = fxaaLuma(uv + float2(0.0, -px.y));
    float lumaS = fxaaLuma(uv + float2(0.0, px.y));
    float lumaW = fxaaLuma(uv + float2(-px.x, 0.0));
    float lumaE = fxaaLuma(uv + float2(px.x, 0.0));

    float lumaMin = min(lumaC, min(min(lumaN, lumaS), min(lumaW, lumaE)));
    float lumaMax = max(lumaC, max(max(lumaN, lumaS), max(lumaW, lumaE)));
    float range = lumaMax - lumaMin;
    if (range < max(postParams[2].x, lumaMax * postParams[1].x)) {
        return postOutput(centreColor);
    }

    float lumaNW = fxaaLuma(uv + float2(-px.x, -px.y));
    float lumaNE = fxaaLuma(uv + float2(px.x, -px.y));
    float lumaSW = fxaaLuma(uv + float2(-px.x, px.y));
    float lumaSE = fxaaLuma(uv + float2(px.x, px.y));

    float edgeHorizontal = abs(-2.0 * lumaW + lumaNW + lumaSW) + 2.0 * abs(-2.0 * lumaC + lumaN + lumaS) +
                           abs(-2.0 * lumaE + lumaNE + lumaSE);
    float edgeVertical = abs(-2.0 * lumaN + lumaNW + lumaNE) + 2.0 * abs(-2.0 * lumaC + lumaW + lumaE) +
                         abs(-2.0 * lumaS + lumaSW + lumaSE);
    bool horizontal = edgeHorizontal >= edgeVertical;

    float luma1 = horizontal ? lumaN : lumaW;
    float luma2 = horizontal ? lumaS : lumaE;
    float gradient1 = luma1 - lumaC;
    float gradient2 = luma2 - lumaC;
    bool steepest1 = abs(gradient1) >= abs(gradient2);
    float gradientScaled = 0.25 * max(abs(gradient1), abs(gradient2));

    float stepLength = horizontal ? px.y : px.x;
    float lumaLocalAverage;
    if (steepest1) {
        stepLength = -stepLength;
        lumaLocalAverage = 0.5 * (luma1 + lumaC);
    } else {
        lumaLocalAverage = 0.5 * (luma2 + lumaC);
    }

    float2 edgeUv = uv;
    if (horizontal) {
        edgeUv.y += stepLength * 0.5;
    } else {
        edgeUv.x += stepLength * 0.5;
    }

    float2 offset = horizontal ? float2(px.x, 0.0) : float2(0.0, px.y);
    float2 uv1 = edgeUv - offset;
    float2 uv2 = edgeUv + offset;
    float lumaEnd1 = fxaaLuma(uv1) - lumaLocalAverage;
    float lumaEnd2 = fxaaLuma(uv2) - lumaLocalAverage;
    bool reached1 = abs(lumaEnd1) >= gradientScaled;
    bool reached2 = abs(lumaEnd2) >= gradientScaled;
    if (!reached1) {
        uv1 -= offset;
    }
    if (!reached2) {
        uv2 += offset;
    }

    int steps = int(postParams[3].x);
    for (int i = 2; i < steps && !(reached1 && reached2); ++i) {
        if (!reached1) {
            lumaEnd1 = fxaaLuma(uv1) - lumaLocalAverage;
        }
        if (!reached2) {
            lumaEnd2 = fxaaLuma(uv2) - lumaLocalAverage;
        }
        reached1 = abs(lumaEnd1) >= gradientScaled;
        reached2 = abs(lumaEnd2) >= gradientScaled;
        if (!reached1) {
            uv1 -= offset * fxaaStepScale(i);
        }
        if (!reached2) {
            uv2 += offset * fxaaStepScale(i);
        }
    }

    float distance1 = horizontal ? uv.x - uv1.x : uv.y - uv1.y;
    float distance2 = horizontal ? uv2.x - uv.x : uv2.y - uv.y;
    bool direction1 = distance1 < distance2;
    float distanceFinal = min(distance1, distance2);
    float edgeThickness = distance1 + distance2;
    float pixelOffset = -distanceFinal / max(edgeThickness, 1e-6) + 0.5;

    bool centreSmaller = lumaC < lumaLocalAverage;
    bool correctVariation = ((direction1 ? lumaEnd1 : lumaEnd2) < 0.0) != centreSmaller;
    float finalOffset = correctVariation ? pixelOffset : 0.0;

    float lumaAverage = (1.0 / 12.0) * (2.0 * (lumaN + lumaS + lumaW + lumaE) + lumaNW + lumaNE + lumaSW + lumaSE);
    float subPixel1 = saturate(abs(lumaAverage - lumaC) / range);
    float subPixel2 = (-2.0 * subPixel1 + 3.0) * subPixel1 * subPixel1;
    finalOffset = max(finalOffset, subPixel2 * subPixel2 * postParams[0].x);

    float2 finalUv = uv;
    if (horizontal) {
        finalUv.y += finalOffset * stepLength;
    } else {
        finalUv.x += finalOffset * stepLength;
    }
    return postOutput(sampleInput(finalUv));
}

#endif
