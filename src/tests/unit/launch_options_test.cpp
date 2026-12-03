#include "engine/core/launch_options.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using namespace zigzag;

// argv[0] is the program name, as in main().
std::expected<LaunchOptions_t, std::string> parse(std::vector<std::string> args) {
    args.insert(args.begin(), "program");
    std::vector<char*> argv;
    for (std::string& arg : args) {
        argv.push_back(arg.data());
    }
    return parseLaunchOptions(static_cast<int>(argv.size()), argv.data());
}

TEST(LaunchOptions, DefaultsWithoutArguments) {
    const auto options = parse({});
    ASSERT_TRUE(options.has_value());
    EXPECT_EQ(options->tickRate, kDefaultTickRate);
    EXPECT_EQ(options->port, kDefaultPort);
    EXPECT_EQ(options->host, "127.0.0.1");
    EXPECT_TRUE(options->log.file.empty());
}

TEST(LaunchOptions, ReadsEveryFlag) {
    const auto options = parse({"--tick-rate=128", "--host=10.0.0.5", "--port=9000", "--log-level=warn", "--log-cat=net:trace", "--log-file=a.log"});
    ASSERT_TRUE(options.has_value()) << options.error();
    EXPECT_EQ(options->tickRate, 128u);
    EXPECT_EQ(options->host, "10.0.0.5");
    EXPECT_EQ(options->port, 9000);
    EXPECT_EQ(options->log.level, ELogLevel::kWarn);
    EXPECT_EQ(options->log.categoryLevels, "net:trace");
    EXPECT_EQ(options->log.file, "a.log");
}

TEST(LaunchOptions, RejectsBadValues) {
    EXPECT_FALSE(parse({"--tick-rate=abc"}).has_value());
    EXPECT_FALSE(parse({"--tick-rate=5"}).has_value());     // below kMinTickRate
    EXPECT_FALSE(parse({"--tick-rate=9999"}).has_value());  // above kMaxTickRate
    EXPECT_FALSE(parse({"--port=70000"}).has_value());      // does not fit in 16 bits
    EXPECT_FALSE(parse({"--log-level=loud"}).has_value());
    EXPECT_FALSE(parse({"--unknown"}).has_value());
}

TEST(LogLevel, NamesParseAndPrintBack) {
    EXPECT_EQ(parseLogLevel("trace"), ELogLevel::kTrace);
    EXPECT_EQ(parseLogLevel("off"), ELogLevel::kOff);
    EXPECT_FALSE(parseLogLevel("TRACE").has_value());
    EXPECT_EQ(logLevelName(ELogLevel::kError), "error");
}

TEST(TickRate, RangeAndDelta) {
    EXPECT_TRUE(isValidTickRate(kMinTickRate));
    EXPECT_TRUE(isValidTickRate(kMaxTickRate));
    EXPECT_FALSE(isValidTickRate(kMinTickRate - 1));
    EXPECT_FALSE(isValidTickRate(kMaxTickRate + 1));
    EXPECT_FLOAT_EQ(tickDeltaFor(64), 1.0f / 64.0f);
}

}  // namespace
