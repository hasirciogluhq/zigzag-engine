#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <fstream>
#include <sstream>
#include <thread>

namespace {

using namespace zigzag;

std::string readLogFile() {
    std::ifstream file{e2e::logFile()};
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

// The logger is asynchronous: flush() asks the log thread to write; wait until the text shows up in the file.
bool logFileGets(const std::string& text) {
    e2e::log()->flush();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        if (readLogFile().contains(text)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

class Log : public testing::Test {
protected:
    void SetUp() override { ASSERT_NE(e2e::log(), nullptr) << "log module did not start"; }

    // Back to the quiet setting the other tests run with.
    void TearDown() override { configure(ELogLevel::kWarn, ""); }

    static void configure(ELogLevel level, const std::string& categories) {
        e2e::log()->configure(LogConfig_t{.level = level, .categoryLevels = categories, .file = e2e::logFile().string()});
    }
};

TEST_F(Log, LevelFiltersEverythingBelowIt) {
    configure(ELogLevel::kWarn, "");
    EXPECT_FALSE(e2e::log()->enabled(ELogLevel::kInfo, "any"));
    EXPECT_TRUE(e2e::log()->enabled(ELogLevel::kWarn, "any"));
    EXPECT_TRUE(e2e::log()->enabled(ELogLevel::kError, "any"));
}

TEST_F(Log, CategoryLevelOverridesTheGlobalOne) {
    configure(ELogLevel::kWarn, "net:trace,render:off,broken");
    EXPECT_TRUE(e2e::log()->enabled(ELogLevel::kTrace, "net"));
    EXPECT_FALSE(e2e::log()->enabled(ELogLevel::kError, "render"));
    EXPECT_FALSE(e2e::log()->enabled(ELogLevel::kInfo, "other"));
}

TEST_F(Log, OffDisablesEverything) {
    configure(ELogLevel::kOff, "");
    EXPECT_FALSE(e2e::log()->enabled(ELogLevel::kFatal, "any"));
}

// The macros of this executable are bound to the sink (bindCoreLog covers core.dll, the header state is ours).
TEST_F(Log, MessagesReachTheFileWithCategoryAndSourceFile) {
    configure(ELogLevel::kInfo, "");
    logging::bind(e2e::log());
    ZIGZAG_LOG_INFO("e2e", "marker-{}", 12345);
    ASSERT_TRUE(logFileGets("marker-12345"));
    const std::string text = readLogFile();
    EXPECT_TRUE(text.contains("[e2e] log_test.cpp:"));
    EXPECT_TRUE(text.contains("[info]"));
}

TEST_F(Log, DisabledMessagesAreNotWritten) {
    configure(ELogLevel::kInfo, "");
    logging::bind(e2e::log());
    ZIGZAG_LOG_DEBUG("e2e", "hidden-debug-line");
    ZIGZAG_LOG_INFO("e2e", "visible-info-line");
    ASSERT_TRUE(logFileGets("visible-info-line"));
    EXPECT_FALSE(readLogFile().contains("hidden-debug-line"));
}

}  // namespace
