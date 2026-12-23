#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_compression.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_vars.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>

namespace zigzag {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr std::string_view kSourceFolder = "shaders";
constexpr std::array kAllTargets{EShaderTarget::kSpirv, EShaderTarget::kMsl, EShaderTarget::kDxil};
constexpr uint32_t kCacheMagic = 0x48535a5a;  // "ZZSH"
constexpr uint32_t kCacheFormat = 1;
constexpr std::size_t kMaxCacheBytes = 64u * 1024 * 1024;  // a cache file never unpacks to more than this
constexpr int kMaxIncludeDepth = 32;

// --- hashing: FNV-1a 64. Not cryptographic, and it does not need to be: it only names cache files. ---

class CHash {
public:
    CHash& add(std::span<const uint8_t> bytes) {
        for (const uint8_t byte : bytes) {
            m_value = (m_value ^ byte) * 0x100000001b3ull;
        }
        return *this;
    }
    // Strings end with a zero so "ab" + "c" and "a" + "bc" differ.
    CHash& add(std::string_view text) {
        add({reinterpret_cast<const uint8_t*>(text.data()), text.size()});
        const uint8_t end = 0;
        return add({&end, 1});
    }
    CHash& add(uint64_t number) {
        std::array<uint8_t, 8> bytes{};
        std::memcpy(bytes.data(), &number, bytes.size());
        return add(bytes);
    }
    [[nodiscard]] uint64_t value() const { return m_value; }

private:
    uint64_t m_value = 0xcbf29ce484222325ull;
};

std::string_view targetName(EShaderTarget target) {
    switch (target) {
        case EShaderTarget::kSpirv: return "spv";
        case EShaderTarget::kMsl: return "msl";
        case EShaderTarget::kDxil: return "dxil";
    }
    return "unknown";
}

std::vector<ShaderDefine_t> sortedDefines(std::vector<ShaderDefine_t> defines) {
    std::ranges::sort(defines, [](const ShaderDefine_t& a, const ShaderDefine_t& b) {
        return a.name != b.name ? a.name < b.name : a.value < b.value;
    });
    return defines;
}

uint64_t keyOf(std::string_view name, const ShaderOptions_t& options) {
    CHash hash;
    hash.add(name).add(static_cast<uint64_t>(options.kind)).add(options.entry);
    for (const ShaderDefine_t& define : sortedDefines(options.defines)) {
        hash.add(define.name).add(define.value);
    }
    return hash.value();
}

// --- sources and includes ---

std::string folderOf(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string_view::npos ? std::string{} : std::string{path.substr(0, slash)};
}

// An #include "x" is looked up next to the including file first, then under shaders/.
std::optional<std::string> resolveInclude(std::string_view requested, std::string_view includer) {
    const std::string folder = folderOf(includer);
    for (const std::string& candidate : {folder.empty() ? std::string{requested} : folder + "/" + std::string{requested},
                                         std::string{kSourceFolder} + "/" + std::string{requested}}) {
        if (files::isSafePath(candidate) && files::exists(candidate)) {
            return candidate;
        }
    }
    return std::nullopt;
}

// The names inside #include "..." / <...> lines (a plain scan: enough to know which files a shader depends on).
std::vector<std::string> includesIn(std::string_view text) {
    std::vector<std::string> names;
    while (!text.empty()) {
        const std::size_t end = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        line.remove_prefix(std::min(line.find_first_not_of(" \t"), line.size()));
        if (!line.starts_with('#')) {
            continue;
        }
        line.remove_prefix(1);
        line.remove_prefix(std::min(line.find_first_not_of(" \t"), line.size()));
        if (!line.starts_with("include")) {
            continue;
        }
        const std::size_t open = line.find_first_of("\"<");
        if (open == std::string_view::npos) {
            continue;
        }
        const std::size_t close = line.find(line[open] == '"' ? '"' : '>', open + 1);
        if (close != std::string_view::npos) {
            names.emplace_back(line.substr(open + 1, close - open - 1));
        }
    }
    return names;
}

// A shader's source and every file it includes, read once in the job and handed to the compiler from memory.
struct SourceSet_t {
    std::string main;                         // "shaders/<name>.hlsl"
    std::map<std::string, std::string> texts;  // path -> text, the main file included
    std::map<std::pair<std::string, std::string>, std::string> resolved;  // (requested, includer) -> path
    uint64_t contentHash = 0;
};

void readIncludes(SourceSet_t& set, const std::string& path, int depth) {
    if (depth > kMaxIncludeDepth) {
        return;
    }
    for (const std::string& requested : includesIn(set.texts[path])) {
        const std::optional<std::string> found = resolveInclude(requested, path);
        if (!found) {
            continue;  // the compiler reports it with file and line
        }
        set.resolved[{requested, path}] = *found;
        if (set.texts.contains(*found)) {
            continue;
        }
        TextResult_t text = files::readText(*found);
        if (text) {
            set.texts[*found] = std::move(*text);
            readIncludes(set, *found, depth + 1);
        }
    }
}

// nullopt: the main file is not there.
std::optional<SourceSet_t> readSources(std::string_view name) {
    SourceSet_t set{.main = std::format("{}/{}.hlsl", kSourceFolder, name)};
    TextResult_t text = files::readText(set.main);
    if (!text) {
        return std::nullopt;
    }
    set.texts[set.main] = std::move(*text);
    readIncludes(set, set.main, 0);
    CHash hash;
    for (const auto& [path, content] : set.texts) {  // std::map: a fixed order
        hash.add(path).add(content);
    }
    set.contentHash = hash.value();
    return set;
}

std::optional<ShaderInclude_t> includeFromSet(std::string_view requested, std::string_view includer, void* user) {
    const SourceSet_t& set = *static_cast<const SourceSet_t*>(user);
    const auto path = set.resolved.find({std::string{requested}, std::string{includer}});
    if (path == set.resolved.end()) {
        return std::nullopt;
    }
    const auto text = set.texts.find(path->second);
    if (text == set.texts.end()) {
        return std::nullopt;
    }
    return ShaderInclude_t{.name = text->first, .text = text->second};
}

// --- cache files ---

class CWriter {
public:
    void u8(uint8_t value) { m_bytes.push_back(value); }
    void u32(uint32_t value) { raw(&value, sizeof(value)); }
    void u64(uint64_t value) { raw(&value, sizeof(value)); }
    void text(std::string_view value) {
        u32(static_cast<uint32_t>(value.size()));
        raw(value.data(), value.size());
    }
    void bytes(std::span<const uint8_t> value) {
        u32(static_cast<uint32_t>(value.size()));
        raw(value.data(), value.size());
    }
    [[nodiscard]] Bytes& result() { return m_bytes; }

private:
    void raw(const void* data, std::size_t size) {
        const auto* first = static_cast<const uint8_t*>(data);
        m_bytes.insert(m_bytes.end(), first, first + size);
    }
    Bytes m_bytes;
};

// Every read checks the bounds; after the first failure ok() stays false and reads give zeros.
class CReader {
public:
    explicit CReader(std::span<const uint8_t> bytes) : m_bytes(bytes) {}
    uint8_t u8() {
        uint8_t value = 0;
        raw(&value, sizeof(value));
        return value;
    }
    uint32_t u32() {
        uint32_t value = 0;
        raw(&value, sizeof(value));
        return value;
    }
    uint64_t u64() {
        uint64_t value = 0;
        raw(&value, sizeof(value));
        return value;
    }
    std::string text() {
        const uint32_t size = u32();
        if (!fits(size)) return {};
        std::string value(reinterpret_cast<const char*>(m_bytes.data() + m_at), size);
        m_at += size;
        return value;
    }
    Bytes bytes() {
        const uint32_t size = u32();
        if (!fits(size)) return {};
        Bytes value(m_bytes.begin() + static_cast<std::ptrdiff_t>(m_at), m_bytes.begin() + static_cast<std::ptrdiff_t>(m_at + size));
        m_at += size;
        return value;
    }
    // A count of items that each take at least one byte: refuses counts the rest of the data cannot hold.
    uint32_t count() {
        const uint32_t value = u32();
        if (value > m_bytes.size() - std::min(m_at, m_bytes.size())) {
            m_ok = false;
            return 0;
        }
        return value;
    }
    [[nodiscard]] bool ok() const { return m_ok; }
    [[nodiscard]] std::span<const uint8_t> rest() const { return m_ok ? m_bytes.subspan(m_at) : std::span<const uint8_t>{}; }

private:
    bool fits(std::size_t size) {
        if (!m_ok || m_at + size > m_bytes.size()) {
            m_ok = false;
            return false;
        }
        return true;
    }
    void raw(void* out, std::size_t size) {
        if (fits(size)) {
            std::memcpy(out, m_bytes.data() + m_at, size);
            m_at += size;
        }
    }
    std::span<const uint8_t> m_bytes;
    std::size_t m_at = 0;
    bool m_ok = true;
};

void writeResources(CWriter& out, const std::vector<ShaderResource_t>& resources) {
    out.u32(static_cast<uint32_t>(resources.size()));
    for (const ShaderResource_t& resource : resources) {
        out.text(resource.name);
        out.u32(resource.set);
        out.u32(resource.slot);
        out.u8(resource.readOnly ? 1 : 0);
    }
}

std::vector<ShaderResource_t> readResources(CReader& in) {
    std::vector<ShaderResource_t> resources(in.count());
    for (ShaderResource_t& resource : resources) {
        resource.name = in.text();
        resource.set = in.u32();
        resource.slot = in.u32();
        resource.readOnly = in.u8() != 0;
    }
    return resources;
}

void writeReflection(CWriter& out, const ShaderReflection_t& reflection) {
    out.u8(static_cast<uint8_t>(reflection.kind));
    out.u32(static_cast<uint32_t>(reflection.inputs.size()));
    for (const ShaderVertexInput_t& input : reflection.inputs) {
        out.text(input.name);
        out.u32(input.location);
        out.u8(static_cast<uint8_t>(input.type));
        out.u32(input.components);
    }
    out.u32(static_cast<uint32_t>(reflection.uniformBlocks.size()));
    for (const ShaderUniformBlock_t& block : reflection.uniformBlocks) {
        out.text(block.name);
        out.u32(block.set);
        out.u32(block.slot);
        out.u32(block.size);
        out.u32(static_cast<uint32_t>(block.members.size()));
        for (const ShaderUniformMember_t& member : block.members) {
            out.text(member.name);
            out.u32(member.offset);
            out.u32(member.size);
            out.u8(static_cast<uint8_t>(member.type));
            out.u32(member.components);
            out.u32(member.columns);
            out.u32(member.arraySize);
        }
    }
    writeResources(out, reflection.textures);
    writeResources(out, reflection.storageTextures);
    writeResources(out, reflection.storageBuffers);
    for (const uint32_t threads : reflection.threadCount) {
        out.u32(threads);
    }
}

ShaderReflection_t readReflection(CReader& in) {
    ShaderReflection_t reflection;
    reflection.kind = static_cast<EShaderKind>(in.u8());
    reflection.inputs.resize(in.count());
    for (ShaderVertexInput_t& input : reflection.inputs) {
        input.name = in.text();
        input.location = in.u32();
        input.type = static_cast<EShaderValueType>(in.u8());
        input.components = in.u32();
    }
    reflection.uniformBlocks.resize(in.count());
    for (ShaderUniformBlock_t& block : reflection.uniformBlocks) {
        block.name = in.text();
        block.set = in.u32();
        block.slot = in.u32();
        block.size = in.u32();
        block.members.resize(in.count());
        for (ShaderUniformMember_t& member : block.members) {
            member.name = in.text();
            member.offset = in.u32();
            member.size = in.u32();
            member.type = static_cast<EShaderValueType>(in.u8());
            member.components = in.u32();
            member.columns = in.u32();
            member.arraySize = in.u32();
        }
    }
    reflection.textures = readResources(in);
    reflection.storageTextures = readResources(in);
    reflection.storageBuffers = readResources(in);
    for (uint32_t& threads : reflection.threadCount) {
        threads = in.u32();
    }
    return reflection;
}

// What one cache file holds: the bytecode of one variant for one target.
struct CacheEntry_t {
    std::string compilerVersion;
    uint64_t contentHash = 0;  // of the sources it was made from
    ShaderBytecode_t bytecode;
    ShaderReflection_t reflection;
};

// Header (magic, format, packed flag) + payload; the payload is zstd-packed when compression.dll was given.
Bytes encodeCache(const CacheEntry_t& entry, const ICompression* compression) {
    CWriter payload;
    payload.text(entry.compilerVersion);
    payload.u64(entry.contentHash);
    payload.u8(static_cast<uint8_t>(entry.bytecode.target));
    payload.text(entry.bytecode.entry);
    payload.bytes(entry.bytecode.bytes);
    writeReflection(payload, entry.reflection);

    CWriter file;
    file.u32(kCacheMagic);
    file.u32(kCacheFormat);
    if (compression != nullptr) {
        if (CompressionResult_t packed = compression->compress(ECompression::kZstd, payload.result())) {
            file.u8(1);
            file.u64(payload.result().size());
            file.bytes(*packed);
            return std::move(file.result());
        }
    }
    file.u8(0);
    file.bytes(payload.result());
    return std::move(file.result());
}

std::optional<CacheEntry_t> decodeCache(std::span<const uint8_t> bytes, const ICompression* compression) {
    CReader file(bytes);
    if (file.u32() != kCacheMagic || file.u32() != kCacheFormat) {
        return std::nullopt;
    }
    const bool packed = file.u8() != 0;
    const uint64_t size = packed ? file.u64() : 0;
    Bytes payload = file.bytes();
    if (!file.ok()) {
        return std::nullopt;
    }
    if (packed) {
        if (compression == nullptr || size > kMaxCacheBytes) {
            return std::nullopt;  // packed, but nothing here can unpack it
        }
        CompressionResult_t unpacked = compression->decompress(ECompression::kZstd, payload, static_cast<std::size_t>(size));
        if (!unpacked) {
            return std::nullopt;
        }
        payload = std::move(*unpacked);
    }
    CReader in(payload);
    CacheEntry_t entry;
    entry.compilerVersion = in.text();
    entry.contentHash = in.u64();
    entry.bytecode.target = static_cast<EShaderTarget>(in.u8());
    entry.bytecode.entry = in.text();
    entry.bytecode.bytes = in.bytes();
    entry.reflection = readReflection(in);
    if (!in.ok() || entry.bytecode.bytes.empty()) {
        return std::nullopt;
    }
    return entry;
}

// --- jobs ---

// Everything a job needs, copied: the job never touches the module's state.
struct JobInput_t {
    ShaderId_t id = 0;
    std::string name;
    ShaderOptions_t options;
    uint64_t variantKey = 0;
    std::vector<EShaderTarget> targets;  // empty: whatever the cache has (no compiler)
    IShaderCompiler* compiler = nullptr;
    ICompression* compression = nullptr;
    bool useCache = true;
    std::string cacheDir;
    bool debugInfo = false;
    bool reload = false;
};

struct JobResult_t {
    ShaderId_t id = 0;
    bool reload = false;
    bool ok = false;
    bool compiled = false;  // the compiler ran
    bool fromCache = false;  // everything came from the cache
    uint32_t cacheWrites = 0;
    std::array<std::optional<ShaderBytecode_t>, kShaderTargetCount> bytecode;
    ShaderReflection_t reflection;
    std::vector<std::string> files;  // the source and its includes, for hot reload
    std::string error;
    std::vector<ShaderError_t> errors;
};

std::string cachePath(const JobInput_t& input, EShaderTarget target) {
    const uint64_t key = CHash{}.add(input.variantKey).add(static_cast<uint64_t>(target)).add(input.debugInfo ? 1u : 0u).value();
    return std::format("{}/{:016x}.{}", input.cacheDir, key, targetName(target));
}

// The cache file from the write root first (this machine's compiles), then through the mounts (a shipped cache).
std::optional<CacheEntry_t> readCache(const std::string& path, const ICompression* compression) {
    if (IFiles* fileSystem = files::get(); fileSystem != nullptr && !fileSystem->writeRoot().empty()) {
        if (ReadResult_t bytes = files::readFile(fileSystem->writeRoot() / path)) {
            if (std::optional<CacheEntry_t> entry = decodeCache(*bytes, compression)) {
                return entry;
            }
        }
    }
    if (ReadResult_t bytes = files::read(path)) {
        return decodeCache(*bytes, compression);
    }
    return std::nullopt;
}

bool writeCache(const std::string& path, const CacheEntry_t& entry, const ICompression* compression) {
    IFiles* fileSystem = files::get();
    if (fileSystem == nullptr || fileSystem->writeRoot().empty()) {
        return false;
    }
    const auto written = fileSystem->write(path, encodeCache(entry, compression));
    if (!written) {
        ZIGZAG_LOG_WARN("shaders", "cannot write the shader cache file {}: {}", path, written.error());
    }
    return written.has_value();
}

std::string errorText(const std::vector<ShaderError_t>& errors) {
    std::string text;
    for (const ShaderError_t& error : errors) {
        if (!text.empty()) text += '\n';
        text += error.line > 0 ? std::format("{}:{}: {}", error.file, error.line, error.message) : error.message;
    }
    return text;
}

// One target: the cache when it is current, else the compiler. false + result.errors when it failed.
bool makeTarget(const JobInput_t& input, const std::optional<SourceSet_t>& sources, EShaderTarget target, JobResult_t& result) {
    const std::string path = cachePath(input, target);
    const std::string_view compilerVersion = input.compiler != nullptr ? input.compiler->version() : std::string_view{};
    if (input.useCache) {
        if (std::optional<CacheEntry_t> entry = readCache(path, input.compression)) {
            const bool sameSource = sources && entry->contentHash == sources->contentHash;
            const bool sameCompiler = entry->compilerVersion == compilerVersion;
            // Without a compiler any cached bytecode is better than none; with one, only a current file counts.
            if (input.compiler == nullptr || (sameSource && sameCompiler)) {
                if (input.compiler == nullptr && sources && !sameSource) {
                    ZIGZAG_LOG_WARN("shaders", "{}: the cached bytecode is older than the source (no compiler to rebuild it)", path);
                }
                result.reflection = std::move(entry->reflection);
                result.bytecode[static_cast<std::size_t>(target)] = std::move(entry->bytecode);
                return true;
            }
        }
    }
    if (input.compiler == nullptr) {
        return false;
    }
    if (!sources) {
        result.errors.push_back({.message = std::format("shader source not found: {}/{}.hlsl", kSourceFolder, input.name)});
        return false;
    }
    result.compiled = true;
    const ShaderCompileDesc_t desc{.name = sources->main,
                                   .source = sources->texts.at(sources->main),
                                   .entry = input.options.entry,
                                   .kind = input.options.kind,
                                   .defines = input.options.defines,
                                   .target = target,
                                   .debugInfo = input.debugInfo};
    ShaderCompileResult_t compiled = input.compiler->compile(desc, &includeFromSet, const_cast<SourceSet_t*>(&*sources));
    if (!compiled.ok()) {
        result.errors = std::move(compiled.errors);
        if (result.errors.empty()) {
            result.errors.push_back({.message = "the compiler returned no bytecode"});
        }
        return false;
    }
    if (input.useCache && writeCache(path, {.compilerVersion = std::string{compilerVersion},
                                            .contentHash = sources->contentHash,
                                            .bytecode = compiled.bytecode,
                                            .reflection = compiled.reflection},
                                      input.compression)) {
        ++result.cacheWrites;
    }
    result.reflection = std::move(compiled.reflection);
    result.bytecode[static_cast<std::size_t>(target)] = std::move(compiled.bytecode);
    return true;
}

// The work of one job: every target of one shader.
JobResult_t runJob(const JobInput_t& input) {
    JobResult_t result{.id = input.id, .reload = input.reload};
    const std::optional<SourceSet_t> sources = readSources(input.name);
    if (sources) {
        for (const auto& [path, text] : sources->texts) {
            result.files.push_back(path);
        }
    } else {
        result.files.push_back(std::format("{}/{}.hlsl", kSourceFolder, input.name));
    }

    const std::vector<EShaderTarget> targets =
        input.targets.empty() ? std::vector<EShaderTarget>{kAllTargets.begin(), kAllTargets.end()} : input.targets;
    uint32_t made = 0;
    bool failed = false;
    for (const EShaderTarget target : targets) {
        if (makeTarget(input, sources, target, result)) {
            ++made;
        } else if (!input.targets.empty()) {
            failed = true;
            break;
        }
    }
    result.ok = !failed && made > 0;
    result.fromCache = result.ok && !result.compiled;
    if (!result.ok && result.errors.empty()) {
        result.errors.push_back({.message = input.compiler == nullptr
                                                ? std::format("{} ({}) is not in the shader cache and there is no compiler", input.name, input.options.entry)
                                                : std::format("{} ({}): nothing compiled", input.name, input.options.entry)});
    }
    result.error = errorText(result.errors);
    return result;
}

// Where jobs leave their results for pump(). One per initialize(): results of an older one land in a box nobody reads.
struct Inbox_t {
    IMutex* lock = nullptr;  // the module's; null without threads.dll (then jobs run inline on the main thread)
    std::vector<JobResult_t> results;
};

// --- the library ---

struct Shader_t {
    std::string name;
    ShaderOptions_t options;
    uint64_t variantKey = 0;
    EShaderState state = EShaderState::kCompiling;
    std::string error;
    std::vector<ShaderError_t> errors;
    uint32_t version = 0;
    std::array<std::optional<ShaderBytecode_t>, kShaderTargetCount> bytecode;
    ShaderReflection_t reflection;
    std::vector<std::string> files;
    bool busy = false;   // a job is running
    bool again = false;  // a file changed while it ran: run once more
};

// Shaders001.
class CShaders final : public IShaders {
public:
    // Created at the first CreateInterface, after CModule::load bound the thread pool. The lock is never destroyed:
    // jobs of an earlier initialize() may still hold it.
    CShaders() {
        if (IThreads* threads = threading::get()) {
            m_lock = threads->createMutex();
        }
        m_inbox = std::make_shared<Inbox_t>(Inbox_t{.lock = m_lock});
    }

    void initialize(const ShadersDesc_t& desc) override {
        if (m_watch != 0 && files::get() != nullptr) {
            files::get()->unwatch(m_watch);
        }
        m_watch = 0;
        m_desc = desc;
        m_shaders.clear();
        m_byKey.clear();
        m_stats = {};
        m_inbox = std::make_shared<Inbox_t>(Inbox_t{.lock = m_lock});
        if (IVars* vars = desc.vars) {
            vars->define({.name = "shader_hot_reload", .description = "recompile shaders whose source files change", .defaultValue = true});
            vars->define({.name = "shader_cache", .description = "keep compiled shaders on disk (under the files write root)", .defaultValue = true});
            vars->define({.name = "shader_cache_dir", .description = "folder of the shader cache, relative to the write root",
                          .defaultValue = std::string{"shadercache"}});
            vars->define({.name = "shader_debug_info", .description = "compile shaders with debug information (GPU debuggers)",
                          .defaultValue = false});
        }
        if (IFiles* fileSystem = files::get()) {
            m_watch = fileSystem->watch(kSourceFolder);
        }
    }

    void setCompiler(IShaderCompiler* compiler) override { m_desc.compiler = compiler; }

    [[nodiscard]] ShaderId_t load(std::string_view name, const ShaderOptions_t& options) override {
        if (!files::isSafePath(name) || options.entry.empty()) {
            ZIGZAG_LOG_WARN("shaders", "refused shader name '{}' (entry '{}')", name, options.entry);
            return 0;
        }
        const uint64_t key = keyOf(name, options);
        if (const auto known = m_byKey.find(key); known != m_byKey.end()) {
            return known->second;
        }
        m_shaders.push_back({.name = std::string{name}, .options = options, .variantKey = key});
        m_shaders.back().options.defines = sortedDefines(options.defines);
        const auto id = static_cast<ShaderId_t>(m_shaders.size());
        m_byKey.emplace(key, id);
        startJob(id, false);
        return id;
    }

    std::vector<ShaderId_t> compileAll(std::span<const ShaderRequest_t> requests) override {
        std::vector<ShaderId_t> ids;
        for (const ShaderRequest_t& request : requests) {
            ids.push_back(load(request.name, request.options));
        }
        return ids;
    }

    [[nodiscard]] uint64_t variantKey(std::string_view name, const ShaderOptions_t& options) const override {
        return keyOf(name, options);
    }

    [[nodiscard]] ShaderState_t state(ShaderId_t id) const override {
        const Shader_t* shader = find(id);
        if (shader == nullptr) {
            return {.state = EShaderState::kFailed, .error = "unknown shader id"};
        }
        return {.state = shader->state, .error = shader->error, .errors = shader->errors, .version = shader->version};
    }

    [[nodiscard]] ShaderInfo_t info(ShaderId_t id) const override {
        const Shader_t* shader = find(id);
        return shader == nullptr ? ShaderInfo_t{} : ShaderInfo_t{.name = shader->name, .options = shader->options, .variantKey = shader->variantKey};
    }

    [[nodiscard]] const ShaderBytecode_t* bytecode(ShaderId_t id, EShaderTarget target) const override {
        const Shader_t* shader = find(id);
        if (shader == nullptr || shader->version == 0) {
            return nullptr;
        }
        const std::optional<ShaderBytecode_t>& code = shader->bytecode[static_cast<std::size_t>(target)];
        return code ? &*code : nullptr;
    }

    [[nodiscard]] const ShaderReflection_t* reflection(ShaderId_t id) const override {
        const Shader_t* shader = find(id);
        return shader == nullptr || shader->version == 0 ? nullptr : &shader->reflection;
    }

    void onChanged(ShaderChangedFn fn, void* user) override {
        if (fn != nullptr && std::ranges::find(m_callbacks, std::pair{fn, user}) == m_callbacks.end()) {
            m_callbacks.emplace_back(fn, user);
        }
    }

    void removeOnChanged(ShaderChangedFn fn, void* user) override { std::erase(m_callbacks, std::pair{fn, user}); }

    void pump() override {
        std::vector<JobResult_t> results;
        {
            threading::CLock hold(m_inbox->lock);
            results.swap(m_inbox->results);
        }
        std::vector<ShaderId_t> changed;
        for (JobResult_t& result : results) {
            if (apply(result)) {
                changed.push_back(result.id);
            }
        }
        reloadChangedFiles();
        const auto callbacks = m_callbacks;  // a callback may unregister itself
        for (const ShaderId_t id : changed) {
            for (const auto& [fn, user] : callbacks) {
                fn(id, user);
            }
        }
    }

    [[nodiscard]] uint32_t pending() const override {
        return static_cast<uint32_t>(std::ranges::count_if(m_shaders, [](const Shader_t& shader) { return shader.busy; }));
    }

    [[nodiscard]] ShadersStats_t stats() const override {
        ShadersStats_t stats = m_stats;
        stats.shaders = static_cast<uint32_t>(m_shaders.size());
        for (const Shader_t& shader : m_shaders) {
            stats.ready += shader.state == EShaderState::kReady ? 1 : 0;
            stats.compiling += shader.state == EShaderState::kCompiling ? 1 : 0;
            stats.failed += shader.state == EShaderState::kFailed ? 1 : 0;
        }
        return stats;
    }

private:
    [[nodiscard]] const Shader_t* find(ShaderId_t id) const {
        return id == 0 || id > m_shaders.size() ? nullptr : &m_shaders[id - 1];
    }

    [[nodiscard]] bool varBool(std::string_view name, bool fallback) const {
        return m_desc.vars != nullptr && m_desc.vars->defined(name) ? m_desc.vars->getBool(name) : fallback;
    }

    [[nodiscard]] std::vector<EShaderTarget> targets() const {
        if (!m_desc.targets.empty()) {
            return m_desc.targets;
        }
        return m_desc.compiler != nullptr ? m_desc.compiler->targets() : std::vector<EShaderTarget>{};
    }

    void startJob(ShaderId_t id, bool reload) {
        Shader_t& shader = m_shaders[id - 1];
        shader.busy = true;
        shader.again = false;
        const std::string cacheDir = m_desc.vars != nullptr && m_desc.vars->defined("shader_cache_dir")
                                         ? m_desc.vars->getString("shader_cache_dir")
                                         : std::string{"shadercache"};
        JobInput_t input{.id = id,
                         .name = shader.name,
                         .options = shader.options,
                         .variantKey = shader.variantKey,
                         .targets = targets(),
                         .compiler = m_desc.compiler,
                         .compression = m_desc.compression,
                         .useCache = varBool("shader_cache", true) && files::isSafePath(cacheDir),
                         .cacheDir = cacheDir,
                         .debugInfo = varBool("shader_debug_info", false),
                         .reload = reload};
        threading::run([input = std::move(input), inbox = m_inbox] {
            JobResult_t result = runJob(input);
            threading::CLock hold(inbox->lock);
            inbox->results.push_back(std::move(result));
        });
    }

    // true: the shader's state or bytecode changed.
    bool apply(JobResult_t& result) {
        if (result.id == 0 || result.id > m_shaders.size()) {
            return false;
        }
        Shader_t& shader = m_shaders[result.id - 1];
        shader.busy = false;
        shader.files = std::move(result.files);
        m_stats.compileJobs += result.compiled ? 1 : 0;
        m_stats.compileErrors += result.compiled && !result.ok ? 1 : 0;
        m_stats.cacheHits += result.fromCache ? 1 : 0;
        m_stats.cacheWrites += result.cacheWrites;
        m_stats.reloads += result.reload ? 1 : 0;
        if (result.ok) {
            shader.bytecode = std::move(result.bytecode);
            shader.reflection = std::move(result.reflection);
            shader.state = EShaderState::kReady;
            shader.error.clear();
            shader.errors.clear();
            ++shader.version;
        } else {
            // A failed reload keeps the bytecode it had: the error is reported, the shader keeps drawing.
            shader.state = shader.version > 0 ? EShaderState::kReady : EShaderState::kFailed;
            shader.error = result.error;
            shader.errors = std::move(result.errors);
            ZIGZAG_LOG_WARN("shaders", "{} ({}): {}", shader.name, shader.options.entry, shader.error);
        }
        if (shader.again) {
            startJob(result.id, true);
        }
        return true;
    }

    // Changed files under shaders/ -> a recompile of every shader that reads one of them.
    void reloadChangedFiles() {
        IFiles* fileSystem = files::get();
        if (fileSystem == nullptr || m_watch == 0) {
            return;
        }
        std::set<std::string> changed;
        while (std::optional<FileChange_t> change = fileSystem->nextChange(m_watch)) {
            changed.insert(std::move(change->path));
        }
        if (changed.empty() || !varBool("shader_hot_reload", true) || m_desc.compiler == nullptr) {
            return;
        }
        for (std::size_t index = 0; index < m_shaders.size(); ++index) {
            Shader_t& shader = m_shaders[index];
            if (!std::ranges::any_of(shader.files, [&](const std::string& path) { return changed.contains(path); })) {
                continue;
            }
            ZIGZAG_LOG_INFO("shaders", "reloading {} ({})", shader.name, shader.options.entry);
            if (shader.busy) {
                shader.again = true;
            } else {
                startJob(static_cast<ShaderId_t>(index + 1), true);
            }
        }
    }

    ShadersDesc_t m_desc;
    std::vector<Shader_t> m_shaders;  // id = index + 1
    std::map<uint64_t, ShaderId_t> m_byKey;
    std::vector<std::pair<ShaderChangedFn, void*>> m_callbacks;
    ShadersStats_t m_stats;
    IMutex* m_lock = nullptr;
    std::shared_ptr<Inbox_t> m_inbox;
    WatchId_t m_watch = 0;
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CShaders, IShaders, kShadersInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
