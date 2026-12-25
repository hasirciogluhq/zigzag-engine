// Built-in template `unlit`: colour + emissive, fog applied (fragment_unlit of the old scene shader).
// Depth and shadow passes: vertex_main + fragment_depth.
#include "material_common.hlsli"

#ifdef ZIGZAG_FRAGMENT
// fragment b1
cbuffer MaterialParams_t : ZIGZAG_MATERIAL_REGISTER {
    float4 base_color;  // linear
    float3 emissive;
    float alpha_cutoff;  // ZIGZAG_ALPHA_TEST
};

Texture2D<float4> base_color_map : ZIGZAG_MATERIAL_TEXTURE(0);
SamplerState base_color_sampler : ZIGZAG_MATERIAL_SAMPLER(0);

float4 surfaceColor(MeshOut_t input) {
    float4 color = base_color * base_color_map.Sample(base_color_sampler, input.uv);
#ifdef ZIGZAG_ALPHA_TEST
    clip(color.a - alpha_cutoff);
#endif
    return color;
}
#endif

#ifdef ZIGZAG_VERTEX
MeshOut_t vertex_main(MeshVertexIn_t input) {
    return meshVertex(input);
}
#endif

#ifdef ZIGZAG_FRAGMENT
float4 fragment_main(MeshOut_t input) : SV_Target0 {
    float4 color = surfaceColor(input);
    return float4(applyFog(color.rgb + emissive, input.worldPosition), color.a);
}

// Surface pass: light does not change it, so it mirrors nothing.
float4 fragment_surface(MeshOut_t input) : SV_Target0 {
#ifdef ZIGZAG_ALPHA_TEST
    surfaceColor(input);
#endif
    return surfaceOutput(input.normal, 1.0, 0.0);
}

void fragment_depth(MeshOut_t input) {
#ifdef ZIGZAG_ALPHA_TEST
    surfaceColor(input);
#endif
}
#endif
