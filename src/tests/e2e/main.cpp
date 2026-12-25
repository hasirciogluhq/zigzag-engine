// End-to-end tests: xmake run e2e_tests
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <cstdlib>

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

// The tests run beside someone's work: no icon in the Dock, no window that takes the keyboard. SDL reads these when it
// starts, so they are set before any module is loaded.
static void stayInBackground() {
#ifdef _WIN32
    const auto set = [](const char* name, const char* value) { _putenv_s(name, value); };
#else
    const auto set = [](const char* name, const char* value) { setenv(name, value, 1); };
#endif
    set("SDL_MAC_BACKGROUND_APP", "1");
    set("SDL_WINDOW_ACTIVATE_WHEN_SHOWN", "0");
    set("SDL_WINDOW_ACTIVATE_WHEN_RAISED", "0");
}

int main(int argc, char** argv) {
    stayInBackground();
    testing::InitGoogleTest(&argc, argv);
    // The test exe is in out/.../tests, the engine modules in out/.../engine.
    const std::filesystem::path outDir = std::filesystem::absolute(argv[0]).parent_path().parent_path();
    const bool started = zigzag::e2e::start(outDir / "engine", outDir / "logs" / "e2e_tests.log");
    const int result = RUN_ALL_TESTS();
    zigzag::e2e::host().exit(started ? result : 1);
}
