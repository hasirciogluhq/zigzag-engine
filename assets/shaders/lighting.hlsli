// lighting.dll's side of a lit shader (interface: src/engine/interface/i_lighting.hpp). Fragment stage only.
//
// Include it in the fragment stage of a lit shader; it guards itself and declares fragment resources only.
//
// Bindings (bound by the renderer from ILighting::bindings()):
//   b2 space3       LightingUniforms_t: camera view, ambient, sky, directional lights, shadow matrices
//   t8 / s8 space2  the shadow atlas (depth) + a COMPARISON sampler (SampleCmpLevelZero, less-equal)
//   t9..t11 space2  lights, cluster ranges, light index list (storage buffers, bindStorageBuffer slots 0..2; not with
//                   ZIGZAG_LIGHTING_UNIFORM_LIGHTS). SDL_GPU puts fragment storage buffers right after the shader's
//                   textures, so these registers follow the highest texture register used (t8 today). When the
//                   environment texture arrives they move here, nowhere else.
// With ZIGZAG_LIGHTING_SCREEN_OCCLUSION (light_screen_occlusion 1: ILighting::shaderDefines()):
//   t9 / s9 space2  how much ambient light (r) and light of the first directional light (g) reaches each pixel of the
//                   view; the storage buffers are at t10..t12
// With ZIGZAG_LIGHTING_UNIFORM_LIGHTS (a device without storage buffers: ILighting::shaderDefines()) the lights are a
// fixed array at the end of the block and every fragment loops over all of them.
// Fog is not here: it lives in the renderer's view block (LightingFrame_t::fog hands the values over).
//
// Functions (stable names and signatures):
//   float3 evaluateLights(position, normal, view, albedo, metallic, roughness, specular, occlusion)
//   float3 evaluateLights(position, normal, view, albedo, metallic, roughness)   (specular 0.18, occlusion 1)
//   float3 evaluateLightsSpecular(position, normal, view, diffuse, specularColor, specularPower, occlusion)
//   float3 evaluateSky(direction)
//   float3 lightingAmbient(normal)
//   float  lightingShadow(shadowIndex, position, normal, ndl)    one shadow view, 3x3 PCF; 1 lit, 0 shadowed
//   float  lightingSunShadow(position, normal)                   the first directional light's cascaded shadow
//   float2 lightingScreenOcclusion(position)                     x: ambient, y: first directional light; 1 lit. Already in
//                                                                evaluateLights(); for a shader with lights of its own
// The place on the screen follows from `position`. A shader that draws somewhere else (a weapon with a field of view of its
// own) sets `lightingScreenUv = SV_Position.xy / viewport` first, or `lightingScreenOccluded = false` to take none.
// position: world space; normal: normalized geometric normal (the normal offset against acne is applied here);
// view: normalized, from the surface toward the camera. Results are linear HDR radiance, without fog.
#ifndef ZIGZAG_LIGHTING_HLSLI
#define ZIGZAG_LIGHTING_HLSLI

#define ZIGZAG_LIGHTING_MAX_DIRECTIONAL 4
#define ZIGZAG_LIGHTING_MAX_SHADOWS 48
#define ZIGZAG_LIGHTING_UNIFORM_LIGHT_COUNT 128

// One light (matches lighting.dll's GpuLight_t).
struct LightingLight_t {
    float4 positionRange;   // xyz: position, w: range
    float4 directionType;   // xyz: direction the light travels (normalized), w: 0 directional / 1 point / 2 spot
    float4 colorIntensity;  // rgb: colour * intensity
    float4 coneShadow;      // x: cos(inner), y: cos(outer), z: first shadow (-1: none), w: shadow count
};

// One shadow view (matches GpuShadow_t).
struct LightingShadow_t {
    float4x4 atlasMatrix;  // world -> (atlas u, atlas v, depth) after the divide by w
    float4 rect;           // atlas uv: min xy, max zw (PCF taps stay inside)
    float4 params;         // x: depth bias, y: normal offset (metres; per metre of distance when z == 1),
                           // z: 1 perspective / 0 orthographic, w: slope depth bias
};

#ifdef ZIGZAG_FRAGMENT

cbuffer LightingUniforms_t : register(b2, space3) {
    float4x4 lightingView;            // world -> view of the camera
    float4x4 lightingViewProjection;
    uint4 lightingCounts;            // x: directional lights, y: lights, z: shadow views, w: sun cascades
    float4 lightingClusterGrid;       // xyz: tiles x, tiles y, slices
    float4 lightingClusterDepth;      // x: slice scale, y: slice bias (slice = log(depth) * x + y), z: near, w: far
    float4 lightingAmbientSky;        // rgb * intensity (upper hemisphere)
    float4 lightingAmbientGround;     // rgb * intensity (lower hemisphere)
    float4 lightingSkyZenith;         // rgb, w: sun disc strength
    float4 lightingSkyHorizon;
    float4 lightingSkyGround;
    float4 lightingShadowParams;      // x: 1 / atlas size, y: shadows on (1) / off (0), zw: jitter of the picture in uv
    float4 lightingCascadeSplits;     // far view depth of cascades 0..3
    LightingLight_t lightingDirectional[ZIGZAG_LIGHTING_MAX_DIRECTIONAL];
    LightingShadow_t lightingShadows[ZIGZAG_LIGHTING_MAX_SHADOWS];
#ifdef ZIGZAG_LIGHTING_UNIFORM_LIGHTS
    LightingLight_t lightingLights[ZIGZAG_LIGHTING_UNIFORM_LIGHT_COUNT];
#endif
};

Texture2D<float> lightingShadowAtlas : register(t8, space2);
SamplerComparisonState lightingShadowSampler : register(s8, space2);

#ifdef ZIGZAG_LIGHTING_SCREEN_OCCLUSION
Texture2D<float4> lightingScreenOcclusionImage : register(t9, space2);
SamplerState lightingScreenOcclusionSampler : register(s9, space2);
#endif

#ifndef ZIGZAG_LIGHTING_UNIFORM_LIGHTS
#ifdef ZIGZAG_LIGHTING_SCREEN_OCCLUSION
StructuredBuffer<LightingLight_t> lightingLights : register(t10, space2);
StructuredBuffer<uint2> lightingClusters : register(t11, space2);
StructuredBuffer<uint> lightingLightIndices : register(t12, space2);
#else
StructuredBuffer<LightingLight_t> lightingLights : register(t9, space2);
StructuredBuffer<uint2> lightingClusters : register(t10, space2);  // x: first index, y: count
StructuredBuffer<uint> lightingLightIndices : register(t11, space2);
#endif
#endif

static float2 lightingScreenUv = float2(-1.0, -1.0);  // below 0: where the position is on the screen
static bool lightingScreenOccluded = true;

float2 lightingScreenOcclusion(float3 position) {
#ifdef ZIGZAG_LIGHTING_SCREEN_OCCLUSION
    if (!lightingScreenOccluded) {
        return float2(1.0, 1.0);
    }
    float2 uv = lightingScreenUv;
    if (uv.x < 0.0) {
        float4 clip = mul(lightingViewProjection, float4(position, 1.0));
        uv = clip.xy / max(clip.w, 1e-6) * float2(0.5, -0.5) + 0.5 + lightingShadowParams.zw;
    }
    return lightingScreenOcclusionImage.SampleLevel(lightingScreenOcclusionSampler, uv, 0.0).rg;
#else
    return float2(1.0, 1.0);
#endif
}

// 1: lit, 0: in shadow. 3x3 PCF on the comparison sampler, kept inside the view's atlas rectangle.
float lightingShadow(int shadowIndex, float3 position, float3 normal, float ndl) {
    if (shadowIndex < 0 || lightingShadowParams.y < 0.5) {
        return 1.0;
    }
    LightingShadow_t shadow = lightingShadows[shadowIndex];
    float offsetScale = 1.0;
    if (shadow.params.z > 0.5) {
        offsetScale = max(mul(shadow.atlasMatrix, float4(position, 1.0)).w, 0.0);
    }
    float4 projected = mul(shadow.atlasMatrix, float4(position + normal * shadow.params.y * offsetScale, 1.0));
    if (projected.w <= 0.0) {
        return 1.0;
    }
    float3 uvz = projected.xyz / projected.w;
    if (uvz.x < shadow.rect.x || uvz.y < shadow.rect.y || uvz.x > shadow.rect.z || uvz.y > shadow.rect.w ||
        uvz.z > 1.0 || uvz.z < 0.0) {
        return 1.0;
    }
    float texel = lightingShadowParams.x;
    float compare = uvz.z - (shadow.params.x + shadow.params.w * (1.0 - ndl));
    float2 low = shadow.rect.xy + texel * 0.5;
    float2 high = shadow.rect.zw - texel * 0.5;
    float lit = 0.0;
    for (int x = -1; x <= 1; ++x) {
        for (int y = -1; y <= 1; ++y) {
            float2 uv = clamp(uvz.xy + float2(x, y) * texel, low, high);
            lit += lightingShadowAtlas.SampleCmpLevelZero(lightingShadowSampler, uv, compare);
        }
    }
    return lit / 9.0;
}

// Where a world position lies in a shadow view: atlas uv and depth (the axes of LightingShadow_t::atlasMatrix).
float3 lightingShadowPosition(int shadowIndex, float3 position) {
    float4 projected = mul(lightingShadows[shadowIndex].atlasMatrix, float4(position, 1.0));
    return projected.xyz / projected.w;
}

// The depth stored in the atlas at an atlas uv, without comparison and without filtering (0 at the light, 1 = nothing
// drawn). For the blocker search of soft shadows: keep the uv inside lightingShadows[i].rect.
float lightingShadowDepth(float2 atlasUv) {
    return lightingShadowAtlas.Load(int3(int2(atlasUv / lightingShadowParams.x), 0));
}

float3 lightingAmbient(float3 normal) {
    return lerp(lightingAmbientGround.rgb, lightingAmbientSky.rgb, normal.y * 0.5 + 0.5);
}

float3 lightingBlinnPhong(float3 L, float3 normal, float3 view, float3 radiance, float3 diffuse, float3 specularColor,
                          float specularPower) {
    float ndl = max(dot(normal, L), 0.0);
    float3 H = normalize(L + view);
    float spec = pow(max(dot(normal, H), 0.0), specularPower) * step(0.0001, ndl);
    return (diffuse * ndl + specularColor * spec) * radiance;
}

// Shadow of a directional light: the cascade is picked by the camera's view depth.
float lightingDirectionalShadow(LightingLight_t light, float3 position, float3 normal, float ndl) {
    int first = (int)light.coneShadow.z;
    int count = (int)light.coneShadow.w;
    if (first < 0 || count <= 0) {
        return 1.0;
    }
    float depth = -mul(lightingView, float4(position, 1.0)).z;
    for (int c = 0; c < count; ++c) {
        if (depth <= lightingCascadeSplits[c]) {
            return lightingShadow(first + c, position, normal, ndl);
        }
    }
    return 1.0;
}

// Point lights: the cube face by the major axis (+X, -X, +Y, -Y, +Z, -Z), like ShadowView_t::index.
int lightingPointFace(float3 d) {
    float3 a = abs(d);
    if (a.x >= a.y && a.x >= a.z) {
        return d.x > 0.0 ? 0 : 1;
    }
    if (a.y >= a.z) {
        return d.y > 0.0 ? 2 : 3;
    }
    return d.z > 0.0 ? 4 : 5;
}

// A point or spot light, attenuation and cone as the renderer had them.
float3 lightingLocal(LightingLight_t light, float3 position, float3 normal, float3 view, float3 diffuse,
                     float3 specularColor, float specularPower) {
    float3 toLight = light.positionRange.xyz - position;
    float dist = max(length(toLight), 1e-4);
    float3 L = toLight / dist;
    float falloff = saturate(1.0 - pow(dist / max(light.positionRange.w, 1e-4), 4.0));
    float atten = falloff * falloff / (dist * dist + 1.0);
    if (light.directionType.w > 1.5) {
        atten *= smoothstep(light.coneShadow.y, light.coneShadow.x, dot(-L, light.directionType.xyz));
    }
    if (atten <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    float ndl = max(dot(normal, L), 0.0);
    int first = (int)light.coneShadow.z;
    if (first >= 0) {
        int face = light.coneShadow.w > 1.5 ? lightingPointFace(position - light.positionRange.xyz) : 0;
        atten *= lightingShadow(first + face, position, normal, ndl);
    }
    return lightingBlinnPhong(L, normal, view, light.colorIntensity.rgb * atten, diffuse, specularColor, specularPower);
}

#ifndef ZIGZAG_LIGHTING_UNIFORM_LIGHTS
// The cluster of a world position (same maths as lighting::clusterIndex in src/engine/lighting/math/lighting_math.hpp).
uint lightingClusterIndex(float3 position) {
    float4 clip = mul(lightingViewProjection, float4(position, 1.0));
    float2 ndc = clip.xy / max(clip.w, 1e-6);
    float depth = -mul(lightingView, float4(position, 1.0)).z;
    float3 grid = lightingClusterGrid.xyz;
    float x = clamp(floor((ndc.x * 0.5 + 0.5) * grid.x), 0.0, grid.x - 1.0);
    float y = clamp(floor((0.5 - ndc.y * 0.5) * grid.y), 0.0, grid.y - 1.0);
    float z = clamp(floor(log(max(depth, lightingClusterDepth.z)) * lightingClusterDepth.x + lightingClusterDepth.y), 0.0,
                    grid.z - 1.0);
    return (uint)x + (uint)grid.x * ((uint)y + (uint)grid.y * (uint)z);
}
#endif

float lightingSunShadow(float3 position, float3 normal) {
    if (lightingCounts.x == 0) {
        return 1.0;
    }
    LightingLight_t sun = lightingDirectional[0];
    return lightingDirectionalShadow(sun, position, normal, max(dot(normal, -sun.directionType.xyz), 0.0));
}

// Everything that lights a surface: ambient (times occlusion), directional lights (the first one with cascaded
// shadows), point and spot lights (clustered), with Blinn-Phong highlights. specularColor 0.18 and power 48 give the
// old renderer's look.
float3 evaluateLightsSpecular(float3 position, float3 normal, float3 view, float3 diffuse, float3 specularColor,
                              float specularPower, float occlusion) {
    float3 color = diffuse * lightingAmbient(normal) * 0.9 * occlusion;
#ifdef ZIGZAG_LIGHTING_SCREEN_OCCLUSION
    float2 screen = lightingScreenOcclusion(position);
    color *= screen.x;
#endif

    for (uint d = 0; d < lightingCounts.x; ++d) {
        LightingLight_t light = lightingDirectional[d];
        float3 L = -light.directionType.xyz;
        float ndl = max(dot(normal, L), 0.0);
        float shadow = lightingDirectionalShadow(light, position, normal, ndl);
#ifdef ZIGZAG_LIGHTING_SCREEN_OCCLUSION
        shadow *= d == 0 ? screen.y : 1.0;
#endif
        color += lightingBlinnPhong(L, normal, view, light.colorIntensity.rgb * shadow, diffuse, specularColor,
                                    specularPower);
    }

#ifdef ZIGZAG_LIGHTING_UNIFORM_LIGHTS
    uint count = min(lightingCounts.y, (uint)ZIGZAG_LIGHTING_UNIFORM_LIGHT_COUNT);
    for (uint i = 0; i < count; ++i) {
        color += lightingLocal(lightingLights[i], position, normal, view, diffuse, specularColor, specularPower);
    }
#else
    uint2 range = lightingClusters[lightingClusterIndex(position)];
    for (uint i = 0; i < range.y; ++i) {
        LightingLight_t light = lightingLights[lightingLightIndices[range.x + i]];
        color += lightingLocal(light, position, normal, view, diffuse, specularColor, specularPower);
    }
#endif
    return color;
}

// Metallic-roughness inputs mapped onto the Blinn-Phong model above:
//   specularPower = 2 / max(roughness^4, 1e-4) - 2   (roughness 1 / sqrt(5) = 0.447 gives the old 48)
//   diffuse = albedo * (1 - metallic), specularColor = lerp(specular, albedo, metallic)
// metallic 0, roughness 0.447, specular 0.18, occlusion 1 is the old default material exactly.
float3 evaluateLights(float3 position, float3 normal, float3 view, float3 albedo, float metallic, float roughness,
                      float specular, float occlusion) {
    float r2 = roughness * roughness;
    float specularPower = clamp(2.0 / max(r2 * r2, 1e-4) - 2.0, 1.0, 20000.0);
    float3 specularColor = lerp(float3(specular, specular, specular), albedo, metallic);
    float3 diffuse = albedo * (1.0 - metallic);
    return evaluateLightsSpecular(position, normal, view, diffuse, specularColor, specularPower, occlusion);
}

float3 evaluateLights(float3 position, float3 normal, float3 view, float3 albedo, float metallic, float roughness) {
    return evaluateLights(position, normal, view, albedo, metallic, roughness, 0.18, 1.0);
}

// The sky in a direction (normalized): gradient + the first directional light's glow and disc (today's sky).
float3 evaluateSky(float3 direction) {
    float up = direction.y;
    float3 sky = lerp(lightingSkyHorizon.rgb, lightingSkyZenith.rgb, pow(saturate(up), 0.55));
    float3 below = lerp(lightingSkyHorizon.rgb, lightingSkyGround.rgb, saturate(-up * 4.0));
    float3 color = up >= 0.0 ? sky : below;
    if (lightingCounts.x > 0 && lightingSkyZenith.w > 0.0) {
        LightingLight_t sun = lightingDirectional[0];
        float s = max(dot(direction, -sun.directionType.xyz), 0.0);
        float3 glow = sun.colorIntensity.rgb * (pow(s, 24.0) * 0.12 + pow(s, 400.0) * 0.6);
        glow += sun.colorIntensity.rgb * smoothstep(0.9996, 0.9999, s) * 4.0;
        color += glow * lightingSkyZenith.w;
    }
    return color;
}

#endif  // ZIGZAG_FRAGMENT

#endif
