# Graphics (`graphics.dll`, `Graphics001`)

The GPU device: swapchain, buffers, textures, samplers, shaders, pipelines and one command stream. It is the **only module that includes SDL_GPU**; every drawing module (`render`, `render2d`, `draw2d`, `materials`, `lighting`, `postfx`) is handed an `IGraphics*` by the host and records through it. It knows nothing about scenes, materials or UI. Interface: `src/engine/interface/i_graphics.hpp`, types in `graphics_types.hpp`. Implementation: `src/engine/graphics/` (`CSdlGpuDevice`).

No module can reach the native device any more: there is no `nativeDevice()` and no way to record raw SDL_GPU commands from outside.

## Wiring (host)

```cpp
auto* platform = queryInterface<IPlatform>(&resolveInterface, kPlatformInterface);
auto* graphics = queryInterface<IGraphics>(&resolveInterface, kGraphicsInterface);

platform->createWindow({...});
graphics->initialize({.window = platform->nativeWindow(), .vsync = true});   // window first, then graphics
// then everything that draws, each handed `graphics` in its description struct:
// shaders, materials, lighting, postfx, draw2d, render / render2d ("Who draws what" in architecture.md)

// every frame the host owns the frame, so every module can draw into it in turn:
if (graphics->beginFrame()) {
    renderer->endFrame();                   // the 3D frame: draws into the open frame, leaves it open
    // render2d, gui (through draw2d) and debugui draw here (graphics->currentFrame())
    graphics->endFrame();                   // submit + present
}
// (a host with nothing but the 3D renderer may call renderer->endFrame() alone: it begins and presents itself)

// shutdown: users first, the device last
graphics->shutdown();
```

`initialize({})` (no window) gives an **off-screen** device: no swapchain, `beginFrame` returns nothing; draw into render targets and call `submit()` or `readTexture()`. Tests and tools use this. SDL_GPU needs SDL's video subsystem, so `initialize` starts it (and `shutdown` releases it); SDL counts these calls, so it does not matter whether `platform.dll` started it first.

`GraphicsDesc_t::backend`: `kAuto` (SDL picks: Metal on macOS, D3D12 on Windows, Vulkan on Linux), or `kMetal` / `kVulkan` / `kD3D12`. The backend that runs and the shader format it wants are in `capabilities()`.

## What it gives

| Need | Use |
| --- | --- |
| Device | `initialize`, `shutdown`, `lastError`, `setVsync`, `resize` (SDL_GPU follows the window itself), `waitIdle` |
| Limits | `capabilities()`: backend + name, `shaderFormat` (SPIR-V / MSL / DXIL), swapchain and depth format, max texture size, colour targets, uniform bytes, texture slots, depth range 0..1; `supportsFormat(format, usage)` |
| Numbers | `stats()`: draw calls, render passes, pipeline binds, uploaded bytes since `beginFrame`; live buffers / textures / samplers / shaders / pipelines; destroys still waiting |
| Buffers | `createBuffer({size, usage: vertex / index / storage, debugName}, data)`. No uniform buffers: uniforms are pushed per draw |
| Textures | `createTexture({width, height, layers, mipLevels (0 = full chain), format, usage: sampled / colour target / depth target, generateMips})`, `textureInfo` |
| Samplers | filters, address modes, anisotropy, depth-compare samplers |
| Shaders | `createShader({stage, format, code bytes, entryPoint, uniform / sampler / storage counts})` |
| Pipelines | `createPipeline`: vertex layout (up to 4 buffers, per-vertex or per-instance), topology, cull, winding, wireframe, depth test / write / compare, depth bias (shadows), up to 4 colour targets each with format + blend (`kAlpha`, `kPremultiplied`, `kAdditive`, `kMultiply`) |
| Frame | `beginFrame` → `GpuFrame_t` (swapchain image as a texture handle, size, format) or nothing; `currentFrame`; `endFrame` presents; `submit` sends recorded work without presenting |
| Drawing | `beginRenderPass` (colour targets with mip / layer, depth target, load / clear / store), `bindPipeline`, `bindVertexBuffer`, `bindIndexBuffer`, `bindTexture` and `bindStorageBuffer` per stage and slot, `setUniformBytes` / `setUniforms<T>` per stage and slot, `setViewport`, `setScissor`, `draw`, `drawIndexed` (instanced), `endRenderPass` |
| Copies | `updateBuffer` (preserve or discard), `uploadTexture` (whole mip or a sub-rectangle), `copyTexture`, `blitTexture` (scaled, any format), `generateMips` |
| Debug | debug names on every resource, `pushDebugGroup` / `popDebugGroup`, a render pass with a `debugName` is a group of its own (shown in Xcode / RenderDoc captures) |
| Read back | `readTexture(texture or region)`, `readBuffer`: **submit and wait for the GPU**, tests and tools only |

## Rules

- **One command stream, main thread only.** Modules record one after another in frame order; each ends the passes it begins. Copies are recorded outside a render pass.
- **State:** pipeline, textures and storage buffers bound in a pass last until the pass ends; uniforms are copies and stay until set again. A pass starts with viewport and scissor on the whole target (the scissor is always on; there is no per-pipeline switch).
- **Handles** are index + generation. A destroyed handle never resolves again; calls with stale or invalid handles do nothing (a misuse records `lastError`).
- **Deferred destruction:** `destroy` invalidates the handle at once; the GPU object is released after the commands recorded so far are submitted, so a resource used by the frame in flight outlives it.
- **Uploads at creation** (`createBuffer` / `createTexture` with data) are submitted immediately on their own command buffer: the data is there before anything recorded later.
- Pixel data is tightly packed rows, row 0 at the top. Depth textures and the swapchain image cannot be read back.
- No SDL type in the interface: the window crosses as `void*` (`IPlatform::nativeWindow()`).

## Shaders

Graphics only takes bytecode in the format the backend wants (`capabilities().shaderFormat`). Where that bytecode comes from is `shaders.dll`'s job: HLSL files compiled to SPIR-V or MSL ([shaders.md](shaders.md)). DXIL is not produced yet, so the D3D12 backend has no shaders; use Vulkan on Windows.

## Tests

`src/tests/e2e/graphics_test.cpp` (skipped without a GPU): capabilities, buffer and texture round trips (also a sub-rectangle and array layers), a triangle drawn into an off-screen target and read back pixel by pixel, scissor cuts, deferred destruction, stale handles, presenting to a window. The drawing tests carry MSL and run on Metal only. `window_test.cpp` runs the renderer on top of graphics, both with the renderer owning the frame and with the host owning it.
