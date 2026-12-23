// Chrome trace JSON ("Trace Event Format"): opens in ui.perfetto.dev and chrome://tracing.
#include "engine/profiler/profiler.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <map>
#include <set>

#include <nlohmann/json.hpp>

namespace zigzag {
namespace {

constexpr uint32_t kFrameTrack = 0;  // thread tracks start at 1

std::string jsonText(std::string_view text) {
    return nlohmann::json(text).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// Written as text, one event per line: a capture has far too many events for a JSON tree in memory.
class CTraceWriter {
public:
    explicit CTraceWriter(int64_t epoch) : m_epoch(epoch) {}

    void threadName(uint32_t track, std::string_view name) {
        line(std::format(R"({{"ph":"M","pid":1,"tid":{},"name":"thread_name","args":{{"name":{}}}}})", track, jsonText(name)));
        line(std::format(R"({{"ph":"M","pid":1,"tid":{0},"name":"thread_sort_index","args":{{"sort_index":{0}}}}})", track));
    }

    void span(uint32_t track, const std::string& quotedName, int64_t start, int64_t end) {
        line(std::format(R"({{"ph":"X","pid":1,"tid":{},"name":{},"ts":{:.3f},"dur":{:.3f}}})", track, quotedName, micros(start - m_epoch),
                         micros(end - start)));
    }

    void counter(const std::string& quotedName, int64_t time, double value) {
        if (std::isfinite(value)) {  // JSON has no infinity
            line(std::format(R"({{"ph":"C","pid":1,"name":{},"ts":{:.3f},"args":{{"value":{}}}}})", quotedName, micros(time - m_epoch), value));
        }
    }

    [[nodiscard]] std::string finish() { return std::move(m_text) + "\n]}\n"; }

private:
    static double micros(int64_t ns) { return static_cast<double>(ns) * 1e-3; }

    void line(std::string_view event) {
        m_text += m_first ? "\n" : ",\n";
        m_text += event;
        m_first = false;
    }

    int64_t m_epoch;
    bool m_first = true;
    std::string m_text = R"({"displayTimeUnit":"ms","traceEvents":[)";
};

// No negative times: a scope of the first frame may have started before it.
int64_t firstTime(std::span<const RawFrame_t> frames) {
    int64_t first = frames.empty() ? 0 : frames.front().start;
    for (const RawFrame_t& frame : frames) {
        for (const Event_t& event : frame.events) {
            first = std::min(first, event.time);
        }
    }
    return first;
}

}  // namespace

std::string profiler::chromeTrace(std::span<const RawFrame_t> frames) {
    CTraceWriter writer(firstTime(frames));
    writer.threadName(kFrameTrack, "frames");
    std::set<uint32_t> named;
    std::map<const char*, std::string> names;  // each literal is quoted once
    for (const RawFrame_t& frame : frames) {
        writer.span(kFrameTrack, jsonText(std::format("frame {}", frame.index)), frame.start, frame.end);
        for (const ProfileCounter_t& counter : countersOf(frame)) {
            writer.counter(jsonText(counter.name), frame.start, counter.value);
        }
        for (const RawFrame_t::Part_t& part : frame.parts) {
            if (named.insert(part.track->id()).second) {
                writer.threadName(part.track->id(), part.track->name());
            }
            for (const Event_t& event : std::span{frame.events}.subspan(part.first, part.count)) {
                if (event.kind != EProfileEvent::kScope) {
                    continue;
                }
                std::string& name = names[event.name];
                if (name.empty()) {
                    name = jsonText(event.name);
                }
                writer.span(part.track->id(), name, event.time, event.payload);
            }
        }
    }
    return writer.finish();
}

}  // namespace zigzag
