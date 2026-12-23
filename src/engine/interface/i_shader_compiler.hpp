#pragma once

#include "engine/interface/shader_types.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zigzag {

// shadercompiler.dll interface: the shader toolchain. HLSL source in, bytecode for one backend + reflection + errors
// out. A pure function over bytes: it holds no state, reads no file (includes come through a callback) and may be
// called from any job at the same time. Optional: a shipped game runs from the shader cache without it
// (shaders.dll, i_shaders.hpp). Binding conventions (register spaces, slots): shader_types.hpp.
//
// Defines the compiler adds to every compile: ZIGZAG_VERTEX / ZIGZAG_FRAGMENT / ZIGZAG_COMPUTE (the stage, value 1)
// and ZIGZAG_SPIRV / ZIGZAG_MSL / ZIGZAG_DXIL (the target, value 1), so one file can hold the resources of
// several stages and declare each only where it is used.

struct ShaderCompileDesc_t {
    std::string name;  // the file name shown in errors and handed to the include callback ("shaders/scene.hlsl")
    std::string source;
    std::string entry;  // the HLSL function
    EShaderKind kind = EShaderKind::kVertex;
    std::vector<ShaderDefine_t> defines;
    EShaderTarget target = EShaderTarget::kSpirv;
    bool debugInfo = false;  // keep names and source lines in the bytecode (GPU debuggers)
};

// An #include resolved by the caller: the name errors will show, and the text.
struct ShaderInclude_t {
    std::string name;
    std::string text;
};
// `requested` as written in the #include, `includer` the name of the file that contains it. nullopt: not found
// (the compile fails with an error at the #include line). Called on the compiling thread.
using ShaderIncludeFn = std::optional<ShaderInclude_t> (*)(std::string_view requested, std::string_view includer, void* user);

struct ShaderCompileResult_t {
    ShaderBytecode_t bytecode;  // empty bytes when it failed
    ShaderReflection_t reflection;
    std::vector<ShaderError_t> errors;  // empty when it worked
    std::string log;                    // the toolchain's full text output (warnings included)

    [[nodiscard]] bool ok() const { return errors.empty() && !bytecode.bytes.empty(); }
};

class IShaderCompiler {
public:
    virtual ~IShaderCompiler() = default;

    // Any thread, any number at once. include may be nullptr (then every #include fails).
    [[nodiscard]] virtual ShaderCompileResult_t compile(const ShaderCompileDesc_t& desc, ShaderIncludeFn include,
                                                        void* user) const = 0;
    // Names the toolchain and its versions; part of the shader cache key (a new compiler invalidates old bytecode).
    [[nodiscard]] virtual std::string_view version() const = 0;
    // The targets this build can produce. Compiling for another one fails with an error.
    [[nodiscard]] virtual std::vector<EShaderTarget> targets() const = 0;
};

inline constexpr char kShaderCompilerInterface[] = "ShaderCompiler001";

}  // namespace zigzag
