// The built-in panels: Variables, Console, Log, Threads, Draw2D. They use only interfaces and ImGui, and are
// registered like any other panel (registerPanel), so debugui's core knows none of them.
#include "engine/debugui/debug_ui.hpp"

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zigzag::debugui {

namespace {

constexpr ImVec4 kErrorColor{1.0f, 0.4f, 0.4f, 1.0f};

[[nodiscard]] BuiltinPanels_t& stateOf(void* user) {
    return *static_cast<BuiltinPanels_t*>(user);
}

// --- Variables ---------------------------------------------------------------------------------------------------

[[nodiscard]] const char* sourceName(EVarSource source) {
    constexpr std::array<const char*, kVarSourceCount> kNames{"default", "config", "launch", "user", "server"};
    return kNames[static_cast<std::size_t>(source)];
}

[[nodiscard]] std::string flagsText(EVarFlags flags) {
    constexpr std::array<std::pair<EVarFlags, std::string_view>, 5> kNames{{{EVarFlags::kArchive, "archive"},
                                                                            {EVarFlags::kReplicated, "replicated"},
                                                                            {EVarFlags::kCheat, "cheat"},
                                                                            {EVarFlags::kLatched, "latched"},
                                                                            {EVarFlags::kReadOnly, "read-only"}}};
    std::string text;
    for (const auto& [flag, name] : kNames) {
        if (hasFlag(flags, flag)) {
            text += text.empty() ? "" : " ";
            text += name;
        }
    }
    return text;
}

void setValue(BuiltinPanels_t& state, IVars& vars, const std::string& name, const VarValue_t& value) {
    const std::expected<void, std::string> result = vars.set(name, value, EVarSource::kUser);
    state.varsError = result ? std::string{} : name + ": " + result.error();
}

void editBool(BuiltinPanels_t& state, IVars& vars, const VarInfo_t& info) {
    bool value = std::get<bool>(info.value);
    if (ImGui::Checkbox("##value", &value)) {
        setValue(state, vars, info.desc.name, value);
    }
}

void editInt(BuiltinPanels_t& state, IVars& vars, const VarInfo_t& info) {
    int value = std::get<int>(info.value);
    const bool ranged = info.desc.minimum && info.desc.maximum;
    const bool changed = ranged ? ImGui::SliderInt("##value", &value, static_cast<int>(*info.desc.minimum), static_cast<int>(*info.desc.maximum))
                                : ImGui::InputInt("##value", &value);
    if (changed) {
        setValue(state, vars, info.desc.name, value);
    }
}

void editFloat(BuiltinPanels_t& state, IVars& vars, const VarInfo_t& info) {
    float value = std::get<float>(info.value);
    const bool ranged = info.desc.minimum && info.desc.maximum;
    const bool changed = ranged ? ImGui::SliderFloat("##value", &value, *info.desc.minimum, *info.desc.maximum)
                                : ImGui::InputFloat("##value", &value);
    if (changed) {
        setValue(state, vars, info.desc.name, value);
    }
}

void editString(BuiltinPanels_t& state, IVars& vars, const VarInfo_t& info) {
    const std::string& current = std::get<std::string>(info.value);
    if (info.desc.choices.empty()) {
        // While the field is active ImGui keeps its own copy of the text; this one is written on Enter.
        std::string text = current;
        if (ImGui::InputText("##value", &text, ImGuiInputTextFlags_EnterReturnsTrue)) {
            setValue(state, vars, info.desc.name, text);
        }
        return;
    }
    if (ImGui::BeginCombo("##value", current.c_str())) {
        for (const std::string& choice : info.desc.choices) {
            if (ImGui::Selectable(choice.c_str(), choice == current)) {
                setValue(state, vars, info.desc.name, choice);
            }
        }
        ImGui::EndCombo();
    }
}

void editValue(BuiltinPanels_t& state, IVars& vars, const VarInfo_t& info) {
    const bool locked = hasFlag(info.desc.flags, EVarFlags::kReadOnly) ||
                        (hasFlag(info.desc.flags, EVarFlags::kCheat) && !vars.cheatsAllowed());
    ImGui::BeginDisabled(locked);
    ImGui::SetNextItemWidth(-FLT_MIN);
    switch (static_cast<EVarType>(info.value.index())) {
        case EVarType::kBool: editBool(state, vars, info); break;
        case EVarType::kInt: editInt(state, vars, info); break;
        case EVarType::kFloat: editFloat(state, vars, info); break;
        case EVarType::kString: editString(state, vars, info); break;
    }
    ImGui::EndDisabled();
}

void drawVariableRow(BuiltinPanels_t& state, IVars& vars, const VarInfo_t& info) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(info.desc.name.c_str());
    ImGui::TableNextColumn();
    ImGui::PushID(info.desc.name.c_str());
    editValue(state, vars, info);
    ImGui::PopID();
    ImGui::TableNextColumn();
    ImGui::Text("%s%s", sourceName(info.source), info.latchedPending ? " (pending)" : "");
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(flagsText(info.desc.flags).c_str());
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(info.desc.description.c_str());
}

// Generated from IVars::list(). Edits go through IVars::set (kUser); the host's commit() applies them.
void drawVariables(void* user) {
    BuiltinPanels_t& state = stateOf(user);
    IVars* vars = state.desc.vars;
    if (vars == nullptr) {
        ImGui::TextUnformatted("No IVars was given to debugui.");
        return;
    }
    if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();  // the filter: type to narrow the list, Tab to the first value
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##filter", "filter: part of a name", &state.varsFilter);
    if (!state.varsError.empty()) {
        ImGui::TextColored(kErrorColor, "%s", state.varsError.c_str());
    }
    // No ScrollY: that would put the rows in a child window (the panel window scrolls instead).
    constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable("variables", 5, kFlags)) {
        return;
    }
    ImGui::TableSetupColumn("Name");
    ImGui::TableSetupColumn("Value");
    ImGui::TableSetupColumn("Source");
    ImGui::TableSetupColumn("Flags");
    ImGui::TableSetupColumn("Description");
    ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);  // Tab goes from the filter straight to the values
    ImGui::TableHeadersRow();
    ImGui::PopItemFlag();
    for (const VarInfo_t& info : vars->list()) {
        if (state.varsFilter.empty() || info.desc.name.find(state.varsFilter) != std::string::npos) {
            drawVariableRow(state, *vars, info);
        }
    }
    ImGui::EndTable();
}

// --- Console -----------------------------------------------------------------------------------------------------

void addConsoleText(BuiltinPanels_t& state, std::string_view text) {
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        state.consoleLines.emplace_back(text.substr(start, end - start));
        start = end + 1;
    }
    if (state.consoleLines.size() > kConsoleLines) {
        state.consoleLines.erase(state.consoleLines.begin(), state.consoleLines.end() - kConsoleLines);
    }
    state.consoleScrollToEnd = true;
}

void runConsoleLine(BuiltinPanels_t& state, IVars& vars) {
    const std::string line = state.consoleInput;
    state.consoleInput.clear();
    state.historyPos = -1;
    if (line.find_first_not_of(' ') == std::string::npos) {
        return;
    }
    if (state.consoleHistory.empty() || state.consoleHistory.back() != line) {
        state.consoleHistory.push_back(line);
    }
    addConsoleText(state, "> " + line);
    addConsoleText(state, vars.execute(line, EVarSource::kUser));
}

// The longest start every candidate shares.
[[nodiscard]] std::string commonPrefix(const std::vector<std::string>& words) {
    std::string prefix = words.front();
    for (const std::string& word : words) {
        const auto mismatch = std::ranges::mismatch(prefix, word);
        prefix.erase(mismatch.in1, prefix.end());
    }
    return prefix;
}

void completeWord(BuiltinPanels_t& state, IVars& vars, ImGuiInputTextCallbackData& data) {
    const std::string_view text{data.Buf, static_cast<std::size_t>(data.CursorPos)};
    const std::size_t separator = text.find_last_of(" ;");
    const std::size_t start = separator == std::string_view::npos ? 0 : separator + 1;
    const std::string word{text.substr(start)};  // a copy: the buffer changes below
    const std::vector<std::string> candidates = vars.complete(word);
    if (candidates.empty()) {
        return;
    }
    const std::string replacement = candidates.size() == 1 ? candidates.front() + " " : commonPrefix(candidates);
    if (candidates.size() > 1) {
        for (const std::string& candidate : candidates) {
            addConsoleText(state, "  " + candidate);
        }
    }
    data.DeleteChars(static_cast<int>(start), static_cast<int>(word.size()));
    data.InsertChars(data.CursorPos, replacement.c_str());
}

void browseHistory(BuiltinPanels_t& state, ImGuiInputTextCallbackData& data) {
    const int count = static_cast<int>(state.consoleHistory.size());
    if (count == 0) {
        return;
    }
    if (data.EventKey == ImGuiKey_UpArrow) {
        state.historyPos = state.historyPos < 0 ? count - 1 : std::max(state.historyPos - 1, 0);
    } else if (data.EventKey == ImGuiKey_DownArrow && state.historyPos >= 0) {
        state.historyPos = state.historyPos + 1 < count ? state.historyPos + 1 : -1;
    }
    data.DeleteChars(0, data.BufTextLen);
    if (state.historyPos >= 0) {
        data.InsertChars(0, state.consoleHistory[static_cast<std::size_t>(state.historyPos)].c_str());
    }
}

int consoleCallback(ImGuiInputTextCallbackData* data) {
    BuiltinPanels_t& state = stateOf(data->UserData);
    if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion && state.desc.vars != nullptr) {
        completeWord(state, *state.desc.vars, *data);
    } else if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory) {
        browseHistory(state, *data);
    }
    return 0;
}

// IVars::execute with completion (Tab), history (Up / Down) and scroll-back.
void drawConsole(void* user) {
    BuiltinPanels_t& state = stateOf(user);
    IVars* vars = state.desc.vars;
    if (vars == nullptr) {
        ImGui::TextUnformatted("No IVars was given to debugui.");
        return;
    }
    const float inputHeight = ImGui::GetFrameHeightWithSpacing();
    if (ImGui::BeginChild("scrollback", ImVec2{0.0f, -inputHeight}, ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
        for (const std::string& line : state.consoleLines) {
            ImGui::TextUnformatted(line.c_str());
        }
        if (state.consoleScrollToEnd) {
            ImGui::SetScrollHereY(1.0f);
            state.consoleScrollToEnd = false;
        }
    }
    ImGui::EndChild();
    if (ImGui::IsWindowAppearing() || state.consoleRefocus) {
        ImGui::SetKeyboardFocusHere();
        state.consoleRefocus = false;
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    constexpr ImGuiInputTextFlags kFlags =
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCompletion | ImGuiInputTextFlags_CallbackHistory;
    if (ImGui::InputText("##input", &state.consoleInput, kFlags, &consoleCallback, &state)) {
        runConsoleLine(state, *vars);
        state.consoleRefocus = true;  // keep typing
    }
}

// --- Log ---------------------------------------------------------------------------------------------------------

// ILog has no way to read written lines back, so this panel shows what it can ask: which levels a category writes.
void drawLog(void* user) {
    BuiltinPanels_t& state = stateOf(user);
    ILog* log = state.desc.log;
    ImGui::TextWrapped("The log cannot be read back through ILog: the lines are in the console and the log file.");
    if (log == nullptr) {
        ImGui::TextUnformatted("No ILog was given to debugui.");
        return;
    }
    ImGui::InputText("category", &state.logCategory);
    for (int level = 0; level < static_cast<int>(ELogLevel::kOff); ++level) {
        const auto logLevel = static_cast<ELogLevel>(level);
        const std::string_view name = logLevelName(logLevel);
        ImGui::Text("%-6.*s %s", static_cast<int>(name.size()), name.data(), log->enabled(logLevel, state.logCategory) ? "written" : "dropped");
    }
    if (ImGui::Button("Flush")) {
        log->flush();
    }
}

// --- Threads -----------------------------------------------------------------------------------------------------

void drawThreads(void* user) {
    const BuiltinPanels_t& state = stateOf(user);
    IThreads* threads = state.desc.threads != nullptr ? state.desc.threads : threading::get();
    if (threads == nullptr) {
        ImGui::TextUnformatted("No IThreads: work runs on the calling thread.");
        return;
    }
    const ThreadsStats_t stats = threads->stats();
    ImGui::Text("hardware threads  %u", threads->hardwareThreads());
    ImGui::Text("workers           %u", stats.workers);
    ImGui::Text("long-lived        %u", stats.threads);
    ImGui::Text("queued jobs       %u", stats.queuedJobs);
    ImGui::Text("running jobs      %u", stats.runningJobs);
    ImGui::Text("finished jobs     %llu", static_cast<unsigned long long>(stats.finishedJobs));
    ImGui::Text("main queue        %u", stats.mainQueue);
}

// --- Draw2D ------------------------------------------------------------------------------------------------------

void drawDraw2D(void* user) {
    const BuiltinPanels_t& state = stateOf(user);
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::Text("frame             %.2f ms (%.0f fps)", 1000.0f / std::max(io.Framerate, 0.001f), io.Framerate);
    if (state.desc.draw2d == nullptr) {
        return;
    }
    const Draw2DStats_t stats = state.desc.draw2d->stats();
    ImGui::SeparatorText("last flush");
    ImGui::Text("lists             %u", stats.lists);
    ImGui::Text("commands          %u", stats.commands);
    ImGui::Text("draw calls        %u", stats.drawCalls);
    ImGui::Text("vertices          %u", stats.vertices);
    ImGui::Text("indices           %u", stats.indices);
    ImGui::Text("texture switches  %u", stats.textureSwitches);
    ImGui::Text("textures alive    %u", stats.textures);
}

}  // namespace

void registerBuiltinPanels(IDebugUI& ui, BuiltinPanels_t& state) {
    ui.registerPanel("Variables", &drawVariables, &state);
    ui.registerPanel("Console", &drawConsole, &state);
    ui.registerPanel("Log", &drawLog, &state);
    ui.registerPanel("Threads", &drawThreads, &state);
    ui.registerPanel("Draw2D", &drawDraw2D, &state);
}

}  // namespace zigzag::debugui
