#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zigzag {

class IDebugUI;
class IVars;

// profiler.dll interface: where the CPU time of a frame goes. Optional: without it, or while it does not record, a scope
// costs one or two atomic loads. See docs/profiler.md.
//
// Any code in any module or in the game, on any thread:
//   ZIGZAG_PROFILE_SCOPE("ai");                     // from here to the end of the enclosing block
//   ZIGZAG_PROFILE_COUNTER("enemies", count);       // the value of this frame (the last one set wins)
//   ZIGZAG_PROFILE_COUNT("path searches", 1);       // added up over the frame, from every thread
// and the game, once per turn of its main loop, on the main thread:
//   ZIGZAG_PROFILE_FRAME();
//
// Like the log it reaches every module by itself: the host starts it once (startProfiler, module_loader.hpp) and it is
// handed to every module, those loaded before it too (BindProfiler). Built with ZIGZAG_PROFILE_OFF the macros are nothing.
//
// Everything below except beginScope, endScope and the counters is called on the main thread only.

inline constexpr uint32_t kNoProfileNode = ~0u;
inline constexpr uint32_t kProfilerDefaultFrames = 240;
inline constexpr uint32_t kProfilerMaxFrames = 5000;

// Every run of one scope at one place of the tree, in one frame.
struct ProfileNode_t {
    std::string_view name;             // the literal given to the scope: valid until the process ends
    uint32_t parent = kNoProfileNode;  // index in ProfileThread_t::nodes
    uint32_t depth = 0;
    uint32_t count = 0;
    double totalMs = 0.0;
    double selfMs = 0.0;  // totalMs without the scopes inside
};

struct ProfileThread_t {
    std::string name;
    std::vector<ProfileNode_t> nodes;  // parents before their children, siblings in the order they first ran
};

struct ProfileCounter_t {
    std::string_view name;
    double value = 0.0;
};

// From one frame mark to the next. A scope belongs to the frame it ended in.
struct ProfileFrame_t {
    uint64_t index = 0;
    double ms = 0.0;
    std::vector<ProfileThread_t> threads;  // those that ran a scope, oldest thread first
    std::vector<ProfileCounter_t> counters;
    uint32_t dropped = 0;  // scopes and counters lost because a thread had too many between two marks
};

// Over the frames kept.
struct ProfileStats_t {
    uint32_t frames = 0;
    double averageMs = 0.0;
    double maxMs = 0.0;
    double low1Ms = 0.0;  // average of the slowest 1 % of the frames (at least one)
    double averageFps = 0.0;
    double low1Fps = 0.0;  // the "1 % low"
};

// The last saveCapture().
struct ProfileCapture_t {
    std::string path;
    std::string error;  // empty: fine
    bool saving = false;
};

class IProfiler {
public:
    virtual ~IProfiler() = default;

    // --- recording, any thread: use the macros. name must live until the process ends (a string literal) ---
    [[nodiscard]] bool recording() const { return m_recording.load(std::memory_order_relaxed); }
    virtual void beginScope(const char* name) = 0;
    virtual void endScope() = 0;
    virtual void setCounter(const char* name, double value) = 0;
    virtual void addCounter(const char* name, double value) = 0;

    // --- control ---
    // Ends the current frame and starts the next one. The first mark after recording starts only opens a frame.
    virtual void markFrame() = 0;
    // Starts off. Stopping keeps the frames (this is "pause"); starting again goes on after them.
    virtual void setRecording(bool recording) = 0;
    virtual void setHistory(uint32_t frames) = 0;  // how many frames are kept, 2 .. kProfilerMaxFrames
    virtual void clear() = 0;                      // forgets the frames
    // Variables: profiler_enable (bool, off) and profiler_frames (int, 240). They take effect at once and at each
    // commit(). nullptr: no longer follow any.
    virtual void bindVars(IVars* vars) = 0;

    // --- results: plain data, copied ---
    [[nodiscard]] virtual uint32_t frameCount() const = 0;
    // age 0 = the newest complete frame. Nothing: not that many frames.
    [[nodiscard]] virtual std::optional<ProfileFrame_t> frame(uint32_t age) const = 0;
    virtual void frameTimes(std::vector<float>& outMs) const = 0;  // oldest first
    [[nodiscard]] virtual ProfileStats_t stats() const = 0;

    // --- captures: every frame kept, as Chrome trace JSON (ui.perfetto.dev, chrome://tracing) ---
    [[nodiscard]] virtual std::string chromeTrace() const = 0;
    // Writes it under files.dll's write root, in a job. false: see lastCapture().error.
    virtual bool saveCapture(std::string_view relativePath) = 0;
    [[nodiscard]] virtual const ProfileCapture_t& lastCapture() const = 0;

    // --- overlay ---
    // Adds the "Profiler" panel to an initialized debug UI. Again after each IDebugUI::initialize(); nullptr removes it.
    // false: the panel could not be registered.
    virtual bool attachDebugUI(IDebugUI* debugUI) = 0;

protected:
    std::atomic<bool> m_recording{false};  // here, not behind a virtual call: every scope reads it
};

inline constexpr char kProfilerInterface[] = "Profiler001";

namespace profiling {

// One pointer per module (this header is embedded in each DLL; BindProfiler sets each one). Atomic: the profiler may be
// started while worker threads are already running.
inline std::atomic<IProfiler*> g_profiler{nullptr};

inline void bind(IProfiler* profiler) {
    g_profiler.store(profiler, std::memory_order_release);
}

[[nodiscard]] inline IProfiler* get() {
    return g_profiler.load(std::memory_order_acquire);
}

// The profiler while it records, else nullptr.
[[nodiscard]] inline IProfiler* active() {
    IProfiler* profiler = get();
    return profiler != nullptr && profiler->recording() ? profiler : nullptr;
}

inline void markFrame() {
    if (IProfiler* profiler = active()) profiler->markFrame();
}

inline void setCounter(const char* name, double value) {
    if (IProfiler* profiler = active()) profiler->setCounter(name, value);
}

inline void addCounter(const char* name, double value) {
    if (IProfiler* profiler = active()) profiler->addCounter(name, value);
}

// Remembers the profiler it began with, so a scope stays balanced when recording stops inside it.
class CScope {
public:
    explicit CScope(const char* name) : m_profiler(active()) {
        if (m_profiler != nullptr) m_profiler->beginScope(name);
    }
    ~CScope() {
        if (m_profiler != nullptr) m_profiler->endScope();
    }
    CScope(const CScope&) = delete;
    CScope& operator=(const CScope&) = delete;

private:
    IProfiler* m_profiler;
};

}  // namespace profiling
}  // namespace zigzag

// The "" in front of a name makes anything but a string literal a compile error.
#define ZIGZAG_PROFILE_JOIN_(a, b) a##b
#define ZIGZAG_PROFILE_JOIN(a, b) ZIGZAG_PROFILE_JOIN_(a, b)

#if defined(ZIGZAG_PROFILE_OFF)
#define ZIGZAG_PROFILE_SCOPE(name) static_cast<void>(0)
#define ZIGZAG_PROFILE_COUNTER(name, value) static_cast<void>(sizeof(value))
#define ZIGZAG_PROFILE_COUNT(name, value) static_cast<void>(sizeof(value))
#define ZIGZAG_PROFILE_FRAME() static_cast<void>(0)
#else
#define ZIGZAG_PROFILE_SCOPE(name) const ::zigzag::profiling::CScope ZIGZAG_PROFILE_JOIN(profileScope, __LINE__)("" name)
#define ZIGZAG_PROFILE_COUNTER(name, value) ::zigzag::profiling::setCounter("" name, static_cast<double>(value))
#define ZIGZAG_PROFILE_COUNT(name, value) ::zigzag::profiling::addCounter("" name, static_cast<double>(value))
#define ZIGZAG_PROFILE_FRAME() ::zigzag::profiling::markFrame()
#endif
