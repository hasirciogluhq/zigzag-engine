// Test fixture (src/tests/e2e/window_test.cpp): a game's own material for the surface pass. Its vertex shader leans everything
// in the world (z += x / 2), so neither the mesh's normals nor its transform tell where the faces point, and hands more to the
// fragment shader than the engine's fallback reads. As games do for the weapon in the hand, the unused bottom row of the
// model matrix may hold a field of view of its own: then the vertex moves on the screen only, before the world.
//   fragment_main      lit
//   fragment_surface   the true normal, and the roughness and reflectance of the parameters
#include "material_common.hlsli"

struct LeaningOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] float3 worldPosition : TEXCOORD0;
    [[vk::location(1)]] float3 normal : TEXCOORD1;
    [[vk::location(2)]] float2 uv : TEXCOORD2;
    [[vk::location(3)]] nointerpolation float3 axis : TEXCOORD3;
};

#ifdef ZIGZAG_VERTEX
LeaningOut_t vertex_main(MeshVertexIn_t input) {
    MeshOut_t mesh = meshVertex(input);
    LeaningOut_t output;
    output.worldPosition = mesh.worldPosition;
    output.worldPosition.z += output.worldPosition.x * 0.5;
    output.normal = mesh.normal;
    output.normal.x -= output.normal.z * 0.5;
    output.uv = mesh.uv;
    output.axis = modelMatrix(input)[0].xyz;
    output.position = mul(viewProjection, float4(output.worldPosition, 1.0));
    float own = modelMatrix(input)[3][0];
    if (own > 0.0) {
        output.position.xy *= own;
        output.position.z = 0.5 * (output.position.w - 0.01);
    }
    return output;
}
#endif

#ifdef ZIGZAG_FRAGMENT
#if defined(ZIGZAG_PASS_COLOR) || defined(TEST_LIGHTS_IN_SURFACE)
#include "lighting.hlsli"
#endif

cbuffer MaterialParams_t : ZIGZAG_MATERIAL_REGISTER {
    float4 base_color;
    float roughness;
    float reflectance;
};

Texture2D<float4> base_color_map : ZIGZAG_MATERIAL_TEXTURE(0);
SamplerState base_color_sampler : ZIGZAG_MATERIAL_SAMPLER(0);

float4 surfaceColor(LeaningOut_t input) {
    float4 color = base_color * base_color_map.Sample(base_color_sampler, input.uv);
#ifdef ZIGZAG_ALPHA_TEST
    clip(color.a - 0.5);
#endif
    return color;
}

#ifdef ZIGZAG_PASS_COLOR
float4 fragment_main(LeaningOut_t input) : SV_Target0 {
    float4 color = surfaceColor(input);
    float3 view = normalize(cameraPosition.xyz - input.worldPosition);
    return float4(evaluateLights(input.worldPosition, normalize(input.normal), view, color.rgb, 0.0, roughness, reflectance, 1.0) +
                  input.axis * 1e-6, 1.0);
}
#endif

#ifdef ZIGZAG_PASS_SURFACE
float4 fragment_surface(LeaningOut_t input) : SV_Target0 {
    surfaceColor(input);
    float rough = roughness;
#ifdef TEST_LIGHTS_IN_SURFACE
    rough += lightingAmbient(input.normal).r;
#endif
    return surfaceOutput(input.normal, rough, reflectance);
}
#endif
#endif
