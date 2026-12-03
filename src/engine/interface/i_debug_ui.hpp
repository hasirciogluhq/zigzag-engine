#pragma once

#include <string>
#include <string_view>

namespace zigzag {

class IPlatform;
class IDraw2D;
class IVars;
class ILog;
class IThreads;

// debugui.dll interface: Dear ImGui adapted to the engine, for developer tools only (the player never sees it, and a
// shipped game may leave the module out). See docs/debugui.md.
//
// - Input: ImGui's official SDL3 backend, fed from IPlatform::setEventHook (debugui sets the hook in initialize()).
// - Drawing: through IDraw2D. endFrame() submits one list; the host calls IDraw2D::flush() as usual. The font atlas is
//   a draw2d texture; debugui never sees a GPU device.
// - Panels: windows listed in a menu bar, each with a show flag. Built in: Variables, Console, Log, Threads, Draw2D.
//   Other modules and games add theirs with registerPanel().
// - Layout: ImGui's window layout and the show flags are kept in "debugui_layout.ini" under files.dll's write root:
//   loaded by initialize(), saved by shutdown(), after ImGui reports a change, and by saveLayout().
//
// Frame flow (main thread): platform->pollEvents() -> beginFrame(dt) -> any ImGui::* calls -> endFrame() ->
// draw2d->flush(...).
//
// Code outside debugui.dll that calls ImGui directly links imgui itself and shares this module's context first:
//   ImGui::SetCurrentContext(static_cast<ImGuiContext*>(debugUI->context()));
//   debugUI->allocatorFunctions(&alloc, &free, &user);
//   ImGui::SetAllocatorFunctions(reinterpret_cast<ImGuiMemAllocFunc>(alloc), reinterpret_cast<ImGuiMemFreeFunc>(free), user);

// Draws the inside of a panel: called between ImGui::Begin(name) and ImGui::End() while the panel is shown.
using DebugPanelFn = void (*)(void* user);

struct DebugUIDesc_t {
    IPlatform* platform = nullptr;  // required, with a window
    IDraw2D* draw2d = nullptr;      // required
    IVars* vars = nullptr;          // debugui_enable / debugui_scale, the Variables and Console panels
    ILog* log = nullptr;            // the Log panel
    IThreads* threads = nullptr;    // the Threads panel
};

class IDebugUI {
public:
    virtual ~IDebugUI() = default;

    // Creates the ImGui context, starts the SDL3 input backend on the platform's window, sets the platform's event
    // hook, defines the variables and loads the layout. false: see lastError().
    [[nodiscard]] virtual bool initialize(const DebugUIDesc_t& desc) = 0;
    // Saves the layout, frees the draw2d textures, clears the event hook and destroys the context.
    virtual void shutdown() = 0;
    [[nodiscard]] virtual const std::string& lastError() const = 0;

    // dt: seconds since the last frame (<= 0: measured by the backend).
    virtual void beginFrame(float dt) = 0;
    // Draws the menu bar and the shown panels, then submits the frame's list to draw2d (only when visible and
    // debugui_enable is on).
    virtual void endFrame() = 0;

    // The runtime toggle (a key in the host). Starts hidden. Hidden or debugui_enable off: nothing is submitted and
    // wantsMouse / wantsKeyboard are false.
    virtual void setVisible(bool visible) = 0;
    [[nodiscard]] virtual bool visible() const = 0;

    // Does the debug UI use the mouse / keyboard right now? Then the game should ignore them.
    [[nodiscard]] virtual bool wantsMouse() const = 0;
    [[nodiscard]] virtual bool wantsKeyboard() const = 0;

    // ImGuiContext*, and the ImGui allocator (ImGuiMemAllocFunc, ImGuiMemFreeFunc, user data) as raw pointers so no
    // ImGui type crosses the interface.
    [[nodiscard]] virtual void* context() const = 0;
    virtual void allocatorFunctions(void** alloc, void** free, void** user) const = 0;

    // --- panels ---
    // name is the window title and the menu entry. false: the name is taken or draw is null.
    virtual bool registerPanel(std::string_view name, DebugPanelFn draw, void* user) = 0;
    virtual void unregisterPanel(std::string_view name) = 0;
    virtual void setPanelShown(std::string_view name, bool shown) = 0;
    [[nodiscard]] virtual bool panelShown(std::string_view name) const = 0;

    // --- layout ---
    // Writes / reads the layout file now (initialize and shutdown already do). false: no files.dll write root, or
    // the file could not be written / read.
    virtual bool saveLayout() = 0;
    virtual bool loadLayout() = 0;
};

inline constexpr char kDebugUIInterface[] = "DebugUI001";

}  // namespace zigzag
