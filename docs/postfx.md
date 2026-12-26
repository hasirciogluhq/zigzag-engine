# Post effects (`postfx.dll`, `PostFx001`)

The image after the scene: an ordered stack of effects per camera, from an HDR colour input (plus optional depth) into an output (a texture or this frame's swapchain image). Used by the 3D renderer and the 2D renderer alike. Interface: `src/engine/interface/i_post_fx.hpp`. Implementation: `src/engine/postfx/` (`system/post_fx.cpp` stacks, effects, volumes; `render/post_render.cpp` shaders, pipelines, targets, passes). Shaders: `assets/shaders/postfx_*.hlsl` + `postfx_common.hlsli`.

It draws only through `IGraphics` and gets bytecode only from `IShaders`; it never waits for a compile.

## How to use it

```cpp
auto* postfx = module.getInterface<zigzag::IPostFx>(zigzag::kPostFxInterface);
postfx->initialize({.graphics = graphics, .shaders = shaders, .vars = vars});

zigzag::PostStackId_t stack = postfx->createStack();              // one per camera; every effect in it, all off
postfx->setEnabled(stack, zigzag::kPostBloom, true);
postfx->setEnabled(stack, zigzag::kPostExposure, true);
postfx->setEnabled(stack, zigzag::kPostTonemap, true);
postfx->setEnabled(stack, zigzag::kPostVignette, true);          // = the old renderer's look
postfx->setInt(stack, zigzag::kPostTonemap, "mode", 0);            // ACES

// every frame, after shaders->pump():
postfx->pump();
postfx->render({.stack = stack, .input = hdrColor, .depth = sceneDepth,
                .output = {},                                     // invalid: this frame's swapchain image
                .time = seconds, .camera = {.position = eye, .nearPlane = 0.1f, .farPlane = 500.0f}});
```

`render` records full-screen passes through `IGraphics` (outside any render pass) and returns. The output's size is the target size; the input may be any size (it is scaled, e.g. a lower internal resolution). Values are linear. The swapchain image is written sRGB-encoded when its format does not encode by itself (an 8-bit unorm swapchain), as the old renderer did; a texture output gets encoded values only with `encodeSrgb = true`.

With no effect enabled (or a stale stack, `postfx_enable 0`, or shaders not ready yet) the input is **copied**: `copyTexture` when size and format match (exact), otherwise `blitTexture`, or the copy shader when the output needs encoding.

## Stacks, effects, parameters

A stack is an ordered list of every effect (built-in and custom), each with an enabled flag and typed parameters. `setFloat / setInt / setVec / setColor / setTexture(stack, effect, name, value)` refuse a wrong type (`setColor` only on colour parameters, `setVec` only on vec4 ones). `setOrder(stack, names)` moves the listed effects to the front in that order; `order(stack)` gives the run order. Every call with a stale id, an unknown name or a wrong type does nothing and returns false.

Built-ins, in their default order:

| Effect | Parameters (default) | What it does |
| --- | --- | --- |
| `dof` | `focusDistance` (10), `focusRange` (5), `maxRadius` px (8) | Depth of field from depth (needs depth; skipped without): CoC from linear depth → half-size image → disc blur (gather, a far sample cannot spread over a nearer sharp pixel) → blend by CoC |
| `bloom` | `threshold` (1), `intensity` (0.35), `radius` (1) | Bright part (brightest channel above the threshold) → half-size 13-tap downsample chain → tent upsample, each level added onto the next → added to the image. Same meaning of threshold and strength as the old renderer (`intensity` = its `bloomStrength`) |
| `exposure` | `exposure` (1) | Multiplies the colour (manual) |
| `tonemap` | `mode` int (0) | 0 ACES (fitted, as before), 1 Reinhard, 2 Khronos PBR Neutral, 3 clamp (the old `kLinear`) |
| `grading` | `lift`, `gamma`, `gain` colours (0 / 1 / 1), `saturation` (1), `contrast` (1, around middle grey), `lutContribution` (1), texture `lut` | Lift / gamma / gain, contrast, saturation, then an optional LUT: a strip N·N wide and N high (N slices of blue, red along x, green along y). No LUT set: skipped |
| `outline` | `color` (black; alpha = strength), `thickness` px (1), `depthThreshold` (0.1, relative), `colorThreshold` (0.2) | Lines where linear depth jumps; without depth, where luminance jumps (2D) |
| `fxaa` | `subpixel` (0.75), `edgeThreshold` (0.125), `edgeThresholdMin` (0.0312) | FXAA 3.11-style: edge direction, search along the edge (4 / 8 / 12 steps by quality), blend across it, sub-pixel smoothing |
| `pixelate` | `cellSize` px (4) | Each cell shows the source pixel at its centre |
| `palette` | `count` int (4), `color0` … `color15` | Every pixel becomes the nearest palette colour (default: four greens) |
| `chromatic` | `amount` px (4) | Red and blue sampled shifted outward / inward, 0 in the centre, `amount` pixels at the corners |
| `crt` | `curvature` (0.1), `scanlines` (0.3), `scanlineSize` px (3) | Barrel curvature (black outside the screen) and scanlines |
| `vignette` | `intensity` (0.4), `inner` (0.3), `outer` (0.85), `color` (black) | Fades towards `color` between `inner` and `outer` distance from the centre (in uv), as the old renderer |
| `grain` | `intensity` (0.05), `size` px (1.5) | Noise from the pixel and `floor(time · 24)`: the same `time` gives the same grain |

The old renderer's single post pass corresponds to the stack bloom → exposure → tonemap → vignette (the default order), at the cost of a few more passes (one per effect plus the bloom chain).

## Custom effects

```cpp
postfx->registerEffect({.name = "underwater", .shader = "underwater", .entry = "fragment_main",
                        .parameters = {{.name = "tint", .type = zigzag::EPostParamType::kColor, .defaultValue = glm::vec4{0, 0.3f, 0.5f, 1}},
                                       {.name = "caustics", .type = zigzag::EPostParamType::kTexture, .defaultValue = zigzag::GpuTextureHandle_t{}}},
                        .requiresDepth = false,
                        .place = zigzag::EPostPlace::kBefore, .relativeTo = zigzag::kPostTonemap});
```

The game writes `shaders/underwater.hlsl`: it includes `postfx_common.hlsli` and returns `postOutput(colour)` from the entry. Bindings (all the shader's own, nothing else to set up):

| Binding | What |
| --- | --- |
| `t0` / `sampleInput(uv)` | The colour so far (linear filtering, clamp) |
| `t1` / `sampleDepth(uv)`, `linearDepth(d)`, `hasDepth()` | Depth (white = far when the frame has none) |
| `t2` … `t5` (`postTexture0..3`) | Texture parameters in declaration order (white 1×1 when not set) |
| `b0` `PostFrame_t` | `postSize` (target w, h, 1/w, 1/h), `postSource` (t0's), `postTime` (time, quality, has depth, encode), `postCamera` (near, far, orthographic) |
| `b1` `postParams[n]` | Non-texture parameters in declaration order, one float4 each (float / int in `.x`) |

A registered effect is added to the default order and to every existing stack (disabled). Until its shader is ready (or when it failed: `lastError()`), it is skipped; `ready()` is false until every shader, custom ones included, is on the GPU; `effectReady(name)` says it of one effect, so a game can show another one instead of a broken one. Limits: `kPostMaxParams` (63) non-texture and `kPostMaxTextures` (4) texture parameters, `kPostMaxPrePasses` (32) pre-passes, `kPostMaxPassImages` (8) pre-pass images in one pass, 16 textures in one pass. A bad description is refused with the effect's name and the reason in `lastError()`. The fixture `assets/shaders/test_postfx_invert.hlsl` is a minimal example.

### The sun's shadows in an effect

With `.sunShadow = true` an effect also gets the sun of the view being drawn and its shadow atlas, e.g. for fog that the sun lights. The shader includes `postfx_sun.hlsli`:

| Name | What |
| --- | --- |
| `postWorldPosition(uv, depth)` | World position of a depth buffer value |
| `postSunLit(position)` | 1 where the sun reaches a world position, 0 in shadow (one tap; lit past `shadow_distance`) |
| `postSunStoredDepth(atlasUv)` | The atlas as plain depth |
| `postSunDirection`, `postSunColor` | `xyz` the direction the light travels, `w` cascades (0: no shadow); `rgb` linear colour times intensity, `w` 1 / atlas size |
| `postSunMatrices`, `postSunRects`, `postSunSplits`, `postSunBias` | Per cascade: world → atlas uv + depth, atlas rectangle, far view depth, depth bias |

```hlsl
#include "postfx_common.hlsli"
#include "postfx_sun.hlsli"

float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    float3 eye = postWorldPosition(input.uv, 0.0);
    float3 surface = postWorldPosition(input.uv, sampleDepth(input.uv));
    float lit = 0.0;
    for (int i = 0; i < 16; ++i) {
        lit += postSunLit(lerp(eye, surface, (i + 0.5) / 16.0)) / 16.0;
    }
    return postOutput(float4(sampleInput(input.uv).rgb + postSunColor.rgb * lit * postParams[0].x, 1.0));
}
```

It uses `t6` and `b2`, so the 4 textures and 63 parameters stay the effect's own. The atlas is shared by all views; the renderer runs a view's effects before it draws the next view's shadows, so the data always belongs to that view and frame. Who calls `IPostFx::render` without the renderer fills `PostRenderDesc_t::sun`, `view` and `projection`; without them the effect sees no sun (colour 0, everything lit). Nothing is bound for an effect without the flag.

### Several passes, and the view's matrices

`.prePasses` lists passes that run before the effect's own one, each into its own image: a depth pyramid, a smaller copy of the scene, a colour table.

```cpp
desc.prePasses = {{.entry = "fragment_table", .width = 1024, .height = 32},         // a fixed size
                  {.entry = "fragment_half", .halvings = 1},                          // half of the input
                  {.shader = "my_pyramid", .entry = "fragment_mip1", .powerOfTwo = true, .halvings = 2}};
```

- A pre-pass has the same bindings as the effect (`t0` is the effect's input colour, `b1` its parameters) plus images of the pre-passes before it. `postSize` is the size of its own image. It returns the raw value, not `postOutput`.
- `postfx_passes.hlsli` declares the images: number n is `postPass<n>` at `t7 + n`, with linear filtering (use `Load` for exact texels; 32 bit float images are never filtered). An image cannot be read by the pass that draws it.
- `.images` lists the pre-passes that a pass reads: `{4, 2}` puts the image of pre-pass 4 into `postPass0` and that of 2 into `postPass1`. Empty means all before it. A pass reads at most 8, so later passes of a longer chain need the list, and so does the effect's own pass (`PostEffectDesc_t::images`).
- The size counts from the frame's input, the scene picture. With `.sourceSize = true` it counts from the picture that the effect receives, which is larger when `render_scale` is below 1 and an effect before it has already drawn at the output size. A pass that filters the finished picture (antialiasing, sharpening) needs this, or the result is softer.
- With `.outputSize = true` it counts from the output of `render`: for a pass that enlarges the scene picture itself, or keeps an image as large as the finished picture.
- `.widthHalvings` and `.heightHalvings` halve one side further, on top of `.halvings`: `{.halvings = 1, .heightHalvings = 1}` is half as wide and a quarter as high as the picture. A side with a fixed size ignores them.
- `.format` is the format of the image, by default RGBA16F. It must be a colour format that the device can draw into.
- `.setup` is a function that fills the pass's own uniform block, for constants that are worked out on the CPU (filter weights). It is bound at `b1` in place of the parameters (in a compute pass beside them); the shader declares its own `cbuffer` there. The function gets the sizes, the quality, the `render` argument and `IPostFx`, whose `value()` gives the parameters; `context.effect` is the name of the effect that runs, so one function serves the same effect registered under several names. It returns the bytes used (at most `kGpuMaxUniformBytes`), the rest of the block is 0. Returning 0 skips the pass: its image is white for passes that read it, and is not published.
- The images come from the pool of intermediate targets. They live for this one run of the effect, a published image until the last effect of this `render`, and one with `.keep` until the next frame (below). When one cannot be made, the effect copies its input.
- A disabled effect runs no pre-pass and holds no image.

With `.viewMatrices = true` the shaders include `postfx_view.hlsli`: `postView`, `postProjection`, `postInverseView` (its last column is the eye) and `postInverseProjection` of the view being drawn, then `postPreviousView`, `postPreviousProjection` and `postJitter` (below). Who calls `IPostFx::render` without the renderer fills `PostRenderDesc_t::view` and `projection`. The fixture `assets/shaders/test_postfx_passes.hlsl` uses both.

### Images for other effects

A pre-pass with `.publish = "name"` gives its image to the effects that run later in the same `render`. Such an effect lists the name in `.reads`, with the value it sees when nobody published it. Here the tone mapping adds the bloom itself:

```cpp
// Makes the image "bloom" and leaves the picture alone.
postfx->registerEffect({.name = "soft_bloom", .shader = "soft_bloom",
                        .parameters = {{.name = "radius", .type = zigzag::EPostParamType::kFloat, .defaultValue = 4.0f}},
                        .prePasses = {{.entry = "fragment_bright", .halvings = 1},
                                      {.entry = "fragment_blur_x", .halvings = 1, .images = {0}, .setup = blurWeights},
                                      {.entry = "fragment_blur_y", .halvings = 1, .images = {1}, .publish = "bloom", .setup = blurWeights}},
                        .imagesOnly = true});

postfx->registerEffect({.name = "film", .shader = "film",
                        .place = zigzag::EPostPlace::kAfter,
                        .reads = {{.image = "bloom", .fallback = 0.0f}}});
```

```hlsl
#include "postfx_common.hlsli"
#include "postfx_inputs.hlsli"

float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    float3 color = sampleInput(input.uv).rgb + postRead0.SampleLevel(postRead0Sampler, input.uv, 0.0).rgb;
    return postOutput(float4(color / (1.0 + color), 1.0));
}
```

- `postRead<n>` is read n, in every pass of the effect. `postfx_inputs.hlsli` declares only the reads that the effect lists, so a wrong number does not compile.
- With `.imagesOnly = true` an effect has no pass of its own (`entry` is not used, `shader` only for pre-passes that name none). It runs only when an enabled effect after it reads one of its images, so switching the reader off switches the maker off.
- The publisher off, its shader not ready or its pass skipped: the fallback, without a message. A publisher that runs after the reader, or a name that no registered effect publishes: the fallback, and `lastError()` and the log name the effect and the image once. `.optional = true` on a read says that nobody has to register a publisher, then only the wrong order is reported.
- Several effects may publish the same name: the last one before the reader counts. This is how a game replaces the bloom of a tone mapping by its own.
- `registerEffect` refuses: more than 16 textures in one pass (7 fixed, then the pass's images, the surface with `kSurface`, the motion with `kMotion`, the opaque picture with `kOpaque`, the reads, the kept images), a pass that reads an image not drawn before it, a repeated name, an effect that reads its own image, and effects that need each other's images in a circle (over all registered effects, enabled or not).
- A picture-sized image costs memory for the whole `render`; publish the small one.

The fixtures are `test_postfx_publish.hlsl` and `test_postfx_read.hlsl`.

### Images kept from frame to frame

A pre-pass with `.keep = true` finds its own image of the last frame again: for eye adaptation, or anything that builds up over frames.

```cpp
postfx->registerEffect({.name = "adapt", .shader = "adapt",
                        .prePasses = {{.entry = "fragment_adapt", .width = 1, .height = 1, .publish = "exposure", .keep = true}},
                        .imagesOnly = true});

postfx->render({.stack = stack, .input = hdrColor, .output = output,
                .deltaSeconds = delta, .historyId = 1, .historyValid = !firstFrame && !cameraJumped});
```

```hlsl
#include "postfx_common.hlsli"
#include "postfx_inputs.hlsli"

float4 fragment_adapt(PostVertexOut_t input) : SV_Target0 {
    float now = luminance(sampleInput(float2(0.5, 0.5)).rgb);
    float before = postKept0.SampleLevel(postKept0Sampler, input.uv, 0.0).r;
    return postHistoryValid() ? lerp(before, now, 0.05) : now;
}
```

- `postKept<n>` is the image of the n-th pass with `.keep`, in every pass of the effect. `postfx_inputs.hlsli` declares only those that exist.
- The images belong to a stack and a `historyId`. The caller of `render` gives each camera its own number, the same every frame, and renders it once per frame. With 0 nothing is kept.
- `postHistoryValid()` is false, and every kept image of the effect is a 1×1 image of 0, when `historyValid` is false (first frame, camera cut), when the effect or one of its kept passes did not run in the last frame of the view, or when an image has a new size. An effect must work without history.
- An image is freed when its pass does not run in a frame of the view, when the size changes, when the stack is destroyed, and after more than 3 `pump()` calls without a frame of the view. While the effect runs, each view holds one image per kept pass; a second one to draw into comes from the pool.
- Through `IRenderer` the view sets it: `ViewDesc_t::historyId` and `cameraCut` ([rendering.md](rendering.md), "The history of a view"). The 2D renderer keeps nothing.

### Compute passes

A pre-pass with `.compute = true` is a compute shader that writes every pixel of its image, for work that a full-screen draw cannot do. With `.depth` above 1 the image is a 3D image.

```cpp
desc.prePasses = {{.entry = "compute_grid", .width = 32, .height = 18, .compute = true, .depth = 16},
                  {.entry = "compute_blur", .compute = true}};
```

```hlsl
#include "postfx_compute.hlsli"
#include "postfx_passes.hlsli"

#ifdef POST_ENTRY_compute_grid
POST_IMAGE(postInput, 0)
POST_IMAGE(postDepth, 1)

[numthreads(4, 4, 4)]
void compute_grid(uint3 id : SV_DispatchThreadID) {
    float2 uv = (float2(id.xy) + 0.5) * postSize.zw;
    postTargetVolume[id] = postInput.SampleLevel(postInputSampler, uv, 0.0) * postDepth.SampleLevel(postDepthSampler, uv, 0.0).r;
}
#endif

#ifdef POST_ENTRY_compute_blur
POST_VOLUME(postPass0Volume, 0)

[numthreads(8, 8, 1)]
void compute_blur(uint3 id : SV_DispatchThreadID) {
    float2 uv = (float2(id.xy) + 0.5) * postSize.zw;
    postTarget[id.xy] = postPass0Volume.SampleLevel(postPass0VolumeSampler, float3(uv, 0.5), 0.0);
}
#endif
```

- The number of thread groups follows from the size and `[numthreads]`. The last groups may reach over the edge; writes there do nothing.
- The entry writes `postTarget`, or `postTargetVolume` in a pass with a depth, and nothing else.
- Compute registers have no gaps, so an entry gets only the textures that it reads. `POST_IMAGE(name, register)` and `POST_VOLUME(name, register)` declare them under the names of the fragment passes. The compiler counts everything the file declares, so each compute entry is in a file of its own, or in `#ifdef POST_ENTRY_<entry>` with its images (defined for the compute passes, and for every pass of an effect with 3D images).
- Uniform blocks: `b0` and `b1` as in a fragment pass, but in `space2`. From `b2` on, without a gap: a block of the pass's own, under any name, that `.setup` fills (it does not replace the parameters here), and the view's matrices from `postfx_view.hlsli`, at `b2` or at the register defined as `POST_VIEW_SLOT` (no flag needed). `postfx_sun.hlsli` is for fragment passes.
- A 3D image is `postPass<n>Volume` (or `postKept<n>Volume`) in the other passes of the effect, fragment passes included. It cannot be published. The 2D name does not exist then, so a mistake does not compile.
- `registerEffect` refuses a compute pass on a device without compute, a format it cannot write, and a `.depth` without `.compute`. A compute shader that reads a name its pass does not have fails with the name in `lastError()`.

The fixture is `test_postfx_compute.hlsl`.

### At the size of the scene

With `.stage = EPostStage::kScene` an effect draws the picture at the size of `PostRenderDesc_t::input`, before a kOutput effect enlarges it. At `render_scale` 0.5 it shades a quarter of the pixels.

- Such effects must run before every enabled kOutput effect that draws. One that does not is skipped, and `lastError()` names both once. The built-ins are kOutput, so give it a place at the start (`.place = kBefore, .relativeTo = ""`) or use `setOrder`.
- When only kScene effects run and the sizes differ, the last picture is scaled into the output at the end.
- Pre-passes count their size from the scene picture in both stages, unless they set `.sourceSize`.

### Before the scene is lit

With `.stage = EPostStage::kLight` an effect runs between the surface pass and the colour pass and publishes how much light reaches each pixel, for the lit shaders (`docs/lighting.md`, Screen occlusion; the variable `light_screen_occlusion` must be on at the start):

```cpp
postfx->registerEffect({.name = "corners", .shader = "corners",
                        .prePasses = {{.entry = "fragment_corners", .format = zigzag::EGpuFormat::kRg8Unorm, .publish = zigzag::kPostLightOcclusion}},
                        .imagesOnly = true, .needs = zigzag::EPostNeed::kSurface, .stage = zigzag::EPostStage::kLight});
```

- r: ambient light, g: the first directional light, 1 all of it.
- t1 is the depth of the opaque scene. There is no picture yet: t0 is white, `sampleInput()` gives 1. `.imagesOnly` is a must and `kSurface` the only need; motion, jitter and the opaque picture do not exist yet. The previous matrices and kept images work, so an effect can follow the camera from frame to frame, but not what moved by itself.
- Several such effects make a chain: one that lists `kPostLightOcclusion` in `.reads` gets what the one before it made and publishes the changed image. One whose image is replaced unread does not run.
- Effects of the other stages may read the image too.
- `IRenderer` calls `renderLight()`. Who draws without it calls that between its depth pass and its lights, then `render()` for the same view.

### What an effect needs from the renderer

`.needs` names what the renderer must prepare: `kSurface`, `kMotion`, `kOpaque`, `kJitter` (with `.jitterSamples`). `needs(stack, position)` gives the union of the effects that a `render` at this camera position would run, so a renderer prepares nothing for effects that are off. `PostRenderDesc_t` has the fields for the results. `IRenderer` asks for every view and serves `kSurface` and `kOpaque`, and for views with a `historyId` also `kMotion` and `kJitter`.

With `kSurface` every pass of the effect can read the surface under a pixel: world normal, roughness, reflectance.

```cpp
desc.needs = zigzag::EPostNeed::kSurface;
```

```hlsl
#include "postfx_common.hlsli"
#include "postfx_surface.hlsli"

float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    PostSurface_t surface = sampleSurface(input.uv);
    if (!surface.drawn) {                       // the sky, or a material that is not in the surface pass
        return postOutput(sampleInput(input.uv));
    }
    return postOutput(float4(surface.normal * 0.5 + 0.5, 1.0));
}
```

- `surface.reflectance` is 0 where the material does not know it (materials without a surface shader; their `roughness` is 1). Transparent things are not in the image: it shows what lies behind them. Which material writes what: [materials.md](materials.md), "The surface shader".
- The image `postSurface` has the size of the scene picture. Read single texels (`sampleSurface` does): mixed normals decode to nonsense.
- A compute pass declares `POST_IMAGE(postSurface, n)` and calls `decodeSurface(postSurface.Load(int3(pixel, 0)))`.
- Who calls `render` without the renderer hands the image over as `PostRenderDesc_t::surface`; without one, `drawn` is false everywhere.

The fixture is `test_postfx_surface.hlsl`.

With `kMotion` every pass of the effect can ask where the point under a pixel was one frame ago, whoever moved: the camera, the thing, its bones, the wind.

```hlsl
#include "postfx_common.hlsli"
#include "postfx_motion.hlsli"

float4 fragment_main(PostVertexOut_t input) : SV_Target0 {
    float2 previousUv = input.uv - sampleMotion(input.uv);  // where to read an image of the last frame
    return postOutput(sampleInput(previousUv));
}
```

- The value is uv now minus uv one frame ago, +x right and +y down, both without the jitter. It is 0 everywhere in a frame of the view without a last one (the first, a camera cut, a new size), and for a view without a `historyId`.
- Outside of 0..1 `previousUv` was not on the last picture. Whether something else covered the point there, the effect finds out itself.
- The image `postMotion` has the size of the scene picture, with point filtering. Half floats: a motion of 200 pixels is exact to about 0.06 pixels at a width of 1920, a smaller one better.
- The sky is infinitely far away: it moves when the camera turns, not when it walks.
- Transparent things, particles and text have the motion of what lies behind them. What a game must do for things that move: [rendering.md](rendering.md), "Motion pass".
- A compute pass declares `POST_IMAGE(postMotion, n)`.
- Who calls `render` without the renderer hands the image over as `PostRenderDesc_t::motion`; without one it is 0.

The fixture is `test_postfx_motion.hlsl`.

With `kOpaque` every pass of the effect can read the scene picture as it was before the transparent draws, text, debug lines and the overlay queue: `sampleOpaque(uv)` of `postfx_opaque.hlsli`, or `POST_IMAGE(postOpaque, n)` in a compute pass. Where it differs from the scene picture, the pixel shows something that the depth and the motion image know nothing about: a tracer, smoke, a pane. An effect that mixes the last frames into the picture lets the new frame count more there. The renderer copies the picture once and splits the colour pass in two for it, only in views that draw something of these. Without them the image is the scene picture itself, and so it is for a `render` without `PostRenderDesc_t::opaque`. The fixture is `test_postfx_opaque.hlsl`.

`IRenderer` also fills `previousView`, `previousProjection`, `jitter`, `previousJitter`, `deltaSeconds` and `historyFrames`, a count of the frames of the view for noise that changes with each of them (setup functions read it). Shaders read the first four from `postfx_view.hlsli`: `postPreviousView`, `postPreviousProjection`, `postJitter` (`xy` this frame, `zw` the last one, in pixels of the scene picture). They hold the last frame only while `postHistoryValid()`. Both projections contain the jitter of their own frame. A pixel at `uv` whose surface stood still was, in a picture without jitter, at `uv - jitter / size` in this frame and at `previousUv - previousJitter / size` in the last one, where `previousUv` comes from the two previous matrices.

## Volumes

```cpp
zigzag::PostVolumeId_t cave = postfx->createVolume(stack, {.shape = zigzag::EPostVolumeShape::kBox,
                                                           .center = {10, 0, 0}, .halfExtents = {5, 3, 5},
                                                           .blendDistance = 2.0f, .priority = 1});
postfx->overrideValue(cave, zigzag::kPostExposure, "exposure", 2.5f);
postfx->overrideEnabled(cave, zigzag::kPostVignette, true);
```

Global, axis-aligned box and sphere volumes belong to one stack (destroyed with it). The weight at the camera position is 1 inside, falls linearly to 0 over `blendDistance` outside, times the volume's `weight`. `resolve(stack, position)` (render() calls it with `camera.position`) starts from the stack's settings and applies the volumes from low to high priority (equal: creation order): floats and vectors are interpolated by the weight, ints / textures / enabled flags switch when the weight reaches 0.5. `enabled(stack, effect)` and `value(stack, effect, name)` read the result of the last resolve. The engine blends; which values a place gets is the game's decision.

## Targets, variables, numbers

- Intermediate targets are RGBA16F at the output size (bloom levels and the depth-of-field images at half sizes and below, pre-passes at the size and format they ask for), pooled, and freed after 8 `render` calls without use, so they follow a resize. The last effect writes straight into the output.
- Variables (on the `IVars` given to `initialize`): `postfx_enable` (bool, on), `postfx_quality` (0..2, 1: bloom levels 3 / 5 / 7, FXAA search steps 4 / 8 / 12, depth-of-field taps 8 / 16 / 24), and `postfx_<effect>` for every built-in (bool, on: off skips the effect in every stack).
- `stats()`: passes (draws and compute passes), effects that ran, pixels shaded and whether it copied, for the last `render`; targets and their bytes alive now.
- Without `graphics` the module still keeps stacks and volumes and resolves them (tools, tests); `render` does nothing.

## Not done

- **Auto exposure**: no built-in effect. A custom one can keep its image between frames, for views with a `historyId`.
- **SSAO**: post-multiplying the finished image darkens direct light too; done properly it is an input to the ambient term of lighting / materials, and the surface pass gives it the normals. Left out instead of a half effect.
- **Motion blur** and **TAA**: no built-in effect. A custom one has all it needs: `kMotion`, `kJitter` and kept images.
- Volumes are axis-aligned (no rotated boxes) and per stack (a second camera adds its own).

## Tests

`src/tests/e2e/postfx_test.cpp`. `PostFxSettings` (no GPU): new stack contents, typed setters, sphere / box / priority / discrete volume blending, `setOrder`, custom effect placement, refused effects (textures, images, names, circles), stale ids. `PostFxRender` (off-screen device, skipped without one; shaders compiled through `shadercompiler` + `shaders`): the empty stack copies exactly, exposure, every tonemapper, vignette, bloom spread, bloom levels by quality, pixelate blocks, palette colours only, saturation 0 is grey, chromatic aberration at the edge, FXAA on a hard diagonal, deterministic grain, order, a custom effect at its place, pre-passes, their sizes per side, image lists, formats and setup functions (which know the effect's name), images between effects and their fallbacks, images kept per view and when they are freed, effects at the size of the scene, the union of needs, compute passes with a 3D image and their refusals, volumes by camera position, targets after a resize, variables, stale stack, no shaders → copy. `SunShadow` in `window_test.cpp` (needs a display): a lit and a shadowed point through the renderer, also with several views in one frame, and a sun without shadows.
