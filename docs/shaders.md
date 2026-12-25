# Shaders (`shaders.dll`, `Shaders001`; `shadercompiler.dll`, `ShaderCompiler001`)

Two modules:

| Module | Interface | Holds | Present |
| --- | --- | --- | --- |
| `shaders.dll` | `Shaders001` (`src/engine/interface/i_shaders.hpp`) | The **library**: names → bytecode + reflection, variants, the disk cache, hot reload | Always |
| `shadercompiler.dll` | `ShaderCompiler001` (`src/engine/interface/i_shader_compiler.hpp`) | The **toolchain**: HLSL → bytecode for one backend + reflection + errors. Stateless, reads no file. | Development builds; a shipped game runs from the cache without it |

The types both share (stage, target, defines, reflection, bytecode, errors) and the binding conventions are in `src/engine/interface/shader_types.hpp`. Include `i_shader_compiler.hpp` only to use `IShaderCompiler` itself.

Sources are HLSL under `assets/shaders/` (`<name>.hlsl`, shared code in `.hlsli`).

## The toolchain

**glslang** (its HLSL front end) compiles HLSL to SPIR-V; **SPIRV-Cross** turns SPIR-V into MSL and reads the reflection. Both come from the xmake repository and are linked statically into `shadercompiler.dll` only; no other module sees them.

The plan named SDL_shadercross (DXC + SPIRV-Cross). It is not in the xmake repository, and xmake's `directxshadercompiler` package is "unsupported on macosx/arm64", so DXC is out on our main platform. Consequences:

- `targets()` is `{kSpirv, kMsl}`. Compiling for `kDxil` fails with an error. Direct3D 12 needs DXC (Windows) added behind the same interface later; nothing outside `shadercompiler.dll` changes.
- glslang's HLSL front end does not cover the newest HLSL (templates and most Shader Model 6 features). Everything the engine's shaders use works.
- HLSL keeps every declared resource in the bytecode, used or not. Declare a block or texture only for the stage that reads it (`#ifdef ZIGZAG_VERTEX` / `ZIGZAG_FRAGMENT`).

`version()` names glslang's version and the module's own revision; it is part of the cache check.

## Binding conventions (SDL_GPU)

| Stage | What | HLSL register | SPIR-V set | MSL |
| --- | --- | --- | --- | --- |
| vertex | textures + their samplers | `t<n>` + `s<n>`, `space0` | 0 | `texture(n)` + `sampler(n)` |
| vertex | uniform blocks | `b<n>`, `space1` | 1 | `buffer(n)` |
| fragment | textures + their samplers | `t<n>` + `s<n>`, `space2` | 2 | `texture(n)` + `sampler(n)` |
| fragment | uniform blocks | `b<n>`, `space3` | 3 | `buffer(n)` |
| compute | textures + their samplers, then read-only `StructuredBuffer`s | `t<n>` + `s<n>`, `space0` | 0 | `texture(n)` + `sampler(n)`; `buffer(uniform blocks + i)` |
| compute | written textures (`RWTexture2D`, `RWTexture3D`), then written buffers (`RWStructuredBuffer`) | `u<n>`, `space1` | 1 | `texture(textures + n)`; `buffer(uniform blocks + read-only buffers + i)` |
| compute | uniform blocks | `b<n>`, `space2` | 2 | `buffer(n)` |

- `b<n>` is the SDL uniform slot: `SDL_PushGPUVertexUniformData(cmd, n, ...)` / `SDL_PushGPUFragmentUniformData(cmd, n, ...)`.
- `t<n>` and `s<n>` with the same `n` become **one combined image sampler** (glslang's "upgrade texture, remove sampler" mode): SDL texture-sampler binding `n`. The `SamplerState` declarations vanish from the bytecode, so read each texture only with the sampler of its own number.
- Compute registers count from 0 in each space, in the order of the table and without a gap. Anything else is a compile error that names the resource and the register it needs: Metal has one row of slots for what is read and written, so a wrong number would bind the wrong thing on one backend only.
- A written texture needs no format in the shader. The SPIR-V leaves it open, so one shader writes RGBA8 and RGBA16F (on Vulkan this uses the optional feature `shaderStorageImageWriteWithoutFormat`, which SDL turns on where the device has it).
- `GetDimensions()` of a structured buffer is an error in a compute shader for Metal: pass the count in a uniform block.
- Vertex inputs: `[[vk::location(n)]]` = `SDL_GPUVertexAttribute::location`. MSL gets `[[attribute(n)]]` and `[[stage_in]]`.
- Matrices are `column_major` (HLSL's default): glm matrices are uploaded as they are and `mul(M, v)` is `M * v`.
- Entry points are named after their stage: `vertex_*`, `fragment_*`, `compute_*`. The MSL keeps the name unless Metal reserves it; always pass `ShaderBytecode_t::entry` to SDL, not the HLSL name.
- The compiler defines `ZIGZAG_VERTEX` / `ZIGZAG_FRAGMENT` / `ZIGZAG_COMPUTE` and `ZIGZAG_SPIRV` / `ZIGZAG_MSL` / `ZIGZAG_DXIL` (value 1) in every compile.
- `ShaderReflection_t::samplerCount()` / `uniformBufferCount()` are the highest slot + 1: what `SDL_CreateGPUShader` asks for.

## Using the library

```cpp
shaders->initialize({.compiler = compiler /* may be nullptr */, .vars = vars, .compression = compression,
                     .targets = {EShaderTarget::kMsl}});   // the device's format; empty = every compiler target
ShaderId_t id = shaders->load("my_effect", {.kind = EShaderKind::kFragment, .entry = "fragment_main"});  // shaders/my_effect.hlsl
// every frame (host): files->pump(); threads->pumpMain(); shaders->pump();
if (shaders->state(id).state == EShaderState::kReady) {
    const ShaderBytecode_t* code = shaders->bytecode(id, EShaderTarget::kMsl);  // MSL: source text, no NUL
    const ShaderReflection_t* info = shaders->reflection(id);
}
```

- `load` returns at once; reading the cache and compiling run as one job per shader on `threads.dll`. The result is applied inside `pump()`, so bytecode never changes between two `pump()` calls. Pointers from `bytecode()` / `reflection()` stay valid until the next `pump()` or `initialize()`.
- The same name + options give the same id. `variantKey(name, options)` hashes name, kind, entry and the defines (sorted: order does not matter).
- `state(id)`: `kCompiling`, `kReady` or `kFailed` with `error` (text) and `errors` (file, line, message). `version` goes up each time new bytecode is applied.
- `onChanged(fn, user)`: called inside `pump()` when a shader becomes ready, fails, or is swapped by hot reload.
- `compileAll(requests)`: `load` for each (fills the cache ahead of time, an offline cook step).
- `initialize` again starts over (every id is forgotten); `setCompiler` changes the compiler for later jobs.
- `stats()`: shaders, ready / compiling / failed, `compileJobs` (jobs that ran the compiler), `compileErrors`, `cacheHits`, `cacheWrites`, `reloads`.

`src/engine/interface/gpu_shader.hpp` (header only) turns a ready shader into a GPU shader; every drawing module uses it:

- `shaderTargetOf(format)`: the `EShaderTarget` of a device's `GpuCaps_t::shaderFormat` (for `ShadersDesc_t::targets`).
- `gpuShaderDescOf(code, reflection, format, stage, name)`: what `IGraphics::createShader` takes, filled from the reflection; `makeGpuShader` uses it.
- `makeGpuShader(graphics, shaders, id, stage, name, error)`: bytecode + reflection → `IGraphics::createShader`. An invalid handle means it failed and `error` says why (no bytecode for the device, or the device's error); the caller adds its own prefix and owns the handle.

Sources are read through `files.dll`: `shaders/<name>.hlsl`; an `#include "x"` is looked up next to the including file, then under `shaders/`.

## The disk cache

- One file per variant and target: `<shader_cache_dir>/<16 hex digits>.<spv|msl|dxil>` under the files **write root**. The name is a hash (FNV-1a 64, not cryptographic) of the variant key, the target and the debug flag.
- The file holds the compiler's `version()`, a hash of the source **and every file it includes**, the bytecode, its entry name and the reflection. With `compression.dll` given, the payload is zstd-packed.
- A file counts only when its content hash and compiler version match the current source and compiler. **Without a compiler** any cache file for the variant is used (a shipped game may not even carry the sources); an uncached shader then fails with "not in the shader cache and there is no compiler".
- Read order: the write root (this machine's compiles), then the mounts (a cache shipped with the game, e.g. `assets/shadercache/`).

## Hot reload

`initialize` watches the `shaders` folder through `files.dll`. In `pump()`, every changed file starts a recompile job for each shader that read it (its source or any include). The result is swapped in on the main thread. A failed recompile **keeps the old bytecode**: the state stays `kReady`, `error` / `errors` say why, `onChanged` fires; the next good save clears the error. Needs a compiler and `shader_hot_reload` on.

## Variables (on the `IVars` given to `initialize`)

| Variable | Default | Meaning |
| --- | --- | --- |
| `shader_hot_reload` | on | recompile shaders whose source files change |
| `shader_cache` | on | read and write the disk cache |
| `shader_cache_dir` | `shadercache` | cache folder, relative to the write root |
| `shader_debug_info` | off | compile with debug information (names and lines for GPU debuggers) |

## Where the engine's shaders live

All in `assets/shaders/`, each file owned by the module that loads it (`shaders.dll` itself owns none):

| Files | Owner |
| --- | --- |
| `material_*.hlsl`, `material_*.hlsli` | `materials.dll` (the built-in material templates) |
| `lighting.hlsli` | `lighting.dll` (included by lit materials) |
| `postfx_*.hlsl`, `postfx_*.hlsli` | `postfx.dll` |
| `draw2d.hlsl` | `draw2d.dll` |
| `render_*.hlsl` | `render.dll` (debug lines, world-space text) |
| `test_*.hlsl`, `test_*.hlsli` | test fixtures only (`test_shaders_*` for `shaders_test.cpp`); never loaded by the engine |

Things to know when writing one:

- A depth texture read as `Texture2D<float>` becomes `texture2d<float>` in MSL, not `depth2d<float>` (that needs `SampleCmp`).
- HLSL `fmod` compiles to a floored modulo (glslang's mapping), not C's truncated one: they differ for negative inputs.

## Tests

`src/tests/unit/gpu_shader_test.cpp`: `shaderTargetOf` for every format; `makeGpuShader` with fakes (what the device is given, missing bytecode, a device error).

`src/tests/e2e/shaders_test.cpp` (no display): each stage compiles for SPIR-V and MSL; an error reports file and line, also inside an include; defines change the bytecode; what a compute shader writes gets the Metal slots after what it reads, and a compute register in the wrong place is an error; the include callback resolves nested includes; reflection matches the source (blocks, members, offsets, slots, inputs); every entry of the fixture `test_shaders_mesh.hlsl` (+ `test_shaders_common.hlsli`, with a `SKINNED` variant) compiles for MSL and SPIR-V; many compiles at once from jobs; the library loads a shader for every target; a missing or broken source fails cleanly; the second load is a cache hit (no compile job); variant keys differ; hot reload swaps, a failed recompile keeps the old shader and reports the error; a changed include reloads its users; without a compiler a cached shader loads and an uncached one fails.
