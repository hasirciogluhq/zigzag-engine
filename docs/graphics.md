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

`GraphicsDesc_t::backend`: `kAuto` (Metal on macOS, Vulkan on Windows and Linux), or `kMetal` / `kVulkan` / `kD3D12`. The backend that runs and the shader format it wants are in `capabilities()`.

## What it gives

| Need | Use |
| --- | --- |
| Device | `initialize`, `shutdown`, `lastError`, `setVsync`, `resize` (SDL_GPU follows the window itself), `waitIdle` |
| Limits | `capabilities()`: backend + name, `shaderFormat` (SPIR-V / MSL / DXIL), swapchain and depth format, max texture size, colour targets, uniform bytes, texture slots, depth range 0..1, `compute`, `maxTexture3dSize` (0: no 3D textures); `supportsFormat(format, usage)`, `supportsStorageWrite(format)` |
| Numbers | `stats()`: draw calls, render passes, pipeline binds, uploaded bytes since `beginFrame`; compute passes, dispatches; command buffers sent; live buffers / textures / samplers / shaders / pipelines / compute pipelines; destroys still waiting |
| Buffers | `createBuffer({size, usage: vertex / index / storage / storage write, debugName}, data)`. No uniform buffers: uniforms are pushed per draw |
| Textures | `createTexture({width, height, layers, mipLevels (0 = full chain), format, usage: sampled / colour target / depth target / storage write, generateMips, type, depth})`, `textureInfo`. `type = k3d` with `depth` slices makes a 3D texture |
| Samplers | filters, address modes, anisotropy, depth-compare samplers |
| Shaders | `createShader({stage, format, code bytes, entryPoint, uniform / sampler / storage counts})`; `gpuShaderDescOf` in `gpu_shader.hpp` fills it from the reflection |
| Pipelines | `createPipeline`: vertex layout (up to 4 buffers, per-vertex or per-instance), topology, cull, winding, wireframe, depth test / write / compare, depth bias (shadows), up to 4 colour targets each with format + blend (`kAlpha`, `kPremultiplied`, `kAdditive`, `kMultiply`) |
| Frame | `beginFrame` → `GpuFrame_t` (swapchain image as a texture handle, size, format) or nothing; `currentFrame`; `endFrame` presents; `submit` sends recorded work without presenting |
| Drawing | `beginRenderPass` (colour targets with mip / layer, depth target, load / clear / store), `bindPipeline`, `bindVertexBuffer`, `bindIndexBuffer`, `bindTexture` and `bindStorageBuffer` per stage and slot, `setUniformBytes` / `setUniforms<T>` per stage and slot, `setViewport`, `setScissor`, `draw`, `drawIndexed` (instanced), `endRenderPass` |
| Compute | `createComputePipeline`, `beginComputePass` (the textures and buffers it writes), `bindComputePipeline`, `dispatch`, `endComputePass`; textures, storage buffers and uniforms through the same `bind*` / `setUniforms` calls with `EShaderStage::kCompute` |
| Copies | `updateBuffer` (preserve or discard), `uploadTexture` (whole mip or a sub-rectangle), `copyTexture`, `blitTexture` (scaled, any format), `generateMips` |
| GPU times | variable `graphics_gpu_times`, then `gpuTimes()`: an upper bound per pass ([below](#gpu-times)) |
| Debug | debug names on every resource, `pushDebugGroup` / `popDebugGroup`, a render pass with a `debugName` is a group of its own (shown in Xcode / RenderDoc captures) |
| Read back | `readTexture(texture or region)`, `readBuffer`: **submit and wait for the GPU**, tests and tools only |

## Rules

- **One command stream, main thread only.** Modules record one after another in frame order; each ends the passes it begins. Copies are recorded outside a render or compute pass, and the two kinds of pass never overlap.
- **State:** pipeline, textures and storage buffers bound in a pass last until the pass ends; uniforms are copies and stay until set again. A pass starts with viewport and scissor on the whole target (the scissor is always on; there is no per-pipeline switch).
- **Handles** are index + generation. A destroyed handle never resolves again; calls with stale or invalid handles do nothing (a misuse records `lastError`).
- **Deferred destruction:** `destroy` invalidates the handle at once; the GPU object is released after the commands recorded so far are submitted, so a resource used by the frame in flight outlives it.
- **Uploads at creation** (`createBuffer` / `createTexture` with data) are submitted immediately on their own command buffer: the data is there before anything recorded later.
- Pixel data is tightly packed rows, row 0 at the top. Depth textures and the swapchain image cannot be read back.
- No SDL type in the interface: the window crosses as `void*` (`IPlatform::nativeWindow()`).

## Compute

A compute pass names everything it writes, then runs one or more shaders over it. The shader reads through the same calls as a draw, with the stage `kCompute`:

```hlsl
// assets/shaders/half_size.hlsl
Texture2D<float4> source : register(t0, space0);
SamplerState sourceSampler : register(s0, space0);
RWTexture2D<float4> image : register(u0, space1);           // written textures first,
RWStructuredBuffer<uint> histogram : register(u1, space1);  // then written buffers
cbuffer Size : register(b0, space2) { float2 texel; };

[numthreads(8, 8, 1)]
void compute_half(uint3 id : SV_DispatchThreadID) {
    const float4 colour = source.SampleLevel(sourceSampler, (float2(id.xy) + 0.5) * texel, 0);
    image[id.xy] = colour;
    InterlockedAdd(histogram[min(uint(colour.g * 64.0), 63)], 1);
}
```

```cpp
const GpuTextureHandle_t image = graphics->createTexture({.width = w, .height = h, .format = EGpuFormat::kRgba16Float,
                                                          .usage = EGpuTextureUsage::kSampled | EGpuTextureUsage::kStorageWrite}, {});
const GpuBufferHandle_t histogram = graphics->createBuffer({.sizeBytes = 64 * 4, .usage = EGpuBufferUsage::kStorageWrite}, {});
const GpuShaderHandle_t shader = makeGpuShader(*graphics, *shaders, id, EShaderStage::kCompute, "half size", error);
const GpuComputePipelineHandle_t pipeline = graphics->createComputePipeline({.shader = shader, .debugName = "half size"});

graphics->beginComputePass({.textures = {image}, .buffers = {histogram}, .textureCount = 1, .bufferCount = 1, .debugName = "half size"});
graphics->bindComputePipeline(pipeline);
graphics->bindTexture(EShaderStage::kCompute, 0, source, linearClamp);
graphics->setUniforms(EShaderStage::kCompute, 0, texel);
graphics->dispatch((w + 7) / 8, (h + 7) / 8, 1);  // groups, not threads
graphics->endComputePass();
```

- Ask `capabilities().compute` first, and `supportsStorageWrite(format)` for any format but `kRgba8Unorm`, `kRgba16Float`, `kR32Float` and `kRgba32Float`. `kRg16Float` is common but not promised.
- **What a pass writes is read in the next pass.** That holds between two dispatches of one pass too: when the second needs the result of the first, end the pass and begin another. A texture or buffer that is bound for reading and written by the same pass is an error.
- A shader does not read a texture it writes (`RWTexture2D` on the right side of an assignment): only some devices and formats can.
- Written textures are bound at mip 0, layer 0; a 3D texture as a whole.
- At most `kGpuMaxWriteTextures` textures and `kGpuMaxWriteBuffers` buffers per pass.
- `dispatch` checks that everything the shader declares is bound. If not, `lastError` names the slot and nothing runs.
- A buffer that is written by compute and read by a shader has the usage `kStorage | kStorageWrite`.
- A game that uses none of this pays nothing: no pass, no extra binding work per draw.

## 3D textures

`createTexture({.width, .height, .format, .type = EGpuTextureType::k3d, .depth})` is a volume, read in a shader as `Texture3D` (filtered on all three axes, `addressW` of the sampler) and written by compute as `RWTexture3D`. The initial pixels hold every slice, one after another. In `uploadTexture`, `copyTexture`, `blitTexture` (as the source) and `readTexture` the `layer` of a region is the slice. One mip, no array, no render target.

## GPU times

What does a pass cost? SDL_GPU has no timestamps, so there is a measuring mode instead: every pass is put into a command buffer of its own, sent to an idle GPU and waited for. Off by default; hand the device the game's variables once, then switch it at run time:

```cpp
graphics->initialize({.window = platform->nativeWindow(), .vars = vars});   // defines graphics_gpu_times

vars->execute("graphics_gpu_times 1");
vars->commit();                          // counts from the next frame on
// ... after graphics->endFrame():
for (const GpuPassTime_t& pass : graphics->gpuTimes()) {
    ZIGZAG_LOG_INFO("gpu", "{:24} at most {:.2f} ms", pass.name, pass.upperBoundMs);
}
```

The list holds the passes of the last `endFrame`, `submit` or read back that sent any, in the order they ran, named by their `debugName`. What was uploaded, copied, blitted or given mips between two passes is one entry of the kind `kCopy` without a name.

**What the number means:** the wall clock time from handing the pass to the GPU until the CPU knows that it is done.

- It is an **upper bound**, never less than the pass costs. It also contains the way to the GPU and back, which the smallest pass pays too. On an Apple M3 (release build, Metal, smallest of 100) a 512x512 dispatch with next to no work takes 0.12 ms, clearing 1920x1920 pixels 0.22 ms. A pass near these numbers is cheap; how cheap, this mode cannot tell.
- The GPU may run at a lower clock, because it idles between two passes.
- **Do not add the times up to a frame.** In a normal frame passes overlap: the vertex work of one runs beside the pixels of the one before.
- **Use it to compare** two versions of a pass, or a pass with one that does almost nothing, on one machine at one resolution. Take the smallest of many frames, from a release build: noise only adds.
- The frame rate and the CPU profiler mean nothing while it is on.
- Real times come from a capture: Xcode on macOS, RenderDoc elsewhere.

While it is on, the frame is drawn into a texture and copied to the window at the end, because a swapchain image belongs to one command buffer. That copy is not in the list. Debug groups are left out. The picture stays the same. While it is off, nothing of this exists: a frame is one command buffer, as before.

| Name | Type | Default | |
| --- | --- | --- | --- |
| `graphics_gpu_times` | bool | false | Time every pass. Applies from the next frame (off-screen: the next commands) |

## Shaders

Graphics only takes bytecode in the format the backend wants (`capabilities().shaderFormat`). Where that bytecode comes from is `shaders.dll`'s job: HLSL files compiled to SPIR-V or MSL ([shaders.md](shaders.md)). DXIL is not produced yet, so `kD3D12` works only for a game that brings its own DXIL.

## Tests

`src/tests/e2e/graphics_test.cpp` (skipped without a GPU): capabilities, buffer and texture round trips (also a sub-rectangle and array layers), a triangle drawn into an off-screen target and read back pixel by pixel, scissor cuts, deferred destruction, stale handles, presenting to a window. The drawing tests carry MSL and run on Metal only. `compute_test.cpp`: a compute shader that reads two textures and two buffers and writes a 2D image, a 3D image and two buffers, compared value by value; a 3D texture filtered across its slices; RG16F; slice uploads and copies; every misuse with its error. `gpu_times_test.cpp`: one command buffer per frame while off; names, kinds and order while on; a heavy pass against an empty one; frames in a window. `window_test.cpp` runs the renderer on top of graphics, both with the renderer owning the frame and with the host owning it.
