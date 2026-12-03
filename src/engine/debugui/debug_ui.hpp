#pragma once

#include "engine/debugui/api.hpp"
#include "engine/interface/i_debug_ui.hpp"
#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_threads.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

struct ImGuiContext;
struct ImDrawData;
struct ImTextureData;

namespace zigzag {

// State of the built-in panels (panels.cpp). The panel functions get a pointer to it as their user data.
struct BuiltinPanels_t {
    DebugUIDesc_t desc;

    std::string varsFilter;
    std::string varsError;  // why the last edit was refused

    std::string consoleInput;
    std::vector<std::string> consoleLines;    // scroll-back, oldest first
    std::vector<std::string> consoleHistory;  // lines typed, oldest first
    int historyPos = -1;                      // -1: not browsing the history
    bool consoleScrollToEnd = false;
    bool consoleRefocus = false;

    std::string logCategory = "debugui";
};

namespace debugui {

inline constexpr char kLayoutFile[] = "debugui_layout.ini";
inline constexpr std::size_t kConsoleLines = 1000;

// Registers Variables, Console, Log, Threads and Draw2D on ui. state must outlive the registration.
void registerBuiltinPanels(IDebugUI& ui, BuiltinPanels_t& state);

}  // namespace debugui

// DebugUI001: one ImGui context per process, input through imgui_impl_sdl3, drawing through IDraw2D.
class DEBUGUI_API CDebugUI final : public IDebugUI {
public:
    CDebugUI() = default;
    CDebugUI(const CDebugUI&) = delete;
    CDebugUI& operator=(const CDebugUI&) = delete;
    ~CDebugUI() override;

    [[nodiscard]] bool initialize(const DebugUIDesc_t& desc) override;
    void shutdown() override;
    [[nodiscard]] const std::string& lastError() const override { return m_error; }

    void beginFrame(float dt) override;
    void endFrame() override;

    void setVisible(bool visible) override { m_visible = visible; }
    [[nodiscard]] bool visible() const override { return m_visible; }
    [[nodiscard]] bool wantsMouse() const override;
    [[nodiscard]] bool wantsKeyboard() const override;

    [[nodiscard]] void* context() const override;
    void allocatorFunctions(void** alloc, void** free, void** user) const override;

    bool registerPanel(std::string_view name, DebugPanelFn draw, void* user) override;
    void unregisterPanel(std::string_view name) override;
    void setPanelShown(std::string_view name, bool shown) override;
    [[nodiscard]] bool panelShown(std::string_view name) const override;

    bool saveLayout() override;
    bool loadLayout() override;

    // Called by the platform's event hook and by the ImGui settings handler (static functions in debug_ui.cpp).
    void processEvent(const void* event);
    void readPanelLine(const char* line);
    [[nodiscard]] std::string writePanelLines() const;

private:
    struct Panel_t {
        std::string name;
        DebugPanelFn draw = nullptr;
        void* user = nullptr;
        bool shown = false;
    };

    [[nodiscard]] bool fail(std::string error);
    [[nodiscard]] bool active() const;  // initialized, debugui_enable on and visible
    void applyScale();
    void drawMenuBar();
    void drawPanels();
    // false: a texture could not be created, so the frame is not drawn.
    [[nodiscard]] bool updateTextures(ImDrawData& drawData);
    [[nodiscard]] bool updateTexture(ImTextureData& texture);
    void destroyTextures();
    void submit(const ImDrawData& drawData);
    void saveLayoutInBackground();

    DebugUIDesc_t m_desc;
    std::string m_error;
    ImGuiContext* m_context = nullptr;
    bool m_visible = false;
    bool m_wasActive = false;
    float m_appliedScale = 0.0f;
    JobId_t m_saveJob = 0;  // the layout being written in the background

    std::vector<Panel_t> m_panels;
    std::map<std::string, bool, std::less<>> m_savedShown;  // show flags read from the layout, by panel name
    BuiltinPanels_t m_builtin;

    // The frame's list, reused every frame.
    std::vector<Draw2DVertex_t> m_vertices;
    std::vector<uint32_t> m_indices;
    std::vector<Draw2DCommand_t> m_commands;
};

}  // namespace zigzag
