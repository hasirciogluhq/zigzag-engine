#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zigzag {

// shadercompiler.dll interface: the shader toolchain. HLSL source in, bytecode for one backend + reflection + errors
// out. A pure function over bytes: it holds no state, reads no file (includes come through a callback) and may be
// called from any job at the same time. Optional: a shipped game runs from the shader cache without it
// (shaders.dll, i_shaders.hpp).
//
// Binding conventions (the ones SDL_GPU expects; every HLSL file of the engine follows them):
//
//   stage      what                                  HLSL register        SPIR-V set   MSL
//   vertex     textures (+ their samplers)           t<n> / s<n> space0    0           texture(n) / sampler(n)
//   vertex     storage textures, storage buffers     t<n> / u<n> space0    0           after the textures / buffers
//   vertex     uniform blocks                        b<n> space1           1           buffer(n)
//   fragment   textures (+ their samplers)           t<n> / s<n> space2    2           texture(n) / sampler(n)
//   fragment   storage textures, storage buffers     t<n> / u<n> space2    2           after the textures / buffers
//   fragment   uniform blocks                        b<n> space3           3           buffer(n)
//
//   - A uniform block's register number is its SDL_GPU uniform slot (SDL_PushGPUVertexUniformData(cmd, n, ...)).
//   - A texture and the sampler it is read with share one number (t1 + s1): the pair becomes ONE combined image
//     sampler (SDL_GPUTextureSamplerBinding n). The SamplerState declarations disappear from the bytecode, so a
//     texture must always be read with the sampler of its own number.
//   - Vertex inputs: semantic TEXCOORD<n> (or any semantic) in declaration order is location n; give them
//     [[vk::location(n)]] to be explicit. SDL_GPUVertexAttribute::location = n.
//   - Matrices are column_major (HLSL's default), so glm matrices are uploaded as they are and mul(M, v) is M * v.
//   - Compute: read-only resources in space0, read-write in space1, uniform blocks in space2.
//
// Defines the compiler adds to every compile: ZIGZAG_VERTEX / ZIGZAG_FRAGMENT / ZIGZAG_COMPUTE (the stage, value 1)
// and ZIGZAG_SPIRV / ZIGZAG_MSL / ZIGZAG_DXIL (the target, value 1), so one file can hold the resources of
// several stages and declare each only where it is used.

enum class EShaderKind : uint8_t { kVertex, kFragment, kCompute };

// What the bytecode is for. kSpirv: Vulkan (SDL_GPU_SHADERFORMAT_SPIRV). kMsl: Metal source text
// (SDL_GPU_SHADERFORMAT_MSL). kDxil: Direct3D 12 (SDL_GPU_SHADERFORMAT_DXIL).
enum class EShaderTarget : uint8_t { kSpirv, kMsl, kDxil };
inline constexpr std::size_t kShaderTargetCount = 3;

struct ShaderDefine_t {
    std::string name;
    std::string value = "1";

    bool operator==(const ShaderDefine_t&) const = default;
};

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

// --- reflection ---

enum class EShaderValueType : uint8_t { kUnknown, kFloat, kInt, kUint, kBool, kStruct };

struct ShaderVertexInput_t {
    std::string name;
    uint32_t location = 0;
    EShaderValueType type = EShaderValueType::kFloat;
    uint32_t components = 1;  // float3 = 3
};

struct ShaderUniformMember_t {
    std::string name;
    uint32_t offset = 0;  // bytes from the start of the block
    uint32_t size = 0;    // bytes, the whole array for an array
    EShaderValueType type = EShaderValueType::kFloat;
    uint32_t components = 1;  // float4 = 4, float4x4 = 4
    uint32_t columns = 1;     // float4x4 = 4
    uint32_t arraySize = 0;   // 0: not an array
};

struct ShaderUniformBlock_t {
    std::string name;
    uint32_t set = 0;   // SPIR-V descriptor set (1 vertex, 3 fragment)
    uint32_t slot = 0;  // the b<n> register: the SDL_GPU uniform slot
    uint32_t size = 0;  // bytes
    std::vector<ShaderUniformMember_t> members;
};

// A texture, a storage texture or a storage buffer.
struct ShaderResource_t {
    std::string name;
    uint32_t set = 0;
    uint32_t slot = 0;   // the register number: the SDL_GPU binding index
    bool readOnly = true;
};

struct ShaderReflection_t {
    EShaderKind kind = EShaderKind::kVertex;
    std::vector<ShaderVertexInput_t> inputs;  // vertex shaders only, by location
    std::vector<ShaderUniformBlock_t> uniformBlocks;  // by slot
    std::vector<ShaderResource_t> textures;  // combined texture + sampler, by slot
    std::vector<ShaderResource_t> storageTextures;
    std::vector<ShaderResource_t> storageBuffers;
    std::array<uint32_t, 3> threadCount{0, 0, 0};  // compute only: [numthreads(x, y, z)]

    // What SDL_CreateGPUShader asks for: the highest slot used + 1 (a resource the code never reads is left out of
    // the bytecode, so slots may have holes; the caller still binds every slot below the count).
    [[nodiscard]] uint32_t samplerCount() const {
        uint32_t count = 0;
        for (const ShaderResource_t& texture : textures) {
            count = texture.slot + 1 > count ? texture.slot + 1 : count;
        }
        return count;
    }
    [[nodiscard]] uint32_t uniformBufferCount() const {
        uint32_t count = 0;
        for (const ShaderUniformBlock_t& block : uniformBlocks) {
            count = block.slot + 1 > count ? block.slot + 1 : count;
        }
        return count;
    }
    // Storage resources follow the textures in the same set (SDL's order); their slot is the register number.
    [[nodiscard]] uint32_t storageTextureCount() const { return static_cast<uint32_t>(storageTextures.size()); }
    [[nodiscard]] uint32_t storageBufferCount() const { return static_cast<uint32_t>(storageBuffers.size()); }
};

// --- result ---

struct ShaderError_t {
    std::string file;  // the source or include file the error is in; "" when the toolchain does not say
    uint32_t line = 0;  // 1-based; 0 when unknown
    std::string message;
};

// What a backend is handed: kSpirv / kDxil binary, kMsl source text (UTF-8, no terminating zero).
struct ShaderBytecode_t {
    EShaderTarget target = EShaderTarget::kSpirv;
    std::vector<uint8_t> bytes;
    std::string entry;  // the entry point name in `bytes` (a backend may rename it: pass this one to SDL)
};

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
