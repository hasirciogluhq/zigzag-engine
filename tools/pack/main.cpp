// zigzag_pack: packs folders into one pack file, lists and verifies packs. docs/files.md, "The pack tool".
#include "engine/host/game_files.hpp"
#include "engine/host/host.hpp"
#include "engine/interface/i_compression.hpp"
#include "engine/interface/i_files.hpp"

#include <array>
#include <charconv>
#include <expected>
#include <filesystem>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace zigzag;
namespace fs = std::filesystem;

constexpr int kFailed = 1;
constexpr int kBadUsage = 2;

constexpr std::string_view kUsage = R"(usage:
  zigzag_pack build <out.pack> <folder>... [options]   packs the files below the folders; a later folder wins
  zigzag_pack list <pack>                              path, size, stored size and codec of every file
  zigzag_pack verify <pack>                            reads every file and compares its checksum

build options:
  --include <pattern>   only files that match (repeatable)
  --exclude <pattern>   leave out files that match (repeatable, wins over --include)
                        '*' and '?'; without '/' matched against the file name, with '/' against the path in the pack
  --at <path>           the folders after it are put under this path in the pack ("" = the root again)
  --codec <name>        zstd (default), lz4, gzip, zlib, brotli or none
  --level <number>      of the codec; default: its standard level

any command:
  --engine <folder>     where the engine modules are; default: next to the tool, ../engine, ../lib or engine/

exit code: 0 done, 1 failed, 2 wrong command line)";

constexpr std::array<std::string_view, 5> kCodecNames{"zstd", "lz4", "gzip", "zlib", "brotli"};  // the order of ECompression

struct Command_t {
    std::string name;
    fs::path pack;
    std::vector<PackSource_t> sources;
    PackOptions_t options;
    fs::path engineDir;
    bool help = false;
};

std::expected<std::optional<ECompression>, std::string> parseCodec(std::string_view text) {
    if (text == "none") {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < kCodecNames.size(); ++i) {
        if (text == kCodecNames[i]) {
            return static_cast<ECompression>(i);
        }
    }
    return std::unexpected("unknown codec: " + std::string{text});
}

// One "--name value" option.
std::expected<void, std::string> applyOption(Command_t& command, std::string& mountPoint, std::string_view name, const std::string& value) {
    if (name == "--engine") {
        command.engineDir = value;
        return {};
    }
    if (command.name != "build") {
        return std::unexpected("unknown option: " + std::string{name});
    }
    if (name == "--include") {
        command.options.include.push_back(value);
    } else if (name == "--exclude") {
        command.options.exclude.push_back(value);
    } else if (name == "--at") {
        mountPoint = value;
    } else if (name == "--codec") {
        const auto codec = parseCodec(value);
        if (!codec) {
            return std::unexpected(codec.error());
        }
        command.options.codec = *codec;
    } else if (name == "--level") {
        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), command.options.level);
        if (error != std::errc{} || end != value.data() + value.size()) {
            return std::unexpected("not a level: " + value);
        }
    } else {
        return std::unexpected("unknown option: " + std::string{name});
    }
    return {};
}

std::expected<Command_t, std::string> parse(std::span<char* const> args) {
    Command_t command;
    std::string mountPoint;
    std::vector<std::string> words;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string word = args[i];
        if (word == "--help" || word == "-h") {
            command.help = true;
            return command;
        }
        if (word.starts_with("--")) {
            if (i + 1 == args.size()) {
                return std::unexpected("no value after " + word);
            }
            if (auto applied = applyOption(command, mountPoint, word, args[++i]); !applied) {
                return std::unexpected(applied.error());
            }
        } else if (command.name.empty()) {
            command.name = word;
        } else if (command.pack.empty()) {
            command.pack = word;
        } else {
            command.sources.push_back({.folder = word, .mountPoint = mountPoint});
        }
    }
    if (command.name != "build" && command.name != "list" && command.name != "verify") {
        return std::unexpected(command.name.empty() ? "no command" : "unknown command: " + command.name);
    }
    if (command.pack.empty()) {
        return std::unexpected(std::string{"no pack file given"});
    }
    if ((command.name == "build") == command.sources.empty()) {
        return std::unexpected(command.sources.empty() ? "no folder to pack" : "one pack at a time");
    }
    return command;
}

// The build tree has the modules in ../engine, an installed package in ../lib, a shipped game in engine/.
std::expected<fs::path, std::string> findEngine(const fs::path& given) {
    const fs::path own = executableDir();
    const std::vector<fs::path> places = given.empty() ? std::vector<fs::path>{own, own / "../engine", own / "../lib", own / "engine"}
                                                       : std::vector<fs::path>{given};
    std::string tried;
    for (const fs::path& place : places) {
        std::error_code error;
        if (fs::is_regular_file(place / moduleFileName("files"), error)) {
            return place;
        }
        tried += "\n  " + place.lexically_normal().string();
    }
    return std::unexpected("no engine modules found (--engine <folder> names them); looked in:" + tried);
}

std::expected<void, std::string> list(const IFiles& files, const fs::path& pack) {
    const auto contents = files.packContents(pack);
    if (!contents) {
        return std::unexpected(contents.error());
    }
    for (const PackFile_t& file : *contents) {
        const std::string_view codec = file.codec ? kCodecNames[static_cast<std::size_t>(*file.codec)] : "plain";
        std::println("{:>12} {:>12} {:<6} {}", file.size, file.storedSize, codec, file.path);
    }
    return {};
}

// "<pack>: 12 files, 3400 bytes, 1200 stored"
std::expected<void, std::string> summary(const IFiles& files, const fs::path& pack) {
    const auto contents = files.packContents(pack);
    if (!contents) {
        return std::unexpected(contents.error());
    }
    uint64_t size = 0;
    uint64_t stored = 0;
    for (const PackFile_t& file : *contents) {
        size += file.size;
        stored += file.storedSize;
    }
    std::println("{}: {} files, {} bytes, {} stored", pack.string(), contents->size(), size, stored);
    return {};
}

std::expected<void, std::string> run(CHost& host, const Command_t& command) {
    auto* compression = host.get<ICompression>("compression", kCompressionInterface);
    if (compression == nullptr) {
        return std::unexpected(std::string{"the compression module does not load"});
    }
    IFiles& files = *host.files();
    files.setCompression(compression);
    if (command.name == "list") {
        return list(files, command.pack);
    }
    const auto done = command.name == "build" ? files.buildPack(command.sources, command.pack, command.options) : files.verifyPack(command.pack);
    return done ? summary(files, command.pack) : done;
}

}  // namespace

int main(int argc, char** argv) {
    const auto command = parse(std::span{argv, static_cast<std::size_t>(argc)}.subspan(1));
    if (!command) {
        std::println(stderr, "zigzag_pack: {}\n\n{}", command.error(), kUsage);
        return kBadUsage;
    }
    if (command->help) {
        std::println("{}", kUsage);
        return 0;
    }
    const auto engineDir = findEngine(command->engineDir);
    if (!engineDir) {
        std::println(stderr, "zigzag_pack: {}", engineDir.error());
        return kFailed;
    }
    CHost host;
    if (!host.start({.engineDir = *engineDir, .log = {.level = ELogLevel::kError}})) {
        std::println(stderr, "zigzag_pack: the engine modules in {} do not load", engineDir->string());
        host.exit(kFailed);
    }
    const auto done = run(host, *command);
    if (!done) {
        std::println(stderr, "zigzag_pack: {}", done.error());
    }
    host.exit(done ? 0 : kFailed);  // flushes stdout and stderr
}
