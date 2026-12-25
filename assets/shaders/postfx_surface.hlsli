// The surface under each pixel, for a custom post effect registered with PostEffectDesc_t::needs = EPostNeed::kSurface
// (docs/postfx.md). Include it after "postfx_common.hlsli". What surfaceOutput() of "material_common.hlsli" wrote, at the size
// of the scene picture:
//   rg  world normal, octahedral    b  roughness    a  reflectance at normal incidence; 0: unknown, below 0: nothing drawn
//
// The texture is postSurface, point filtering (the encoded normals must not be mixed). Its slot follows the pass's own images:
// postfx.dll passes it as ZIGZAG_POST_SURFACE. A compute pass declares it with POST_IMAGE(postSurface, n) and hands a texel to
// decodeSurface().
#ifndef ZIGZAG_POSTFX_SURFACE_HLSLI
#define ZIGZAG_POSTFX_SURFACE_HLSLI

#include "postfx_common.hlsli"

#if defined(ZIGZAG_FRAGMENT) || defined(ZIGZAG_COMPUTE)
struct PostSurface_t {
    bool drawn;         // false: the sky, or a material that is not in the surface pass. The rest is no surface then
    float3 normal;      // world space
    float roughness;    // 0..1
    float reflectance;  // 0..1, brightness of the mirror colour at normal incidence; 0: unknown
};

PostSurface_t decodeSurface(float4 texel) {
    PostSurface_t surface;
    float3 n = float3(texel.xy, 1.0 - abs(texel.x) - abs(texel.y));
    float fold = max(-n.z, 0.0);
    n.xy -= float2(n.x >= 0.0 ? fold : -fold, n.y >= 0.0 ? fold : -fold);
    surface.normal = normalize(n);
    surface.roughness = texel.b;
    surface.reflectance = max(texel.a, 0.0);
    surface.drawn = texel.a >= 0.0;
    return surface;
}
#endif

#if defined(ZIGZAG_FRAGMENT) && defined(ZIGZAG_POST_SURFACE)
#define POST_SURFACE_AT(kind, slot) register(kind##slot, space2)
#define POST_SURFACE_REGISTER(kind, slot) POST_SURFACE_AT(kind, slot)
Texture2D<float4> postSurface : POST_SURFACE_REGISTER(t, ZIGZAG_POST_SURFACE);
SamplerState postSurfaceSampler : POST_SURFACE_REGISTER(s, ZIGZAG_POST_SURFACE);

PostSurface_t sampleSurface(float2 uv) {
    return decodeSurface(postSurface.SampleLevel(postSurfaceSampler, uv, 0.0));
}
#endif

#endif
