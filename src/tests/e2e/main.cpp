// End-to-end tests: xmake run e2e_tests
#include "engine/core/engine_log.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <map>
#include <memory>

namespace zigzag::e2e {
namespace {

std::filesystem::path g_engineDir;
std::filesystem::path g_logFile;
ILog* g_log = nullptr;
IThreads* g_threads = nullptr;
IFiles* g_files = nullptr;
CModule g_logModule;
std::map<std::string, std::unique_ptr<CModule>> g_modules;

}  // namespace

void start(const std::filesystem::path& engineDir, const std::filesystem::path& logFile) {
    g_engineDir = engineDir;
    g_logFile = logFile;
    std::filesystem::remove(logFile);
    // Warn and above only: the test output stays readable. log_test changes the levels itself.
    g_log = startLogging(g_logModule, engineDir, LogConfig_t{.level = ELogLevel::kWarn, .file = logFile.string()});
    bindCoreLog(g_log);
    // The thread pool next, so every module loaded after this is handed it (four workers on any machine: the tests
    // behave the same everywhere).
    auto& threadsModule = g_modules["threads"];
    threadsModule = std::make_unique<CModule>();
    g_threads = startThreads(*threadsModule, engineDir, ThreadsConfig_t{.workers = 4});
    if (threadsModule->factory() != nullptr) {
        registerModuleFactory(threadsModule->factory());
    }
    // The file system next (assets/ folders from the run directory upward), bound to every module loaded after this
    // and to core (fonts).
    auto& filesModule = g_modules["files"];
    filesModule = std::make_unique<CModule>();
    g_files = startFiles(*filesModule, engineDir);
    bindCoreFiles(g_files);
    if (filesModule->factory() != nullptr) {
        registerModuleFactory(filesModule->factory());
    }
}

ILog* log() {
    return g_log;
}

IThreads* threads() {
    return g_threads;
}

IFiles* files() {
    return g_files;
}

const std::filesystem::path& logFile() {
    return g_logFile;
}

CModule& module(const std::string& name) {
    auto& slot = g_modules[name];
    if (slot == nullptr) {
        slot = std::make_unique<CModule>();
        if (slot->load(g_engineDir / moduleFileName(name))) {
            registerModuleFactory(slot->factory());
        }
    }
    return *slot;
}

}  // namespace zigzag::e2e

int main(int argc, char** argv) {
    testing::InitGoogleTest(&argc, argv);
    // The test exe is in out/.../tests, the engine modules in out/.../engine.
    const std::filesystem::path outDir = std::filesystem::absolute(argv[0]).parent_path().parent_path();
    zigzag::e2e::start(outDir / "engine", outDir / "logs" / "e2e_tests.log");
    const int result = RUN_ALL_TESTS();
    if (zigzag::e2e::threads() != nullptr) {
        zigzag::e2e::threads()->shutdown();
    }
    // Like the hosts: leave without static destructors (modules log from theirs after the log thread pool is gone).
    zigzag::exitProcess(zigzag::e2e::log(), result);
}
