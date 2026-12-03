#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace zigzag {

// threads.dll interface: the ONE place the engine's threads and locks come from. No module starts a std::thread
// of its own; all of them share this pool, so the number of threads fits the machine and one place can name,
// count and stop them.
//
// What it gives:
//   jobs          short pieces of work for the worker pool: submit(), wait(), parallelFor()
//   main thread   runOnMain(): work that must happen on the main thread (GPU uploads, UI), run by pumpMain()
//   threads       startThread(): a long-lived thread with a name, for loops that must not share the pool
//   locks         mutex, read/write mutex, event; globalMutex(name) is the same object in every module
//
// Like the log, it reaches every module by itself: the host starts it once (startThreads, module_loader.hpp),
// CModule::load hands it to each module (BindThreads), and module code uses the helpers at the bottom of this
// header: threading::run(), threading::runThen(), threading::CLock. Without threads.dll the helpers run the work
// at once on the calling thread, so a module works either way.
//
// The typical shape of slow work (compiling a shader, loading a model, resolving a host name):
//   threading::runThen([=] { result = slowWork(); },        // on a worker
//                      [=] { useOnMainThread(result); });   // later, inside pumpMain()

using JobFn = void (*)(void* user);
using IndexFn = void (*)(uint32_t index, void* user);
using JobId_t = uint64_t;     // 0 is invalid
using ThreadId_t = uint32_t;  // 0 is invalid

enum class EJobPriority : uint8_t { kLow, kNormal, kHigh };

struct ThreadsConfig_t {
    int workers = 0;  // 0 = one per hardware thread, minus one for the main thread (at least 1)
};

struct ThreadsStats_t {
    uint32_t workers = 0;
    uint32_t threads = 0;       // long-lived threads started with startThread() and not joined yet
    uint32_t queuedJobs = 0;    // waiting for a worker
    uint32_t runningJobs = 0;
    uint64_t finishedJobs = 0;
    uint32_t mainQueue = 0;     // waiting for pumpMain()
};

class IMutex {
public:
    virtual ~IMutex() = default;
    virtual void lock() = 0;
    [[nodiscard]] virtual bool tryLock() = 0;
    virtual void unlock() = 0;
};

// Many readers or one writer.
class ISharedMutex {
public:
    virtual ~ISharedMutex() = default;
    virtual void lock() = 0;
    virtual void unlock() = 0;
    virtual void lockShared() = 0;
    virtual void unlockShared() = 0;
};

// A flag threads can sleep on.
class IEvent {
public:
    virtual ~IEvent() = default;
    virtual void set() = 0;    // wakes the waiters (all of them; the flag stays set until reset())
    virtual void reset() = 0;
    virtual void wait() = 0;
    // false: the time passed and the flag is still not set.
    [[nodiscard]] virtual bool waitFor(double seconds) = 0;
    [[nodiscard]] virtual bool isSet() const = 0;
};

class IThreads {
public:
    virtual ~IThreads() = default;

    // --- lifecycle (the host) ---
    // Starts the workers; the calling thread becomes "the main thread". Calling it again changes the worker count.
    virtual void configure(const ThreadsConfig_t& config) = 0;
    // Finishes every queued job, then stops the workers. Long-lived threads must have been joined by their owners.
    virtual void shutdown() = 0;
    [[nodiscard]] virtual ThreadsStats_t stats() const = 0;
    [[nodiscard]] virtual uint32_t hardwareThreads() const = 0;

    // --- jobs ---
    // fn(user) runs once on some worker. Any thread may submit, a job may submit jobs.
    [[nodiscard]] virtual JobId_t submit(JobFn fn, void* user, EJobPriority priority = EJobPriority::kNormal) = 0;
    [[nodiscard]] virtual bool done(JobId_t job) const = 0;
    // Returns when the job has finished. The waiting thread runs other queued jobs meanwhile, so waiting inside a
    // job cannot starve the pool.
    virtual void wait(JobId_t job) = 0;
    // Returns when every job submitted so far has finished.
    virtual void waitAll() = 0;
    // fn(index, user) for every index in [0, count), spread over the workers and the calling thread. Returns when
    // all are done.
    virtual void parallelFor(uint32_t count, IndexFn fn, void* user) = 0;

    // --- the main thread ---
    [[nodiscard]] virtual bool isMainThread() const = 0;
    // fn(user) runs on the main thread during the next pumpMain(). Any thread may call it.
    virtual void runOnMain(JobFn fn, void* user) = 0;
    // The host, once per frame on the main thread.
    virtual void pumpMain() = 0;

    // --- long-lived threads ---
    [[nodiscard]] virtual ThreadId_t startThread(std::string_view name, JobFn fn, void* user) = 0;
    // Waits for fn to return. The thread's owner tells fn to stop in its own way (an IEvent, an atomic flag).
    virtual void joinThread(ThreadId_t thread) = 0;
    // Name of the calling thread ("main", "worker 3", the name given to startThread); shown by debuggers.
    virtual void setThreadName(std::string_view name) = 0;
    [[nodiscard]] virtual std::string threadName() const = 0;

    // --- locks (owned by this module; destroy() the ones you created when you are done) ---
    [[nodiscard]] virtual IMutex* createMutex() = 0;
    [[nodiscard]] virtual ISharedMutex* createSharedMutex() = 0;
    [[nodiscard]] virtual IEvent* createEvent() = 0;
    virtual void destroy(IMutex* mutex) = 0;
    virtual void destroy(ISharedMutex* mutex) = 0;
    virtual void destroy(IEvent* event) = 0;
    // The mutex of that name: the same object for every caller in every module, created on first use, never
    // destroyed. For things two modules must not do at the same time ("gpu_device", "asset_cache").
    [[nodiscard]] virtual IMutex* globalMutex(std::string_view name) = 0;
};

inline constexpr char kThreadsInterface[] = "Threads001";

namespace threading {

// One pointer per module (this header is embedded in each DLL; BindThreads sets each one).
inline IThreads* g_threads = nullptr;

inline void bind(IThreads* threads) {
    g_threads = threads;
}

[[nodiscard]] inline IThreads* get() {
    return g_threads;
}

namespace detail {
// A callable on the heap, owned by the job that will run it.
template <typename Work>
void* box(Work&& work) {
    return std::make_unique<std::decay_t<Work>>(std::forward<Work>(work)).release();
}
template <typename Work>
void runBoxed(void* user) {
    const std::unique_ptr<Work> work{static_cast<Work*>(user)};
    (*work)();
}
}  // namespace detail

// Runs work() on a worker. Without threads.dll: now, on this thread (returns 0).
template <typename Work>
JobId_t run(Work&& work, EJobPriority priority = EJobPriority::kNormal) {
    if (g_threads == nullptr) {
        work();
        return 0;
    }
    return g_threads->submit(&detail::runBoxed<std::decay_t<Work>>, detail::box(std::forward<Work>(work)), priority);
}

// Runs work() on the main thread at the next pumpMain(). Without threads.dll: now.
template <typename Work>
void onMain(Work&& work) {
    if (g_threads == nullptr) {
        work();
        return;
    }
    g_threads->runOnMain(&detail::runBoxed<std::decay_t<Work>>, detail::box(std::forward<Work>(work)));
}

// work() on a worker, then then() on the main thread.
template <typename Work, typename Then>
JobId_t runThen(Work&& work, Then&& then, EJobPriority priority = EJobPriority::kNormal) {
    return run([work = std::forward<Work>(work), then = std::forward<Then>(then)]() mutable {
        work();
        onMain(std::move(then));
    }, priority);
}

// each(index) for every index in [0, count), in parallel; returns when all are done.
template <typename Each>
void forEach(uint32_t count, Each&& each) {
    if (g_threads == nullptr) {
        for (uint32_t i = 0; i < count; ++i) {
            each(i);
        }
        return;
    }
    g_threads->parallelFor(count, [](uint32_t index, void* user) { (*static_cast<std::remove_reference_t<Each>*>(user))(index); },
                           const_cast<void*>(static_cast<const void*>(&each)));
}

// Holds a mutex for a scope. A null mutex (no threads.dll) locks nothing.
class CLock {
public:
    explicit CLock(IMutex* mutex) : m_mutex(mutex) {
        if (m_mutex != nullptr) m_mutex->lock();
    }
    ~CLock() {
        if (m_mutex != nullptr) m_mutex->unlock();
    }
    CLock(const CLock&) = delete;
    CLock& operator=(const CLock&) = delete;

private:
    IMutex* m_mutex;
};

class CSharedLock {
public:
    explicit CSharedLock(ISharedMutex* mutex) : m_mutex(mutex) {
        if (m_mutex != nullptr) m_mutex->lockShared();
    }
    ~CSharedLock() {
        if (m_mutex != nullptr) m_mutex->unlockShared();
    }
    CSharedLock(const CSharedLock&) = delete;
    CSharedLock& operator=(const CSharedLock&) = delete;

private:
    ISharedMutex* m_mutex;
};

}  // namespace threading
}  // namespace zigzag
