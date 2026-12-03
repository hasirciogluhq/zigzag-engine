#include "host/engine_host.hpp"

#include "engine/core/engine_log.hpp"

#include <print>
#include <string_view>

namespace game {

std::optional<LaunchArgs_t> parseArgs(int argc, char** argv) {
    LaunchArgs_t args;
    std::vector<char*> engineArgs{argv[0]};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--listen") {
            args.listen = true;
        } else if (arg.starts_with("+") && i + 1 < argc) {
            args.vars.emplace_back(arg);
            args.vars.emplace_back(argv[++i]);
        } else {
            args.hostGiven = args.hostGiven || arg.starts_with("--host=");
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

void CEngineHost::start(const char* exe, const std::string& name, zigzag::LogConfig_t log) {
    const std::filesystem::path outDir = std::filesystem::absolute(exe).parent_path().parent_path();
    m_engineDir = outDir / "engine";
    if (log.file.empty()) {
        log.file = (outDir / "logs" / (name + ".log")).string();
    }
    // Order matters: modules loaded later are handed the log, then the threads, then the files.
    m_log = zigzag::startLogging(m_logModule, m_engineDir, log);
    zigzag::bindCoreLog(m_log);
    m_threads = zigzag::startThreads(m_threadsModule, m_engineDir);
    m_files = zigzag::startFiles(m_filesModule, m_engineDir);  // mounts game/assets, then the engine's assets
    zigzag::bindCoreFiles(m_files);
}

void* CEngineHost::find(const std::string& moduleName, const char* interfaceName) {
    auto& module = m_modules[moduleName];
    if (module == nullptr) {
        module = std::make_unique<zigzag::CModule>();
        if (!module->load(m_engineDir / zigzag::moduleFileName(moduleName))) {
            ZIGZAG_LOG_ERROR("host", "module {} could not be loaded from {}", moduleName, m_engineDir.string());
        }
    }
    void* found = module->getInterface<void>(interfaceName);
    if (found == nullptr) {
        ZIGZAG_LOG_ERROR("host", "module {} has no interface {}", moduleName, interfaceName);
    }
    return found;
}

void CEngineHost::pump() {
    if (m_files != nullptr) {
        m_files->pump();
    }
    if (m_threads != nullptr) {
        m_threads->pumpMain();
    }
}

void CEngineHost::exit(int code) {
    if (m_threads != nullptr) {
        m_threads->shutdown();
    }
    zigzag::exitProcess(m_log, code);
}

}  // namespace game
