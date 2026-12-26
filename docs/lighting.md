# Lighting (`lighting.dll`, `Lighting001`)

Lights and shadows for the 3D renderer: the light set, light culling into clusters, the shadow views the renderer must draw and the shadow atlas they go into, the environment (ambient, sky, fog, reflection probe data) and the GPU data lit shaders read. Lighting **never draws a mesh**: it tells the renderer what to draw and what to bind.

Interface: `src/engine/interface/i_lighting.hpp`. Implementation: `src/engine/lighting/` (`system/`: the class, its shadow views and clusters; `math/lighting_math.hpp`). Shader side: `assets/shaders/lighting.hlsli`. Tests: `src/tests/e2e/lighting_test.cpp`.

## Wiring

The host hands it `graphics`, `shaders` and a `vars` set (plan: `graphics + shaders ──► lighting`). With `graphics == nullptr` it runs CPU only: `prepare` computes everything, `upload` and `bindings` do nothing (used by the tests that need no display).

```cpp
lighting->initialize({.graphics = graphics, .shaders = shaders, .vars = vars});
LightHandle_t sun = lighting->create({.kind = ELightKind::kDirectional, .direction = {-0.5f, -0.7f, -0.35f},
                                      .color = {1.0f, 0.93f, 0.8f}, .intensity = 3.2f, .castsShadows = true});

// every frame
lighting->beginFrame();                 // drops last frame's submit() lights
lighting->submit(muzzleFlashes);        // short-lived lights, an array
// per view (the renderer)
LightingFrame_t frame;
lighting->prepare({.view = v, .projection = p, .nearPlane = 0.1f, .farPlane = 500.0f, .width = w, .height = h}, frame);
//   draw frame.shadowViews into frame.shadowAtlas: one depth pass, cleared once; per view setViewport + setScissor
//   to view.rect and draw the casters with view.viewProjection (cull them with IVisibility using eye / farDistance)
lighting->upload();                     // outside a render pass
//   scene pass: after bindPipeline, bindLighting(*graphics, lighting->bindings()); fog goes into the view block
```

Every call is for the main thread and takes arrays. `prepare` may be called for several views in one frame; `upload` and the bindings then hold the last one, so a renderer does prepare → shadows → upload → scene per view.

## Lights

- Handles (`LightHandle_t`, index + generation): `create`, `set`, `destroy`, `get`. A destroyed handle never resolves again; calls with it do nothing (`set` returns false).
- Kinds: directional (no range; the first shadow-casting one is "the sun" and gets the cascades), point, spot (inner / outer half angles). Colour is linear, intensity multiplies it, direction is the direction the light travels.
- `priority`: when `light_max` (or the 4 directional slots, or the shadow atlas) is full, the lowest priority loses first; ties go to the light nearer the camera, then to the earlier one.
- Point and spot lights whose sphere is outside the view frustum are left out before the limit is applied.

## Clusters (forward clustered)

A froxel grid per view: 16 tiles across, rows to match the viewport's aspect (9 for 16:9, at most 16), 24 depth slices spaced exponentially from the near to the far plane. Cluster index = `x + tilesX * (y + tilesY * slice)`, tile row 0 at the top. A light is in exactly the clusters whose view-space box (the box of the froxel's 8 corners) its sphere touches; each depth slice is a `threading::forEach` job. Per cluster the GPU gets `(offset, count)` into one light index list (at most 131072 entries; the rest are counted in `stats().clusterOverflow`).

Without storage buffers on the device (`GpuCaps_t::storageBuffers == false`) there are no clusters: up to 128 lights go into an array at the end of the light block and every fragment loops over them. The shader must then be compiled with `ILighting::shaderDefines()` (`ZIGZAG_LIGHTING_UNIFORM_LIGHTS`). The interface is the same.

## Shadows

- `shadow_quality` 0 off, 1 low, 2 medium, 3 high. Square sizes in the atlas (A = `shadow_atlas_size`): sun cascade A/8, A/4, A/4; spot A/16, A/8, A/8; point light faces only at 3, A/16 each (six faces, all or none).
- **Cascades:** `shadow_cascades` slices of the camera frustum from the near plane to `shadow_distance` (practical split, λ = 0.75). Each cascade is an orthographic view around the bounding sphere of its slice (radius rounded up, so rotating the camera does not change it) with the centre snapped to whole texels in a light space anchored at the world origin: a moving camera moves the map by whole texels and shadows do not shimmer. The near plane is pulled toward the light (at least 50 m) so casters outside the slice still cast. The shader picks the cascade by view depth.
- **Spot:** one perspective view (field of view = twice the outer cone). **Point:** six 90° faces, +X, −X, +Y, −Y, +Z, −Z.
- **Atlas:** one depth texture (`GpuCaps_t::depthFormat`), created and packed by lighting. Squares are power-of-two and cut from a quadtree, so rectangles never overlap and always stay inside. Requests go in priority order: the sun's cascades first, then spot / point casters in light order; one that does not fit loses its shadow (`frame.droppedShadows`), smaller later ones may still fit. At most 48 shadow views per view. With shadows off the atlas is a 16 × 16 placeholder so the binding stays valid.
- **Bias:** `shadow_bias` multiplies all of it: the raster bias the renderer gives its shadow pipeline (`ShadowView_t::depthBiasConstant` 1, `depthBiasSlope` 1.5), a normal offset of 1.5 texels applied in the shader, and a small compare bias that grows at grazing angles.
- PCF: 3 × 3 taps of a comparison sampler (linear, less-equal), clamped to the view's rectangle so taps never read a neighbour's map.

## Environment

`setEnvironment(Environment_t)`:

- Ambient: one colour, or a sky / ground hemisphere blended by the normal's Y; times `intensity`.
- Sky: zenith, horizon and ground colours plus the strength of the sun's glow and disc (`evaluateSky` in the shader draws today's sky with them).
- Fog: colour, density, start distance. **Lighting binds no fog**: the renderer's view block (`MaterialViewBlock_t`, materials) holds it; `LightingFrame_t::fog` hands the values over.
- Reflection probes: up to 8 as data (position, influence box, intensity, the caller's cubemap). Nothing renders, filters or samples a probe yet; `environment()` hands them back.

The defaults reproduce the old renderer's environment; the old sun is a directional light the game creates (see Wiring).

## Shader side: `assets/shaders/lighting.hlsli`

Included in the fragment stage of lit shaders (it guards itself and declares fragment resources only). Bindings follow the slot convention of `i_materials.hpp`:

| Register | What | Bound from |
| --- | --- | --- |
| `b2 space3` | `LightingUniforms_t`: view matrices, cluster grid, ambient, sky, directional lights, shadow matrices (+ the light array in the fallback) | `bindings()` kUniform, slot 2 |
| `t8 / s8 space2` | shadow atlas + comparison sampler | kTexture, slot 8 |
| `t9, t10, t11 space2` | lights, cluster ranges, light index list (storage buffers) | kStorageBuffer, slots 0, 1, 2 |

With `light_screen_occlusion` there is one more, and the storage buffers move up inside `lighting.hlsli`: `t9 / s9` the screen occlusion (kTexture, slot 9), `t10, t11, t12` the buffers. t8..t15 are lighting's; a shader that writes one of these registers itself breaks. SDL_GPU puts fragment storage buffers right after the shader's textures, so their HLSL registers follow the highest texture register. Texture slots below 8 that a material does not use are filled by materials' `prepare`. The C++ mirror of the block is in `system/lighting_system.hpp` (static_asserts on its size; the uniform data is the block without the light array in clustered mode).

Functions (stable):

| Function | |
| --- | --- |
| `evaluateLights(position, normal, view, albedo, metallic, roughness, specular, occlusion)` | Ambient × occlusion, directional lights (sun with cascades), clustered point / spot lights, Blinn-Phong. `specularPower = 2 / max(r⁴, 1e-4) − 2`, `diffuse = albedo × (1 − metallic)`, `specularColor = lerp(specular, albedo, metallic)`. Roughness 0.447, metallic 0, specular 0.18 is the old default material exactly. |
| `evaluateLights(position, normal, view, albedo, metallic, roughness)` | The same with specular 0.18, occlusion 1 |
| `evaluateLightsSpecular(position, normal, view, diffuse, specularColor, specularPower, occlusion)` | The Blinn-Phong core |
| `evaluateSky(direction)` | Sky gradient + the first directional light's glow and disc |
| `lightingAmbient(normal)` | The ambient colour |
| `lightingShadow(index, position, normal, ndl)` / `lightingSunShadow(position, normal)` | One shadow view / the sun's cascaded shadow; 1 lit, 0 shadowed |
| `lightingShadowPosition(index, position)` | Where a world position lies in shadow view `index`: atlas uv and depth |
| `lightingShadowDepth(atlasUv)` | The depth stored in the atlas there, without comparison or filtering (1: nothing drawn) |

The last two are for a game's own shadow filter, e.g. the blocker search of soft shadows (PCSS). They read the same `t8` binding as the comparison and cost nothing when unused. Keep the taps inside `lightingShadows[index].rect`:

```hlsl
int cascade = (int)lightingDirectional[0].coneShadow.z;            // the sun's first shadow view, -1: none
float3 uvz = lightingShadowPosition(cascade, position);
float4 rect = lightingShadows[cascade].rect;
float blocker = lightingShadowDepth(clamp(uvz.xy + offset, rect.xy, rect.zw - lightingShadowParams.x));
bool blocked = blocker < uvz.z - lightingShadows[cascade].params.x;
```

`LightingFrame_t::sun` (`SunShadow_t`, `sun_shadow.hpp`) hands the sun's direction, colour, cascade matrices, rectangles, splits and biases to readers outside a lit shader; the renderer passes it to post effects (`PostEffectDesc_t::sunShadow`, `docs/postfx.md`). It is valid until the next view's shadows are drawn into the atlas.

`position` is world space, `normal` the normalized geometric normal (the anti-acne offset is applied inside), `view` points from the surface to the camera. Results are linear HDR radiance without fog.

## Screen occlusion

A post effect of the stage `kLight` (`docs/postfx.md`) can tell how much light reaches each pixel: ambient light (r) and light of the first directional light (g). The darkening then hits only the light that is blocked, which an effect on the finished picture cannot do.

- `light_screen_occlusion 1` before the start (a config file, the command line). It adds one texture to every lit shader through a define; off, the shaders are the ones without it. An effect that is on without the variable does not run, and the renderer says so once.
- `IRenderer` does the rest: it draws the surface pass, runs the effects and calls `setScreenOcclusion(image)` before the colour pass. Without an effect it sets nothing, and all light arrives.
- `evaluateLights()` and `evaluateLightsSpecular()` use it. A shader that adds up its own lights multiplies them by `lightingScreenOcclusion(position)`: `.x` for ambient light, `.y` for the first directional light.
- The place on the screen follows from the world position. A shader that draws somewhere else (a weapon with a field of view of its own) sets `lightingScreenUv = input.position.xy / viewport` before, or `lightingScreenOccluded = false` to take none.
- The image knows the opaque scene. A transparent surface gets the value of what is behind it: set `lightingScreenOccluded = false` in its shader when that shows.

## Variables

| Name | Type | Default | |
| --- | --- | --- | --- |
| `light_max` | int 1..4096 | 256 | Point + spot lights per view (128 at most without storage buffers) |
| `shadow_quality` | int 0..3 | 2 | See Shadows |
| `shadow_distance` | float | 60 | How far the sun's cascades reach (metres; also capped by the far plane) |
| `shadow_cascades` | int 1..4 | 4 | |
| `shadow_atlas_size` | int 256..16384 | 4096 | Rounded down to a power of two and to the device's limit |
| `shadow_bias` | float 0..10 | 1 | Multiplies every bias |
| `light_screen_occlusion` | bool | 0 | See Screen occlusion. Read once, in `initialize` |

Read at each `prepare`; a change of the atlas size or light capacity recreates the GPU objects (the bindings follow).

## Tests

No display: cluster index vs the cluster boxes, clusters equal a brute-force sphere / box test, cascade splits cover near..distance without gaps, cascade matrices hold their slice's corners and move by whole texels under small camera moves, atlas packing (no overlaps, inside the atlas, groups whole), light limit and shadow placement by priority, frustum culling of lights, stale handles, per-frame lights, variables, environment / fog hand-over. With a GPU (skipped without one): buffers and bindings, and a picture with `assets/shaders/test_lighting.hlsl`: a sun-lit pixel, a pixel shadowed by a roof drawn only into the atlas, and a pixel reddened by a clustered point light; and with `test_shadow_atlas.hlsl` the stored depth (`Load`) next to the comparison in one shader.
