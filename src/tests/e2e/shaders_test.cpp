#include "engine/interface/i_compression.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <thread>

namespace {

using namespace zigzag;
namespace fs = std::filesystem;

constexpr uint32_t kSpirvMagic = 0x07230203;

std::string textOf(const ShaderBytecode_t& code) {
    return {code.bytes.begin(), code.bytes.end()};
}

uint32_t firstWord(const ShaderBytecode_t& code) {
    uint32_t word = 0;
    if (code.bytes.size() >= 4) {
        std::copy_n(code.bytes.begin(), 4, reinterpret_cast<uint8_t*>(&word));
    }
    return word;
}

// Includes for the compiler tests: "shaders/<requested>" through files.dll, like shaders.dll does.
std::optional<ShaderInclude_t> includeFromAssets(std::string_view requested, std::string_view /*includer*/, void* /*user*/) {
    const std::string name = "shaders/" + std::string{requested};
    TextResult_t text = files::readText(name);
    if (!text) {
        return std::nullopt;
    }
    return ShaderInclude_t{.name = name, .text = std::move(*text)};
}

// One entry of a file under assets/shaders.
struct AssetShader_t {
    std::string file;  // "shaders/test_shaders_mesh.hlsl"
    std::string entry;
    EShaderKind kind;
    std::vector<ShaderDefine_t> defines;
};

// The entries of a file by the naming rule (docs/shaders.md): a function whose name starts with vertex_, fragment_
// or compute_, defined at the start of a line ("float4 fragment_lit(" or "MeshOut_t vertex_mesh(").
std::vector<AssetShader_t> entriesOf(const std::string& file, std::string_view text) {
    std::vector<AssetShader_t> entries;
    while (!text.empty()) {
        const std::size_t end = std::min(text.find('\n'), text.size());
        const std::string_view line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        const std::size_t space = line.find(' ');
        const std::size_t open = line.find('(');
        if (line.empty() || line[0] == ' ' || line[0] == '/' || line[0] == '#' || space == std::string_view::npos ||
            open == std::string_view::npos || open < space) {
            continue;
        }
        const std::string_view name = line.substr(space + 1, open - space - 1);
        for (const auto& [prefix, kind] : {std::pair{"vertex_", EShaderKind::kVertex}, std::pair{"fragment_", EShaderKind::kFragment},
                                           std::pair{"compute_", EShaderKind::kCompute}}) {
            if (name.starts_with(prefix) && name.find(' ') == std::string_view::npos) {
                entries.push_back({.file = file, .entry = std::string{name}, .kind = kind});
            }
        }
    }
    return entries;
}

// This test's own fixture (assets/shaders/test_shaders_mesh.hlsl + test_shaders_common.hlsli): a vertex + fragment
// pair with uniform blocks, two textures, an include and a SKINNED variant. The engine's shaders belong to the modules
// that load them (materials, lighting, postfx, draw2d, render) and are tested there.
constexpr char kFixture[] = "shaders/test_shaders_mesh.hlsl";

// ===================================================================== the compiler

class ShaderCompiler : public testing::Test {
protected:
    void SetUp() override { ASSERT_NE(compiler, nullptr); }

    ShaderCompileResult_t compile(std::string source, std::string entry, EShaderKind kind, EShaderTarget target,
                                  std::vector<ShaderDefine_t> defines = {}, ShaderIncludeFn include = nullptr, void* user = nullptr) {
        return compiler->compile({.name = "shaders/test.hlsl",
                                  .source = std::move(source),
                                  .entry = std::move(entry),
                                  .kind = kind,
                                  .defines = std::move(defines),
                                  .target = target},
                                 include, user);
    }

    IShaderCompiler* compiler = e2e::interfaceOf<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
};

constexpr char kVertexSource[] = R"(
cbuffer Pass : register(b0, space1) { float4x4 viewProjection; };
struct In { [[vk::location(0)]] float3 position : TEXCOORD0; [[vk::location(1)]] float2 uv : TEXCOORD1; };
struct Out { float4 position : SV_Position; [[vk::location(0)]] float2 uv : TEXCOORD0; };
Out main_vertex(In input) {
    Out output;
    output.position = mul(viewProjection, float4(input.position, 1.0));
    output.uv = input.uv;
    return output;
}
)";

constexpr char kFragmentSource[] = R"(
Texture2D<float4> image : register(t0, space2);
SamplerState imageSampler : register(s0, space2);
cbuffer Tint : register(b0, space3) { float4 tint; };
float4 main_fragment(float4 position : SV_Position, [[vk::location(0)]] float2 uv : TEXCOORD0) : SV_Target0 {
#ifdef BRIGHT
    return image.Sample(imageSampler, uv) * tint * 2.0;
#else
    return image.Sample(imageSampler, uv) * tint;
#endif
}
)";

constexpr char kComputeSource[] = R"(
RWStructuredBuffer<float> values : register(u0, space1);
[numthreads(64, 1, 1)]
void main_compute(uint3 id : SV_DispatchThreadID) {
    values[id.x] = values[id.x] * 2.0;
}
)";

TEST_F(ShaderCompiler, NamesItsVersionAndTargets) {
    EXPECT_FALSE(compiler->version().empty());
    const std::vector<EShaderTarget> targets = compiler->targets();
    EXPECT_NE(std::ranges::find(targets, EShaderTarget::kSpirv), targets.end());
    EXPECT_NE(std::ranges::find(targets, EShaderTarget::kMsl), targets.end());
    if (std::ranges::find(targets, EShaderTarget::kDxil) == targets.end()) {
        const ShaderCompileResult_t result = compile(kVertexSource, "main_vertex", EShaderKind::kVertex, EShaderTarget::kDxil);
        EXPECT_FALSE(result.ok()) << "a target the build cannot produce fails with an error";
        EXPECT_FALSE(result.errors.empty());
    }
}

TEST_F(ShaderCompiler, CompilesEachStageForSpirvAndMsl) {
    struct Case_t {
        const char* source;
        const char* entry;
        EShaderKind kind;
        const char* mslWord;
    };
    for (const Case_t& item : {Case_t{kVertexSource, "main_vertex", EShaderKind::kVertex, "vertex "},
                               Case_t{kFragmentSource, "main_fragment", EShaderKind::kFragment, "fragment "},
                               Case_t{kComputeSource, "main_compute", EShaderKind::kCompute, "kernel "}}) {
        const ShaderCompileResult_t spirv = compile(item.source, item.entry, item.kind, EShaderTarget::kSpirv);
        ASSERT_TRUE(spirv.ok()) << item.entry << ": " << spirv.log;
        EXPECT_EQ(firstWord(spirv.bytecode), kSpirvMagic) << item.entry;
        EXPECT_EQ(spirv.bytecode.entry, item.entry);
        EXPECT_EQ(spirv.reflection.kind, item.kind);

        const ShaderCompileResult_t msl = compile(item.source, item.entry, item.kind, EShaderTarget::kMsl);
        ASSERT_TRUE(msl.ok()) << item.entry << ": " << msl.log;
        const std::string text = textOf(msl.bytecode);
        EXPECT_NE(text.find("#include <metal_stdlib>"), std::string::npos);
        EXPECT_NE(text.find(item.mslWord), std::string::npos) << text;
        EXPECT_NE(text.find(msl.bytecode.entry + "("), std::string::npos) << "the entry the backend must call";
    }
    const ShaderCompileResult_t compute = compile(kComputeSource, "main_compute", EShaderKind::kCompute, EShaderTarget::kSpirv);
    EXPECT_EQ(compute.reflection.threadCount, (std::array<uint32_t, 3>{64, 1, 1}));
    ASSERT_EQ(compute.reflection.storageBuffers.size(), 1u);
    EXPECT_FALSE(compute.reflection.storageBuffers[0].readOnly);
    EXPECT_EQ(compute.reflection.storageBuffers[0].set, 1u);
}

// Metal has one row of texture slots and one of buffer slots: what a compute shader writes must not land on what it
// reads, although u0 and t0 have the same number.
TEST_F(ShaderCompiler, WrittenResourcesComeAfterTheReadOnesOnMetal) {
    constexpr char kSource[] = R"(
Texture2D<float4> first : register(t0, space0);
SamplerState firstSampler : register(s0, space0);
StructuredBuffer<float> table : register(t1, space0);
RWTexture2D<float4> image : register(u0, space1);
RWStructuredBuffer<float> values : register(u1, space1);
cbuffer Params : register(b0, space2) { float4 scale; };
[numthreads(1, 1, 1)]
void main_compute(uint3 id : SV_DispatchThreadID) {
    image[id.xy] = first.SampleLevel(firstSampler, float2(0.0, 0.0), 0) * scale;
    values[id.x] = table[id.x];
}
)";
    const ShaderCompileResult_t msl = compile(kSource, "main_compute", EShaderKind::kCompute, EShaderTarget::kMsl);
    ASSERT_TRUE(msl.ok()) << (msl.errors.empty() ? msl.log : msl.errors.front().message);
    const std::string text = textOf(msl.bytecode);
    for (const char* part : {"first [[texture(0)]]", "sampler(0)", "access::write> image [[texture(1)]]", "[[buffer(0)]]", "table_1 [[buffer(1)]]",
                             "values_1 [[buffer(2)]]"}) {
        EXPECT_NE(text.find(part), std::string::npos) << part << "\n" << text;
    }
    EXPECT_EQ(msl.reflection.writeTextureCount(), 1u);
    EXPECT_EQ(msl.reflection.writeBufferCount(), 1u);
    EXPECT_EQ(msl.reflection.storageBufferCount(), 2u);
}

TEST_F(ShaderCompiler, AComputeRegisterInTheWrongPlaceIsAnError) {
    struct Case_t {
        const char* declaration;
        const char* expected;
    };
    for (const Case_t& item : {Case_t{"RWStructuredBuffer<float> values : register(u0, space0);", "register(u0, space1)"},
                               Case_t{"RWStructuredBuffer<float> values : register(u1, space1);", "register(u0, space1)"},
                               Case_t{"RWTexture2D<float> image : register(u0, space0); RWStructuredBuffer<float> values : register(u0, space1);",
                                      "register(u0, space1)"},
                               Case_t{"StructuredBuffer<float> table : register(t0, space1); RWStructuredBuffer<float> values : register(u0, space1);",
                                      "register(t0, space0)"},
                               Case_t{"RWTexture2D<float> image : register(u1, space1); RWStructuredBuffer<float> values : register(u0, space1);",
                                      "register(u0, space1)"},
                               Case_t{"cbuffer P : register(b0, space0) { float4 p; }; RWStructuredBuffer<float> values : register(u0, space1);",
                                      "register(b0, space2)"}}) {
        const std::string source = std::string{item.declaration} + "\n[numthreads(1, 1, 1)]\nvoid main_compute(uint3 id : SV_DispatchThreadID) { values[id.x] = 1.0; }\n";
        for (const EShaderTarget target : {EShaderTarget::kSpirv, EShaderTarget::kMsl}) {
            const ShaderCompileResult_t result = compile(source.c_str(), "main_compute", EShaderKind::kCompute, target);
            ASSERT_FALSE(result.ok()) << item.declaration;
            ASSERT_FALSE(result.errors.empty());
            EXPECT_NE(result.errors.front().message.find(item.expected), std::string::npos) << result.errors.front().message;
            EXPECT_FALSE(result.errors.front().file.empty());
        }
    }
}

TEST_F(ShaderCompiler, AnErrorReportsFileAndLine) {
    const ShaderCompileResult_t result =
        compile("float4 broken() : SV_Target0 {\n    float4 color = 1.0;\n    return colour;\n}\n", "broken", EShaderKind::kFragment,
                EShaderTarget::kSpirv);
    EXPECT_FALSE(result.ok());
    EXPECT_TRUE(result.bytecode.bytes.empty());
    ASSERT_FALSE(result.errors.empty());
    EXPECT_EQ(result.errors[0].file, "shaders/test.hlsl");
    EXPECT_EQ(result.errors[0].line, 3u);
    EXPECT_NE(result.errors[0].message.find("colour"), std::string::npos) << result.errors[0].message;

    // An error inside an include names the include.
    const auto broken = [](std::string_view, std::string_view, void*) -> std::optional<ShaderInclude_t> {
        return ShaderInclude_t{.name = "shaders/broken.hlsli", .text = "float a;\nfloat b;\nfloat c = undefinedName;\n"};
    };
    const ShaderCompileResult_t inInclude =
        compile("#include \"broken.hlsli\"\nfloat4 f() : SV_Target0 { return 1.0; }\n", "f", EShaderKind::kFragment, EShaderTarget::kMsl, {},
                broken);
    ASSERT_FALSE(inInclude.errors.empty());
    EXPECT_EQ(inInclude.errors[0].file, "shaders/broken.hlsli");
    EXPECT_EQ(inInclude.errors[0].line, 3u);

    // A missing entry point is an error, not a crash.
    EXPECT_FALSE(compile(kVertexSource, "no_such_entry", EShaderKind::kVertex, EShaderTarget::kSpirv).ok());
    EXPECT_FALSE(compile(kVertexSource, "", EShaderKind::kVertex, EShaderTarget::kSpirv).ok());
}

TEST_F(ShaderCompiler, DefinesChangeTheBytecode) {
    for (const EShaderTarget target : {EShaderTarget::kSpirv, EShaderTarget::kMsl}) {
        const ShaderCompileResult_t plain = compile(kFragmentSource, "main_fragment", EShaderKind::kFragment, target);
        const ShaderCompileResult_t again = compile(kFragmentSource, "main_fragment", EShaderKind::kFragment, target);
        const ShaderCompileResult_t bright = compile(kFragmentSource, "main_fragment", EShaderKind::kFragment, target, {{"BRIGHT"}});
        ASSERT_TRUE(plain.ok() && again.ok() && bright.ok());
        EXPECT_EQ(plain.bytecode.bytes, again.bytecode.bytes) << "the same input gives the same bytes";
        EXPECT_NE(plain.bytecode.bytes, bright.bytecode.bytes);
    }
    // The stage define is set by the compiler.
    const ShaderCompileResult_t staged = compile("#ifndef ZIGZAG_FRAGMENT\n#error no stage define\n#endif\n"
                                                 "float4 f() : SV_Target0 { return 1.0; }\n",
                                                 "f", EShaderKind::kFragment, EShaderTarget::kSpirv);
    EXPECT_TRUE(staged.ok()) << staged.log;
    // A define name cannot smuggle code in.
    EXPECT_FALSE(compile(kFragmentSource, "main_fragment", EShaderKind::kFragment, EShaderTarget::kSpirv, {{"A\n#error x"}}).ok());
}

TEST_F(ShaderCompiler, TheIncludeCallbackResolvesIncludes) {
    struct Calls_t {
        std::vector<std::pair<std::string, std::string>> seen;
    } calls;
    const auto include = [](std::string_view requested, std::string_view includer, void* user) -> std::optional<ShaderInclude_t> {
        static_cast<Calls_t*>(user)->seen.emplace_back(requested, includer);
        if (requested == "color.hlsli") {
            return ShaderInclude_t{.name = "shaders/color.hlsli", .text = "#include \"value.hlsli\"\nfloat4 color() { return value(); }\n"};
        }
        if (requested == "value.hlsli") {
            return ShaderInclude_t{.name = "shaders/value.hlsli", .text = "float4 value() { return float4(1, 0, 0, 1); }\n"};
        }
        return std::nullopt;
    };
    const ShaderCompileResult_t result = compile("#include \"color.hlsli\"\nfloat4 f() : SV_Target0 { return color(); }\n", "f",
                                                 EShaderKind::kFragment, EShaderTarget::kSpirv, {}, include, &calls);
    ASSERT_TRUE(result.ok()) << result.log;
    ASSERT_GE(calls.seen.size(), 2u);
    EXPECT_EQ(calls.seen[0], (std::pair<std::string, std::string>{"color.hlsli", "shaders/test.hlsl"}));
    EXPECT_NE(std::ranges::find(calls.seen, std::pair<std::string, std::string>{"value.hlsli", "shaders/color.hlsli"}), calls.seen.end())
        << "a nested include names its includer";

    const ShaderCompileResult_t missing = compile("\n#include \"missing.hlsli\"\nfloat4 f() : SV_Target0 { return 1.0; }\n", "f",
                                                  EShaderKind::kFragment, EShaderTarget::kSpirv, {}, include, &calls);
    ASSERT_FALSE(missing.errors.empty());
    EXPECT_EQ(missing.errors[0].line, 2u);
    EXPECT_FALSE(compile("#include \"color.hlsli\"\nfloat4 f() : SV_Target0 { return 1.0; }\n", "f", EShaderKind::kFragment,
                         EShaderTarget::kSpirv)
                     .ok())
        << "no callback: every include fails";
}

TEST_F(ShaderCompiler, ReflectionMatchesTheSource) {
    const TextResult_t mesh = files::readText(kFixture);
    ASSERT_TRUE(mesh) << mesh.error();
    const auto compileMesh = [&](const char* entry, EShaderKind kind, std::vector<ShaderDefine_t> defines) {
        return compiler->compile({.name = kFixture, .source = *mesh, .entry = entry, .kind = kind, .defines = std::move(defines)},
                                 &includeFromAssets, nullptr);
    };

    const ShaderCompileResult_t lit = compileMesh("fragment_lit", EShaderKind::kFragment, {});
    ASSERT_TRUE(lit.ok()) << lit.log;
    const ShaderReflection_t& fragment = lit.reflection;
    ASSERT_EQ(fragment.uniformBlocks.size(), 2u);
    EXPECT_EQ(fragment.uniformBlocks[0].name, "FrameUniforms_t");
    EXPECT_EQ(fragment.uniformBlocks[0].set, 3u);
    EXPECT_EQ(fragment.uniformBlocks[0].slot, 0u);
    EXPECT_EQ(fragment.uniformBlocks[0].size, 64u + 10u * 16u + 16u * 64u) << "the block comes from the include";
    const ShaderUniformBlock_t& material = fragment.uniformBlocks[1];
    EXPECT_EQ(material.name, "MaterialUniforms_t");
    EXPECT_EQ(material.slot, 1u);
    EXPECT_EQ(material.size, 48u);
    ASSERT_EQ(material.members.size(), 3u);
    EXPECT_EQ(material.members[0].name, "baseColor");
    EXPECT_EQ(material.members[1].offset, 16u);
    EXPECT_EQ(material.members[2].offset, 32u);
    EXPECT_EQ(material.members[2].components, 4u);
    const ShaderUniformMember_t& lights = fragment.uniformBlocks[0].members.back();
    EXPECT_EQ(lights.name, "lights");
    EXPECT_EQ(lights.arraySize, 16u);
    EXPECT_EQ(lights.offset, 224u);
    ASSERT_EQ(fragment.textures.size(), 2u);
    EXPECT_EQ(fragment.textures[0].name, "shadowMap");
    EXPECT_EQ(fragment.textures[0].set, 2u);
    EXPECT_EQ(fragment.textures[0].slot, 0u);
    EXPECT_EQ(fragment.textures[1].name, "baseTexture");
    EXPECT_EQ(fragment.textures[1].slot, 1u);
    EXPECT_EQ(fragment.samplerCount(), 2u);
    EXPECT_EQ(fragment.uniformBufferCount(), 2u);
    EXPECT_TRUE(fragment.inputs.empty()) << "only vertex shaders list inputs";

    const ShaderCompileResult_t skinned = compileMesh("vertex_mesh", EShaderKind::kVertex, {{"SKINNED"}});
    ASSERT_TRUE(skinned.ok()) << skinned.log;
    const ShaderReflection_t& vertex = skinned.reflection;
    ASSERT_EQ(vertex.inputs.size(), 5u);
    const std::array<uint32_t, 5> components{3, 3, 2, 4, 4};  // position, normal, uv, joints, weights
    for (uint32_t i = 0; i < 5; ++i) {
        EXPECT_EQ(vertex.inputs[i].location, i);
        EXPECT_EQ(vertex.inputs[i].components, components[i]) << i;
        EXPECT_EQ(vertex.inputs[i].type, EShaderValueType::kFloat);
    }
    ASSERT_EQ(vertex.uniformBlocks.size(), 3u);
    EXPECT_EQ(vertex.uniformBlocks[0].set, 1u);
    EXPECT_EQ(vertex.uniformBlocks[0].size, 128u);  // PassUniforms_t
    EXPECT_EQ(vertex.uniformBlocks[1].size, 64u);   // DrawUniforms_t
    EXPECT_EQ(vertex.uniformBlocks[2].slot, 2u);
    EXPECT_EQ(vertex.uniformBlocks[2].size, 8192u);  // BoneUniforms_t
    EXPECT_EQ(vertex.samplerCount(), 0u);

    const ShaderCompileResult_t unskinned = compileMesh("vertex_mesh", EShaderKind::kVertex, {});
    ASSERT_TRUE(unskinned.ok());
    EXPECT_EQ(unskinned.reflection.inputs.size(), 3u);
    EXPECT_EQ(unskinned.reflection.uniformBufferCount(), 2u);

    // The MSL keeps the slots: buffer(n), texture(n), sampler(n) as SDL_GPU binds them.
    const ShaderCompileResult_t litMsl = compiler->compile(
        {.name = kFixture, .source = *mesh, .entry = "fragment_lit", .kind = EShaderKind::kFragment, .target = EShaderTarget::kMsl},
        &includeFromAssets, nullptr);
    ASSERT_TRUE(litMsl.ok());
    const std::string text = textOf(litMsl.bytecode);
    EXPECT_NE(text.find("shadowMap [[texture(0)]]"), std::string::npos) << text;
    EXPECT_NE(text.find("baseTexture [[texture(1)]]"), std::string::npos);
    EXPECT_NE(text.find("MaterialUniforms_t& "), std::string::npos);
    EXPECT_NE(text.find("[[buffer(1)]]"), std::string::npos);
}

TEST_F(ShaderCompiler, EveryFixtureEntryCompilesForMslAndSpirv) {
    ASSERT_NE(e2e::files(), nullptr);
    std::vector<AssetShader_t> shaders{{kFixture, "vertex_mesh", EShaderKind::kVertex, {{"SKINNED"}}}};
    const TextResult_t source = files::readText(kFixture);
    ASSERT_TRUE(source) << source.error();
    const std::vector<AssetShader_t> entries = entriesOf(kFixture, *source);
    ASSERT_EQ(entries.size(), 3u) << "vertex_mesh, fragment_lit, fragment_unlit";
    shaders.insert(shaders.end(), entries.begin(), entries.end());
    for (const AssetShader_t& shader : shaders) {
        const TextResult_t source = files::readText(shader.file);
        ASSERT_TRUE(source) << source.error();
        for (const EShaderTarget target : {EShaderTarget::kSpirv, EShaderTarget::kMsl}) {
            const ShaderCompileResult_t result = compiler->compile({.name = shader.file,
                                                                    .source = *source,
                                                                    .entry = shader.entry,
                                                                    .kind = shader.kind,
                                                                    .defines = shader.defines,
                                                                    .target = target},
                                                                   &includeFromAssets, nullptr);
            EXPECT_TRUE(result.ok()) << shader.file << " " << shader.entry << (shader.defines.empty() ? "" : " SKINNED") << ": " << result.log;
        }
    }
}

TEST_F(ShaderCompiler, CallsFromManyJobsAtOnce) {
    ASSERT_NE(e2e::threads(), nullptr);
    constexpr uint32_t kJobs = 32;
    std::atomic<uint32_t> good = 0;
    threading::forEach(kJobs, [&](uint32_t index) {
        const bool fragment = index % 2 == 0;
        const ShaderCompileResult_t result =
            fragment ? compile(kFragmentSource, "main_fragment", EShaderKind::kFragment, index % 4 == 0 ? EShaderTarget::kMsl : EShaderTarget::kSpirv)
                     : compile(kVertexSource, "main_vertex", EShaderKind::kVertex, EShaderTarget::kMsl);
        if (result.ok()) {
            good.fetch_add(1);
        }
    });
    EXPECT_EQ(good.load(), kJobs);
}

// ===================================================================== the library

class Shaders : public testing::Test {
protected:
    void SetUp() override {
        ASSERT_NE(shaders, nullptr);
        ASSERT_NE(compiler, nullptr);
        ASSERT_NE(e2e::files(), nullptr);
        ASSERT_NE(e2e::threads(), nullptr);
        auto* varsFactory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        ASSERT_NE(varsFactory, nullptr);
        vars = varsFactory->createVars();

        static int run = 0;
        root = fs::temp_directory_path() / ("zigzag_shaders_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                                            "_" + std::to_string(run++));
        fs::create_directories(root / "source" / "shaders");
        oldWriteRoot = e2e::files()->writeRoot();
        ASSERT_TRUE(e2e::files()->setWriteRoot(root / "write"));
        ASSERT_TRUE(e2e::files()->mount(root / "source", {.priority = 1000}));
        writeSource("zz_test", kTestSource);
        initialize(compiler);
    }

    void TearDown() override {
        if (shaders != nullptr) {
            shaders->initialize({});
        }
        if (e2e::files() != nullptr) {
            e2e::files()->unmount(root / "source");
            if (!oldWriteRoot.empty()) {
                (void)e2e::files()->setWriteRoot(oldWriteRoot);
            }
        }
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    void initialize(IShaderCompiler* with, std::vector<EShaderTarget> targets = {EShaderTarget::kSpirv, EShaderTarget::kMsl}) {
        shaders->initialize({.compiler = with, .vars = vars, .compression = compression, .targets = std::move(targets)});
    }

    // A source file in the test's own mount. The size changes with each write, so the file watch sees it.
    void writeSource(const std::string& name, const std::string& text) {
        std::ofstream file(root / "source" / "shaders" / (name + ".hlsl"), std::ios::binary | std::ios::trunc);
        file << text;
    }

    // Pumps like a host's frame until done() or 10 seconds.
    bool pumpUntil(const std::function<bool()>& done) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < end) {
            e2e::files()->pump();
            e2e::threads()->pumpMain();
            shaders->pump();
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    void pumpFor(std::chrono::milliseconds duration) {
        const auto end = std::chrono::steady_clock::now() + duration;
        pumpUntil([&] { return std::chrono::steady_clock::now() >= end; });
    }

    bool settled(ShaderId_t id) {
        return pumpUntil([&] { return shaders->state(id).state != EShaderState::kCompiling && shaders->pending() == 0; });
    }

    static constexpr char kTestSource[] = R"(cbuffer Tint : register(b0, space3) { float4 tint; };
float4 fragment_test() : SV_Target0 {
#ifdef DOUBLE
    return tint * 2.0;
#else
    return tint;
#endif
}
float4 fragment_other() : SV_Target0 {
    return tint.bgra;
}
)";

    IShaders* shaders = e2e::interfaceOf<IShaders>("shaders", kShadersInterface);
    IShaderCompiler* compiler = e2e::interfaceOf<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
    ICompression* compression = e2e::interfaceOf<ICompression>("compression", kCompressionInterface);
    IVars* vars = nullptr;
    fs::path root;
    fs::path oldWriteRoot;
    const ShaderOptions_t testOptions{.kind = EShaderKind::kFragment, .entry = "fragment_test"};
};

TEST_F(Shaders, LoadsAShaderForEveryTarget) {
    const ShaderId_t id = shaders->load("test_shaders_mesh", {.kind = EShaderKind::kFragment, .entry = "fragment_lit"});
    ASSERT_NE(id, 0u);
    EXPECT_EQ(shaders->state(id).state, EShaderState::kCompiling) << "load() returns before the bytecode";
    EXPECT_EQ(shaders->bytecode(id, EShaderTarget::kMsl), nullptr);
    ASSERT_TRUE(settled(id));
    const ShaderState_t state = shaders->state(id);
    ASSERT_EQ(state.state, EShaderState::kReady) << state.error;
    EXPECT_EQ(state.version, 1u);
    const ShaderBytecode_t* spirv = shaders->bytecode(id, EShaderTarget::kSpirv);
    const ShaderBytecode_t* msl = shaders->bytecode(id, EShaderTarget::kMsl);
    ASSERT_NE(spirv, nullptr);
    ASSERT_NE(msl, nullptr);
    EXPECT_EQ(firstWord(*spirv), kSpirvMagic);
    EXPECT_NE(textOf(*msl).find("fragment_lit"), std::string::npos);
    EXPECT_EQ(shaders->bytecode(id, EShaderTarget::kDxil), nullptr) << "not a target of this library";
    ASSERT_NE(shaders->reflection(id), nullptr);
    EXPECT_EQ(shaders->reflection(id)->samplerCount(), 2u);
    EXPECT_EQ(shaders->load("test_shaders_mesh", {.kind = EShaderKind::kFragment, .entry = "fragment_lit"}), id)
        << "same name + options, same id";
    EXPECT_EQ(shaders->info(id).name, "test_shaders_mesh");

    EXPECT_EQ(shaders->load("../outside", testOptions), 0u);
    EXPECT_EQ(shaders->load("zz_test", {.kind = EShaderKind::kFragment}), 0u) << "no entry";
    EXPECT_EQ(shaders->state(9999).state, EShaderState::kFailed);
}

TEST_F(Shaders, AMissingSourceOrAnErrorFailsCleanly) {
    const ShaderId_t missing = shaders->load("zz_no_such_shader", testOptions);
    ASSERT_TRUE(settled(missing));
    EXPECT_EQ(shaders->state(missing).state, EShaderState::kFailed);
    EXPECT_NE(shaders->state(missing).error.find("zz_no_such_shader"), std::string::npos) << shaders->state(missing).error;

    writeSource("zz_broken", "float4 fragment_test() : SV_Target0 {\n    return nothing;\n}\n");
    const ShaderId_t broken = shaders->load("zz_broken", testOptions);
    ASSERT_TRUE(settled(broken));
    const ShaderState_t state = shaders->state(broken);
    EXPECT_EQ(state.state, EShaderState::kFailed);
    ASSERT_FALSE(state.errors.empty());
    EXPECT_EQ(state.errors[0].file, "shaders/zz_broken.hlsl");
    EXPECT_EQ(state.errors[0].line, 2u);
    EXPECT_NE(state.error.find("shaders/zz_broken.hlsl:2"), std::string::npos) << state.error;
    EXPECT_EQ(shaders->bytecode(broken, EShaderTarget::kSpirv), nullptr);
    EXPECT_EQ(shaders->stats().compileErrors, 1u);
}

TEST_F(Shaders, TheSecondLoadIsACacheHit) {
    const ShaderId_t first = shaders->load("zz_test", testOptions);
    ASSERT_TRUE(settled(first));
    ASSERT_EQ(shaders->state(first).state, EShaderState::kReady) << shaders->state(first).error;
    EXPECT_EQ(shaders->stats().compileJobs, 1u);
    EXPECT_EQ(shaders->stats().cacheHits, 0u);
    EXPECT_EQ(shaders->stats().cacheWrites, 2u) << "one file per target";
    const std::vector<uint8_t> compiled = shaders->bytecode(first, EShaderTarget::kSpirv)->bytes;
    EXPECT_TRUE(fs::exists(root / "write" / "shadercache"));

    initialize(compiler);  // starts over: the next load finds the files written above
    const ShaderId_t second = shaders->load("zz_test", testOptions);
    ASSERT_TRUE(settled(second));
    ASSERT_EQ(shaders->state(second).state, EShaderState::kReady);
    EXPECT_EQ(shaders->stats().compileJobs, 0u) << "no compile job on the second load";
    EXPECT_EQ(shaders->stats().cacheHits, 1u);
    EXPECT_EQ(shaders->bytecode(second, EShaderTarget::kSpirv)->bytes, compiled);
    EXPECT_EQ(shaders->reflection(second)->uniformBlocks.size(), 1u) << "the reflection is cached too";

    // A changed source is a miss: the content is part of the key.
    writeSource("zz_test", std::string{kTestSource} + "\n// changed\n");
    initialize(compiler);
    const ShaderId_t third = shaders->load("zz_test", testOptions);
    ASSERT_TRUE(settled(third));
    EXPECT_EQ(shaders->stats().compileJobs, 1u);

    // shader_cache 0: nothing read, nothing written.
    ASSERT_TRUE(vars->set("shader_cache", false));
    vars->commit();
    initialize(compiler);
    const ShaderId_t uncached = shaders->load("zz_test", testOptions);
    ASSERT_TRUE(settled(uncached));
    EXPECT_EQ(shaders->stats().compileJobs, 1u);
    EXPECT_EQ(shaders->stats().cacheWrites, 0u);
}

TEST_F(Shaders, VariantKeysDiffer) {
    const ShaderOptions_t doubled{.kind = EShaderKind::kFragment, .entry = "fragment_test", .defines = {{"DOUBLE"}}};
    const ShaderOptions_t other{.kind = EShaderKind::kFragment, .entry = "fragment_other"};
    const uint64_t key = shaders->variantKey("zz_test", testOptions);
    EXPECT_NE(key, shaders->variantKey("zz_test", doubled));
    EXPECT_NE(key, shaders->variantKey("zz_test", other));
    EXPECT_NE(key, shaders->variantKey("zz_test2", testOptions));
    EXPECT_NE(shaders->variantKey("zz_test", {.kind = EShaderKind::kFragment, .entry = "fragment_test", .defines = {{"A", "1"}}}),
              shaders->variantKey("zz_test", {.kind = EShaderKind::kFragment, .entry = "fragment_test", .defines = {{"A", "2"}}}));
    EXPECT_EQ(shaders->variantKey("zz_test", {.kind = EShaderKind::kFragment, .entry = "e", .defines = {{"A"}, {"B"}}}),
              shaders->variantKey("zz_test", {.kind = EShaderKind::kFragment, .entry = "e", .defines = {{"B"}, {"A"}}}))
        << "define order does not matter";

    const ShaderId_t plain = shaders->load("zz_test", testOptions);
    const ShaderId_t twice = shaders->load("zz_test", doubled);
    EXPECT_NE(plain, twice);
    ASSERT_TRUE(settled(plain) && settled(twice));
    ASSERT_EQ(shaders->state(twice).state, EShaderState::kReady) << shaders->state(twice).error;
    EXPECT_NE(shaders->bytecode(plain, EShaderTarget::kSpirv)->bytes, shaders->bytecode(twice, EShaderTarget::kSpirv)->bytes);
    EXPECT_EQ(shaders->info(twice).variantKey, shaders->variantKey("zz_test", doubled));
    EXPECT_EQ(shaders->stats().cacheWrites, 4u) << "each variant has its own cache files";

    const std::vector<ShaderRequest_t> requests{{"zz_test", testOptions}, {"zz_test", other}};
    const std::vector<ShaderId_t> ids = shaders->compileAll(requests);
    ASSERT_EQ(ids.size(), 2u);
    EXPECT_EQ(ids[0], plain);
    ASSERT_TRUE(settled(ids[1]));
    EXPECT_EQ(shaders->state(ids[1]).state, EShaderState::kReady);
}

TEST_F(Shaders, HotReloadSwapsAndAFailedRecompileKeepsTheOldShader) {
    struct Seen_t {
        std::vector<ShaderId_t> ids;
    } seen;
    const auto onChanged = [](ShaderId_t id, void* user) { static_cast<Seen_t*>(user)->ids.push_back(id); };
    shaders->onChanged(onChanged, &seen);
    shaders->onChanged(onChanged, &seen);  // once only

    const ShaderId_t id = shaders->load("zz_test", testOptions);
    ASSERT_TRUE(settled(id));
    ASSERT_EQ(shaders->state(id).version, 1u);
    EXPECT_EQ(seen.ids, std::vector<ShaderId_t>{id});
    const std::vector<uint8_t> first = shaders->bytecode(id, EShaderTarget::kSpirv)->bytes;
    pumpFor(std::chrono::milliseconds(700));  // the file watch takes its starting state (fs_watch_interval 0.5 s)

    // A good change: recompiled in a job, swapped inside pump().
    writeSource("zz_test", "cbuffer Tint : register(b0, space3) { float4 tint; };\n"
                           "float4 fragment_test() : SV_Target0 {\n    return tint * 0.5;\n}\n");
    ASSERT_TRUE(pumpUntil([&] { return shaders->state(id).version == 2; })) << "the change was not picked up";
    EXPECT_EQ(shaders->state(id).state, EShaderState::kReady);
    EXPECT_TRUE(shaders->state(id).error.empty());
    const std::vector<uint8_t> second = shaders->bytecode(id, EShaderTarget::kSpirv)->bytes;
    EXPECT_NE(second, first);
    EXPECT_GE(shaders->stats().reloads, 1u);
    EXPECT_GE(seen.ids.size(), 2u);

    // A broken change: the error is reported, the shader keeps the bytecode it had.
    writeSource("zz_test", "cbuffer Tint : register(b0, space3) { float4 tint; };\n"
                           "float4 fragment_test() : SV_Target0 {\n    return tint * undefinedThing;\n}\n");
    ASSERT_TRUE(pumpUntil([&] { return !shaders->state(id).error.empty(); }));
    const ShaderState_t broken = shaders->state(id);
    EXPECT_EQ(broken.state, EShaderState::kReady) << "a failed reload keeps the old shader";
    EXPECT_EQ(broken.version, 2u);
    ASSERT_FALSE(broken.errors.empty());
    EXPECT_EQ(broken.errors[0].file, "shaders/zz_test.hlsl");
    EXPECT_EQ(broken.errors[0].line, 3u);
    EXPECT_NE(broken.error.find("undefinedThing"), std::string::npos) << broken.error;
    ASSERT_NE(shaders->bytecode(id, EShaderTarget::kSpirv), nullptr);
    EXPECT_EQ(shaders->bytecode(id, EShaderTarget::kSpirv)->bytes, second);
    EXPECT_GE(seen.ids.size(), 3u) << "a failure is a change too";

    // Fixed again: the error goes away.
    writeSource("zz_test", kTestSource);
    ASSERT_TRUE(pumpUntil([&] { return shaders->state(id).version == 3; }));
    EXPECT_TRUE(shaders->state(id).error.empty());

    // shader_hot_reload 0: a change is ignored.
    ASSERT_TRUE(vars->set("shader_hot_reload", false));
    vars->commit();
    writeSource("zz_test", std::string{kTestSource} + "// ignored\n");
    pumpFor(std::chrono::milliseconds(1200));
    EXPECT_EQ(shaders->state(id).version, 3u);
    shaders->removeOnChanged(onChanged, &seen);
}

TEST_F(Shaders, AChangedIncludeReloadsTheShadersThatUseIt) {
    std::ofstream(root / "source" / "shaders" / "zz_part.hlsli", std::ios::binary) << "float4 part() { return float4(1, 0, 0, 1); }\n";
    writeSource("zz_user", "#include \"zz_part.hlsli\"\nfloat4 fragment_test() : SV_Target0 { return part(); }\n");
    const ShaderId_t id = shaders->load("zz_user", testOptions);
    const ShaderId_t unrelated = shaders->load("zz_test", testOptions);
    ASSERT_TRUE(settled(id) && settled(unrelated));
    ASSERT_EQ(shaders->state(id).state, EShaderState::kReady) << shaders->state(id).error;
    pumpFor(std::chrono::milliseconds(700));

    std::ofstream(root / "source" / "shaders" / "zz_part.hlsli", std::ios::binary | std::ios::trunc)
        << "float4 part() { return float4(0, 1, 0, 1) * 0.25; }\n";
    ASSERT_TRUE(pumpUntil([&] { return shaders->state(id).version == 2; }));
    EXPECT_EQ(shaders->state(unrelated).version, 1u) << "a shader that does not include the file stays";
}

TEST_F(Shaders, WithoutACompilerACachedShaderLoadsAndAnUncachedOneFails) {
    const ShaderId_t warm = shaders->load("zz_test", testOptions);
    ASSERT_TRUE(settled(warm));
    ASSERT_EQ(shaders->state(warm).state, EShaderState::kReady);
    const std::vector<uint8_t> compiled = shaders->bytecode(warm, EShaderTarget::kMsl)->bytes;

    initialize(nullptr);  // a shipped game: no shadercompiler.dll
    const ShaderId_t cached = shaders->load("zz_test", testOptions);
    const ShaderId_t uncached = shaders->load("zz_test", {.kind = EShaderKind::kFragment, .entry = "fragment_other"});
    ASSERT_TRUE(settled(cached) && settled(uncached));
    ASSERT_EQ(shaders->state(cached).state, EShaderState::kReady) << shaders->state(cached).error;
    EXPECT_EQ(shaders->bytecode(cached, EShaderTarget::kMsl)->bytes, compiled);
    EXPECT_EQ(shaders->state(uncached).state, EShaderState::kFailed);
    EXPECT_NE(shaders->state(uncached).error.find("cache"), std::string::npos) << shaders->state(uncached).error;
    EXPECT_EQ(shaders->bytecode(uncached, EShaderTarget::kMsl), nullptr);
    EXPECT_EQ(shaders->stats().compileJobs, 0u);
    EXPECT_EQ(shaders->stats().cacheHits, 1u);

    // Default targets without a compiler: whatever the cache holds.
    initialize(nullptr, {});
    const ShaderId_t any = shaders->load("zz_test", testOptions);
    ASSERT_TRUE(settled(any));
    EXPECT_EQ(shaders->state(any).state, EShaderState::kReady);
    EXPECT_NE(shaders->bytecode(any, EShaderTarget::kSpirv), nullptr);

    // A compiler handed in later compiles what the cache lacks.
    shaders->setCompiler(compiler);
    const ShaderId_t later = shaders->load("zz_test", {.kind = EShaderKind::kFragment, .entry = "fragment_other", .defines = {{"X"}}});
    ASSERT_TRUE(settled(later));
    EXPECT_EQ(shaders->state(later).state, EShaderState::kReady) << shaders->state(later).error;
}

}  // namespace
