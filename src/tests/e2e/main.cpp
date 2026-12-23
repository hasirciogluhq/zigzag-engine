// End-to-end tests: xmake run e2e_tests
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

namespace zigzag::e2e {
namespace {

std::filesystem::path g_logFile;
CHost g_host;

}  // namespace

bool start(const std::filesystem::path& engineDir, const std::filesystem::path& logFile) {
    g_logFile = logFile;
    std::filesystem::remove(logFile);
    // Warn and above only: the test output stays readable. log_test changes the levels itself.
    // Four workers on any machine: the tests behave the same everywhere.
    return g_host.start({.engineDir = engineDir,
                         .log = {.level = ELogLevel::kWarn, .file = logFile.string()},
                         .threads = {.workers = 4},
                         .profiler = true});
}

CHost& host() {
    return g_host;
}

ILog* log() {
    return g_host.log();
}

IThreads* threads() {
    return g_host.threads();
}

IFiles* files() {
    return g_host.files();
}

const std::filesystem::path& logFile() {
    return g_logFile;
}

CModule& module(const std::string& name) {
    return g_host.module(name);
}

}  // namespace zigzag::e2e

int main(int argc, char** argv) {
    testing::InitGoogleTest(&argc, argv);
    // The test exe is in out/.../tests, the engine modules in out/.../engine.
    const std::filesystem::path outDir = std::filesystem::absolute(argv[0]).parent_path().parent_path();
    const bool started = zigzag::e2e::start(outDir / "engine", outDir / "logs" / "e2e_tests.log");
    const int result = RUN_ALL_TESTS();
    zigzag::e2e::host().exit(started ? result : 1);
}
