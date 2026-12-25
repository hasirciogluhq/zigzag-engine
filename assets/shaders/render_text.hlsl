// render.dll: world-space text (IRenderer::submitText). Glyph quads from text.dll, one atlas page per draw, alpha
// blended into the HDR target of each view, depth-tested without depth write.
//
// vertex   b0  the view block of the colour pass (MaterialViewBlock_t, i_materials.hpp)
//          b1  TextAxes_t: the camera's right and up in world space (billboards)
// fragment t0  the atlas page (R8: coverage, or a signed distance field with 0.5 at the edge)
//          b1  TextPage_t: x = 1 for an SDF page
// Vertex (TextVertex_t in src/engine/render/draw/vertex_layouts.hpp):
//   world = anchor.xyz + (right * offsetUv.x + up * offsetUv.y) * anchor.w

struct TextIn_t {
    [[vk::location(0)]] float4 anchor : TEXCOORD0;
    [[vk::location(1)]] float4 offsetUv : TEXCOORD1;
    [[vk::location(2)]] float4 color : TEXCOORD2;
};

struct TextOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float4 color : TEXCOORD1;
};

#ifdef ZIGZAG_VERTEX
cbuffer RenderView_t : register(b0, space1) {
    float4x4 viewProjection;
    float4x4 invViewProjection;
    float4 cameraPosition;
    float4 fog;
    float4 viewport;
};

cbuffer TextAxes_t : register(b1, space1) {
    float4 cameraRight;
    float4 cameraUp;
};

TextOut_t vertex_main(TextIn_t input) {
    float3 offset = cameraRight.xyz * input.offsetUv.x + cameraUp.xyz * input.offsetUv.y;
    float3 world = input.anchor.xyz + offset * input.anchor.w;
    TextOut_t output;
    output.position = mul(viewProjection, float4(world, 1.0));
    output.uv = input.offsetUv.zw;
    output.color = input.color;
    return output;
}
#endif

#ifdef ZIGZAG_FRAGMENT
Texture2D<float4> atlasPage : register(t0, space2);
SamplerState atlasSampler : register(s0, space2);

cbuffer TextPage_t : register(b1, space3) {
    float4 page;  // x: 1 = signed distance field, 0 = coverage
};

float4 fragment_main(TextOut_t input) : SV_Target0 {
    float value = atlasPage.Sample(atlasSampler, input.uv).r;
    float alpha = value;
    if (page.x > 0.5) {
        float width = max(fwidth(value), 0.0001);
        alpha = smoothstep(0.5 - width, 0.5 + width, value);
    }
    return float4(input.color.rgb, input.color.a * alpha);
}
#endif
