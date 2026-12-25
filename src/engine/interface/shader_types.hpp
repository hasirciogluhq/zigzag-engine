#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zigzag {

// Shader types shared by the toolchain (i_shader_compiler.hpp), the library (i_shaders.hpp) and every module that
// describes or creates shaders: stage, target, defines, reflection, bytecode, errors.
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
//   - Compute, each space numbered from 0 without a gap (the compiler rejects anything else):
//       space0  t<n> / s<n>  textures (+ their samplers), then read-only storage buffers
//       space1  u<n>         written textures (RWTexture2D, RWTexture3D), then written buffers (RWStructuredBuffer)
//       space2  b<n>         uniform blocks
//     In MSL the written resources come after the read-only ones: texture(samplerCount() + n), buffer(uniform blocks
//     + read-only buffers + n). A written texture needs no format attribute; do not read from it in the same shader.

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
    // Of those, the ones a compute shader writes.
    [[nodiscard]] uint32_t writeTextureCount() const { return countWritten(storageTextures); }
    [[nodiscard]] uint32_t writeBufferCount() const { return countWritten(storageBuffers); }

    [[nodiscard]] static uint32_t countWritten(const std::vector<ShaderResource_t>& resources) {
        uint32_t count = 0;
        for (const ShaderResource_t& resource : resources) {
            count += resource.readOnly ? 0 : 1;
        }
        return count;
    }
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

}  // namespace zigzag
