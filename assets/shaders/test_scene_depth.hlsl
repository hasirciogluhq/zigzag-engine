// Test fixture (window_test, materials_test): an unlit colour that fades out where it comes close to the opaque scene
// when the template asks for the scene depth, and is plain without it.
#include "material_common.hlsli"

#ifdef ZIGZAG_VERTEX
MeshOut_t vertex_main(MeshVertexIn_t input) {
    return meshVertex(input);
}
#endif

#ifdef ZIGZAG_FRAGMENT
cbuffer MaterialParams_t : ZIGZAG_MATERIAL_REGISTER {
    float4 base_color;
    float fade_distance;
};

float4 fragment_main(MeshOut_t input) : SV_Target0 {
    float4 color = base_color;
#ifdef ZIGZAG_SCENE_DEPTH
    color.a *= sceneDepthFade(input, fade_distance);
#endif
    return color;
}
#endif
