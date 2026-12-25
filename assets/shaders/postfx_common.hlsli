// Shared by every postfx shader (postfx.dll) and by custom effects a game registers (IPostFx::registerEffect).
// Bindings follow shader_types.hpp: fragment textures t<n>/s<n> space2, fragment uniforms b<n> space3.
//
//   b0 space3  PostFrame_t   sizes, time, quality, camera (filled by postfx.dll for every pass)
//   b1 space3  PostParams_t  the effect's parameters: one float4 per non-texture parameter, in declaration order
//                            (float and int in .x, vec / colour in .xyzw)
//   t0 / s0    the colour the effect reads (the previous effect's result), linear filtering, clamp
//   t1 / s1    the depth (0..1, 1 = far), point filtering; a white 1x1 texture when the frame has none
//   t2..t5     the effect's texture parameters, in declaration order (white 1x1 when not set)
//
// A compute pass (PostPassDesc_t::compute) has b0 and b1 in space2, and its images through "postfx_compute.hlsli".
//
// A fragment entry returns postOutput(colour): it applies the sRGB encoding when this pass writes an output that
// needs it.
#ifndef ZIGZAG_POSTFX_COMMON_HLSLI
#define ZIGZAG_POSTFX_COMMON_HLSLI

#define POSTFX_MAX_PARAMS 64

struct PostVertexOut_t {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

#ifdef ZIGZAG_VERTEX
// One triangle that covers the screen; uv (0, 0) is the top-left pixel.
PostVertexOut_t vertex_fullscreen(uint id : SV_VertexID) {
    float2 p = float2(float((id << 1) & 2u), float(id & 2u));
    PostVertexOut_t output;
    output.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
    output.uv = float2(p.x, 1.0 - p.y);
    return output;
}
#endif

#ifdef ZIGZAG_COMPUTE
#define POST_UNIFORM_SPACE space2
#else
#define POST_UNIFORM_SPACE space3
#endif

#if defined(ZIGZAG_FRAGMENT) || defined(ZIGZAG_COMPUTE)
cbuffer PostFrame_t : register(b0, POST_UNIFORM_SPACE) {
    float4 postSize;    // target width, height, 1 / width, 1 / height
    float4 postSource;  // t0 width, height, 1 / width, 1 / height
    float4 postTime;    // time (seconds, from the caller), quality 0..2, has depth (0 / 1), encode sRGB (0 / 1)
    float4 postCamera;  // near, far, orthographic (0 / 1), kept images hold the last frame (0 / 1)
};

cbuffer PostParams_t : register(b1, POST_UNIFORM_SPACE) {
    float4 postParams[POSTFX_MAX_PARAMS];
};
#endif

#ifdef ZIGZAG_FRAGMENT
Texture2D<float4> postInput : register(t0, space2);
SamplerState postInputSampler : register(s0, space2);
Texture2D<float4> postDepth : register(t1, space2);
SamplerState postDepthSampler : register(s1, space2);
Texture2D<float4> postTexture0 : register(t2, space2);
SamplerState postTexture0Sampler : register(s2, space2);
Texture2D<float4> postTexture1 : register(t3, space2);
SamplerState postTexture1Sampler : register(s3, space2);
Texture2D<float4> postTexture2 : register(t4, space2);
SamplerState postTexture2Sampler : register(s4, space2);
Texture2D<float4> postTexture3 : register(t5, space2);
SamplerState postTexture3Sampler : register(s5, space2);

float4 sampleInput(float2 uv) {
    return postInput.SampleLevel(postInputSampler, uv, 0.0);
}

float sampleDepth(float2 uv) {
    return postDepth.SampleLevel(postDepthSampler, uv, 0.0).r;
}
#endif

#if defined(ZIGZAG_FRAGMENT) || defined(ZIGZAG_COMPUTE)
bool hasDepth() {
    return postTime.z > 0.5;
}

// false: the kept images (postfx_inputs.hlsli) are 0, in the first frame, after a cut and after a new size.
bool postHistoryValid() {
    return postCamera.w > 0.5;
}

// Distance from the camera plane in world units (near..far).
float linearDepth(float depth) {
    float nearPlane = postCamera.x;
    float farPlane = postCamera.y;
    if (postCamera.z > 0.5) {
        return nearPlane + depth * (farPlane - nearPlane);
    }
    return nearPlane * farPlane / max(farPlane - depth * (farPlane - nearPlane), 1e-6);
}

float luminance(float3 c) {
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 linearToSrgb(float3 c) {
    float3 low = 12.92 * c;
    float3 high = 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055;
    return float3(c.r <= 0.0031308 ? low.r : high.r, c.g <= 0.0031308 ? low.g : high.g, c.b <= 0.0031308 ? low.b : high.b);
}

// 0..1, the same for the same p on the same device.
float postHash(float3 p) {
    p = frac(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return frac((p.x + p.y) * p.z);
}
#endif

#ifdef ZIGZAG_FRAGMENT
float4 postOutput(float4 color) {
    if (postTime.w > 0.5) {
        return float4(linearToSrgb(saturate(color.rgb)), color.a);
    }
    return color;
}
#endif

#endif
