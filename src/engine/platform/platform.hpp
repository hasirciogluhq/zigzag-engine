#pragma once

#include "engine/interface/i_platform.hpp"

#include <array>
#include <bitset>
#include <mutex>
#include <unordered_map>

struct SDL_Window;
struct SDL_Gamepad;
struct SDL_Sensor;
struct SDL_Cursor;
union SDL_Event;

namespace zigzag {

// Platform001 on SDL3. All SDL access on the window/input side lives in this module.
// One class, four files: platform_window.cpp (lifecycle, window, displays), platform_events.cpp (the event pump),
// platform_input.cpp (keyboard, mouse, gamepads, touch, sensors), platform_system.cpp (clipboard, system, dialogs).
class CPlatform final : public IPlatform {
public:
    CPlatform() = default;
    CPlatform(const CPlatform&) = delete;
    CPlatform& operator=(const CPlatform&) = delete;
    ~CPlatform() override;

    [[nodiscard]] bool initialize() override;
    void shutdown() override;

    [[nodiscard]] bool createWindow(const WindowDesc_t& desc) override;
    void destroyWindow() override;
    [[nodiscard]] bool hasWindow() const override;
    [[nodiscard]] void* nativeWindow() const override;

    [[nodiscard]] glm::ivec2 windowSize() const override;
    [[nodiscard]] glm::ivec2 drawableSize() const override;
    [[nodiscard]] float pixelDensity() const override;
    [[nodiscard]] float displayScale() const override;
    [[nodiscard]] Rect_t safeArea() const override;
    void setWindowSize(glm::ivec2 size) override;
    void setMinimumSize(glm::ivec2 size) override;
    [[nodiscard]] glm::ivec2 windowPosition() const override;
    void setWindowPosition(glm::ivec2 position) override;

    [[nodiscard]] EWindowMode windowMode() const override;
    bool setWindowMode(EWindowMode mode, const std::optional<DisplayMode_t>& displayMode) override;
    void setResizable(bool resizable) override;
    void setDecorated(bool decorated) override;
    void setAlwaysOnTop(bool onTop) override;
    void setOpacity(float opacity) override;
    void setTitle(const char* title) override;
    void setIcon(int width, int height, std::span<const std::byte> rgba) override;

    void showWindow() override;
    void hideWindow() override;
    void minimizeWindow() override;
    void maximizeWindow() override;
    void restoreWindow() override;
    void raiseWindow() override;
    void flashWindow() override;
    [[nodiscard]] bool windowFocused() const override;
    [[nodiscard]] bool windowMinimized() const override;
    [[nodiscard]] bool windowVisible() const override;

    [[nodiscard]] std::vector<DisplayInfo_t> displays() const override;
    [[nodiscard]] std::vector<DisplayMode_t> displayModes(int display) const override;
    [[nodiscard]] int windowDisplay() const override;
    void setAllowedOrientations(bool landscape, bool portrait) override;

    [[nodiscard]] PlatformEvents_t pollEvents() override;
    void setEventHook(PlatformEventFn hook, void* user) override;
    void setLifecycleHook(PlatformLifecycleFn hook, void* user) override;

    [[nodiscard]] bool keyDownByName(const char* keyName) const override;
    [[nodiscard]] bool keyPressedByName(const char* keyName) const override;
    [[nodiscard]] bool keyReleasedByName(const char* keyName) const override;

    void startTextInput() override;
    void stopTextInput() override;
    [[nodiscard]] bool textInputActive() const override;
    [[nodiscard]] bool screenKeyboardShown() const override;

    [[nodiscard]] glm::vec2 mousePosition() const override;
    void warpMouse(glm::vec2 position) override;
    void setRelativeMouse(bool enabled) override;
    [[nodiscard]] bool relativeMouse() const override;
    void setMouseGrab(bool grabbed) override;
    void setCursorVisible(bool visible) override;
    void setCursor(ECursor cursor) override;

    [[nodiscard]] std::vector<GamepadId_t> gamepads() const override;
    [[nodiscard]] std::string gamepadName(GamepadId_t gamepad) const override;
    [[nodiscard]] bool gamepadButton(GamepadId_t gamepad, EGamepadButton button) const override;
    [[nodiscard]] float gamepadAxis(GamepadId_t gamepad, EGamepadAxis axis) const override;
    bool rumbleGamepad(GamepadId_t gamepad, float low, float high, float seconds) override;

    [[nodiscard]] std::vector<TouchPoint_t> touches() const override;
    [[nodiscard]] std::optional<glm::vec3> accelerometer() const override;
    [[nodiscard]] std::optional<glm::vec3> gyroscope() const override;

    [[nodiscard]] std::string clipboardText() const override;
    bool setClipboardText(const char* text) override;

    [[nodiscard]] EPlatform platform() const override;
    [[nodiscard]] const char* platformName() const override;
    [[nodiscard]] bool isMobile() const override;
    [[nodiscard]] bool isTablet() const override;
    [[nodiscard]] ESystemTheme systemTheme() const override;
    [[nodiscard]] std::vector<std::string> preferredLocales() const override;
    [[nodiscard]] PowerInfo_t powerInfo() const override;
    [[nodiscard]] int cpuCount() const override;
    [[nodiscard]] int systemRamMb() const override;
    [[nodiscard]] std::string basePath() const override;
    [[nodiscard]] std::string prefPath(const char* organization, const char* application) const override;
    [[nodiscard]] uint64_t ticksNs() const override;
    void setScreenSaverEnabled(bool enabled) override;
    bool openUrl(const char* url) override;

    void showMessageBox(EMessageBox kind, const char* title, const char* text) override;
    void showFileDialog(EFileDialog kind, const char* filterName, const char* filterPattern) override;

    // SDL callbacks (they arrive as plain function pointers and forward here).
    void onLifecycleEvent(const SDL_Event& event);
    void onDialogResult(const char* const* files);

private:
    void handleEvent(const SDL_Event& event, PlatformEvents_t& events);
    void openGamepad(GamepadId_t id);
    void closeGamepads();
    void openSensors();
    void closeSensors();
    [[nodiscard]] SDL_Gamepad* firstGamepad() const;
    [[nodiscard]] glm::vec2 fingerPosition(float x, float y) const;

    bool m_initialized = false;
    SDL_Window* m_window = nullptr;

    // Edges seen during the last pollEvents(): keys by scancode, mouse buttons by SDL button number (1..5),
    // buttons of the first gamepad by SDL_GamepadButton.
    std::bitset<512> m_keysPressed;
    std::bitset<512> m_keysReleased;
    std::bitset<8> m_mousePressed;
    std::bitset<8> m_mouseReleased;
    std::bitset<32> m_padPressed;
    std::bitset<32> m_padReleased;

    std::unordered_map<GamepadId_t, SDL_Gamepad*> m_gamepads;
    std::vector<GamepadId_t> m_gamepadOrder;  // in the order they were plugged in; the first one answers "Gamepad ..." names
    std::vector<TouchPoint_t> m_touches;
    SDL_Sensor* m_accelerometer = nullptr;
    SDL_Sensor* m_gyroscope = nullptr;
    std::array<SDL_Cursor*, 11> m_cursors{};  // created on first use, one per ECursor

    PlatformEventFn m_hook = nullptr;
    void* m_hookUser = nullptr;
    PlatformLifecycleFn m_lifecycleHook = nullptr;
    void* m_lifecycleUser = nullptr;

    // The file dialog answers from another thread on some systems.
    std::mutex m_dialogMutex;
    bool m_dialogClosed = false;
    std::vector<std::string> m_dialogFiles;
};

}  // namespace zigzag
