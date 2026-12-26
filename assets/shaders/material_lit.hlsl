// Built-in templates `lit` (fragment_main) and `rim` (fragment_rim): metallic-roughness surfaces on lighting.dll's
// lights. Port of fragment_lit / fragment_rimlit of the old scene shader: with the default parameters (metallic 0,
// roughness 1 / sqrt(5) = specular power 48, specular 0.18, flat normal map, white maps) the picture is today's.
// Depth and shadow passes: vertex_main + fragment_depth (alpha test with ZIGZAG_ALPHA_TEST).
#include "material_common.hlsli"

#ifdef ZIGZAG_FRAGMENT
#ifdef ZIGZAG_PASS_COLOR
#include "lighting.hlsli"  // only the colour pass reads lights: depth / shadow passes bind none of lighting's resources
#endif

// fragment b1: the parameters of `lit` and `rim` (rim_amount is rim's only).
cbuffer MaterialParams_t : ZIGZAG_MATERIAL_REGISTER {
    float4 base_color;         // linear (the template's kColor is sRGB; materials.dll converts)
    float3 emissive;           // linear, may be HDR
    float grid_strength;       // 0..1: checkered pattern on the world XZ plane (ground)
    float metallic;
    float roughness;
    float specular;            // dielectric specular strength
    float occlusion_strength;
    float normal_scale;
    float alpha_cutoff;        // ZIGZAG_ALPHA_TEST
    float rim_amount;
    float unused0;
};

Texture2D<float4> base_color_map : ZIGZAG_MATERIAL_TEXTURE(0);
SamplerState base_color_sampler : ZIGZAG_MATERIAL_SAMPLER(0);
Texture2D<float4> normal_map : ZIGZAG_MATERIAL_TEXTURE(1);
SamplerState normal_sampler : ZIGZAG_MATERIAL_SAMPLER(1);
Texture2D<float4> metallic_roughness_map : ZIGZAG_MATERIAL_TEXTURE(2);  // glTF: g roughness, b metallic
SamplerState metallic_roughness_sampler : ZIGZAG_MATERIAL_SAMPLER(2);
Texture2D<float4> occlusion_map : ZIGZAG_MATERIAL_TEXTURE(3);           // r
SamplerState occlusion_sampler : ZIGZAG_MATERIAL_SAMPLER(3);

struct Surface_t {
    float3 albedo;
    float alpha;
    float3 normal;
    float metallic;
    float roughness;
    float occlusion;
};

// Tangent-space normal map through a frame built from screen derivatives (meshes carry no tangents). As glTF: red leans
// the normal to where u grows, green to where v shrinks. The flat texel (128, 128, 255) decodes to exactly (0, 0, 1),
// which leaves the normal untouched.
float3 mappedNormal(float3 n, float3 worldPosition, float2 uv) {
    float3 texel = normal_map.Sample(normal_sampler, uv).xyz * (255.0 / 127.0) - (128.0 / 127.0);
    float2 xy = texel.xy * normal_scale;
    if (dot(xy, xy) < 1e-8) {
        return n;
    }
    float3 dp1 = ddx(worldPosition);
    float3 dp2 = ddy(worldPosition);
    float2 duv1 = ddx(uv);
    float2 duv2 = ddy(uv);
    float3 dp2perp = cross(dp2, n);
    float3 dp1perp = cross(n, dp1);
    float3 t = dp2perp * duv1.x + dp1perp * duv2.x;
    float3 b = dp2perp * duv1.y + dp1perp * duv2.y;
    // ddy goes down the screen: seen from the side n points to, t and b lie against u and v, from the other side along them.
    float side = dot(cross(dp1, dp2), n) < 0.0 ? -1.0 : 1.0;
    float scale = side * rsqrt(max(max(dot(t, t), dot(b, b)), 1e-12));
    return normalize(t * scale * xy.x - b * scale * xy.y + n * max(texel.z, 0.0));
}

Surface_t readSurface(MeshOut_t input) {
    float4 texel = base_color_map.Sample(base_color_sampler, input.uv);
    float4 mr = metallic_roughness_map.Sample(metallic_roughness_sampler, input.uv);
    float occ = occlusion_map.Sample(occlusion_sampler, input.uv).r;

    Surface_t s;
    s.albedo = base_color.rgb * texel.rgb;
    s.alpha = base_color.a * texel.a;
    s.normal = mappedNormal(normalize(input.normal), input.worldPosition, input.uv);
    s.metallic = saturate(metallic * mr.b);
    s.roughness = saturate(roughness * mr.g);
    s.occlusion = lerp(1.0, occ, occlusion_strength);

    // Checkered pattern + thin lines (to make movement visible), on the world XZ plane.
    if (grid_strength > 0.0) {
        float2 p = input.worldPosition.xz;
        float2 w = fwidth(p);
        float2 edge = abs(frac(p - 0.5) - 0.5) / max(w, float2(1e-4, 1e-4));
        float lineMask = 1.0 - min(min(edge.x, edge.y), 1.0);
        lineMask *= 1.0 - smoothstep(0.15, 0.5, max(w.x, w.y));
        float checker = fmod(floor(p.x) + floor(p.y), 2.0);
        s.albedo *= lerp(1.0, lerp(0.78, 1.0, abs(checker)), grid_strength);
        s.albedo = lerp(s.albedo, s.albedo * 0.45, lineMask * 0.6 * grid_strength);
    }
    return s;
}

#ifdef ZIGZAG_PASS_COLOR
float3 shade(MeshOut_t input, Surface_t s) {
    float3 V = normalize(cameraPosition.xyz - input.worldPosition);
    return evaluateLights(input.worldPosition, s.normal, V, s.albedo, s.metallic, s.roughness, specular, s.occlusion);
}
#endif
#endif

#ifdef ZIGZAG_VERTEX
MeshOut_t vertex_main(MeshVertexIn_t input) {
    return meshVertex(input);
}
#endif

#if defined(ZIGZAG_FRAGMENT) && defined(ZIGZAG_PASS_COLOR)
float4 fragment_main(MeshOut_t input) : SV_Target0 {
    Surface_t s = readSurface(input);
#ifdef ZIGZAG_ALPHA_TEST
    clip(s.alpha - alpha_cutoff);
#endif
    float3 color = shade(input, s) + emissive;
    return float4(applyFog(color, input.worldPosition), s.alpha);
}

// Body gradient (dark feet, light head) + fresnel rim light in the fog / horizon colour.
float4 fragment_rim(MeshOut_t input) : SV_Target0 {
    Surface_t s = readSurface(input);
#ifdef ZIGZAG_ALPHA_TEST
    clip(s.alpha - alpha_cutoff);
#endif
    s.albedo *= lerp(0.6, 1.1, saturate(input.worldPosition.y / 1.8));
    float3 color = shade(input, s);

    float3 V = normalize(cameraPosition.xyz - input.worldPosition);
    float rim = pow(1.0 - saturate(dot(s.normal, V)), 3.0);
    color += lerp(fog.rgb, s.albedo, 0.5) * rim * rim_amount;
    color += emissive;
    return float4(applyFog(color, input.worldPosition), s.alpha);
}
#endif

#if defined(ZIGZAG_FRAGMENT) && defined(ZIGZAG_PASS_SURFACE)
float4 fragment_surface(MeshOut_t input) : SV_Target0 {
    Surface_t s = readSurface(input);
#ifdef ZIGZAG_ALPHA_TEST
    clip(s.alpha - alpha_cutoff);
#endif
    float metal = dot(s.albedo, float3(0.2126, 0.7152, 0.0722));
    return surfaceOutput(s.normal, s.roughness, lerp(specular, metal, s.metallic));
}
#endif

#ifdef ZIGZAG_FRAGMENT
// Depth and shadow passes: no colour; alpha-tested templates cut their holes.
void fragment_depth(MeshOut_t input) {
#ifdef ZIGZAG_ALPHA_TEST
    float alpha = base_color.a * base_color_map.Sample(base_color_sampler, input.uv).a;
    clip(alpha - alpha_cutoff);
#endif
}
#endif
