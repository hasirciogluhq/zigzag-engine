#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_profiler.hpp"
#include "engine/interface/i_threads.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
    #include <windows.h>
#else
    #include <pthread.h>
#endif

namespace zigzag {
namespace {

thread_local std::string t_threadName;

// The name debuggers and profilers show.
void nameOsThread(const std::string& name) {
#if defined(_WIN32)
    const std::wstring wide(name.begin(), name.end());
    SetThreadDescription(GetCurrentThread(), wide.c_str());
#elif defined(__APPLE__)
    pthread_setname_np(name.c_str());
#else
    pthread_setname_np(pthread_self(), name.substr(0, 15).c_str());  // Linux allows 15 characters
#endif
}

class CMutex final : public IMutex {
public:
    void lock() override { m_mutex.lock(); }
    [[nodiscard]] bool tryLock() override { return m_mutex.try_lock(); }
    void unlock() override { m_mutex.unlock(); }

private:
    std::mutex m_mutex;
};

class CSharedMutex final : public ISharedMutex {
public:
    void lock() override { m_mutex.lock(); }
    void unlock() override { m_mutex.unlock(); }
    void lockShared() override { m_mutex.lock_shared(); }
    void unlockShared() override { m_mutex.unlock_shared(); }

private:
    std::shared_mutex m_mutex;
};

class CEvent final : public IEvent {
public:
    void set() override {
        {
            const std::scoped_lock lock{m_mutex};
            m_set = true;
        }
        m_changed.notify_all();
    }
    void reset() override {
        const std::scoped_lock lock{m_mutex};
        m_set = false;
    }
    void wait() override {
        std::unique_lock lock{m_mutex};
        m_changed.wait(lock, [this] { return m_set; });
    }
    [[nodiscard]] bool waitFor(double seconds) override {
        std::unique_lock lock{m_mutex};
        return m_changed.wait_for(lock, std::chrono::duration<double>(seconds), [this] { return m_set; });
    }
    [[nodiscard]] bool isSet() const override {
        const std::scoped_lock lock{m_mutex};
        return m_set;
    }

private:
    mutable std::mutex m_mutex;
    std::condition_variable m_changed;
    bool m_set = false;
};

struct Job_t {
    JobId_t id = 0;
    JobFn fn = nullptr;
    void* user = nullptr;
};

// Threads001.
class CThreads final : public IThreads {
public:
    ~CThreads() override { shutdown(); }

    // --- lifecycle ---

    void configure(const ThreadsConfig_t& config) override {
        stopWorkers();
        m_mainThread = std::this_thread::get_id();
        setThreadName("main");
        const uint32_t count = config.workers > 0 ? static_cast<uint32_t>(config.workers) : std::max(hardwareThreads(), 2u) - 1;
        {
            const std::scoped_lock lock{m_mutex};
            m_stopping = false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            m_workers.emplace_back([this, i] { workerLoop(i); });
        }
        ZIGZAG_LOG_INFO("threads", "{} worker(s) on {} hardware thread(s)", count, hardwareThreads());
    }

    void shutdown() override {
        stopWorkers();
        pumpMainFrom(std::this_thread::get_id());  // work that was promised to the main thread still happens
    }

    [[nodiscard]] ThreadsStats_t stats() const override {
        const std::scoped_lock lock{m_mutex};
        uint32_t queued = 0;
        for (const std::deque<Job_t>& queue : m_queues) {
            queued += static_cast<uint32_t>(queue.size());
        }
        const std::scoped_lock mainLock{m_mainMutex};
        const std::scoped_lock threadLock{m_threadMutex};
        return {.workers = static_cast<uint32_t>(m_workers.size()),
                .threads = static_cast<uint32_t>(m_threads.size()),
                .queuedJobs = queued,
                .runningJobs = static_cast<uint32_t>(m_unfinished.size()) - queued,
                .finishedJobs = m_finished,
                .mainQueue = static_cast<uint32_t>(m_mainQueue.size())};
    }

    [[nodiscard]] uint32_t hardwareThreads() const override { return std::max(std::thread::hardware_concurrency(), 1u); }

    // --- jobs ---

    [[nodiscard]] JobId_t submit(JobFn fn, void* user, EJobPriority priority) override {
        if (fn == nullptr) {
            return 0;
        }
        std::unique_lock lock{m_mutex};
        const Job_t job{.id = ++m_lastJob, .fn = fn, .user = user};
        if (m_workers.empty()) {
            // Not started (or already shut down): the work still has to happen.
            lock.unlock();
            fn(user);
            lock.lock();
            ++m_finished;
            return job.id;
        }
        m_unfinished.insert(job.id);
        m_queues[static_cast<std::size_t>(priority)].push_back(job);
        lock.unlock();
        m_work.notify_all();
        return job.id;
    }

    [[nodiscard]] bool done(JobId_t job) const override {
        const std::scoped_lock lock{m_mutex};
        return job != 0 && job <= m_lastJob && !m_unfinished.contains(job);
    }

    void wait(JobId_t job) override {
        helpUntil([this, job] { return !m_unfinished.contains(job); });
    }

    void waitAll() override {
        JobId_t last = 0;
        {
            const std::scoped_lock lock{m_mutex};
            last = m_lastJob;
        }
        helpUntil([this, last] { return std::ranges::none_of(m_unfinished, [last](JobId_t id) { return id <= last; }); });
    }

    void parallelFor(uint32_t count, IndexFn fn, void* user) override {
        if (count == 0 || fn == nullptr) {
            return;
        }
        ZIGZAG_PROFILE_SCOPE("parallel for");
        // Everyone (the helpers and this thread) takes the next index until none is left. The shared state lives
        // on this stack: safe, because this function only returns after every helper has finished.
        struct Shared_t {
            std::atomic<uint32_t> next{0};
            uint32_t count = 0;
            IndexFn fn = nullptr;
            void* user = nullptr;
        } shared{.count = count, .fn = fn, .user = user};
        const JobFn take = [](void* raw) {
            auto* state = static_cast<Shared_t*>(raw);
            for (uint32_t index = state->next.fetch_add(1); index < state->count; index = state->next.fetch_add(1)) {
                state->fn(index, state->user);
            }
        };

        std::vector<JobId_t> helpers;
        const uint32_t wanted = std::min(count - 1, static_cast<uint32_t>(m_workers.size()));
        for (uint32_t i = 0; i < wanted; ++i) {
            helpers.push_back(submit(take, &shared, EJobPriority::kHigh));
        }
        take(&shared);
        for (const JobId_t helper : helpers) {
            wait(helper);
        }
    }

    // --- the main thread ---

    [[nodiscard]] bool isMainThread() const override { return std::this_thread::get_id() == m_mainThread; }

    void runOnMain(JobFn fn, void* user) override {
        if (fn != nullptr) {
            const std::scoped_lock lock{m_mainMutex};
            m_mainQueue.push_back({.fn = fn, .user = user});
        }
    }

    void pumpMain() override {
        ZIGZAG_PROFILE_SCOPE("main thread queue");
        pumpMainFrom(m_mainThread);
    }

    // --- long-lived threads ---

    [[nodiscard]] ThreadId_t startThread(std::string_view name, JobFn fn, void* user) override {
        if (fn == nullptr) {
            return 0;
        }
        const std::scoped_lock lock{m_threadMutex};
        const ThreadId_t id = ++m_lastThread;
        m_threads.emplace(id, std::thread([this, fn, user, name = std::string{name}] {
            setThreadName(name);
            fn(user);
        }));
        return id;
    }

    void joinThread(ThreadId_t id) override {
        std::thread thread;
        {
            const std::scoped_lock lock{m_threadMutex};
            const auto found = m_threads.find(id);
            if (found == m_threads.end()) {
                return;
            }
            thread = std::move(found->second);
            m_threads.erase(found);
        }
        thread.join();
    }

    void setThreadName(std::string_view name) override {
        t_threadName = name;
        nameOsThread(t_threadName);
    }

    [[nodiscard]] std::string threadName() const override { return t_threadName; }

    // --- locks ---

    [[nodiscard]] IMutex* createMutex() override { return create(m_mutexes); }
    [[nodiscard]] ISharedMutex* createSharedMutex() override { return create(m_sharedMutexes); }
    [[nodiscard]] IEvent* createEvent() override { return create(m_events); }
    void destroy(IMutex* mutex) override { erase(m_mutexes, mutex); }
    void destroy(ISharedMutex* mutex) override { erase(m_sharedMutexes, mutex); }
    void destroy(IEvent* event) override { erase(m_events, event); }

    [[nodiscard]] IMutex* globalMutex(std::string_view name) override {
        const std::scoped_lock lock{m_lockMutex};
        std::unique_ptr<CMutex>& slot = m_globalMutexes[std::string{name}];
        if (slot == nullptr) {
            slot = std::make_unique<CMutex>();
        }
        return slot.get();
    }

private:
    template <typename Object>
    Object* create(std::vector<std::unique_ptr<Object>>& list) {
        const std::scoped_lock lock{m_lockMutex};
        return list.emplace_back(std::make_unique<Object>()).get();
    }
    template <typename Object, typename Interface>
    void erase(std::vector<std::unique_ptr<Object>>& list, Interface* object) {
        const std::scoped_lock lock{m_lockMutex};
        std::erase_if(list, [object](const std::unique_ptr<Object>& item) { return item.get() == object; });
    }

    // Highest priority first. Needs m_mutex.
    std::optional<Job_t> popJob() {
        for (auto queue = m_queues.rbegin(); queue != m_queues.rend(); ++queue) {
            if (!queue->empty()) {
                const Job_t job = queue->front();
                queue->pop_front();
                return job;
            }
        }
        return std::nullopt;
    }

    // Runs a job with the lock released, then records that it is finished.
    void runJob(const Job_t& job, std::unique_lock<std::mutex>& lock) {
        lock.unlock();
        {
            ZIGZAG_PROFILE_SCOPE("job");
            job.fn(job.user);
        }
        lock.lock();
        m_unfinished.erase(job.id);
        ++m_finished;
        m_work.notify_all();
    }

    void workerLoop(uint32_t index) {
        setThreadName(std::format("worker {}", index));
        std::unique_lock lock{m_mutex};
        while (true) {
            if (const std::optional<Job_t> job = popJob()) {
                runJob(*job, lock);
            } else if (m_stopping) {
                return;  // only once the queues are empty: queued work is never dropped
            } else {
                m_work.wait(lock);
            }
        }
    }

    // Waits for finished() (checked under m_mutex), running queued jobs instead of sleeping while there are any.
    template <typename Finished>
    void helpUntil(Finished finished) {
        std::unique_lock lock{m_mutex};
        while (!finished()) {
            if (const std::optional<Job_t> job = popJob()) {
                runJob(*job, lock);
            } else {
                m_work.wait(lock);
            }
        }
    }

    void stopWorkers() {
        {
            const std::scoped_lock lock{m_mutex};
            m_stopping = true;
        }
        m_work.notify_all();
        for (std::thread& worker : m_workers) {
            worker.join();
        }
        m_workers.clear();
    }

    void pumpMainFrom(std::thread::id thread) {
        if (std::this_thread::get_id() != thread) {
            return;
        }
        // Take the list first: work that queues more work gets its turn at the next pump.
        std::deque<Job_t> ready;
        {
            const std::scoped_lock lock{m_mainMutex};
            ready.swap(m_mainQueue);
        }
        for (const Job_t& job : ready) {
            job.fn(job.user);
        }
    }

    // Jobs
    mutable std::mutex m_mutex;
    // One signal for "a job was queued", "a job finished" and "we are stopping": workers and threads inside
    // wait() sleep on the same one, so a waiting thread also wakes up to help when new work arrives.
    std::condition_variable m_work;
    std::array<std::deque<Job_t>, 3> m_queues;  // by EJobPriority
    std::unordered_set<JobId_t> m_unfinished;   // queued or running
    JobId_t m_lastJob = 0;
    uint64_t m_finished = 0;
    bool m_stopping = false;
    std::vector<std::thread> m_workers;
    // Main thread
    std::thread::id m_mainThread = std::this_thread::get_id();
    mutable std::mutex m_mainMutex;
    std::deque<Job_t> m_mainQueue;
    // Long-lived threads
    mutable std::mutex m_threadMutex;
    std::unordered_map<ThreadId_t, std::thread> m_threads;
    ThreadId_t m_lastThread = 0;
    // Locks
    std::mutex m_lockMutex;
    std::vector<std::unique_ptr<CMutex>> m_mutexes;
    std::vector<std::unique_ptr<CSharedMutex>> m_sharedMutexes;
    std::vector<std::unique_ptr<CEvent>> m_events;
    std::map<std::string, std::unique_ptr<CMutex>> m_globalMutexes;
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CThreads, IThreads, kThreadsInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
