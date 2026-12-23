#pragma once

#include "engine/core/launch_options.hpp"
#include "engine/host/host.hpp"

#include <optional>
#include <string>
#include <vector>

// What both executables do the same way: read the command line and say where the engine is. Loading and wiring the
// modules is the engine's host library (docs/host.md). The game's own code never loads a module.
namespace game {

struct LaunchArgs_t {
    zigzag::LaunchOptions_t options;  // --tick-rate= --host= --port= --log-*=
    std::vector<std::string> vars;    // "+name value" pairs, for IVars::applyLaunchArgs
    // --host=: kClient; --listen: kListen; neither: kOffline.
    zigzag::ESessionMode mode = zigzag::ESessionMode::kOffline;
};

// Prints the reason and returns nothing when an argument is wrong.
[[nodiscard]] std::optional<LaunchArgs_t> parseArgs(int argc, char** argv);

// exe: argv[0]. The engine modules are in <exe folder>/../engine; the log goes to <exe folder>/../logs/<name>.log
// unless the command line named a file.
[[nodiscard]] zigzag::HostDesc_t hostDesc(const char* exe, const std::string& name, const zigzag::LogConfig_t& log);

}  // namespace game
