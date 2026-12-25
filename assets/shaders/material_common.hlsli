// Shared by every material shader (materials.dll). The slot convention and the C++ mirrors of these blocks are in
// src/engine/interface/i_materials.hpp; keep both in step (float4 / float4x4 only, no padding).
//
//   vertex   b0 view (renderer)    b1 object (renderer)    b2 bones (renderer, ZIGZAG_SKINNED)
//   fragment b0 view (renderer)    b1 material parameters (materials.dll, declared by each shader file)
//            b2 lights (3D: lighting.hlsli, 2D: material_light2d.hlsli)
//            t0..t7 material textures (ZIGZAG_SCENE_DEPTH: t7 is the scene depth), t8.. lighting.dll
#ifndef ZIGZAG_MATERIAL_COMMON_HLSLI
#define ZIGZAG_MATERIAL_COMMON_HLSLI

#define ZIGZAG_MATERIAL_MAX_BONES 128

#ifdef ZIGZAG_VERTEX
#define ZIGZAG_VIEW_REGISTER register(b0, space1)
#else
#define ZIGZAG_VIEW_REGISTER register(b0, space3)
#endif

// vertex b0 + fragment b0: MaterialViewBlock_t
cbuffer ViewUniforms_t : ZIGZAG_VIEW_REGISTER {
    float4x4 viewProjection;
    float4x4 invViewProjection;
    float4 cameraPosition;  // xyz: camera, w: time in seconds
    float4 fog;             // rgb: fog colour (linear), a: density
    float4 viewport;        // xy: size in pixels, zw: 1 / size
};

// Material registers: fragment b1, textures t<n> / s<n> in space2.
#define ZIGZAG_MATERIAL_REGISTER register(b1, space3)
#define ZIGZAG_MATERIAL_TEXTURE(n) register(t##n, space2)
#define ZIGZAG_MATERIAL_SAMPLER(n) register(s##n, space2)

// The fog of today's scene shader: towards the fog colour with distance.
float3 applyFog(float3 color, float3 worldPosition) {
    float dist = length(cameraPosition.xyz - worldPosition);
    return lerp(fog.rgb, color, exp(-dist * fog.a));
}

#ifdef ZIGZAG_FRAGMENT
// What the fragment shader of the surface pass returns (MaterialTemplateDesc_t::surface, ZIGZAG_PASS_SURFACE). Post effects
// read it through "postfx_surface.hlsli", which explains the channels.
//   normal       world space, any length above 0: the one the material is lit with
//   reflectance  0..1, brightness of the mirror colour at normal incidence: about 0.04 for stone, plastic and wood, for metal
//                the brightness of its colour
float4 surfaceOutput(float3 normal, float roughness, float reflectance) {
    float size = abs(normal.x) + abs(normal.y) + abs(normal.z);
    normal = size > 0.0 ? normal / size : float3(0.0, 0.0, 1.0);  // a mesh without normals
    if (normal.z < 0.0) {
        normal.xy = (1.0 - abs(normal.yx)) * float2(normal.x >= 0.0 ? 1.0 : -1.0, normal.y >= 0.0 ? 1.0 : -1.0);
    }
    return float4(normal.xy, saturate(roughness), clamp(reflectance, 0.001, 1.0));  // 0 means unknown
}

// For a material that does not know its reflectance.
float4 surfaceOutput(float3 normal, float roughness) {
    return float4(surfaceOutput(normal, roughness, 1.0).rgb, 0.0);
}
#endif

#ifdef ZIGZAG_VERTEX

#ifndef ZIGZAG_INSTANCED
// vertex b1: MaterialObjectBlock_t
cbuffer ObjectUniforms_t : register(b1, space1) {
    float4x4 model;
};
#endif

#ifdef ZIGZAG_SKINNED
// vertex b2: MaterialBoneBlock_t (node world * inverse bind)
cbuffer BoneUniforms_t : register(b2, space1) {
    float4x4 bones[ZIGZAG_MATERIAL_MAX_BONES];
};
#endif

// Mesh inputs (kPosNormalUv, + skin, + per-instance model matrix).
struct MeshVertexIn_t {
    [[vk::location(0)]] float3 position : TEXCOORD0;
    [[vk::location(1)]] float3 normal : TEXCOORD1;
    [[vk::location(2)]] float2 uv : TEXCOORD2;
#ifdef ZIGZAG_SKINNED
    [[vk::location(3)]] float4 joints : TEXCOORD3;  // ubyte4 normalized: joint = round(x * 255)
    [[vk::location(4)]] float4 weights : TEXCOORD4;
#endif
#ifdef ZIGZAG_INSTANCED
    [[vk::location(8)]] float4 model0 : TEXCOORD8;
    [[vk::location(9)]] float4 model1 : TEXCOORD9;
    [[vk::location(10)]] float4 model2 : TEXCOORD10;
    [[vk::location(11)]] float4 model3 : TEXCOORD11;
#endif
};

float4x4 modelMatrix(MeshVertexIn_t input) {
#ifdef ZIGZAG_INSTANCED
    // The four inputs are columns; HLSL's float4x4(a, b, c, d) takes rows.
    return transpose(float4x4(input.model0, input.model1, input.model2, input.model3));
#else
    return model;
#endif
}

// Position and normal in model space, with the skin applied for ZIGZAG_SKINNED (the skinned normal takes the
// rotation part of the skin matrix: assumes an unscaled skeleton).
void meshPositionNormal(MeshVertexIn_t input, out float3 position, out float3 normal) {
#ifdef ZIGZAG_SKINNED
    uint4 j = uint4(input.joints * 255.0 + 0.5);
    float4x4 skin = bones[j.x] * input.weights.x + bones[j.y] * input.weights.y + bones[j.z] * input.weights.z +
                    bones[j.w] * input.weights.w;
    position = mul(skin, float4(input.position, 1.0)).xyz;
    normal = mul(skin, float4(input.normal, 0.0)).xyz;
#else
    position = input.position;
    normal = input.normal;
#endif
}

#endif  // ZIGZAG_VERTEX

// What mesh vertex shaders hand the fragment shaders.
struct MeshOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] float3 worldPosition : TEXCOORD0;
    [[vk::location(1)]] float3 normal : TEXCOORD1;
    [[vk::location(2)]] float2 uv : TEXCOORD2;
};

#ifdef ZIGZAG_VERTEX
// World position, normal (cofactor matrix: right under non-uniform scale) and clip position of a mesh vertex.
MeshOut_t meshVertex(MeshVertexIn_t input) {
    float3 position;
    float3 normal;
    meshPositionNormal(input, position, normal);
    float4x4 m = modelMatrix(input);
    float4 world = mul(m, float4(position, 1.0));
    float3 c0 = float3(m[0][0], m[1][0], m[2][0]);
    float3 c1 = float3(m[0][1], m[1][1], m[2][1]);
    float3 c2 = float3(m[0][2], m[1][2], m[2][2]);
    float3 n = cross(c1, c2) * normal.x + cross(c2, c0) * normal.y + cross(c0, c1) * normal.z;

    MeshOut_t output;
    output.position = mul(viewProjection, world);
    output.worldPosition = world.xyz;
    output.normal = normalize(n);
    output.uv = input.uv;
    return output;
}
#endif

// Only for templates with MaterialRenderState_t::sceneDepth (transparent and overlay queues): the depth of the opaque
// scene of the same view. Distances are view depth: metres from the camera plane, along the view direction.
#if defined(ZIGZAG_FRAGMENT) && defined(ZIGZAG_SCENE_DEPTH)
Texture2D<float4> sceneDepthTexture : ZIGZAG_MATERIAL_TEXTURE(7);
SamplerState sceneDepthSampler : ZIGZAG_MATERIAL_SAMPLER(7);

// The opaque scene at this pixel (SV_Position of the fragment). Very far when the pass has no scene depth (2D).
float sceneDepth(float4 svPosition) {
    return sceneDepthTexture.SampleLevel(sceneDepthSampler, svPosition.xy * viewport.zw, 0.0).r;
}

// The view depth of a world position. The third row of the matrix is the view direction, scaled.
float viewDepth(float3 worldPosition) {
    return dot(normalize(viewProjection[2].xyz), worldPosition - cameraPosition.xyz);
}

// 0 where the surface touches the opaque scene, 1 from `distance` metres in front of it.
float sceneDepthFade(MeshOut_t input, float distance) {
    return saturate((sceneDepth(input.position) - viewDepth(input.worldPosition)) / max(distance, 1e-5));
}
#endif

#endif
