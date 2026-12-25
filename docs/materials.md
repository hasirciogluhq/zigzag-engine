# Materials

`materials.dll` (`Materials001`, `src/engine/interface/i_materials.hpp`) decides what a surface looks like, for the 3D renderer and the 2D renderer alike. It owns material templates, instances, parameter blocks, texture sets, shader variants and the pipeline cache. It does not decide when or in what order things draw, and it knows nothing about lights: those are the renderer's and `lighting.dll`'s.

It is handed `IGraphics` (initialized), `IShaders` and optionally `IVars`; files come through the bound `files.dll`, loading jobs through `threads.dll`.

## Words

- **Template:** a shader per pass (colour, depth, shadow) + typed parameters with defaults + textures with defaults + render state (blend, depth test / write / compare, cull, queue, cast shadow).
- **Instance** (`MaterialId_t`, index + generation): `create(template)`, then `setFloat / setVec / setColor / setInt / setBool / setTexture / reset` by name. Instances of one template share the template's pipelines; only the parameter block and texture set differ. A destroyed id never resolves again.
- **Pass** (`MaterialPassId_t`): registered once by a renderer with `registerPass({kind, vertex layout, target formats, depth bias})`. Pipelines are cached per (template, pass, variant).
- **Variant:** `EMaterialVariant::kSkinned` / `kInstanced`, compiled as the defines `ZIGZAG_SKINNED` / `ZIGZAG_INSTANCED`.

## Using it from a renderer

```cpp
materials->initialize({.graphics = graphics, .shaders = shaders, .vars = vars, .defines = lighting->shaderDefines()});
const MaterialPassId_t colour = materials->registerPass({.name = "scene", .kind = EMaterialPass::kColor,
                                                         .vertexLayout = meshLayout, .colorTargetCount = 1,
                                                         .colorFormats = {EGpuFormat::kRgba16Float},
                                                         .depthFormat = caps.depthFormat});
// every frame, once per batch (never per object):
materials->prepare(ids, colour, EMaterialVariant::kNone, prepared);
// sort by prepared[i].sortKey (queue, pipeline, textures, instance), then for each draw:
//   skip unless prepared.pipeline is valid (kSkipped / kInvalid never are)
//   bindPipeline, setUniformBytes(parameterStage, parameterSlot, parameters), bindTexture for each of textures
```

The host calls `materials->pump()` once per frame after `shaders->pump()` (hot reload of material files).

`PreparedMaterial_t::status`:

| Status | Meaning | Pipeline |
| --- | --- | --- |
| `kReady` | the material's own pipeline | its own |
| `kFallback` | its shader is still compiling or its file still loading | flat grey stand-in |
| `kError` | shader, file or pipeline failed; reason in `lastError(material)` | magenta stand-in |
| `kSkipped` | does not draw in this pass (no shader for it, transparent in depth / shadow, `castShadow` false in shadow) | invalid |
| `kInvalid` | stale id or pass | invalid |

The stand-ins themselves compile too (requested at `initialize`); until they are ready their pipeline is invalid as well.

## Slot convention

Fixed; the full table is at the top of `i_materials.hpp`. In short:

| Stage | Slot | What | Who |
| --- | --- | --- | --- |
| vertex + fragment | b0 | view block `MaterialViewBlock_t` (view-projection, inverse, camera + time, fog, viewport) | renderer, every pass |
| vertex | b1 | object block `MaterialObjectBlock_t` (model) | renderer, per draw |
| vertex | b2 | bones `MaterialBoneBlock_t` (skinned variant) | renderer |
| fragment | b1 | material parameters | materials (`prepare`) |
| fragment | b2 | 3D: lights (`lighting.hlsli`, `i_lighting.hpp`); 2D: `MaterialLight2DBlock_t` | lighting / render2d |
| fragment | t0..t7 | material textures in template order | materials (`prepare`, holes filled with white) |
| fragment | t7, only with `state.sceneDepth` | linear view depth of the opaque scene (below) | renderer |
| fragment | t8..t15, storage buffers | shadow atlas, light lists | lighting |

Vertex inputs: mesh templates read location 0 position, 1 normal, 2 uv (+ 3 joints, 4 weights skinned; + 8..11 model columns instanced); sprite templates 0 position, 1 uv, 2 colour; `sky` has no input (`draw(3, 1, 0)`). The stand-ins read location 0 and the object block, so a 2D pass pushes an identity object block once.

## Built-in templates

| Template | Shader | Parameters | Textures | State |
| --- | --- | --- | --- | --- |
| `lit` | `material_lit` / `fragment_main` | `base_color` (colour), `emissive` (vec3), `grid_strength`, `metallic` 0, `roughness` 0.447, `specular` 0.18, `occlusion_strength` 1, `normal_scale` 1, `alpha_cutoff` 0.5 | `base_color_map`, `normal_map` (flat), `metallic_roughness_map` (g roughness, b metallic), `occlusion_map` | opaque, double sided |
| `rim` | `material_lit` / `fragment_rim` | `lit` + `rim_amount` 0.8 | as `lit` | as `lit` |
| `unlit` | `material_unlit` | `base_color`, `emissive`, `alpha_cutoff` | `base_color_map` | opaque, double sided |
| `sprite` | `material_sprite` | `color`, `alpha_cutoff` | `sprite_map` | alpha blend, no depth, transparent, colour pass only |
| `sprite_lit` | `material_sprite` / `fragment_lit` | as `sprite` | `sprite_map`, `normal_map` | as `sprite`, lit by the 2D light block |
| `sky` | `material_sky` | `tint` | | no depth, background queue, colour pass only |

`lit` keeps today's picture: with its defaults (metallic 0, roughness 1/sqrt(5) = specular power 48, specular 0.18, flat normal, white maps) `evaluateLights` of `lighting.hlsli` gives the old Blinn-Phong shading. Normal maps use a tangent frame from screen derivatives (meshes carry no tangents). Fog (view block) is applied by the material after lighting. The depth and shadow passes use `vertex_main` + `fragment_depth`; templates in the `kAlphaTest` queue are compiled with `ZIGZAG_ALPHA_TEST` and cut holes with `alpha_cutoff`.

Colours (`kColor`) are entered as sRGB and packed linear (rgb^2.2). A parameter is placed in the block by the shader's reflection (member name = parameter name); a parameter the shader does not declare is simply not sent.

## Material files

`loadTemplate("materials/x.json")` reads the file in a job and watches it; a change reloads it (variable `mat_hot_reload`). Until the first read the template is `kLoading` (instances draw the fallback); a file that cannot be read or parsed makes it `kFailed` (error material). A failed reload keeps the last good description and reports the error. A reload keeps every instance: values are carried over by name, and instances that did not override a parameter follow the new default.

```json
{
    "name": "crate",
    "base": "lit",
    "passes": { "color": { "shader": "my_shader", "vertex": "vertex_main", "fragment": "fragment_main",
                           "defines": { "MY_FEATURE": "1" } },
                "shadow": null },
    "parameters": [ { "name": "wear", "type": "float", "default": 0.3 } ],
    "textures": [ { "name": "wear_map", "default": "black" } ],
    "defaults": { "base_color": [0.8, 0.6, 0.4, 1], "roughness": 0.7 },
    "state": { "blend": "none", "depth_test": true, "depth_write": true, "depth_compare": "less",
               "cull": "back", "queue": "opaque", "cast_shadow": true, "scene_depth": false }
}
```

Every field is optional except that the result needs a colour pass shader (from `passes` or from `base`). `name` defaults to the file path. Types: `float vec2 vec3 vec4 color int bool`; texture defaults: `white black flat_normal`; blends: `none alpha premultiplied additive multiply`; queues: `background opaque alpha_test transparent overlay`; culls: `none back front`; a pass set to `null` is not drawn.

## Variables

| Name | Default | Meaning |
| --- | --- | --- |
| `mat_hot_reload` | on | reload changed material files |
| `mat_anisotropy` | 8 | anisotropic filtering of the material sampler (read at `initialize`) |

## Writing a material shader

Include `material_common.hlsli` (view / object / bone blocks, mesh inputs, `meshVertex`, `applyFog`, the `ZIGZAG_MATERIAL_*` register macros), declare the parameter block at `ZIGZAG_MATERIAL_REGISTER` with member names equal to the parameter names, textures at `ZIGZAG_MATERIAL_TEXTURE(n)` in template order, and include `lighting.hlsli` (fragment, colour pass only) for 3D lighting or `material_light2d.hlsli` for 2D lights. Templates are never destroyed while the module runs.

### Reading the scene depth (soft particles, water edges)

A template of the transparent or overlay queue with `state.sceneDepth = true` (file: `"scene_depth": true`) can read how far the opaque scene of the same view is. Its fragment shader is compiled with `ZIGZAG_SCENE_DEPTH`, and `material_common.hlsli` then offers:

| Function | Gives |
| --- | --- |
| `sceneDepth(input.position)` | view depth of the opaque scene at this pixel (metres from the camera plane) |
| `viewDepth(input.worldPosition)` | view depth of a world position |
| `sceneDepthFade(input, distance)` | 0 where the surface touches the scene, 1 from `distance` metres in front of it |

```hlsl
float4 color = base_color;
#ifdef ZIGZAG_SCENE_DEPTH
color.a *= sceneDepthFade(input, fade_distance);
#endif
```

The depth sits in texture slot 7, so such a template names at most 7 textures (`createTemplate` refuses 8, and any other queue). Templates without the flag keep all 8. Where there is no scene depth (`render2d`, or the first frames while the renderer's own shader compiles) the slot holds "very far": nothing fades. What it costs the frame: [rendering.md](rendering.md). Fixture: `assets/shaders/test_scene_depth.hlsl`.

## Tests

`src/tests/e2e/materials_test.cpp` (skipped without a GPU): a parameter and a texture reach the shader (pixel read-back), instances share a pipeline with their own blocks, sort keys group by pipeline, compiling / loading gives the fallback then the real look, a broken shader (`assets/shaders/test_broken_material.hlsl` via `assets/materials/test_broken.json`) and a broken file give the error material, hot reload of a material file changes the pixel, stale ids are ignored, skinned and plain variants get different pipelines, template state reaches the pipeline description, scene depth from a file (and "very far" without a renderer), the queue and slot rules of scene depth.
