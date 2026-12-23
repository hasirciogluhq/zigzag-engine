#include "host/launch.hpp"

#include <filesystem>
#include <print>
#include <string_view>
#include <utility>

namespace game {

std::optional<LaunchArgs_t> parseArgs(int argc, char** argv) {
    using zigzag::ESessionMode;
    LaunchArgs_t args;
    std::vector<char*> engineArgs{argv[0]};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--listen") {
            args.mode = args.mode == ESessionMode::kClient ? args.mode : ESessionMode::kListen;  // --host= wins
        } else if (arg.starts_with("+") && i + 1 < argc) {
            args.vars.emplace_back(arg);
            args.vars.emplace_back(argv[++i]);
        } else {
            if (arg.starts_with("--host=")) {
                args.mode = ESessionMode::kClient;
            }
            engineArgs.push_back(argv[i]);
        }
    }
    auto options = zigzag::parseLaunchOptions(static_cast<int>(engineArgs.size()), engineArgs.data());
    if (!options) {
        std::println(stderr, "{}", options.error());
        std::println(stderr, "usage: [--host=<address>] [--port=N] [--listen] [--tick-rate=N] [--log-level=...] [+variable value]...");
        return std::nullopt;
    }
    args.options = std::move(*options);
    return args;
}

zigzag::HostDesc_t hostDesc(const char* exe, const std::string& name, const zigzag::LogConfig_t& log) {
    const std::filesystem::path outDir = std::filesystem::absolute(exe).parent_path().parent_path();
    zigzag::HostDesc_t desc{.engineDir = outDir / "engine", .log = log};
    if (desc.log.file.empty()) {
        desc.log.file = (outDir / "logs" / (name + ".log")).string();
    }
    return desc;
}

}  // namespace game
