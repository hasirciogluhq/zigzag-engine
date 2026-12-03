#pragma once

#include "engine/core/api.hpp"
#include "engine/core/types.hpp"
#include "engine/interface/i_log.hpp"

#include <cstdint>
#include <expected>
#include <string>

namespace zigzag {

// Command line: --tick-rate=64 --host=127.0.0.1 --port=7777
//               --log-level=debug --log-cat=net:trace,render:warn --log-file=path.log
struct LaunchOptions_t {
    uint32_t tickRate = kDefaultTickRate;
    std::string host = "127.0.0.1";
    uint16_t port = kDefaultPort;
    LogConfig_t log;
};

// argv: char** (argv[0] is the program name and is skipped).
[[nodiscard]] CORE_API std::expected<LaunchOptions_t, std::string> parseLaunchOptions(int argc, char** argv);

}  // namespace zigzag
