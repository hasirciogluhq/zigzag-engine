#pragma once

#include "engine/core/launch_options.hpp"
#include "engine/interface/module_loader.hpp"

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

// What both executables do the same way: read the command line, start the three shared services (log, threads,
// files) and load engine modules by name. The game's own code never loads a module.
namespace game {

struct LaunchArgs_t {
    zigzag::LaunchOptions_t options;  // --tick-rate= --host= --port= --log-*=
    std::vector<std::string> vars;    // "+name value" pairs, for IVars::applyLaunchArgs
    bool hostGiven = false;           // --host= was on the command line: join that server
    bool listen = false;              // --listen: the built-in server also takes players from the network
};

// Prints the reason and returns nothing when an argument is wrong.
[[nodiscard]] std::optional<LaunchArgs_t> parseArgs(int argc, char** argv);

class CEngineHost {
public:
    // exe: argv[0]. The engine modules are in <exe folder>/../engine, the log goes to <exe folder>/../logs/<name>.log.
    void start(const char* exe, const std::string& name, zigzag::LogConfig_t log);
    // The interface of a module, loading the module on first use. nullptr (and a log line) when it is missing.
    template <typename Interface>
    [[nodiscard]] Interface* get(const std::string& moduleName, const char* interfaceName) {
        return static_cast<Interface*>(find(moduleName, interfaceName));
    }
    // Once per frame / tick: finished background work is handed to the main thread, watched files are checked.
    void pump();
    // Flushes the log and leaves without static destructors (modules log from theirs).
    [[noreturn]] void exit(int code);

    [[nodiscard]] zigzag::ILog* log() const { return m_log; }
    [[nodiscard]] zigzag::IThreads* threads() const { return m_threads; }

private:
    [[nodiscard]] void* find(const std::string& moduleName, const char* interfaceName);

    std::filesystem::path m_engineDir;
    zigzag::ILog* m_log = nullptr;
    zigzag::IThreads* m_threads = nullptr;
    zigzag::IFiles* m_files = nullptr;
    zigzag::CModule m_logModule;
    zigzag::CModule m_threadsModule;
    zigzag::CModule m_filesModule;
    std::map<std::string, std::unique_ptr<zigzag::CModule>> m_modules;
};

}  // namespace game
