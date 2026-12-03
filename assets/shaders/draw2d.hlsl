// draw2d.dll: every flat thing (GUI, debug UI, 2D world) is drawn by these two entry points.
// Vertices arrive already transformed into target pixels (origin top-left, +y down); the vertex stage maps them to
// clip space. Bindings follow i_shader_compiler.hpp. Uniform blocks hold float4 only (no packing surprises) and match
// the structs in src/engine/draw2d/module.cpp.

struct VertexOut_t {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : TEXCOORD1;
    float2 pixel : TEXCOORD2;  // target pixel, for the rounded clip
};

#ifdef ZIGZAG_VERTEX

// Draw2DVertex_t: position (float2), uv (float2), color (4 bytes, normalized)
struct VertexIn_t {
    [[vk::location(0)]] float2 position : TEXCOORD0;
    [[vk::location(1)]] float2 uv : TEXCOORD1;
    [[vk::location(2)]] float4 color : TEXCOORD2;
};

// vertex slot 0, per flush
cbuffer Draw2DTarget_t : register(b0, space1) {
    float4 targetSize;  // xy: target width and height in pixels
};

VertexOut_t vertexMain(VertexIn_t input) {
    VertexOut_t output;
    float2 ndc = input.position / targetSize.xy * 2.0 - 1.0;
    output.position = float4(ndc.x, -ndc.y, 0.0, 1.0);
    output.uv = input.uv;
    output.color = input.color;
    output.pixel = input.position;
    return output;
}

#endif  // ZIGZAG_VERTEX

#ifdef ZIGZAG_FRAGMENT

Texture2D<float4> image : register(t0, space2);
SamplerState imageSampler : register(s0, space2);

// fragment slot 0, per draw
cbuffer Draw2DDraw_t : register(b0, space3) {
    float4 clipRect;  // x, y, width, height in target pixels
    float4 params;    // x: clip radius, y: mode (0 colour, 1 alpha, 2 sdf), z: 1 = rounded clip on
};

// Signed distance to a rounded rectangle (negative inside).
float roundedRectDistance(float2 p, float4 rect, float radius) {
    float2 halfSize = rect.zw * 0.5;
    float r = min(radius, min(halfSize.x, halfSize.y));
    float2 q = abs(p - (rect.xy + halfSize)) - (halfSize - r);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

float4 fragmentMain(VertexOut_t input) : SV_Target0 {
    float4 texel = image.Sample(imageSampler, input.uv);
    float4 color;
    if (params.y < 0.5) {
        color = texel * input.color;
    } else if (params.y < 1.5) {
        color = float4(input.color.rgb, input.color.a * texel.r);
    } else {
        // 0.5 is the edge; fwidth gives one screen pixel in distance units, so the edge stays one pixel soft.
        float distance = texel.r - 0.5;
        float width = max(fwidth(distance), 1e-5);
        color = float4(input.color.rgb, input.color.a * saturate(distance / width + 0.5));
    }
    if (params.z > 0.5) {
        float coverage = saturate(0.5 - roundedRectDistance(input.pixel, clipRect, params.x));
        if (coverage <= 0.0) {
            discard;  // also drops the corners of opaque draws, which ignore alpha
        }
        color.a *= coverage;
    }
    return color;
}

#endif  // ZIGZAG_FRAGMENT
