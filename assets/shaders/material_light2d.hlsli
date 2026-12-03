// fragment b2 in 2D passes: the 2D light block render2d.dll pushes (MaterialLight2DBlock_t in i_materials.hpp).
#ifndef ZIGZAG_MATERIAL_LIGHT2D_HLSLI
#define ZIGZAG_MATERIAL_LIGHT2D_HLSLI

#define ZIGZAG_MATERIAL_MAX_LIGHTS_2D 16

struct Light2D_t {
    float4 positionRadius;  // xy: position, z: height above the sprites, w: radius
    float4 colorIntensity;  // rgb: colour * intensity (linear)
};

cbuffer Light2DUniforms_t : register(b2, space3) {
    float4 ambient2d;  // rgb: ambient colour
    float4 counts2d;   // x: light count
    Light2D_t lights2d[ZIGZAG_MATERIAL_MAX_LIGHTS_2D];
};

// Ambient + every 2D light on a surface at worldPosition facing normal (z towards the viewer).
float3 evaluateLights2D(float3 worldPosition, float3 normal) {
    float3 light = ambient2d.rgb;
    int count = min(int(counts2d.x), ZIGZAG_MATERIAL_MAX_LIGHTS_2D);
    for (int i = 0; i < count; ++i) {
        Light2D_t l = lights2d[i];
        float3 toLight = float3(l.positionRadius.xy - worldPosition.xy, l.positionRadius.z);
        float dist = length(toLight.xy);
        float falloff = saturate(1.0 - dist / max(l.positionRadius.w, 1e-4));
        float ndl = saturate(dot(normal, normalize(toLight)));
        light += l.colorIntensity.rgb * ndl * falloff * falloff;
    }
    return light;
}

#endif
