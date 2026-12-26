// Test fixture (src/tests/e2e/window_test.cpp): a game's own material for the motion pass. Everything drifts along x with the
// time, half a metre per second. As games do for the weapon in the hand, the unused bottom row of the model matrix may hold a
// field of view of its own: then the vertex moves on the screen only, before the world.
//   vertex_motion        made by ZIGZAG_MOTION_VERTEX
//   TEST_BONES_DIRECTLY  the mistake that must not compile in the motion pass
#include "material_common.hlsli"

struct DriftOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] nointerpolation float3 axis : TEXCOORD0;
};

#ifdef ZIGZAG_VERTEX
DriftOut_t vertex_main(MeshVertexIn_t input) {
    float3 world = meshVertex(input).worldPosition;
    world.x += cameraPosition.w * 0.5;
#ifdef TEST_BONES_DIRECTLY
    world += bones[0][3].xyz;
#endif
    DriftOut_t output;
    output.axis = modelMatrix(input)[0].xyz;
    output.position = mul(viewProjection, float4(world, 1.0));
    float own = modelMatrix(input)[3][0];
    if (own > 0.0) {
        // The view direction out of the inverse matrix: that has to be without the jitter too when the motion is worked out.
        float4 ahead = mul(invViewProjection, float4(0.0, 0.0, 0.5, 1.0));
        float3 forward = normalize(ahead.xyz / ahead.w - cameraPosition.xyz);
        float3 offset = world - cameraPosition.xyz;
        float along = dot(offset, forward);
        output.position = mul(viewProjection, float4(cameraPosition.xyz + forward * along + (offset - forward * along) * own, 1.0));
        output.position.z = 0.5 * (output.position.w - 0.01);
    }
    return output;
}

ZIGZAG_MOTION_VERTEX(vertex_main, MeshVertexIn_t, DriftOut_t)
#endif

#ifdef ZIGZAG_FRAGMENT
float4 fragment_main(DriftOut_t input) : SV_Target0 {
    return float4(1.0, 0.5, 0.25, 1.0) + float4(input.axis, 0.0) * 1e-6;
}
#endif
