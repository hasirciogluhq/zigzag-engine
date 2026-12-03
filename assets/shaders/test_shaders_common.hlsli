// Test fixture for src/tests/e2e/shaders_test.cpp (included by test_shaders_mesh.hlsl). Not used by the engine.
// The block layouts are fixed: the test checks their reflection (sizes, offsets, slots).
#ifndef TEST_SHADERS_COMMON_HLSLI
#define TEST_SHADERS_COMMON_HLSLI

#define TEST_MAX_LIGHTS 16
#define TEST_MAX_BONES 128

#ifdef ZIGZAG_VERTEX
// vertex slot 0: 128 bytes
cbuffer PassUniforms_t : register(b0, space1) {
    float4x4 viewProjection;
    float4x4 lightViewProjection;
};
#endif

#ifdef ZIGZAG_FRAGMENT
struct Light_t {
    float4 positionRange;
    float4 colorIntensity;
    float4 directionType;
    float4 cone;
};

// fragment slot 0: 64 + 10 * 16 + 16 * 64 = 1248 bytes, lights at offset 224
cbuffer FrameUniforms_t : register(b0, space3) {
    float4x4 invViewProjection;
    float4 cameraPosition;
    float4 sunDirection;
    float4 sunColor;
    float4 skyColor;
    float4 horizonColor;
    float4 groundColor;
    float4 params0;
    float4 params1;
    float4 params2;
    float4 params3;
    Light_t lights[TEST_MAX_LIGHTS];
};
#endif

#endif
