# 2D drawer (`draw2d.dll`, `Draw2D001`)

The one low-level 2D drawer. The retained GUI (`gui.dll`), the debug UI (`debugui.dll`) and the 2D world renderer (`render2d.dll`) all hand it triangle lists; none of them touches the GPU (decision 3 in [plan.md](plan.md)). It draws through `IGraphics` and gets its shaders from `IShaders`. Interface: `src/engine/interface/i_draw2d.hpp`. Implementation: `src/engine/draw2d/`. Shader: `assets/shaders/draw2d.hlsl`.

## How to use it

```cpp
auto* draw2d = module.getInterface<zigzag::IDraw2D>(zigzag::kDraw2DInterface);
draw2d->initialize({.graphics = graphics, .shaders = shaders});   // starts the shader compile, returns at once

zigzag::Draw2DTexture_t atlas = draw2d->createTexture({.width = 512, .height = 512, .format = zigzag::EDraw2DFormat::kR8}, {});
draw2d->updateTexture(atlas, x, y, w, h, dirtyPixels);           // a dirty rectangle only
zigzag::Draw2DTexture_t scene = draw2d->wrapTexture(zigzag::packGraphicsTexture(sceneTarget), width, height);

// every frame, between IGraphics::beginFrame and endFrame (and after IShaders::pump):
draw2d->submit(list);                                            // copied; the caller keeps its buffers
draw2d->flush(0, frame.width, frame.height);                     // 0: this frame's swapchain image
draw2d->flush(zigzag::packGraphicsTexture(target), w, h);        // or any colour target
```

A list is vertices (`position`, `uv`, `color` as r, g, b, a bytes, straight alpha), 32-bit indices and commands. Each command names a run of indices and its state: texture, mode, blend, scissor, rounded clip, transform. Commands are drawn in order; later lists cover earlier ones. `flush` draws everything submitted since the last flush into the target and forgets it. It never clears: what is in the target stays under the drawing. Call it once per layer.

## Targets and texture handles

`flush` and `wrapTexture` take an IGraphics texture as a `uint64`: `packGraphicsTexture(handle)` puts the generation in the high 32 bits and the index in the low 32 bits (`unpackGraphicsTexture` goes back). A valid handle never packs to 0, so `flush(0, ...)` means the swapchain image of the current frame (`IGraphics::currentFrame()`). Without a current frame (an off-screen device, a minimised window), `flush(0, ...)` draws nothing and says why in `lastError()`. Pipelines are made per target format and blend mode, the first time a flush needs them.

## Modes, blending, clipping

| Mode | Colour |
| --- | --- |
| `kColor` | texture rgba × vertex colour (`kNoDraw2DTexture` is a white 1×1 texture, so: the vertex colour) |
| `kAlpha` | vertex rgb, vertex a × texture r (one-channel coverage: bitmap glyphs) |
| `kSdf` | vertex rgb, vertex a × edge of a one-channel distance field (0.5 = edge). The edge width comes from screen-space derivatives (`fwidth`), so it stays one pixel soft at any scale |

Blend: `kAlpha` (straight alpha over), `kAdditive` (rgb × a added), `kOpaque` (replaces the target, alpha ignored).

- **Scissor** (`width <= 0`: none) is in target pixels, edges rounded to the nearest pixel and cut to the target. A command cut away entirely is skipped.
- **Rounded clip** (`clip.width <= 0`: none) is evaluated in the fragment shader as a rounded-rectangle distance with a 1 px soft edge; pixels fully outside are discarded (so it also works for `kOpaque`).
- **Transform** (`mat3x2`) is applied on the CPU in `submit`: commands with the identity share one copy of the list's vertices; others get a moved copy of the vertex range they use. The GPU state therefore does not depend on the transform, and commands with different transforms still merge.

## Batching

`submit` appends to one frame buffer of vertices and indices. `flush` uploads both once (`kDiscard`, so several flushes per frame never wait for the GPU), merges neighbouring commands whose texture, mode, blend, scissor and clip are equal into one draw, and records one render pass. 100 quads with one state are one draw call; a texture switch splits.

`stats()` describes the last flush: lists and commands as submitted, draw calls after merging, vertices and indices uploaded, texture switches (binds after the first), textures alive.

## Textures

- `createTexture`: RGBA8 or R8, linear or nearest (pixel art), clamp or repeat. `pixels` empty or exactly width × height × bytes per pixel, rows top to bottom.
- `updateTexture`: a rectangle inside the texture; refused outside it or for a wrapped texture.
- `wrapTexture`: a texture IGraphics already owns (a render target, the 3D scene), sampled linear + clamp. `destroyTexture` forgets it without destroying it.
- **Ids are never reused** (a counter from 1). A destroyed or unknown id is ignored everywhere: `updateTexture` returns false, `destroyTexture` does nothing, and a command that names it is skipped at flush.

## Shaders

`initialize` asks `IShaders` for `draw2d` (`vertexMain`, `fragmentMain`) and returns at once. Until both are ready, `flush` draws nothing (the frame's lists are dropped), `stats().drawCalls` is 0 and `lastError()` says "compiling" or the compile error; draw2d never waits for a compile. When the shaders arrive, or a hot reload brings a new version, the shader objects and every pipeline are rebuilt at the next flush; a failed reload keeps the old ones.

Uniforms (pushed per draw, float4 only): vertex slot 0 `targetSize`; fragment slot 0 `clipRect` and `params` (clip radius, mode, clip on). Bindings follow `i_shader_compiler.hpp`.

## Tests

`src/tests/e2e/draw2d_test.cpp` loads `graphics`, `shadercompiler`, `shaders` and `draw2d`, makes an off-screen device, pumps until the draw2d shaders are ready (with a timeout) and checks read-back pixels: solid and textured quads (nearest sampling of a 2×2 texture), `kAlpha` and `kSdf`, alpha / additive / opaque blending against a known background, scissor, rounded clip corners, transforms, draw order, partial texture updates, merging counts, a wrapped render target, an empty flush, a destroyed texture and `flush(0)` without a frame. Without a GPU the tests are skipped.
