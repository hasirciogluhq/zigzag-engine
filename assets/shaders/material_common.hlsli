// Shared by every material shader (materials.dll). The slot convention and the C++ mirrors of these blocks are in
// src/engine/interface/i_materials.hpp; keep both in step (float4 / float4x4 only, no padding).
//
//   vertex   b0 view (renderer)    b1 object (renderer)    b2 bones (renderer, ZIGZAG_SKINNED)
//            b3 the last frame (renderer, ZIGZAG_PASS_MOTION)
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

#if defined(ZIGZAG_VERTEX) && defined(ZIGZAG_PASS_MOTION)
// The motion pass (docs/materials.md, "The motion shader") runs the material's vertex shader for this frame and for the last one.
// So everything that differs between them, the time in cameraPosition.w too, is a variable here that ZIGZAG_MOTION_VERTEX fills
// before each run. A shader that reads the names below needs no change for it.
cbuffer ViewUniforms_t : ZIGZAG_VIEW_REGISTER {
    float4x4 drawnViewProjection;
    float4x4 drawnInvViewProjection;
    float4 drawnCameraPosition;
    float4 drawnFog;
    float4 drawnViewport;
};

// vertex b3: MaterialMotionBlock_t
cbuffer MotionUniforms_t : register(b3, space1) {
    float4x4 steadyViewProjection;  // this frame without the jitter
    float4x4 steadyInvViewProjection;
    float4x4 previousViewProjection;  // the last frame, without the jitter
    float4x4 previousInvViewProjection;
    float4 previousCameraPosition;
    float4 previousFog;
    float4 previousViewport;
    float4x4 previousModel;
#ifdef ZIGZAG_SKINNED
    float4x4 previousBones[ZIGZAG_MATERIAL_MAX_BONES];
#endif
};

static float4x4 viewProjection;
static float4x4 invViewProjection;
static float4 cameraPosition;
static float4 fog;
static float4 viewport;
static bool lastFrame;  // this run is for the last frame
#else
// vertex b0 + fragment b0: MaterialViewBlock_t
cbuffer ViewUniforms_t : ZIGZAG_VIEW_REGISTER {
    float4x4 viewProjection;
    float4x4 invViewProjection;
    float4 cameraPosition;  // xyz: camera, w: time in seconds
    float4 fog;             // rgb: fog colour (linear), a: density
    float4 viewport;        // xy: size in pixels, zw: 1 / size
};
#endif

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
#ifdef ZIGZAG_PASS_MOTION
    float4x4 drawnModel;
#else
    float4x4 model;
#endif
};
#ifdef ZIGZAG_PASS_MOTION
static float4x4 model;
#endif
#endif

#ifdef ZIGZAG_SKINNED
// vertex b2: MaterialBoneBlock_t (node world * inverse bind)
cbuffer BoneUniforms_t : register(b2, space1) {
#ifdef ZIGZAG_PASS_MOTION
    float4x4 drawnBones[ZIGZAG_MATERIAL_MAX_BONES];  // no `bones` here: a shader that reads it would miss the last frame
#else
    float4x4 bones[ZIGZAG_MATERIAL_MAX_BONES];
#endif
};

// The matrix of a joint. A shader with ZIGZAG_MOTION_VERTEX must use it in place of bones[joint].
float4x4 boneMatrix(uint joint) {
#ifdef ZIGZAG_PASS_MOTION
    if (lastFrame) {
        return previousBones[joint];
    }
    return drawnBones[joint];
#else
    return bones[joint];
#endif
}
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
#ifdef ZIGZAG_PASS_MOTION
    [[vk::location(12)]] float4 previousModel0 : TEXCOORD12;
    [[vk::location(13)]] float4 previousModel1 : TEXCOORD13;
    [[vk::location(14)]] float4 previousModel2 : TEXCOORD14;
    [[vk::location(15)]] float4 previousModel3 : TEXCOORD15;
#endif
#endif
};

float4x4 modelMatrix(MeshVertexIn_t input) {
#ifdef ZIGZAG_INSTANCED
#ifdef ZIGZAG_PASS_MOTION
    if (lastFrame) {
        return transpose(float4x4(input.previousModel0, input.previousModel1, input.previousModel2, input.previousModel3));
    }
#endif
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
    float4x4 skin = boneMatrix(j.x) * input.weights.x + boneMatrix(j.y) * input.weights.y + boneMatrix(j.z) * input.weights.z +
                    boneMatrix(j.w) * input.weights.w;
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

// What the motion pass hands its fragment shader (material_fallback.hlsl). Both positions are clip positions without the jitter.
struct MotionOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] float4 now : TEXCOORD0;
    [[vk::location(1)]] float4 previous : TEXCOORD1;
};

// ZIGZAG_MOTION_VERTEX(function, In_t, Out_t) at the end of a material shader makes the entry vertex_motion for
// MaterialTemplateDesc_t::motion: Out_t function(In_t), the vertex shader of the colour pass, run for this frame and for the last
// one. Out_t has its clip position in the member `position`.
#if defined(ZIGZAG_VERTEX) && defined(ZIGZAG_PASS_MOTION)
void useThisFrame() {
    viewProjection = drawnViewProjection;
    invViewProjection = drawnInvViewProjection;
    cameraPosition = drawnCameraPosition;
    fog = drawnFog;
    viewport = drawnViewport;
#ifndef ZIGZAG_INSTANCED
    model = drawnModel;
#endif
    lastFrame = false;
}

void useLastFrame() {
    viewProjection = previousViewProjection;
    invViewProjection = previousInvViewProjection;
    cameraPosition = previousCameraPosition;
    fog = previousFog;
    viewport = previousViewport;
#ifndef ZIGZAG_INSTANCED
    model = previousModel;
#endif
    lastFrame = true;
}

#define ZIGZAG_MOTION_VERTEX(function, In_t, Out_t)  \
    MotionOut_t vertex_motion(In_t input) {          \
        MotionOut_t result;                          \
        useThisFrame();                              \
        Out_t drawn = function(input);               \
        result.position = drawn.position;            \
        viewProjection = steadyViewProjection;       \
        invViewProjection = steadyInvViewProjection; \
        Out_t steady = function(input);              \
        result.now = steady.position;                \
        useLastFrame();                              \
        Out_t before = function(input);              \
        result.previous = before.position;           \
        return result;                               \
    }
#else
#define ZIGZAG_MOTION_VERTEX(function, In_t, Out_t)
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
