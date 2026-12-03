// Test fixture (materials_test.cpp): a material shader that never compiles, so its material draws the error
// material and lastError() names the reason.
#include "material_common.hlsli"

#ifdef ZIGZAG_VERTEX
MeshOut_t vertex_main(MeshVertexIn_t input) {
    return meshVertex(input);
}
#endif

#ifdef ZIGZAG_FRAGMENT
float4 fragment_main(MeshOut_t input) : SV_Target0 {
    return this_function_does_not_exist(input.uv);
}
#endif
