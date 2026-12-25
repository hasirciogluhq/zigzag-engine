#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_shader_compiler.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstring>
#include <expected>
#include <memory>
#include <mutex>

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>
#include <spirv_cross/spirv_msl.hpp>

namespace zigzag {
namespace {

// glslang (its HLSL front end) turns HLSL into SPIR-V; SPIRV-Cross turns SPIR-V into MSL and reads the reflection.
// DXC is not used: it does not build through xmake on macOS arm64 (docs/shaders.md), so there is no DXIL either.

constexpr uint32_t kComputeReadSet = 0;     // compute: textures, then read-only storage buffers
constexpr uint32_t kComputeWriteSet = 1;    // compute: written textures, then written buffers
constexpr uint32_t kComputeUniformSet = 2;  // compute: uniform blocks

// glslang wants InitializeProcess() once per process before any compile; it is never undone (FinalizeProcess at
// DLL unload would race with nothing gained).
void initializeGlslang() {
    static std::once_flag once;
    std::call_once(once, [] { glslang::InitializeProcess(); });
}

EShLanguage languageOf(EShaderKind kind) {
    switch (kind) {
        case EShaderKind::kVertex: return EShLangVertex;
        case EShaderKind::kFragment: return EShLangFragment;
        case EShaderKind::kCompute: return EShLangCompute;
    }
    return EShLangVertex;
}

std::string_view stageDefine(EShaderKind kind) {
    switch (kind) {
        case EShaderKind::kVertex: return "ZIGZAG_VERTEX";
        case EShaderKind::kFragment: return "ZIGZAG_FRAGMENT";
        case EShaderKind::kCompute: return "ZIGZAG_COMPUTE";
    }
    return {};
}

std::string_view targetDefine(EShaderTarget target) {
    switch (target) {
        case EShaderTarget::kSpirv: return "ZIGZAG_SPIRV";
        case EShaderTarget::kMsl: return "ZIGZAG_MSL";
        case EShaderTarget::kDxil: return "ZIGZAG_DXIL";
    }
    return {};
}

// "#define NAME VALUE" lines, the stage and target first. Names are checked so a define cannot inject code.
std::expected<std::string, std::string> preambleOf(const ShaderCompileDesc_t& desc) {
    std::string preamble;
    preamble += "#define " + std::string{stageDefine(desc.kind)} + " 1\n";
    preamble += "#define " + std::string{targetDefine(desc.target)} + " 1\n";
    for (const ShaderDefine_t& define : desc.defines) {
        const bool goodName = !define.name.empty() && !std::isdigit(static_cast<unsigned char>(define.name[0])) &&
                              std::ranges::all_of(define.name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
        if (!goodName || define.value.find_first_of("\r\n") != std::string::npos) {
            return std::unexpected("bad define: " + define.name);
        }
        preamble += "#define " + define.name + " " + define.value + "\n";
    }
    return preamble;
}

// Hands glslang's #include requests to the caller's callback. Owns the texts until glslang releases them.
class CIncluder final : public glslang::TShader::Includer {
public:
    CIncluder(ShaderIncludeFn include, void* user) : m_include(include), m_user(user) {}

    IncludeResult* includeLocal(const char* requested, const char* includer, size_t /*depth*/) override {
        return resolve(requested, includer);
    }
    IncludeResult* includeSystem(const char* requested, const char* includer, size_t /*depth*/) override {
        return resolve(requested, includer);
    }
    void releaseInclude(IncludeResult* result) override {
        std::erase_if(m_results, [result](const std::unique_ptr<Entry>& entry) { return entry->result.get() == result; });
    }

private:
    struct Entry {
        std::string text;
        std::unique_ptr<IncludeResult> result;
    };

    IncludeResult* resolve(const char* requested, const char* includer) {
        if (m_include == nullptr) {
            return nullptr;
        }
        std::optional<ShaderInclude_t> found = m_include(requested, includer != nullptr ? includer : "", m_user);
        if (!found) {
            return nullptr;
        }
        auto entry = std::make_unique<Entry>();
        entry->text = std::move(found->text);
        entry->result = std::make_unique<IncludeResult>(found->name, entry->text.data(), entry->text.size(), nullptr);
        IncludeResult* result = entry->result.get();
        m_results.push_back(std::move(entry));
        return result;
    }

    ShaderIncludeFn m_include;
    void* m_user;
    std::vector<std::unique_ptr<Entry>> m_results;
};

// glslang's log: "ERROR: <file>:<line>: <message>" lines. Anything else that says ERROR keeps file "" and line 0.
std::vector<ShaderError_t> parseErrors(std::string_view log) {
    std::vector<ShaderError_t> errors;
    while (!log.empty()) {
        const std::size_t end = std::min(log.find('\n'), log.size());
        std::string_view line = log.substr(0, end);
        log.remove_prefix(std::min(end + 1, log.size()));
        constexpr std::string_view kError = "ERROR: ";
        if (!line.starts_with(kError)) {
            continue;
        }
        line.remove_prefix(kError.size());
        ShaderError_t error{.message = std::string{line}};
        // "<file>:<line>: <message>": the line number is the last ':'-delimited number before ": ".
        const std::size_t messageAt = line.find(": ");
        if (messageAt != std::string_view::npos) {
            const std::string_view place = line.substr(0, messageAt);
            const std::size_t colon = place.rfind(':');
            uint32_t number = 0;
            if (colon != std::string_view::npos &&
                std::from_chars(place.data() + colon + 1, place.data() + place.size(), number).ec == std::errc{} && number > 0) {
                error.file = std::string{place.substr(0, colon)};
                error.line = number;
                error.message = std::string{line.substr(messageAt + 2)};
            }
        }
        // glslang's summary line ("N compilation errors.  No code generated.") says nothing new.
        if (error.line == 0 && error.message.find("compilation errors") != std::string::npos && !errors.empty()) {
            continue;
        }
        errors.push_back(std::move(error));
    }
    return errors;
}

// --- reflection ---

EShaderValueType valueTypeOf(const spirv_cross::SPIRType& type) {
    using Base = spirv_cross::SPIRType::BaseType;
    switch (type.basetype) {
        case Base::Float:
        case Base::Half:
        case Base::Double: return EShaderValueType::kFloat;
        case Base::Int:
        case Base::Short:
        case Base::Int64: return EShaderValueType::kInt;
        case Base::UInt:
        case Base::UShort:
        case Base::UInt64: return EShaderValueType::kUint;
        case Base::Boolean: return EShaderValueType::kBool;
        case Base::Struct: return EShaderValueType::kStruct;
        default: return EShaderValueType::kUnknown;
    }
}

uint32_t decoration(const spirv_cross::Compiler& compiler, spirv_cross::ID id, spv::Decoration which) {
    return compiler.get_decoration(id, which);
}

ShaderUniformBlock_t uniformBlockOf(const spirv_cross::Compiler& compiler, const spirv_cross::Resource& resource) {
    const spirv_cross::SPIRType& type = compiler.get_type(resource.base_type_id);
    ShaderUniformBlock_t block{.name = compiler.get_name(resource.base_type_id),
                               .set = decoration(compiler, resource.id, spv::DecorationDescriptorSet),
                               .slot = decoration(compiler, resource.id, spv::DecorationBinding),
                               .size = static_cast<uint32_t>(compiler.get_declared_struct_size(type))};
    if (block.name.empty()) {
        block.name = resource.name;
    }
    for (uint32_t i = 0; i < type.member_types.size(); ++i) {
        const spirv_cross::SPIRType& member = compiler.get_type(type.member_types[i]);
        block.members.push_back({.name = compiler.get_member_name(type.self, i),
                                 .offset = compiler.type_struct_member_offset(type, i),
                                 .size = static_cast<uint32_t>(compiler.get_declared_struct_member_size(type, i)),
                                 .type = valueTypeOf(member),
                                 .components = member.vecsize,
                                 .columns = member.columns,
                                 .arraySize = member.array.empty() ? 0u : member.array[0]});
    }
    return block;
}

ShaderResource_t resourceOf(const spirv_cross::Compiler& compiler, const spirv_cross::Resource& resource, bool readOnly) {
    return {.name = resource.name,
            .set = decoration(compiler, resource.id, spv::DecorationDescriptorSet),
            .slot = decoration(compiler, resource.id, spv::DecorationBinding),
            .readOnly = readOnly};
}

ShaderReflection_t reflect(const spirv_cross::Compiler& compiler, EShaderKind kind) {
    const spirv_cross::ShaderResources resources = compiler.get_shader_resources();
    ShaderReflection_t reflection{.kind = kind};
    if (kind == EShaderKind::kVertex) {
        for (const spirv_cross::Resource& input : resources.stage_inputs) {
            const spirv_cross::SPIRType& type = compiler.get_type(input.type_id);
            reflection.inputs.push_back({.name = input.name,
                                         .location = decoration(compiler, input.id, spv::DecorationLocation),
                                         .type = valueTypeOf(type),
                                         .components = type.vecsize});
        }
    }
    for (const spirv_cross::Resource& block : resources.uniform_buffers) {
        reflection.uniformBlocks.push_back(uniformBlockOf(compiler, block));
    }
    for (const spirv_cross::Resource& texture : resources.sampled_images) {
        reflection.textures.push_back(resourceOf(compiler, texture, true));
    }
    // A Texture2D read without a sampler (Load) stays a separate image; SDL still binds it as a texture.
    for (const spirv_cross::Resource& texture : resources.separate_images) {
        reflection.textures.push_back(resourceOf(compiler, texture, true));
    }
    for (const spirv_cross::Resource& image : resources.storage_images) {
        reflection.storageTextures.push_back(resourceOf(compiler, image, kind != EShaderKind::kCompute));
    }
    for (const spirv_cross::Resource& buffer : resources.storage_buffers) {
        // By its HLSL type, not by its register: checkComputeRegisters compares the two.
        const bool writable = kind == EShaderKind::kCompute && !compiler.get_buffer_block_flags(buffer.id).get(spv::DecorationNonWritable);
        reflection.storageBuffers.push_back(resourceOf(compiler, buffer, !writable));
    }
    if (kind == EShaderKind::kCompute) {
        for (uint32_t axis = 0; axis < 3; ++axis) {
            reflection.threadCount[axis] = compiler.get_execution_mode_argument(spv::ExecutionModeLocalSize, axis);
        }
    }
    const auto bySlot = [](const auto& a, const auto& b) { return a.slot < b.slot; };
    std::ranges::sort(reflection.inputs, [](const auto& a, const auto& b) { return a.location < b.location; });
    std::ranges::sort(reflection.uniformBlocks, bySlot);
    std::ranges::sort(reflection.textures, bySlot);
    std::ranges::sort(reflection.storageTextures, bySlot);
    std::ranges::sort(reflection.storageBuffers, bySlot);
    return reflection;
}

// Compute only: whether every resource sits where SDL_GPU looks for it (shader_types.hpp). A wrong register would bind
// something else without a word, on one backend and not on the other, so it is an error here. "" when all is well.
std::string checkComputeRegisters(const ShaderReflection_t& reflection) {
    std::array<uint32_t, 3> next{};
    std::string error;
    const auto expect = [&](std::string_view what, const std::string& name, char letter, uint32_t set, uint32_t slot, uint32_t wantedSet) {
        const uint32_t wantedSlot = next[wantedSet]++;
        if (error.empty() && (set != wantedSet || slot != wantedSlot)) {
            error = std::string{what} + " '" + name + "' must be register(" + letter + std::to_string(wantedSlot) + ", space" +
                    std::to_string(wantedSet) + "), it is at " + std::to_string(slot) + ", space" + std::to_string(set) +
                    ". Compute registers have no gaps: textures then read-only buffers in space0, written textures then "
                    "written buffers in space1, uniform blocks in space2";
        }
    };
    for (const ShaderResource_t& texture : reflection.textures) {
        expect("texture", texture.name, 't', texture.set, texture.slot, kComputeReadSet);
    }
    for (const ShaderResource_t& texture : reflection.storageTextures) {
        expect("written texture", texture.name, 'u', texture.set, texture.slot, kComputeWriteSet);
    }
    for (const ShaderResource_t& buffer : reflection.storageBuffers) {
        expect(buffer.readOnly ? "read-only buffer" : "written buffer", buffer.name, buffer.readOnly ? 't' : 'u', buffer.set, buffer.slot,
               buffer.readOnly ? kComputeReadSet : kComputeWriteSet);
    }
    for (const ShaderUniformBlock_t& block : reflection.uniformBlocks) {
        expect("uniform block", block.name, 'b', block.set, block.slot, kComputeUniformSet);
    }
    return error;
}

// --- MSL ---

spv::ExecutionModel executionModelOf(EShaderKind kind) {
    switch (kind) {
        case EShaderKind::kVertex: return spv::ExecutionModelVertex;
        case EShaderKind::kFragment: return spv::ExecutionModelFragment;
        case EShaderKind::kCompute: return spv::ExecutionModelGLCompute;
    }
    return spv::ExecutionModelVertex;
}

// SDL_GPU's Metal order: [[texture]] sampled textures then storage textures, [[sampler]] matching the textures,
// [[buffer]] uniform buffers then storage buffers. The SPIR-V binding numbers already follow that order per set,
// so a texture keeps its binding, a uniform block its slot, and storage buffers come after the uniform blocks.
// Metal has no sets: what a compute shader writes (u0.. of its own set) comes after everything it reads.
void bindForMetal(spirv_cross::CompilerMSL& msl, const ShaderReflection_t& reflection, spv::ExecutionModel model) {
    const auto add = [&](uint32_t set, uint32_t binding, uint32_t buffer, uint32_t texture, uint32_t sampler) {
        spirv_cross::MSLResourceBinding resource;
        resource.stage = model;
        resource.desc_set = set;
        resource.binding = binding;
        resource.msl_buffer = buffer;
        resource.msl_texture = texture;
        resource.msl_sampler = sampler;
        msl.add_msl_resource_binding(resource);
    };
    for (const ShaderUniformBlock_t& block : reflection.uniformBlocks) {
        add(block.set, block.slot, block.slot, 0, 0);
    }
    for (const ShaderResource_t& texture : reflection.textures) {
        add(texture.set, texture.slot, 0, texture.slot, texture.slot);
    }
    for (const ShaderResource_t& image : reflection.storageTextures) {
        add(image.set, image.slot, 0, image.readOnly ? image.slot : reflection.samplerCount() + image.slot, 0);
    }
    // Storage buffers: numbered from 0 within their set after the textures, placed after the uniform buffers.
    const uint32_t firstBuffer = reflection.uniformBufferCount();
    std::array<uint32_t, 4> nextInSet{};
    if (reflection.kind == EShaderKind::kCompute) {
        nextInSet[kComputeWriteSet] = reflection.storageBufferCount() - reflection.writeBufferCount();
    }
    for (const ShaderResource_t& buffer : reflection.storageBuffers) {
        const uint32_t set = std::min<uint32_t>(buffer.set, 3);
        add(buffer.set, buffer.slot, firstBuffer + nextInSet[set]++, 0, 0);
    }
}

std::expected<ShaderBytecode_t, std::string> toMsl(const std::vector<uint32_t>& spirv, const ShaderCompileDesc_t& desc,
                                                   const ShaderReflection_t& reflection) {
    try {
        spirv_cross::CompilerMSL msl(spirv);
        const spv::ExecutionModel model = executionModelOf(desc.kind);
        spirv_cross::CompilerMSL::Options options;
        options.set_msl_version(2, 1);
        options.platform = spirv_cross::CompilerMSL::Options::macOS;
        msl.set_msl_options(options);
        bindForMetal(msl, reflection, model);
        for (const spirv_cross::Resource& image : msl.get_shader_resources().storage_images) {
            // access::write unless the shader reads it (SPIRV-Cross takes this back then): read_write is a feature of
            // its own that not every Mac has for every format.
            msl.set_decoration(image.id, spv::DecorationNonReadable);
        }
        const std::string text = msl.compile();
        if (desc.kind == EShaderKind::kCompute && msl.needs_buffer_size_buffer()) {
            return std::unexpected("GetDimensions() of a structured buffer has no value on Metal: pass the count in a uniform block");
        }
        return ShaderBytecode_t{.target = EShaderTarget::kMsl,
                                .bytes = {text.begin(), text.end()},
                                .entry = msl.get_cleansed_entry_point_name(desc.entry, model)};
    } catch (const std::exception& error) {  // SPIRV-Cross reports failures by throwing
        return std::unexpected(std::string{"spirv-cross: "} + error.what());
    }
}

// --- the compile ---

ShaderCompileResult_t failure(std::string message, std::string log = {}) {
    ShaderCompileResult_t result;
    result.errors.push_back({.message = std::move(message)});
    result.log = std::move(log);
    return result;
}

// HLSL -> SPIR-V. On failure the result carries the errors and the log.
std::expected<std::vector<uint32_t>, ShaderCompileResult_t> toSpirv(const ShaderCompileDesc_t& desc, ShaderIncludeFn include,
                                                                    void* user) {
    const std::expected<std::string, std::string> preamble = preambleOf(desc);
    if (!preamble) {
        return std::unexpected(failure(preamble.error()));
    }
    const EShLanguage language = languageOf(desc.kind);
    glslang::TShader shader(language);
    const char* text = desc.source.c_str();
    const int length = static_cast<int>(desc.source.size());
    const char* name = desc.name.c_str();
    shader.setStringsWithLengthsAndNames(&text, &length, &name, 1);
    shader.setPreamble(preamble->c_str());
    shader.setEntryPoint(desc.entry.c_str());
    shader.setSourceEntryPoint(desc.entry.c_str());
    shader.setEnvInput(glslang::EShSourceHlsl, language, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    shader.setHlslIoMapping(true);  // register(b1, space3) -> binding 1, set 3
    shader.setAutoMapLocations(true);
    // RWTexture2D<float4> says nothing about the format of the texture: without this glslang would assume RGBA32F, and
    // writing any other format through it is undefined on Vulkan.
    shader.setNoStorageFormat(desc.kind == EShaderKind::kCompute);
    // t<n> + s<n> become one combined image sampler (what SDL_GPU binds); the SamplerStates disappear.
    shader.setTextureSamplerTransformMode(EShTexSampTransUpgradeTextureRemoveSampler);
    if (desc.debugInfo) {
        shader.setDebugInfo(true);
    }
    const auto messages = static_cast<EShMessages>(EShMsgReadHlsl | EShMsgSpvRules | EShMsgVulkanRules |
                                                   (desc.debugInfo ? EShMsgDebugInfo : 0));
    CIncluder includer(include, user);
    if (!shader.parse(GetDefaultResources(), 100, false, messages, includer)) {
        const std::string log = shader.getInfoLog();
        ShaderCompileResult_t result = failure({}, log);
        result.errors = parseErrors(log);
        if (result.errors.empty()) {
            result.errors.push_back({.message = log.empty() ? "glslang: parse failed" : log});
        }
        return std::unexpected(std::move(result));
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages) || !program.mapIO()) {
        const std::string log = program.getInfoLog();
        ShaderCompileResult_t result = failure({}, log);
        result.errors = parseErrors(log);
        if (result.errors.empty()) {
            result.errors.push_back({.message = log.empty() ? "glslang: link failed" : log});
        }
        return std::unexpected(std::move(result));
    }
    std::vector<uint32_t> spirv;
    glslang::SpvOptions options;
    options.generateDebugInfo = desc.debugInfo;
    options.disableOptimizer = true;
    glslang::GlslangToSpv(*program.getIntermediate(language), spirv, &options);
    if (spirv.empty()) {
        return std::unexpected(failure("glslang: no SPIR-V generated", shader.getInfoLog()));
    }
    return spirv;
}

std::vector<uint8_t> bytesOf(const std::vector<uint32_t>& words) {
    std::vector<uint8_t> bytes(words.size() * sizeof(uint32_t));
    std::memcpy(bytes.data(), words.data(), bytes.size());
    return bytes;
}

std::string makeVersion() {
    const glslang::Version version = glslang::GetVersion();
    return "glslang " + std::to_string(version.major) + "." + std::to_string(version.minor) + "." +
           std::to_string(version.patch) + " spirv-cross msl2.1; zigzag shadercompiler 2";
}

// ShaderCompiler001: holds no state; every call stands alone.
class CShaderCompiler final : public IShaderCompiler {
public:
    [[nodiscard]] ShaderCompileResult_t compile(const ShaderCompileDesc_t& desc, ShaderIncludeFn include, void* user) const override {
        if (desc.target == EShaderTarget::kDxil) {
            return failure("this build cannot produce DXIL (no DXC)");
        }
        if (desc.entry.empty()) {
            return failure("no entry point");
        }
        initializeGlslang();
        std::expected<std::vector<uint32_t>, ShaderCompileResult_t> spirv = toSpirv(desc, include, user);
        if (!spirv) {
            return std::move(spirv.error());
        }
        ShaderCompileResult_t result;
        try {
            const spirv_cross::Compiler compiler(*spirv);
            result.reflection = reflect(compiler, desc.kind);
        } catch (const std::exception& error) {
            return failure(std::string{"spirv-cross: "} + error.what());
        }
        if (desc.kind == EShaderKind::kCompute) {
            if (std::string error = checkComputeRegisters(result.reflection); !error.empty()) {
                ShaderCompileResult_t failed = failure(std::move(error));
                failed.errors.front().file = desc.name;
                return failed;
            }
        }
        if (desc.target == EShaderTarget::kSpirv) {
            result.bytecode = {.target = EShaderTarget::kSpirv, .bytes = bytesOf(*spirv), .entry = desc.entry};
            return result;
        }
        std::expected<ShaderBytecode_t, std::string> msl = toMsl(*spirv, desc, result.reflection);
        if (!msl) {
            return failure(msl.error());
        }
        result.bytecode = std::move(*msl);
        return result;
    }

    [[nodiscard]] std::string_view version() const override {
        static const std::string kVersion = makeVersion();
        return kVersion;
    }

    [[nodiscard]] std::vector<EShaderTarget> targets() const override { return {EShaderTarget::kSpirv, EShaderTarget::kMsl}; }
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CShaderCompiler, IShaderCompiler, kShaderCompilerInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
