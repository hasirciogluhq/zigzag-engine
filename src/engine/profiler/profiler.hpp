#pragma once

#include "engine/interface/i_profiler.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <vector>

namespace zigzag {

struct VarChange_t;

inline constexpr uint32_t kTrackEvents = 8192;  // per thread between two frame marks; a power of two
inline constexpr uint32_t kMaxScopeDepth = 64;

enum class EProfileEvent : uint32_t { kScope, kSetCounter, kAddCounter };

// 32 bytes. Written when a scope ends, so an inner scope comes before the one around it.
struct Event_t {
    const char* name = nullptr;
    int64_t time = 0;     // ns; a scope's start
    int64_t payload = 0;  // a scope's end (ns), or the bits of a counter's double
    uint32_t depth = 0;
    EProfileEvent kind = EProfileEvent::kScope;
};

// What one thread records: its open scopes and a ring with one writer (that thread) and one reader (markFrame).
// Tracks are never freed: a thread may still record while the process ends.
class CThreadTrack {
public:
    CThreadTrack(uint32_t id, std::string name) : m_id(id), m_name(std::move(name)) {}

    // The owning thread.
    void begin(const char* name);
    void end();
    void push(const Event_t& event);

    // The main thread. Appends what was recorded since the last call; returns how many events were lost.
    [[nodiscard]] uint32_t drain(std::vector<Event_t>& out);

    [[nodiscard]] uint32_t id() const { return m_id; }
    [[nodiscard]] const std::string& name() const { return m_name; }

    std::atomic<bool> inUse{true};  // false: its thread is gone, the next one with the same name takes it over
    CThreadTrack* next = nullptr;   // set before the track is published

private:
    struct OpenScope_t {
        const char* name = nullptr;
        int64_t start = 0;
    };

    const uint32_t m_id;
    const std::string m_name;
    std::array<OpenScope_t, kMaxScopeDepth> m_open;
    uint32_t m_depth = 0;
    std::array<Event_t, kTrackEvents> m_events;
    alignas(64) std::atomic<uint32_t> m_head{0};  // next to write; both counters only grow (and wrap)
    alignas(64) std::atomic<uint32_t> m_tail{0};  // next to read
    std::atomic<uint32_t> m_lost{0};
};

// One recorded frame, as drained.
struct RawFrame_t {
    struct Part_t {
        const CThreadTrack* track = nullptr;
        uint32_t first = 0;
        uint32_t count = 0;
    };
    uint64_t index = 0;
    int64_t start = 0;
    int64_t end = 0;
    uint32_t dropped = 0;
    std::vector<Event_t> events;
    std::vector<Part_t> parts;  // by track id
};

namespace profiler {
[[nodiscard]] ProfileFrame_t describe(const RawFrame_t& frame);
[[nodiscard]] std::vector<ProfileCounter_t> countersOf(const RawFrame_t& frame);
[[nodiscard]] std::string chromeTrace(std::span<const RawFrame_t> frames);  // trace.cpp
}  // namespace profiler

// Interface: IProfiler. One per process.
class CProfiler final : public IProfiler {
public:
    void beginScope(const char* name) override;
    void endScope() override;
    void setCounter(const char* name, double value) override;
    void addCounter(const char* name, double value) override;

    void markFrame() override;
    void setRecording(bool recording) override;
    void setHistory(uint32_t frames) override;
    void clear() override { m_frames.clear(); }
    void bindVars(IVars* vars) override;

    [[nodiscard]] uint32_t frameCount() const override { return static_cast<uint32_t>(m_frames.size()); }
    [[nodiscard]] std::optional<ProfileFrame_t> frame(uint32_t age) const override;
    void frameTimes(std::vector<float>& outMs) const override;
    [[nodiscard]] ProfileStats_t stats() const override;

    [[nodiscard]] std::string chromeTrace() const override;
    bool saveCapture(std::string_view relativePath) override;
    [[nodiscard]] const ProfileCapture_t& lastCapture() const override { return m_capture; }

    bool attachDebugUI(IDebugUI* debugUI) override;  // panel.cpp

private:
    [[nodiscard]] CThreadTrack& track();
    [[nodiscard]] CThreadTrack* claimTrack();
    void collect(RawFrame_t& frame);
    static void onVarChange(const VarChange_t& change, void* user);
    void applyRecording(bool recording);

    // panel.cpp
    void drawPanel();
    void drawControls();
    void drawFrameTimes();
    void refreshShown();

    std::atomic<CThreadTrack*> m_tracks{nullptr};  // newest first; only ever grows
    std::atomic<uint32_t> m_trackCount{0};

    std::deque<RawFrame_t> m_frames;  // oldest first
    RawFrame_t m_next;                // filled by the next mark; reuses the memory of the frame that fell out
    uint32_t m_history = kProfilerDefaultFrames;
    uint64_t m_frameIndex = 0;
    int64_t m_frameStart = 0;  // 0: no frame is open
    IVars* m_vars = nullptr;
    ProfileCapture_t m_capture;

    IDebugUI* m_debugUI = nullptr;
    ProfileFrame_t m_shown;  // what the panel lists: renewed a few times per second, so it can be read
    double m_shownAt = 0.0;
    int m_shownAge = 0;      // chosen while paused
    std::vector<float> m_plot;
};

}  // namespace zigzag
