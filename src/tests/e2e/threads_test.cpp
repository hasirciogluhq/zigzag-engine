#include "engine/interface/i_network.hpp"
#include "engine/interface/i_threads.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <set>
#include <thread>
#include <vector>

namespace {

using namespace zigzag;

// threads.dll as the test host started it (startThreads: four workers, this thread is the main thread).
class Threads : public testing::Test {
protected:
    void SetUp() override { ASSERT_NE(threads, nullptr); }

    // Waits without helping: wait() would let this thread run the job itself, and these tests want a worker to.
    void letAWorkerFinish(JobId_t job) const {
        while (!threads->done(job)) {
            std::this_thread::yield();
        }
    }

    IThreads* threads = e2e::threads();
};

TEST_F(Threads, TheHostStartedItAndEveryModuleSharesIt) {
    EXPECT_EQ(threads, e2e::interfaceOf<IThreads>("threads", kThreadsInterface)) << "one instance per process";
    EXPECT_EQ(threading::get(), threads) << "bound to this executable";
    EXPECT_EQ(threads->stats().workers, 4u);
    EXPECT_GE(threads->hardwareThreads(), 1u);
    EXPECT_TRUE(threads->isMainThread());
    EXPECT_EQ(threads->threadName(), "main");
}

TEST_F(Threads, JobsRunOnWorkersNotOnTheCaller) {
    std::atomic<int> ran{0};
    std::atomic<bool> onMain{true};
    std::string workerName;
    const JobId_t job = threading::run([&] {
        onMain = threads->isMainThread();
        workerName = threads->threadName();
        ++ran;
    });
    ASSERT_NE(job, 0u);
    letAWorkerFinish(job);
    threads->wait(job);  // already finished: returns at once
    EXPECT_TRUE(threads->done(job));
    EXPECT_EQ(ran, 1);
    EXPECT_FALSE(onMain);
    EXPECT_TRUE(workerName.starts_with("worker "));
    EXPECT_FALSE(threads->done(job + 1000)) << "a job nobody submitted";
    EXPECT_EQ(threads->submit(nullptr, nullptr), 0u);
}

TEST_F(Threads, ManyJobsAllRunExactlyOnce) {
    constexpr int kJobs = 2000;
    std::vector<std::atomic<int>> counts(kJobs);
    const uint64_t before = threads->stats().finishedJobs;
    for (int i = 0; i < kJobs; ++i) {
        threading::run([&counts, i] { ++counts[static_cast<std::size_t>(i)]; });
    }
    threads->waitAll();
    for (const std::atomic<int>& count : counts) {
        ASSERT_EQ(count, 1);
    }
    EXPECT_EQ(threads->stats().finishedJobs - before, static_cast<uint64_t>(kJobs));
    EXPECT_EQ(threads->stats().queuedJobs, 0u);
}

// More waiting jobs than workers: without the waiter helping, the pool would stand still.
TEST_F(Threads, AJobMayWaitForJobsItStarted) {
    std::atomic<int> leaves{0};
    std::vector<JobId_t> parents;
    for (int i = 0; i < 16; ++i) {
        parents.push_back(threading::run([&] {
            std::vector<JobId_t> children;
            for (int j = 0; j < 8; ++j) {
                children.push_back(threading::run([&] { ++leaves; }));
            }
            for (const JobId_t child : children) {
                threads->wait(child);
            }
        }));
    }
    for (const JobId_t parent : parents) {
        threads->wait(parent);
    }
    EXPECT_EQ(leaves, 16 * 8);
}

TEST_F(Threads, HighPriorityJobsOvertakeTheQueue) {
    // Hold every worker, queue low then high, let go: the high one must start first.
    IEvent* gate = threads->createEvent();
    std::atomic<int> holding{0};
    std::vector<JobId_t> holders;
    for (int i = 0; i < 4; ++i) {
        holders.push_back(threading::run([&] {
            ++holding;
            gate->wait();
        }));
    }
    while (holding < 4) {
        std::this_thread::yield();
    }
    std::atomic<int> order{0};
    std::atomic<int> highAt{0};
    std::vector<JobId_t> rest;
    for (int i = 0; i < 20; ++i) {
        rest.push_back(threading::run([&] { ++order; }, EJobPriority::kLow));
    }
    rest.push_back(threading::run([&] { highAt = ++order; }, EJobPriority::kHigh));
    gate->set();
    for (const JobId_t job : holders) threads->wait(job);
    for (const JobId_t job : rest) threads->wait(job);
    EXPECT_LE(highAt, 4) << "at most the jobs other workers grabbed at the same moment came before it";
    threads->destroy(gate);
}

TEST_F(Threads, ParallelForVisitsEveryIndexOnceOnSeveralThreads) {
    constexpr uint32_t kCount = 10000;
    std::vector<std::atomic<int>> visits(kCount);
    IMutex* mutex = threads->createMutex();
    std::set<std::thread::id> used;
    threading::forEach(kCount, [&](uint32_t index) {
        ++visits[index];
        if (index % 97 == 0) {
            const threading::CLock lock{mutex};
            used.insert(std::this_thread::get_id());
            std::this_thread::sleep_for(std::chrono::microseconds(200));  // give the others a chance to join in
        }
    });
    for (const std::atomic<int>& visit : visits) {
        ASSERT_EQ(visit, 1);
    }
    EXPECT_GT(used.size(), 1u);
    threads->parallelFor(0, nullptr, nullptr);  // nothing to do is fine
    threads->destroy(mutex);
}

TEST_F(Threads, WorkForTheMainThreadWaitsForThePump) {
    std::atomic<int> stage{0};
    std::atomic<bool> thenOnMain{false};
    const JobId_t job = threading::runThen([&] { stage = 1; },  // on a worker
                                           [&] {                 // on the main thread, later
                                               thenOnMain = threads->isMainThread();
                                               stage = 2;
                                           });
    letAWorkerFinish(job);
    EXPECT_EQ(stage, 1) << "nothing runs on the main thread behind its back";
    EXPECT_EQ(threads->stats().mainQueue, 1u);
    threads->pumpMain();
    EXPECT_EQ(stage, 2);
    EXPECT_TRUE(thenOnMain);

    // Another thread cannot pump the main queue.
    threading::onMain([&] { stage = 3; });
    threads->joinThread(threads->startThread("not main", [](void* user) { static_cast<IThreads*>(user)->pumpMain(); }, threads));
    EXPECT_EQ(stage, 2);
    threads->pumpMain();
    EXPECT_EQ(stage, 3);
}

TEST_F(Threads, ALongLivedThreadHasANameAndIsJoined) {
    struct Loop_t {
        IThreads* threads = nullptr;
        IEvent* stop = nullptr;
        std::string name;
        std::atomic<int> turns{0};
    } loop{.threads = threads, .stop = threads->createEvent()};

    const ThreadId_t thread = threads->startThread("audio mixer", [](void* user) {
        auto* self = static_cast<Loop_t*>(user);
        self->name = self->threads->threadName();
        while (!self->stop->waitFor(0.001)) {
            ++self->turns;
        }
    }, &loop);
    ASSERT_NE(thread, 0u);
    EXPECT_EQ(threads->stats().threads, 1u);
    while (loop.turns < 3) {
        std::this_thread::yield();
    }
    loop.stop->set();
    threads->joinThread(thread);
    EXPECT_EQ(loop.name, "audio mixer");
    EXPECT_EQ(threads->stats().threads, 0u);
    threads->joinThread(thread);  // twice is harmless
    threads->destroy(loop.stop);
}

TEST_F(Threads, AMutexKeepsACounterWhole) {
    IMutex* mutex = threads->createMutex();
    int counter = 0;  // not atomic on purpose
    threading::forEach(20000, [&](uint32_t) {
        const threading::CLock lock{mutex};
        ++counter;
    });
    EXPECT_EQ(counter, 20000);

    mutex->lock();
    std::atomic<bool> got{true};
    letAWorkerFinish(threading::run([&] { got = mutex->tryLock(); }));
    EXPECT_FALSE(got) << "held by this thread";
    mutex->unlock();
    EXPECT_TRUE(mutex->tryLock());
    mutex->unlock();
    threads->destroy(mutex);
}

TEST_F(Threads, GlobalMutexesAreSharedByName) {
    IMutex* gpu = threads->globalMutex("test_gpu_device");
    EXPECT_EQ(threads->globalMutex("test_gpu_device"), gpu) << "the same object for everyone who asks";
    EXPECT_NE(threads->globalMutex("test_asset_cache"), gpu);

    const threading::CLock lock{gpu};
    std::atomic<bool> got{true};
    letAWorkerFinish(threading::run([&] { got = threads->globalMutex("test_gpu_device")->tryLock(); }));
    EXPECT_FALSE(got);
}

TEST_F(Threads, ManyReadersOrOneWriter) {
    ISharedMutex* mutex = threads->createSharedMutex();
    IEvent* release = threads->createEvent();
    std::atomic<int> readers{0};
    std::vector<JobId_t> jobs;
    for (int i = 0; i < 3; ++i) {
        jobs.push_back(threading::run([&] {
            const threading::CSharedLock lock{mutex};
            ++readers;
            release->wait();
        }));
    }
    while (readers < 3) {
        std::this_thread::yield();  // all three are inside at the same time
    }
    release->set();
    for (const JobId_t job : jobs) threads->wait(job);
    mutex->lock();
    mutex->unlock();
    threads->destroy(mutex);
    threads->destroy(release);
}

TEST_F(Threads, AnEventWakesWaitersAndCanTimeOut) {
    IEvent* event = threads->createEvent();
    EXPECT_FALSE(event->isSet());
    EXPECT_FALSE(event->waitFor(0.01));
    const JobId_t job = threading::run([&] { event->set(); });
    event->wait();
    EXPECT_TRUE(event->isSet());
    EXPECT_TRUE(event->waitFor(0.0));
    threads->wait(job);
    event->reset();
    EXPECT_FALSE(event->isSet());
    threads->destroy(event);
}

// --- network.dll on top of it: connecting never blocks the caller ---

class NonBlockingConnect : public testing::Test {
protected:
    void SetUp() override {
        auto* factory = e2e::interfaceOf<INetworkFactory>("network", kNetworkFactoryInterface);
        ASSERT_NE(factory, nullptr);
        server = factory->createNetwork();
        client = factory->createNetwork();
        port = s_nextPort++;
    }
    void TearDown() override {
        client->shutdown();
        server->shutdown();
    }

    // Pumps both ends until the client hears the outcome.
    std::optional<ENetEvent> outcome() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            server->pump();
            client->pump();
            if (const auto event = client->nextEvent()) {
                return event->type;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return std::nullopt;
    }

    static inline uint16_t s_nextPort = 47950;
    INetwork* server = nullptr;
    INetwork* client = nullptr;
    uint16_t port = 0;
};

TEST_F(NonBlockingConnect, AHostNameIsLookedUpOnAWorker) {
    ASSERT_TRUE(server->listen(port));
    const uint64_t jobsBefore = e2e::threads()->stats().finishedJobs;
    ASSERT_TRUE(client->connect("localhost", port));
    EXPECT_FALSE(client->connected()) << "connect() only starts it";
    EXPECT_EQ(outcome(), ENetEvent::kConnected);
    EXPECT_TRUE(client->connected());
    EXPECT_GT(e2e::threads()->stats().finishedJobs, jobsBefore) << "the lookup was a job";
}

TEST_F(NonBlockingConnect, NobodyListeningIsAnEventNotAWait) {
    const auto before = std::chrono::steady_clock::now();
    ASSERT_TRUE(client->connect("127.0.0.1", port));  // no server on this port
    EXPECT_LT(std::chrono::steady_clock::now() - before, std::chrono::milliseconds(50));
    EXPECT_EQ(outcome(), ENetEvent::kDisconnected);
    EXPECT_FALSE(client->connected());
}

TEST_F(NonBlockingConnect, AnUnknownHostIsAnEvent) {
    ASSERT_TRUE(client->connect("no-such-host.invalid", port));
    EXPECT_EQ(outcome(), ENetEvent::kDisconnected);
}

TEST_F(NonBlockingConnect, ShuttingDownDuringALookupIsSafe) {
    ASSERT_TRUE(client->connect("no-such-host.invalid", port));
    client->shutdown();  // the lookup job is still running, or about to
    e2e::threads()->waitAll();
    client->pump();
    EXPECT_FALSE(client->nextEvent()) << "an abandoned attempt reports nothing";
}

}  // namespace
