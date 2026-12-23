#include "engine/interface/i_profiler.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using namespace zigzag;

// Writes down what the macros call.
class CFakeProfiler final : public IProfiler {
public:
    void beginScope(const char* name) override { calls.push_back(std::string{"begin "} + name); }
    void endScope() override { calls.emplace_back("end"); }
    void setCounter(const char* name, double value) override { calls.push_back(std::string{"set "} + name + " " + std::to_string(value)); }
    void addCounter(const char* name, double value) override { calls.push_back(std::string{"add "} + name + " " + std::to_string(value)); }
    void markFrame() override { calls.emplace_back("frame"); }
    void setRecording(bool recording) override { m_recording = recording; }
    void setHistory(uint32_t) override {}
    void clear() override {}
    void bindVars(IVars*) override {}
    [[nodiscard]] uint32_t frameCount() const override { return 0; }
    [[nodiscard]] std::optional<ProfileFrame_t> frame(uint32_t) const override { return std::nullopt; }
    void frameTimes(std::vector<float>&) const override {}
    [[nodiscard]] ProfileStats_t stats() const override { return {}; }
    [[nodiscard]] std::string chromeTrace() const override { return {}; }
    bool saveCapture(std::string_view) override { return false; }
    [[nodiscard]] const ProfileCapture_t& lastCapture() const override { return m_capture; }
    bool attachDebugUI(IDebugUI*) override { return false; }

    std::vector<std::string> calls;

private:
    ProfileCapture_t m_capture;
};

class ProfilerMacros : public testing::Test {
protected:
    void TearDown() override { profiling::bind(nullptr); }

    static void useEveryMacro() {
        ZIGZAG_PROFILE_FRAME();
        ZIGZAG_PROFILE_SCOPE("outer");
        ZIGZAG_PROFILE_COUNTER("size", 3);
        ZIGZAG_PROFILE_COUNT("hits", 0.5f);
    }

    CFakeProfiler profiler;
};

TEST_F(ProfilerMacros, DoNothingWithoutAProfilerOrWhileItDoesNotRecord) {
    useEveryMacro();
    profiling::bind(&profiler);
    useEveryMacro();
    EXPECT_TRUE(profiler.calls.empty());
}

TEST_F(ProfilerMacros, ReachTheBoundProfiler) {
    profiling::bind(&profiler);
    profiler.setRecording(true);
    useEveryMacro();
    EXPECT_EQ(profiler.calls, (std::vector<std::string>{"frame", "begin outer", "set size 3.000000", "add hits 0.500000", "end"}));
}

TEST_F(ProfilerMacros, AScopeStaysBalancedWhenRecordingChangesInsideIt) {
    profiling::bind(&profiler);
    profiler.setRecording(true);
    {
        ZIGZAG_PROFILE_SCOPE("stopped inside");
        profiler.setRecording(false);
    }
    {
        ZIGZAG_PROFILE_SCOPE("started inside");
        profiler.setRecording(true);
    }
    EXPECT_EQ(profiler.calls, (std::vector<std::string>{"begin stopped inside", "end"}));
}

}  // namespace
