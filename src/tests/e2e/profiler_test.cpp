#include "engine/interface/i_physics.hpp"
#include "engine/interface/i_profiler.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace zigzag;

// The host started profiler.dll after log, threads and files (tests/e2e/main.cpp).
class Profiler : public testing::Test {
protected:
    void SetUp() override {
        profiler = e2e::host().profiler();
        ASSERT_NE(profiler, nullptr);
        e2e::threads()->waitAll();  // jobs other tests left behind would show up
        profiler->bindVars(nullptr);
        profiler->setHistory(kProfilerDefaultFrames);
        profiler->clear();
        profiler->setRecording(true);
        profiler->markFrame();  // opens the first frame
    }

    void TearDown() override {
        if (profiler != nullptr) {
            profiler->bindVars(nullptr);
            profiler->setRecording(false);
            profiler->setHistory(kProfilerDefaultFrames);
            profiler->clear();
        }
    }

    // Ends the frame and returns it.
    [[nodiscard]] ProfileFrame_t finishFrame() const {
        ZIGZAG_PROFILE_FRAME();
        return profiler->frame(0).value_or(ProfileFrame_t{});
    }

    static const ProfileThread_t* threadNamed(const ProfileFrame_t& frame, std::string_view name) {
        const auto found = std::ranges::find(frame.threads, name, &ProfileThread_t::name);
        return found != frame.threads.end() ? &*found : nullptr;
    }

    static const ProfileNode_t* nodeNamed(const ProfileThread_t& thread, std::string_view name) {
        const auto found = std::ranges::find(thread.nodes, name, &ProfileNode_t::name);
        return found != thread.nodes.end() ? &*found : nullptr;
    }

    static double counterOf(const ProfileFrame_t& frame, std::string_view name) {
        const auto found = std::ranges::find(frame.counters, name, &ProfileCounter_t::name);
        return found != frame.counters.end() ? found->value : -1.0;
    }

    static void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

    IProfiler* profiler = nullptr;
};

TEST_F(Profiler, NestedScopesMakeATree) {
    {
        ZIGZAG_PROFILE_SCOPE("update");
        for (int i = 0; i < 3; ++i) {
            ZIGZAG_PROFILE_SCOPE("ai");
            ZIGZAG_PROFILE_SCOPE("path");
            sleepMs(1);
        }
        ZIGZAG_PROFILE_SCOPE("animation");
    }
    {
        ZIGZAG_PROFILE_SCOPE("draw");
        ZIGZAG_PROFILE_SCOPE("path");  // the same name at another place is another node
    }
    const ProfileFrame_t frame = finishFrame();
    ASSERT_EQ(frame.threads.size(), 1u);
    const ProfileThread_t& thread = frame.threads[0];
    EXPECT_EQ(thread.name, "main");
    ASSERT_EQ(thread.nodes.size(), 6u);

    struct Expected_t {
        std::string_view name;
        uint32_t parent;
        uint32_t depth;
        uint32_t count;
    };
    const std::vector<Expected_t> expected{{"update", kNoProfileNode, 0, 1}, {"ai", 0, 1, 3},   {"path", 1, 2, 3},
                                           {"animation", 0, 1, 1},           {"draw", kNoProfileNode, 0, 1}, {"path", 4, 1, 1}};
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(thread.nodes[i].name, expected[i].name) << i;
        EXPECT_EQ(thread.nodes[i].parent, expected[i].parent) << i;
        EXPECT_EQ(thread.nodes[i].depth, expected[i].depth) << i;
        EXPECT_EQ(thread.nodes[i].count, expected[i].count) << i;
    }
    EXPECT_GE(thread.nodes[2].totalMs, 3.0);
    EXPECT_GE(thread.nodes[0].totalMs, thread.nodes[1].totalMs);
    EXPECT_NEAR(thread.nodes[0].selfMs, thread.nodes[0].totalMs - thread.nodes[1].totalMs - thread.nodes[3].totalMs, 1e-9);
    EXPECT_GE(frame.ms, thread.nodes[0].totalMs);
    EXPECT_EQ(frame.dropped, 0u);
}

// threads.dll was loaded before the profiler: it got it all the same.
TEST_F(Profiler, JobsShowUpUnderTheirWorker) {
    std::vector<JobId_t> jobs;
    for (int i = 0; i < 8; ++i) {
        jobs.push_back(threading::run([] {
            ZIGZAG_PROFILE_SCOPE("load");
            ZIGZAG_PROFILE_COUNT("loaded", 1);
            sleepMs(1);
        }));
    }
    while (!std::ranges::all_of(jobs, [](JobId_t job) { return e2e::threads()->done(job); })) {
        sleepMs(1);  // not wait(): that would run some of them on this thread
    }
    const ProfileFrame_t frame = finishFrame();
    uint32_t loads = 0;
    for (const ProfileThread_t& thread : frame.threads) {
        EXPECT_TRUE(thread.name.starts_with("worker ")) << thread.name;
        const ProfileNode_t* load = nodeNamed(thread, "load");
        ASSERT_NE(load, nullptr);
        ASSERT_NE(load->parent, kNoProfileNode);
        EXPECT_EQ(thread.nodes[load->parent].name, "job");
        loads += load->count;
    }
    EXPECT_EQ(loads, 8u);
    EXPECT_EQ(counterOf(frame, "loaded"), 8.0);
}

TEST_F(Profiler, AThreadThatComesBackKeepsItsName) {
    for (int round = 0; round < 3; ++round) {
        const ThreadId_t thread = e2e::threads()->startThread("profiled thread", [](void*) { ZIGZAG_PROFILE_SCOPE("work"); }, nullptr);
        e2e::threads()->joinThread(thread);
    }
    const ProfileFrame_t frame = finishFrame();
    ASSERT_EQ(frame.threads.size(), 1u);
    const ProfileThread_t* thread = threadNamed(frame, "profiled thread");
    ASSERT_NE(thread, nullptr);
    EXPECT_EQ(thread->nodes.at(0).count, 3u);
}

TEST_F(Profiler, CountersAreSetOrAddedUpPerFrame) {
    ZIGZAG_PROFILE_COUNTER("enemies", 5);
    ZIGZAG_PROFILE_COUNTER("enemies", 7);
    ZIGZAG_PROFILE_COUNT("shots", 2);
    ZIGZAG_PROFILE_COUNT("shots", 0.5);
    const ProfileFrame_t first = finishFrame();
    ASSERT_EQ(first.counters.size(), 2u);
    EXPECT_EQ(counterOf(first, "enemies"), 7.0);
    EXPECT_EQ(counterOf(first, "shots"), 2.5);
    EXPECT_TRUE(first.threads.empty());
    EXPECT_TRUE(finishFrame().counters.empty());
}

TEST_F(Profiler, KeepsTheLastFramesAndTheirTimes) {
    profiler->setHistory(10);
    for (int i = 0; i < 15; ++i) {
        ZIGZAG_PROFILE_COUNTER("turn", i);
        if (i == 12) {
            sleepMs(30);  // one hitch
        }
        ZIGZAG_PROFILE_FRAME();
    }
    ASSERT_EQ(profiler->frameCount(), 10u);
    EXPECT_EQ(counterOf(*profiler->frame(0), "turn"), 14.0);
    EXPECT_EQ(counterOf(*profiler->frame(9), "turn"), 5.0);
    EXPECT_EQ(profiler->frame(0)->index, profiler->frame(9)->index + 9);
    EXPECT_FALSE(profiler->frame(10).has_value());

    std::vector<float> times;
    profiler->frameTimes(times);
    ASSERT_EQ(times.size(), 10u);
    EXPECT_EQ(std::ranges::max_element(times) - times.begin(), 7);

    const ProfileStats_t stats = profiler->stats();
    EXPECT_EQ(stats.frames, 10u);
    EXPECT_GE(stats.maxMs, 30.0);
    EXPECT_EQ(stats.low1Ms, stats.maxMs);  // 1 % of 10 frames: the slowest one
    EXPECT_LT(stats.averageMs, stats.maxMs);
    EXPECT_GE(stats.averageMs, 3.0);
    EXPECT_NEAR(stats.averageFps, 1000.0 / stats.averageMs, 1e-6);
    EXPECT_LT(stats.low1Fps, stats.averageFps);

    profiler->setHistory(4);
    EXPECT_EQ(profiler->frameCount(), 4u);
    EXPECT_EQ(counterOf(*profiler->frame(3), "turn"), 11.0);
}

TEST_F(Profiler, StoppedItRecordsNothingAndKeepsItsFrames) {
    { ZIGZAG_PROFILE_SCOPE("before"); }
    ZIGZAG_PROFILE_FRAME();
    profiler->setRecording(false);
    { ZIGZAG_PROFILE_SCOPE("while stopped"); }
    ZIGZAG_PROFILE_FRAME();
    EXPECT_EQ(profiler->frameCount(), 1u);

    sleepMs(20);
    profiler->setRecording(true);
    ZIGZAG_PROFILE_FRAME();
    EXPECT_EQ(profiler->frameCount(), 1u);  // the pause is no frame
    ZIGZAG_PROFILE_FRAME();
    ASSERT_EQ(profiler->frameCount(), 2u);
    EXPECT_TRUE(profiler->frame(0)->threads.empty());
    EXPECT_LT(profiler->frame(0)->ms, 20.0);
}

TEST_F(Profiler, AScopeOverAFrameMarkBelongsToTheFrameItEndsIn) {
    {
        ZIGZAG_PROFILE_SCOPE("long");
        { ZIGZAG_PROFILE_SCOPE("inside"); }
        const ProfileFrame_t first = finishFrame();
        ASSERT_EQ(first.threads.size(), 1u);
        ASSERT_EQ(first.threads[0].nodes.size(), 1u);
        EXPECT_EQ(first.threads[0].nodes[0].name, "inside");
        EXPECT_EQ(first.threads[0].nodes[0].parent, kNoProfileNode);
    }
    const ProfileFrame_t second = finishFrame();
    ASSERT_EQ(second.threads.size(), 1u);
    ASSERT_EQ(second.threads[0].nodes.size(), 1u);
    EXPECT_EQ(second.threads[0].nodes[0].name, "long");
}

TEST_F(Profiler, TooManyScopesAreCountedNotStored) {
    for (int i = 0; i < 10000; ++i) {
        ZIGZAG_PROFILE_SCOPE("tiny");
    }
    const ProfileFrame_t frame = finishFrame();
    ASSERT_EQ(frame.threads.size(), 1u);
    EXPECT_GT(frame.dropped, 0u);
    EXPECT_EQ(frame.threads[0].nodes.at(0).count + frame.dropped, 10000u);
    EXPECT_EQ(finishFrame().dropped, 0u);
}

void nest(int levels) {
    ZIGZAG_PROFILE_SCOPE("level");
    if (levels > 1) {
        nest(levels - 1);
    }
}

TEST_F(Profiler, VeryDeepScopesAreCutOff) {
    nest(70);
    const ProfileFrame_t frame = finishFrame();
    ASSERT_EQ(frame.threads.size(), 1u);
    EXPECT_EQ(frame.threads[0].nodes.size() + frame.dropped, 70u);
    EXPECT_EQ(frame.threads[0].nodes.back().depth + 1, frame.threads[0].nodes.size());
}

TEST_F(Profiler, ExportsAChromeTrace) {
    {
        ZIGZAG_PROFILE_SCOPE("say \"hi\"");
        ZIGZAG_PROFILE_SCOPE("inner");
        sleepMs(2);
    }
    ZIGZAG_PROFILE_COUNTER("enemies", 4);
    ZIGZAG_PROFILE_FRAME();

    const nlohmann::json trace = nlohmann::json::parse(profiler->chromeTrace(), nullptr, false);
    ASSERT_FALSE(trace.is_discarded());
    const auto event = [&](const char* phase, const std::string& name) {
        for (const nlohmann::json& item : trace["traceEvents"]) {
            if (item["ph"] == phase && item["name"] == name) {
                return item;
            }
        }
        return nlohmann::json{};
    };
    const nlohmann::json outer = event("X", "say \"hi\"");
    const nlohmann::json inner = event("X", "inner");
    ASSERT_FALSE(outer.is_null());
    ASSERT_FALSE(inner.is_null());
    EXPECT_EQ(outer["tid"], inner["tid"]);
    EXPECT_GE(inner["dur"].get<double>(), 2000.0);  // microseconds
    EXPECT_LE(outer["ts"].get<double>(), inner["ts"].get<double>());
    EXPECT_GE(outer["ts"].get<double>(), 0.0);
    const nlohmann::json counter = event("C", "enemies");
    ASSERT_FALSE(counter.is_null());
    EXPECT_EQ(counter["args"]["value"].get<double>(), 4.0);
    const bool named = std::ranges::any_of(trace["traceEvents"], [&](const nlohmann::json& item) {
        return item["ph"] == "M" && item["name"] == "thread_name" && item["tid"] == outer["tid"] && item["args"]["name"] == "main";
    });
    EXPECT_TRUE(named);
}

TEST_F(Profiler, SavesACaptureInAJob) {
    IFiles* fileSystem = e2e::files();
    const std::filesystem::path previousRoot = fileSystem->writeRoot();
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "zigzag_profiler_test";
    std::filesystem::remove_all(root);
    ASSERT_TRUE(fileSystem->setWriteRoot(root));

    EXPECT_FALSE(profiler->saveCapture("empty.json"));  // no frame yet
    EXPECT_FALSE(profiler->lastCapture().error.empty());

    ZIGZAG_PROFILE_FRAME();
    ASSERT_TRUE(profiler->saveCapture("captures/one.json"));
    EXPECT_TRUE(profiler->lastCapture().saving);
    e2e::threads()->waitAll();
    e2e::threads()->pumpMain();
    EXPECT_FALSE(profiler->lastCapture().saving);
    EXPECT_EQ(profiler->lastCapture().error, "");
    EXPECT_EQ(files::readTextFile(root / "captures/one.json").value_or(""), profiler->chromeTrace());

    ASSERT_TRUE(profiler->saveCapture("../outside.json"));  // files.dll refuses the path
    e2e::threads()->waitAll();
    e2e::threads()->pumpMain();
    EXPECT_FALSE(profiler->lastCapture().error.empty());

    if (!previousRoot.empty()) {
        EXPECT_TRUE(fileSystem->setWriteRoot(previousRoot));
    }
    std::filesystem::remove_all(root);
}

TEST_F(Profiler, FollowsItsVariables) {
    IVars* vars = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface)->createVars();
    profiler->bindVars(vars);
    EXPECT_FALSE(profiler->recording());  // the variable's default
    ASSERT_TRUE(vars->set("profiler_enable", true).has_value());
    ASSERT_TRUE(vars->set("profiler_frames", 3).has_value());
    EXPECT_FALSE(profiler->recording());
    vars->commit();
    EXPECT_TRUE(profiler->recording());
    for (int i = 0; i < 6; ++i) {
        ZIGZAG_PROFILE_FRAME();
    }
    EXPECT_EQ(profiler->frameCount(), 3u);

    profiler->setRecording(false);  // the variable follows
    vars->commit();
    EXPECT_FALSE(vars->getBool("profiler_enable"));
    EXPECT_FALSE(profiler->recording());
}

TEST_F(Profiler, ThePhysicsStepIsAScope) {
    auto* factory = e2e::interfaceOf<IPhysicsFactory>("physics", kPhysicsFactoryInterface);
    ASSERT_NE(factory, nullptr);
    IPhysics* world = factory->createWorld({});
    world->step(1.0f / 60.0f);
    const ProfileFrame_t frame = finishFrame();
    factory->destroyWorld(world);
    const ProfileThread_t* main = threadNamed(frame, "main");
    ASSERT_NE(main, nullptr);
    EXPECT_NE(nodeNamed(*main, "physics step"), nullptr);
}

}  // namespace
