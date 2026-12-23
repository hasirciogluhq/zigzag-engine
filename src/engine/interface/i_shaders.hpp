#pragma once

#include "engine/interface/shader_types.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace zigzag {

class ICompression;
class IShaderCompiler;
class IVars;

// shaders.dll interface: the shader library every drawing module asks. Names -> bytecode + reflection, variants
// (the same file with other defines or another entry), a disk cache, hot reload. Always present; it compiles only
// through the IShaderCompiler it is given, and without one it serves the cache alone (a shipped game).
//
// How a module gets bytecode for the backend it runs on:
//   ShaderId_t id = shaders->load("scene", {.kind = EShaderKind::kFragment, .entry = "fragment_lit"});
//   ... every frame: shaders->pump() (the host), then
//   if (shaders->state(id).state == EShaderState::kReady) {
//       const ShaderBytecode_t* code = shaders->bytecode(id, EShaderTarget::kMsl);   // the target of the device
//       const ShaderReflection_t* info = shaders->reflection(id);                    // counts for SDL_CreateGPUShader
//   }
// makeGpuShader() (gpu_shader.hpp) does that last step: a ready shader -> an IGraphics shader object.
// Sources are "shaders/<name>.hlsl" read through files.dll; an #include "x.hlsli" is looked up next to the including
// file first, then under "shaders/". Binding conventions (register spaces, slots): shader_types.hpp.
//
// Threads: every call is for the main thread. Compiling and cache reads run as jobs on threads.dll; their results
// (and changed files) are applied inside pump(), so bytecode never changes between two pump() calls.

using ShaderId_t = uint32_t;  // 0 is invalid

enum class EShaderState : uint8_t {
    kCompiling,  // a job is reading the cache or compiling; no bytecode yet
    kReady,      // bytecode for every target of the library
    kFailed,     // see ShaderState_t::error; a later hot reload may still make it ready
};

struct ShaderOptions_t {
    EShaderKind kind = EShaderKind::kVertex;
    std::string entry;  // the HLSL function
    std::vector<ShaderDefine_t> defines;  // order does not matter
};

// One shader for compileAll().
struct ShaderRequest_t {
    std::string name;  // "material_lit" = shaders/material_lit.hlsl
    ShaderOptions_t options;
};

struct ShaderState_t {
    EShaderState state = EShaderState::kFailed;
    // Why it failed; for a kReady shader, why the last hot reload failed (the old bytecode stays). "" when all is well.
    std::string error;
    std::vector<ShaderError_t> errors;  // the same with file and line
    uint32_t version = 0;  // goes up each time new bytecode is applied (first compile, hot reload)
};

struct ShaderInfo_t {
    std::string name;
    ShaderOptions_t options;
    uint64_t variantKey = 0;
};

struct ShadersDesc_t {
    IShaderCompiler* compiler = nullptr;  // nullptr: serve the cache only; an uncached shader fails
    IVars* vars = nullptr;                // shader_hot_reload, shader_cache, shader_cache_dir, shader_debug_info
    ICompression* compression = nullptr;  // nullptr: cache files are stored uncompressed
    // The targets every shader is made for (the device's, usually one). Empty: every target the compiler can
    // produce; without a compiler, whatever the cache holds (ready once at least one target was found).
    std::vector<EShaderTarget> targets;
};

struct ShadersStats_t {
    uint32_t shaders = 0;  // ids handed out
    uint32_t ready = 0;
    uint32_t compiling = 0;
    uint32_t failed = 0;
    uint64_t compileJobs = 0;    // jobs that ran the compiler (one per shader and change, all targets inside)
    uint64_t compileErrors = 0;  // of those, the ones that failed
    uint64_t cacheHits = 0;      // shaders served from the disk cache without compiling
    uint64_t cacheWrites = 0;
    uint64_t reloads = 0;        // hot reloads applied (failed ones included)
};

// Called inside pump() whenever a shader's state or bytecode changed (ready, failed, swapped by hot reload).
using ShaderChangedFn = void (*)(ShaderId_t id, void* user);

class IShaders {
public:
    virtual ~IShaders() = default;

    // Calling it again starts over: every shader and id is forgotten (jobs still running are dropped). Defines the
    // variables on desc.vars: shader_hot_reload (bool, on), shader_cache (bool, on), shader_cache_dir (string,
    // "shadercache"), shader_debug_info (bool, off).
    virtual void initialize(const ShadersDesc_t& desc) = 0;
    // nullptr: no compiler from now on (cache only). Shaders already loaded keep their bytecode.
    virtual void setCompiler(IShaderCompiler* compiler) = 0;

    // Returns at once; the bytecode arrives in a later pump(). The same name + options give the same id.
    // 0: a name that is not a safe relative path.
    [[nodiscard]] virtual ShaderId_t load(std::string_view name, const ShaderOptions_t& options) = 0;
    // load() for each, to fill the cache ahead of time (an offline "cook" step). Ids in the same order.
    virtual std::vector<ShaderId_t> compileAll(std::span<const ShaderRequest_t> requests) = 0;
    // The key of a variant: name, kind, entry and the defines (sorted). It names the cache files.
    [[nodiscard]] virtual uint64_t variantKey(std::string_view name, const ShaderOptions_t& options) const = 0;

    // An unknown id gives kFailed with an error.
    [[nodiscard]] virtual ShaderState_t state(ShaderId_t id) const = 0;
    [[nodiscard]] virtual ShaderInfo_t info(ShaderId_t id) const = 0;
    // nullptr: not ready, unknown id, or not made for that target. Valid until the next pump() or initialize().
    [[nodiscard]] virtual const ShaderBytecode_t* bytecode(ShaderId_t id, EShaderTarget target) const = 0;
    [[nodiscard]] virtual const ShaderReflection_t* reflection(ShaderId_t id) const = 0;

    // Hot reload and first arrival. The same fn + user twice is one registration.
    virtual void onChanged(ShaderChangedFn fn, void* user) = 0;
    virtual void removeOnChanged(ShaderChangedFn fn, void* user) = 0;

    // Main thread, once per frame (after files->pump() and threads->pumpMain()): applies finished jobs, starts
    // recompiles for changed source files, calls the onChanged callbacks.
    virtual void pump() = 0;
    // Jobs still running (cache reads and compiles).
    [[nodiscard]] virtual uint32_t pending() const = 0;

    [[nodiscard]] virtual ShadersStats_t stats() const = 0;
};

inline constexpr char kShadersInterface[] = "Shaders001";

}  // namespace zigzag
