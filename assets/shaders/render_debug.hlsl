// render.dll: world-space debug lines (IRenderer::submitDebugLine), drawn into the HDR target of each view with a
// depth test and no depth write. Vertex: float3 position + float4 linear colour (LineVertex_t in
// src/engine/render/draw/vertex_layouts.hpp).
//
// vertex b0: the view block the renderer pushes for every colour pass (MaterialViewBlock_t, i_materials.hpp; the
// same layout as ViewUniforms_t in material_common.hlsli).

struct LineIn_t {
    [[vk::location(0)]] float3 position : TEXCOORD0;
    [[vk::location(1)]] float4 color : TEXCOORD1;
};

struct LineOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] float4 color : TEXCOORD0;
};

#ifdef ZIGZAG_VERTEX
cbuffer RenderView_t : register(b0, space1) {
    float4x4 viewProjection;
    float4x4 invViewProjection;
    float4 cameraPosition;
    float4 fog;
    float4 viewport;
};

LineOut_t vertex_main(LineIn_t input) {
    LineOut_t output;
    output.position = mul(viewProjection, float4(input.position, 1.0));
    output.color = input.color;
    return output;
}
#endif

#ifdef ZIGZAG_FRAGMENT
float4 fragment_main(LineOut_t input) : SV_Target0 {
    return input.color;
}
#endif
