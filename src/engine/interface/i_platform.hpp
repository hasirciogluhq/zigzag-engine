#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace zigzag {

// platform.dll interface (SDL3): the window, displays, the event pump, every input device, clipboard, dialogs and
// system information. It is the single access point to SDL on this side; the same calls work on Windows, macOS,
// Linux, Android and iOS. Where a platform has no such thing (window position on a phone, sensors on a desktop) the
// call does nothing or returns an empty value; it never fails the program.
//
// Units: "points" are window coordinates, "pixels" are drawable coordinates (pixels = points * pixelDensity()).
// Mouse and touch positions, drawableSize() and safeArea() are in pixels. Call everything from the main thread.

// ---------------------------------------------------------------------------
// Window and displays
// ---------------------------------------------------------------------------
enum class EWindowMode : uint8_t {
    kWindowed,
    kBorderless,  // whole screen at the desktop resolution (no mode switch)
    kFullscreen,  // exclusive fullscreen with its own display mode
};

struct WindowDesc_t {
    const char* title = "zigzag";
    // Size in points. Ignored on phones and tablets: the window is always the whole screen there.
    int width = 1280;
    int height = 720;
    EWindowMode mode = EWindowMode::kWindowed;
    int display = 0;  // index into displays(); the window opens centered on it
    bool resizable = false;
    bool decorated = true;         // title bar and borders
    bool highPixelDensity = true;  // retina / high-DPI drawable
    bool hidden = false;           // create without showing; call showWindow() later
    bool maximized = false;
    bool alwaysOnTop = false;
    glm::ivec2 minimumSize{0};  // points; 0 = no limit
};

struct DisplayMode_t {
    int width = 0;  // pixels
    int height = 0;
    float refreshRate = 0.0f;  // Hz, 0 = unknown
    float pixelDensity = 1.0f;
};

enum class EOrientation : uint8_t { kUnknown, kLandscape, kLandscapeFlipped, kPortrait, kPortraitFlipped };

struct Rect_t {
    glm::ivec2 position{0};
    glm::ivec2 size{0};
};

struct DisplayInfo_t {
    std::string name;
    Rect_t bounds;        // in points, in the desktop's coordinate space
    Rect_t usableBounds;  // without the task bar / dock / menu bar
    float contentScale = 1.0f;  // the user's UI scale (1 = 100%)
    DisplayMode_t desktopMode;
    EOrientation orientation = EOrientation::kUnknown;
    bool primary = false;
};

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------
enum class ECursor : uint8_t { kArrow, kText, kWait, kCrosshair, kHand, kMove, kNotAllowed, kResizeHorizontal, kResizeVertical, kResizeDiagonalDown, kResizeDiagonalUp };

using GamepadId_t = uint32_t;  // 0 is invalid

// Buttons by position (kSouth = A on Xbox, Cross on PlayStation, B on Nintendo).
enum class EGamepadButton : uint8_t {
    kSouth, kEast, kWest, kNorth, kBack, kGuide, kStart, kLeftStick, kRightStick,
    kLeftShoulder, kRightShoulder, kDpadUp, kDpadDown, kDpadLeft, kDpadRight,
};

// Sticks are -1..1 (x: right is positive, y: down is positive); triggers are 0..1.
enum class EGamepadAxis : uint8_t { kLeftX, kLeftY, kRightX, kRightY, kLeftTrigger, kRightTrigger };

struct TouchPoint_t {
    uint64_t finger = 0;
    glm::vec2 position{0.0f};  // pixels, top-left origin
    float pressure = 0.0f;     // 0..1
};

enum class ETouchPhase : uint8_t { kDown, kMove, kUp, kCancel };

struct TouchEvent_t {
    ETouchPhase phase = ETouchPhase::kDown;
    TouchPoint_t point;
    glm::vec2 delta{0.0f};  // pixels since the last event of this finger
};

// ---------------------------------------------------------------------------
// System
// ---------------------------------------------------------------------------
enum class EPlatform : uint8_t { kUnknown, kWindows, kMacOS, kLinux, kAndroid, kIOS };
enum class ESystemTheme : uint8_t { kUnknown, kLight, kDark };
enum class EPowerState : uint8_t { kUnknown, kOnBattery, kNoBattery, kCharging, kCharged };
enum class EMessageBox : uint8_t { kInfo, kWarning, kError };
enum class EFileDialog : uint8_t { kOpenFile, kOpenFiles, kSaveFile, kOpenFolder };

struct PowerInfo_t {
    EPowerState state = EPowerState::kUnknown;
    int percent = -1;      // battery level 0..100, -1 = unknown
    int secondsLeft = -1;  // -1 = unknown
};

// Moments the operating system gives no time to wait for the next frame (phones): the hook is called right away,
// possibly in the middle of the frame. Save state in kEnteringBackground / kTerminating; free caches in kLowMemory.
enum class EAppEvent : uint8_t { kEnteringBackground, kEnteredForeground, kLowMemory, kTerminating };
using PlatformLifecycleFn = void (*)(EAppEvent event, void* user);

// event: const SDL_Event* (void* because the interface does not depend on SDL).
using PlatformEventFn = void (*)(const void* event, void* user);

// What happened during one pollEvents().
struct PlatformEvents_t {
    bool quit = false;  // the window was closed or the system asked the app to end

    // Window
    bool resized = false;         // drawableSize() changed
    bool focusGained = false;
    bool focusLost = false;
    bool minimized = false;
    bool restored = false;
    bool displayChanged = false;  // moved to another display, or its scale / orientation changed

    // App (phones; also desktop where the system reports it)
    bool enteredBackground = false;
    bool enteredForeground = false;
    bool lowMemory = false;
    bool themeChanged = false;
    bool gamepadsChanged = false;  // one was plugged in or removed

    // Mouse
    float mouseDeltaX = 0.0f;  // relative motion as the device reports it (not scaled by pixelDensity)
    float mouseDeltaY = 0.0f;
    glm::vec2 wheel{0.0f};     // y: away from the user is positive

    std::string text;                       // UTF-8 typed while text input is active
    std::vector<TouchEvent_t> touches;
    std::vector<std::string> droppedFiles;  // files dragged onto the window
    // Answer of showFileDialog(): dialogClosed is set in the frame the user finishes; dialogFiles is empty if cancelled.
    bool dialogClosed = false;
    std::vector<std::string> dialogFiles;
};

class IPlatform {
public:
    virtual ~IPlatform() = default;

    // --- lifecycle ---
    // Starts SDL (video, gamepads, sensors). createWindow() calls it when needed; call it yourself to ask about
    // displays or the system before a window exists.
    [[nodiscard]] virtual bool initialize() = 0;
    virtual void shutdown() = 0;

    // --- window (one main window) ---
    [[nodiscard]] virtual bool createWindow(const WindowDesc_t& desc) = 0;
    virtual void destroyWindow() = 0;
    [[nodiscard]] virtual bool hasWindow() const = 0;
    // SDL_Window*, for graphics.dll (GraphicsDesc_t::window) and the debug UI.
    [[nodiscard]] virtual void* nativeWindow() const = 0;

    [[nodiscard]] virtual glm::ivec2 windowSize() const = 0;    // points
    [[nodiscard]] virtual glm::ivec2 drawableSize() const = 0;  // pixels
    // Draw pixels per window point (retina = 2). UI size and mouse position are scaled accordingly.
    [[nodiscard]] virtual float pixelDensity() const = 0;
    // pixelDensity * the display's UI scale: how much bigger UI should be drawn than its "100%" design size.
    [[nodiscard]] virtual float displayScale() const = 0;
    // The part of the drawable not covered by a notch, rounded corners or system bars (pixels).
    [[nodiscard]] virtual Rect_t safeArea() const = 0;
    virtual void setWindowSize(glm::ivec2 size) = 0;
    virtual void setMinimumSize(glm::ivec2 size) = 0;
    [[nodiscard]] virtual glm::ivec2 windowPosition() const = 0;
    virtual void setWindowPosition(glm::ivec2 position) = 0;

    [[nodiscard]] virtual EWindowMode windowMode() const = 0;
    // kFullscreen uses `mode` (one of displayModes()), or the nearest one to the desktop mode when it is empty.
    virtual bool setWindowMode(EWindowMode mode, const std::optional<DisplayMode_t>& displayMode = std::nullopt) = 0;
    virtual void setResizable(bool resizable) = 0;
    virtual void setDecorated(bool decorated) = 0;
    virtual void setAlwaysOnTop(bool onTop) = 0;
    virtual void setOpacity(float opacity) = 0;  // 0..1
    virtual void setTitle(const char* title) = 0;
    // RGBA8 pixels, rows tightly packed (width * 4 bytes).
    virtual void setIcon(int width, int height, std::span<const std::byte> rgba) = 0;

    virtual void showWindow() = 0;
    virtual void hideWindow() = 0;
    virtual void minimizeWindow() = 0;
    virtual void maximizeWindow() = 0;
    virtual void restoreWindow() = 0;
    virtual void raiseWindow() = 0;   // bring to front and focus
    virtual void flashWindow() = 0;   // ask for attention until focused
    [[nodiscard]] virtual bool windowFocused() const = 0;
    [[nodiscard]] virtual bool windowMinimized() const = 0;
    [[nodiscard]] virtual bool windowVisible() const = 0;

    // --- displays ---
    [[nodiscard]] virtual std::vector<DisplayInfo_t> displays() const = 0;
    // Exclusive fullscreen modes of a display, best first.
    [[nodiscard]] virtual std::vector<DisplayMode_t> displayModes(int display) const = 0;
    // Index (into displays()) of the display the window is on.
    [[nodiscard]] virtual int windowDisplay() const = 0;
    // Phones: which ways the screen may turn. Call before createWindow().
    virtual void setAllowedOrientations(bool landscape, bool portrait) = 0;

    // --- events ---
    [[nodiscard]] virtual PlatformEvents_t pollEvents() = 0;
    // Called for every SDL_Event inside pollEvents() (event: const SDL_Event*). Feeds the Dear ImGui SDL3 backend.
    virtual void setEventHook(PlatformEventFn hook, void* user) = 0;
    virtual void setLifecycleHook(PlatformLifecycleFn hook, void* user) = 0;

    // --- keys and buttons by name (for a rebindable input system) ---
    // Keyboard: SDL key names ("W", "Space", "Left Shift", "`", "F1").
    // Mouse: "Mouse1" (left), "Mouse2" (right), "Mouse3" (middle), "Mouse4", "Mouse5".
    // First gamepad: "Gamepad " + SDL button name ("Gamepad a", "Gamepad leftshoulder", "Gamepad dpup", "Gamepad start").
    [[nodiscard]] virtual bool keyDownByName(const char* keyName) const = 0;
    // Newly pressed / released during the last pollEvents()? (key repeat is not counted)
    [[nodiscard]] virtual bool keyPressedByName(const char* keyName) const = 0;
    [[nodiscard]] virtual bool keyReleasedByName(const char* keyName) const = 0;

    // --- text input (also opens the on-screen keyboard on phones) ---
    virtual void startTextInput() = 0;
    virtual void stopTextInput() = 0;
    [[nodiscard]] virtual bool textInputActive() const = 0;
    [[nodiscard]] virtual bool screenKeyboardShown() const = 0;

    // --- mouse ---
    [[nodiscard]] virtual glm::vec2 mousePosition() const = 0;  // pixels, top-left origin
    virtual void warpMouse(glm::vec2 position) = 0;
    // Relative mode: the cursor is hidden and locked, only mouseDelta is reported (first-person camera).
    virtual void setRelativeMouse(bool enabled) = 0;
    [[nodiscard]] virtual bool relativeMouse() const = 0;
    virtual void setMouseGrab(bool grabbed) = 0;  // keep the cursor inside the window
    virtual void setCursorVisible(bool visible) = 0;
    virtual void setCursor(ECursor cursor) = 0;

    // --- gamepads ---
    [[nodiscard]] virtual std::vector<GamepadId_t> gamepads() const = 0;
    [[nodiscard]] virtual std::string gamepadName(GamepadId_t gamepad) const = 0;
    [[nodiscard]] virtual bool gamepadButton(GamepadId_t gamepad, EGamepadButton button) const = 0;
    [[nodiscard]] virtual float gamepadAxis(GamepadId_t gamepad, EGamepadAxis axis) const = 0;
    // Strengths 0..1 (low = heavy motor, high = light motor). False if the gamepad cannot rumble.
    virtual bool rumbleGamepad(GamepadId_t gamepad, float low, float high, float seconds) = 0;

    // --- touch and sensors ---
    [[nodiscard]] virtual std::vector<TouchPoint_t> touches() const = 0;  // fingers on the screen right now
    // Device sensors (phones, some gamepads' host devices). Empty if there is none.
    [[nodiscard]] virtual std::optional<glm::vec3> accelerometer() const = 0;  // m/s^2, includes gravity
    [[nodiscard]] virtual std::optional<glm::vec3> gyroscope() const = 0;      // rad/s

    // --- clipboard ---
    [[nodiscard]] virtual std::string clipboardText() const = 0;
    virtual bool setClipboardText(const char* text) = 0;

    // --- system ---
    [[nodiscard]] virtual EPlatform platform() const = 0;
    [[nodiscard]] virtual const char* platformName() const = 0;  // "Windows", "macOS", "Linux", "Android", "iOS"
    [[nodiscard]] virtual bool isMobile() const = 0;             // Android or iOS
    [[nodiscard]] virtual bool isTablet() const = 0;
    [[nodiscard]] virtual ESystemTheme systemTheme() const = 0;
    // The user's languages, most preferred first: "tr-TR", "en-US", or just "en".
    [[nodiscard]] virtual std::vector<std::string> preferredLocales() const = 0;
    [[nodiscard]] virtual PowerInfo_t powerInfo() const = 0;
    [[nodiscard]] virtual int cpuCount() const = 0;
    [[nodiscard]] virtual int systemRamMb() const = 0;
    // Folder of the application (read-only data next to the executable / inside the bundle). Ends with a separator.
    [[nodiscard]] virtual std::string basePath() const = 0;
    // Per-user writable folder for saves and settings; created if missing. Empty on failure.
    [[nodiscard]] virtual std::string prefPath(const char* organization, const char* application) const = 0;
    // Time since initialize(), nanoseconds (monotonic).
    [[nodiscard]] virtual uint64_t ticksNs() const = 0;
    // false: the screen stays on while the app runs (games usually want this).
    virtual void setScreenSaverEnabled(bool enabled) = 0;
    virtual bool openUrl(const char* url) = 0;

    // --- dialogs ---
    // Blocks until the user closes it.
    virtual void showMessageBox(EMessageBox kind, const char* title, const char* text) = 0;
    // Does not block: the answer arrives in a later pollEvents() (dialogClosed / dialogFiles).
    // filterName / filterPattern: e.g. "Images", "png;jpg". Empty pattern = all files. Ignored for kOpenFolder.
    virtual void showFileDialog(EFileDialog kind, const char* filterName, const char* filterPattern) = 0;
};

inline constexpr char kPlatformInterface[] = "Platform001";

}  // namespace zigzag
