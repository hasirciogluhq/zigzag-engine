// The "Profiler" panel of the debug UI: Dear ImGui calls on debugui's context (docs/debugui.md, "Calling ImGui").
#include "engine/profiler/profiler.hpp"

#include "engine/interface/i_debug_ui.hpp"

#include <algorithm>
#include <format>

#include <imgui.h>

namespace zigzag {
namespace {

constexpr char kPanelName[] = "Profiler";
constexpr double kRefreshSeconds = 0.25;
constexpr ImGuiTableFlags kTableFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable;

// This module has its own copy of ImGui's globals.
void shareContext(const IDebugUI& debugUI) {
    void* alloc = nullptr;
    void* free = nullptr;
    void* user = nullptr;
    debugUI.allocatorFunctions(&alloc, &free, &user);
    ImGui::SetAllocatorFunctions(reinterpret_cast<ImGuiMemAllocFunc>(alloc), reinterpret_cast<ImGuiMemFreeFunc>(free), user);
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(debugUI.context()));
}

// Draws nodes[index] and what is inside it; returns the index after them.
std::size_t drawNode(const std::vector<ProfileNode_t>& nodes, std::size_t index) {
    const ProfileNode_t& node = nodes[index];
    std::size_t next = index + 1;
    const bool leaf = next == nodes.size() || nodes[next].depth <= node.depth;
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    const ImGuiTreeNodeFlags flags =
        ImGuiTreeNodeFlags_DefaultOpen | (leaf ? ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen : ImGuiTreeNodeFlags_None);
    const bool open = ImGui::TreeNodeEx(std::string{node.name}.c_str(), flags);
    ImGui::TableNextColumn();
    ImGui::Text("%.3f", node.totalMs);
    ImGui::TableNextColumn();
    ImGui::Text("%.3f", node.selfMs);
    ImGui::TableNextColumn();
    ImGui::Text("%u", node.count);
    while (next < nodes.size() && nodes[next].depth > node.depth) {
        next = open ? drawNode(nodes, next) : next + 1;
    }
    if (open && !leaf) {
        ImGui::TreePop();
    }
    return next;
}

void drawThread(const ProfileThread_t& thread) {
    if (ImGui::CollapsingHeader(thread.name.c_str(), ImGuiTreeNodeFlags_DefaultOpen) && ImGui::BeginTable("scopes", 4, kTableFlags)) {
        ImGui::TableSetupColumn("scope", ImGuiTableColumnFlags_WidthStretch, 4.0f);
        ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("self ms", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("count", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        for (std::size_t index = 0; index < thread.nodes.size();) {
            index = drawNode(thread.nodes, index);
        }
        ImGui::EndTable();
    }
}

void drawCounters(const std::vector<ProfileCounter_t>& counters) {
    if (counters.empty() || !ImGui::CollapsingHeader("Counters", ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    if (ImGui::BeginTable("counters", 2, kTableFlags)) {
        for (const ProfileCounter_t& counter : counters) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(counter.name.data(), counter.name.data() + counter.name.size());
            ImGui::TableNextColumn();
            ImGui::Text("%.10g", counter.value);
        }
        ImGui::EndTable();
    }
}

}  // namespace

bool CProfiler::attachDebugUI(IDebugUI* debugUI) {
    if (m_debugUI != nullptr) {
        m_debugUI->unregisterPanel(kPanelName);
    }
    m_debugUI = debugUI;
    return debugUI == nullptr ||
           debugUI->registerPanel(kPanelName, [](void* user) { static_cast<CProfiler*>(user)->drawPanel(); }, this);
}

void CProfiler::drawPanel() {
    shareContext(*m_debugUI);
    drawControls();
    drawFrameTimes();
    refreshShown();
    if (m_frames.empty()) {
        ImGui::TextUnformatted(recording() ? "No frame yet: does the game call ZIGZAG_PROFILE_FRAME()?" : "Nothing recorded.");
        return;
    }
    ImGui::Text("Frame %llu: %.2f ms", static_cast<unsigned long long>(m_shown.index), m_shown.ms);
    if (m_shown.dropped > 0) {
        ImGui::Text("%u events lost: too many scopes in one frame", m_shown.dropped);
    }
    drawCounters(m_shown.counters);
    for (std::size_t i = 0; i < m_shown.threads.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));  // threads may share a name
        drawThread(m_shown.threads[i]);
        ImGui::PopID();
    }
}

void CProfiler::drawControls() {
    if (ImGui::Button(recording() ? "Pause###record" : "Record###record")) {
        setRecording(!recording());
        m_shownAge = 0;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(m_capture.saving || m_frames.empty());
    if (ImGui::Button("Capture")) {
        saveCapture(std::format("profile_{}.json", m_frames.back().index));
    }
    ImGui::EndDisabled();
    if (m_capture.path.empty()) {
        return;
    }
    ImGui::SameLine();
    if (m_capture.saving) {
        ImGui::Text("saving %s", m_capture.path.c_str());
    } else if (m_capture.error.empty()) {
        ImGui::Text("saved %s", m_capture.path.c_str());
    } else {
        ImGui::Text("not saved: %s", m_capture.error.c_str());
    }
}

void CProfiler::drawFrameTimes() {
    const ProfileStats_t numbers = stats();
    ImGui::Text("average %.2f ms (%.0f fps)   max %.2f ms   1%% low %.2f ms (%.0f fps)", numbers.averageMs, numbers.averageFps,
                numbers.maxMs, numbers.low1Ms, numbers.low1Fps);
    frameTimes(m_plot);
    // From zero to a little above the slowest frame, so heights compare.
    ImGui::PlotHistogram("##frame times", m_plot.data(), static_cast<int>(m_plot.size()), 0, "frame ms", 0.0f,
                         static_cast<float>(numbers.maxMs) * 1.1f, ImVec2{-1.0f, 5.0f * ImGui::GetTextLineHeight()});
    if (!recording() && m_frames.size() > 1) {
        ImGui::SliderInt("frames ago", &m_shownAge, static_cast<int>(m_frames.size()) - 1, 0);
    }
}

void CProfiler::refreshShown() {
    if (m_frames.empty()) {
        m_shown = {};
        return;
    }
    if (recording()) {
        const double now = ImGui::GetTime();  // starts at 0 again with a new context
        const bool nothingShown = m_shown.threads.empty() && m_shown.counters.empty();
        if (nothingShown || now < m_shownAt || now - m_shownAt >= kRefreshSeconds) {
            m_shownAt = now;
            m_shown = profiler::describe(m_frames.back());
        }
        return;
    }
    m_shownAge = std::clamp(m_shownAge, 0, static_cast<int>(m_frames.size()) - 1);
    const RawFrame_t& chosen = m_frames[m_frames.size() - 1 - static_cast<std::size_t>(m_shownAge)];
    if (chosen.index != m_shown.index || m_shown.threads.empty()) {
        m_shown = profiler::describe(chosen);
    }
}

}  // namespace zigzag
