#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_shaders.hpp"

#include <span>
#include <string>

namespace zigzag {

// Between shaders.dll and graphics.dll: a shader of the library as a GPU shader object.

// The bytecode target a device takes (GpuCaps_t::shaderFormat).
[[nodiscard]] constexpr EShaderTarget shaderTargetOf(EGpuShaderFormat format) {
    switch (format) {
        case EGpuShaderFormat::kSpirv: return EShaderTarget::kSpirv;
        case EGpuShaderFormat::kMsl: return EShaderTarget::kMsl;
        case EGpuShaderFormat::kDxil: return EShaderTarget::kDxil;
    }
    return EShaderTarget::kSpirv;
}

// Bytecode + reflection -> what createShader() takes. The result points into `code` and `name`.
[[nodiscard]] inline GpuShaderDesc_t gpuShaderDescOf(const ShaderBytecode_t& code, const ShaderReflection_t& reflection, EGpuShaderFormat format,
                                                     EShaderStage stage, const char* name) {
    return {.stage = stage,
            .format = format,
            .code = std::as_bytes(std::span{code.bytes}),
            .entryPoint = code.entry.c_str(),
            .uniformBufferCount = reflection.uniformBufferCount(),
            .samplerCount = reflection.samplerCount(),
            .storageBufferCount = reflection.storageBufferCount() - reflection.writeBufferCount(),
            .debugName = name,
            .writeTextureCount = reflection.writeTextureCount(),
            .writeBufferCount = reflection.writeBufferCount(),
            .threadCount = reflection.threadCount};
}

// Bytecode + reflection of a ready shader -> GPU shader. Invalid handle: `error` says why (untouched on success).
[[nodiscard]] inline GpuShaderHandle_t makeGpuShader(IGraphics& graphics, const IShaders& shaders, ShaderId_t id, EShaderStage stage,
                                                     const char* name, std::string& error) {
    const EGpuShaderFormat format = graphics.capabilities().shaderFormat;
    const ShaderBytecode_t* code = shaders.bytecode(id, shaderTargetOf(format));
    const ShaderReflection_t* reflection = shaders.reflection(id);
    if (code == nullptr || reflection == nullptr) {
        error = "no bytecode for this device's shader format";
        return {};
    }
    const GpuShaderHandle_t shader = graphics.createShader(gpuShaderDescOf(*code, *reflection, format, stage, name));
    if (!shader.valid()) {
        error = graphics.lastError();
    }
    return shader;
}

}  // namespace zigzag
