// Recording, the frames kept, statistics. Export: trace.cpp; the debug UI panel: panel.cpp.
#include "engine/profiler/profiler.hpp"

#include "engine/interface/i_files.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <functional>
#include <limits>
#include <memory>
#include <numeric>
#include <ranges>
#include <utility>
#include <variant>

namespace zigzag {
namespace {

constexpr char kVarEnable[] = "profiler_enable";
constexpr char kVarFrames[] = "profiler_frames";

int64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double toMs(int64_t ns) {
    return static_cast<double>(ns) * 1e-6;
}

// The calling thread's track; handed back when the thread ends.
struct TrackHandle_t {
    CThreadTrack* track = nullptr;
    ~TrackHandle_t() {
        if (track != nullptr) {
            track->inUse.store(false, std::memory_order_release);
        }
    }
};
thread_local TrackHandle_t t_track;

// --- the tree of one thread ---

struct TreeNode_t {
    ProfileNode_t node;
    int64_t firstStart = 0;
    int64_t totalNs = 0;
    std::vector<uint32_t> children;
};

// tree[0] stands for the thread itself.
uint32_t childOf(std::vector<TreeNode_t>& tree, uint32_t parent, std::string_view name) {
    for (const uint32_t child : tree[parent].children) {
        if (tree[child].node.name == name) {
            return child;
        }
    }
    const auto index = static_cast<uint32_t>(tree.size());
    tree.push_back({.node = {.name = name}, .firstStart = std::numeric_limits<int64_t>::max()});
    tree[parent].children.push_back(index);
    return index;
}

// Events are stored in the order the scopes ended. Backwards, a scope comes before everything inside it.
std::vector<TreeNode_t> buildTree(std::span<const Event_t> events) {
    struct Open_t {
        uint32_t node = 0;  // 0: none
        int64_t start = 0;
    };
    std::array<Open_t, kMaxScopeDepth + 1> path{};  // the last scope seen per depth
    std::vector<TreeNode_t> tree(1);
    for (const Event_t& event : std::views::reverse(events)) {
        if (event.kind != EProfileEvent::kScope) {
            continue;
        }
        // The scope around this one may be missing: still open at the frame mark, or lost. Then it goes to the top.
        uint32_t parent = 0;
        if (event.depth > 0 && path[event.depth - 1].node != 0 && path[event.depth - 1].start <= event.time) {
            parent = path[event.depth - 1].node;
        }
        const uint32_t index = childOf(tree, parent, event.name);
        TreeNode_t& entry = tree[index];
        ++entry.node.count;
        entry.totalNs += event.payload - event.time;
        entry.firstStart = std::min(entry.firstStart, event.time);
        path[event.depth] = {.node = index, .start = event.time};
        for (uint32_t depth = event.depth + 1; depth < path.size() && path[depth].node != 0; ++depth) {
            path[depth] = {};
        }
    }
    return tree;
}

void appendChildren(std::vector<TreeNode_t>& tree, uint32_t index, uint32_t parentOut, uint32_t depth, std::vector<ProfileNode_t>& out) {
    std::vector<uint32_t> children = tree[index].children;
    std::ranges::sort(children, {}, [&](uint32_t child) { return tree[child].firstStart; });
    for (const uint32_t child : children) {
        TreeNode_t& entry = tree[child];
        int64_t inside = 0;
        for (const uint32_t inner : entry.children) {
            inside += tree[inner].totalNs;
        }
        entry.node.parent = parentOut;
        entry.node.depth = depth;
        entry.node.totalMs = toMs(entry.totalNs);
        entry.node.selfMs = toMs(entry.totalNs - inside);
        const auto place = static_cast<uint32_t>(out.size());
        out.push_back(entry.node);
        appendChildren(tree, child, place, depth + 1, out);
    }
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// one thread's track

void CThreadTrack::begin(const char* name) {
    if (m_depth < kMaxScopeDepth) {
        m_open[m_depth] = {.name = name, .start = nowNs()};
    }
    ++m_depth;
}

void CThreadTrack::end() {
    const int64_t now = nowNs();
    if (m_depth == 0) {
        return;
    }
    --m_depth;
    if (m_depth < kMaxScopeDepth) {
        push({.name = m_open[m_depth].name, .time = m_open[m_depth].start, .payload = now, .depth = m_depth});
    } else {
        m_lost.fetch_add(1, std::memory_order_relaxed);
    }
}

void CThreadTrack::push(const Event_t& event) {
    const uint32_t head = m_head.load(std::memory_order_relaxed);
    if (head - m_tail.load(std::memory_order_acquire) == kTrackEvents) {
        m_lost.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    m_events[head % kTrackEvents] = event;
    m_head.store(head + 1, std::memory_order_release);
}

uint32_t CThreadTrack::drain(std::vector<Event_t>& out) {
    const uint32_t head = m_head.load(std::memory_order_acquire);
    uint32_t tail = m_tail.load(std::memory_order_relaxed);
    for (; tail != head; ++tail) {
        out.push_back(m_events[tail % kTrackEvents]);
    }
    m_tail.store(tail, std::memory_order_release);
    return m_lost.exchange(0, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------------------------------------------------
// recording

CThreadTrack& CProfiler::track() {
    if (t_track.track == nullptr) {
        t_track.track = claimTrack();
    }
    return *t_track.track;
}

// Once per thread. No lock: the list only grows at its head.
CThreadTrack* CProfiler::claimTrack() {
    std::string name = threading::get() != nullptr ? threading::get()->threadName() : std::string{};
    if (name.empty()) {
        name = "unnamed thread";
    }
    for (CThreadTrack* old = m_tracks.load(std::memory_order_acquire); old != nullptr; old = old->next) {
        bool free = false;
        if (old->name() == name && old->inUse.compare_exchange_strong(free, true, std::memory_order_acquire)) {
            return old;
        }
    }
    // release(): owned by the list until the process ends, see CThreadTrack.
    CThreadTrack* fresh = std::make_unique<CThreadTrack>(m_trackCount.fetch_add(1) + 1, std::move(name)).release();
    fresh->next = m_tracks.load(std::memory_order_relaxed);
    while (!m_tracks.compare_exchange_weak(fresh->next, fresh, std::memory_order_release, std::memory_order_relaxed)) {
    }
    return fresh;
}

void CProfiler::beginScope(const char* name) {
    track().begin(name);
}

void CProfiler::endScope() {
    track().end();
}

void CProfiler::setCounter(const char* name, double value) {
    track().push({.name = name, .time = nowNs(), .payload = std::bit_cast<int64_t>(value), .kind = EProfileEvent::kSetCounter});
}

void CProfiler::addCounter(const char* name, double value) {
    track().push({.name = name, .time = nowNs(), .payload = std::bit_cast<int64_t>(value), .kind = EProfileEvent::kAddCounter});
}

// ---------------------------------------------------------------------------------------------------------------------
// frames

void CProfiler::collect(RawFrame_t& frame) {
    frame.events.clear();
    frame.parts.clear();
    frame.dropped = 0;
    for (CThreadTrack* item = m_tracks.load(std::memory_order_acquire); item != nullptr; item = item->next) {
        const std::size_t first = frame.events.size();
        frame.dropped += item->drain(frame.events);
        if (const std::size_t count = frame.events.size() - first; count > 0) {
            frame.parts.push_back({.track = item, .first = static_cast<uint32_t>(first), .count = static_cast<uint32_t>(count)});
        }
    }
    std::ranges::reverse(frame.parts);  // the list is newest first
}

void CProfiler::markFrame() {
    if (!recording()) {
        return;
    }
    const int64_t now = nowNs();
    collect(m_next);
    if (m_frameStart != 0) {
        m_next.index = m_frameIndex++;
        m_next.start = m_frameStart;
        m_next.end = now;
        RawFrame_t reused;
        if (m_frames.size() >= m_history) {
            reused = std::move(m_frames.front());
            m_frames.pop_front();
        }
        m_frames.push_back(std::exchange(m_next, std::move(reused)));
    }
    m_frameStart = now;
}

void CProfiler::applyRecording(bool wanted) {
    if (wanted != recording()) {
        m_frameStart = 0;  // the time in between is no frame
        m_recording.store(wanted, std::memory_order_relaxed);
    }
}

void CProfiler::setRecording(bool wanted) {
    applyRecording(wanted);
    if (m_vars != nullptr && !m_vars->set(kVarEnable, wanted)) {
        ZIGZAG_LOG_WARN("profiler", "{} could not be set", kVarEnable);
    }
}

void CProfiler::setHistory(uint32_t frames) {
    m_history = std::clamp(frames, 2u, kProfilerMaxFrames);
    while (m_frames.size() > m_history) {
        m_frames.pop_front();
    }
}

void CProfiler::bindVars(IVars* vars) {
    if (m_vars != nullptr) {
        m_vars->removeOnChange(&CProfiler::onVarChange, this);
    }
    m_vars = vars;
    if (vars == nullptr) {
        return;
    }
    vars->define({.name = kVarEnable, .description = "record scopes, counters and frame times", .defaultValue = false});
    vars->define({.name = kVarFrames,
                  .description = "how many frames the profiler keeps",
                  .defaultValue = static_cast<int>(kProfilerDefaultFrames),
                  .flags = EVarFlags::kArchive,
                  .minimum = 2.0f,
                  .maximum = static_cast<float>(kProfilerMaxFrames)});
    vars->onChange(kVarEnable, &CProfiler::onVarChange, this);
    vars->onChange(kVarFrames, &CProfiler::onVarChange, this);
    applyRecording(vars->getBool(kVarEnable));
    setHistory(static_cast<uint32_t>(vars->getInt(kVarFrames)));
}

void CProfiler::onVarChange(const VarChange_t& change, void* user) {
    auto& self = *static_cast<CProfiler*>(user);
    if (change.name == kVarEnable) {
        self.applyRecording(std::get<bool>(*change.value));
    } else {
        self.setHistory(static_cast<uint32_t>(std::get<int>(*change.value)));
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// results

std::vector<ProfileCounter_t> profiler::countersOf(const RawFrame_t& frame) {
    std::vector<ProfileCounter_t> counters;
    std::vector<int64_t> setTimes;  // parallel to counters: of the value set last
    for (const Event_t& event : frame.events) {
        if (event.kind == EProfileEvent::kScope) {
            continue;
        }
        const auto found = std::ranges::find(counters, std::string_view{event.name}, &ProfileCounter_t::name);
        const auto index = static_cast<std::size_t>(found - counters.begin());
        if (found == counters.end()) {
            counters.push_back({.name = event.name});
            setTimes.push_back(0);
        }
        const auto value = std::bit_cast<double>(event.payload);
        if (event.kind == EProfileEvent::kAddCounter) {
            counters[index].value += value;
        } else if (event.time >= setTimes[index]) {
            counters[index].value = value;
            setTimes[index] = event.time;
        }
    }
    std::ranges::sort(counters, {}, &ProfileCounter_t::name);
    return counters;
}

ProfileFrame_t profiler::describe(const RawFrame_t& frame) {
    ProfileFrame_t result{.index = frame.index, .ms = toMs(frame.end - frame.start), .counters = countersOf(frame), .dropped = frame.dropped};
    for (const RawFrame_t::Part_t& part : frame.parts) {
        std::vector<TreeNode_t> tree = buildTree(std::span{frame.events}.subspan(part.first, part.count));
        if (tree.size() > 1) {  // else counters only
            ProfileThread_t& thread = result.threads.emplace_back(ProfileThread_t{.name = part.track->name()});
            appendChildren(tree, 0, kNoProfileNode, 0, thread.nodes);
        }
    }
    return result;
}

std::optional<ProfileFrame_t> CProfiler::frame(uint32_t age) const {
    if (age >= m_frames.size()) {
        return std::nullopt;
    }
    return profiler::describe(m_frames[m_frames.size() - 1 - age]);
}

void CProfiler::frameTimes(std::vector<float>& outMs) const {
    outMs.clear();
    for (const RawFrame_t& item : m_frames) {
        outMs.push_back(static_cast<float>(toMs(item.end - item.start)));
    }
}

ProfileStats_t CProfiler::stats() const {
    if (m_frames.empty()) {
        return {};
    }
    std::vector<double> times;
    times.reserve(m_frames.size());
    for (const RawFrame_t& item : m_frames) {
        times.push_back(toMs(item.end - item.start));
    }
    std::ranges::sort(times, std::greater{});
    const auto averageOf = [&](std::size_t count) {
        return std::accumulate(times.begin(), times.begin() + static_cast<std::ptrdiff_t>(count), 0.0) / static_cast<double>(count);
    };
    const auto fpsOf = [](double ms) { return ms > 0.0 ? 1000.0 / ms : 0.0; };
    const double average = averageOf(times.size());
    const double low = averageOf(std::max<std::size_t>(times.size() / 100, 1));
    return {.frames = frameCount(),
            .averageMs = average,
            .maxMs = times.front(),
            .low1Ms = low,
            .averageFps = fpsOf(average),
            .low1Fps = fpsOf(low)};
}

// ---------------------------------------------------------------------------------------------------------------------
// captures

std::string CProfiler::chromeTrace() const {
    return profiler::chromeTrace(std::vector<RawFrame_t>(m_frames.begin(), m_frames.end()));
}

bool CProfiler::saveCapture(std::string_view relativePath) {
    if (m_capture.saving) {
        return false;
    }
    m_capture = {.path = std::string{relativePath}};
    IFiles* fileSystem = files::get();
    if (m_frames.empty()) {
        m_capture.error = "no frames recorded";
    } else if (fileSystem == nullptr || fileSystem->writeRoot().empty()) {
        m_capture.error = "files.dll has no write root";
    }
    if (!m_capture.error.empty()) {
        return false;
    }
    // The job gets a copy of the events: formatting and writing them takes longer than a frame.
    m_capture.saving = true;
    auto frames = std::make_shared<const std::vector<RawFrame_t>>(m_frames.begin(), m_frames.end());
    auto error = std::make_shared<std::string>();
    threading::runThen(
        [frames, error, fileSystem, path = m_capture.path] {
            const std::string text = profiler::chromeTrace(*frames);
            const auto written = fileSystem->write(path, {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
            if (!written) {
                *error = written.error();
            }
        },
        [this, error] {
            m_capture.saving = false;
            m_capture.error = *error;
            if (error->empty()) {
                ZIGZAG_LOG_INFO("profiler", "capture written: {}", m_capture.path);
            } else {
                ZIGZAG_LOG_ERROR("profiler", "capture not written: {}", *error);
            }
        });
    return true;
}

}  // namespace zigzag
