#include "engine/platform/platform.hpp"

#include <SDL3/SDL.h>

#include "engine/interface/i_log.hpp"

#include <algorithm>
#include <string_view>

namespace zigzag {
namespace {

// EGamepadButton / EGamepadAxis are declared in SDL's order, so the cast below is the whole mapping.
static_assert(static_cast<int>(EGamepadButton::kSouth) == SDL_GAMEPAD_BUTTON_SOUTH);
static_assert(static_cast<int>(EGamepadButton::kStart) == SDL_GAMEPAD_BUTTON_START);
static_assert(static_cast<int>(EGamepadButton::kDpadRight) == SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
static_assert(static_cast<int>(EGamepadAxis::kLeftX) == SDL_GAMEPAD_AXIS_LEFTX);
static_assert(static_cast<int>(EGamepadAxis::kRightTrigger) == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);

constexpr std::string_view kGamepadPrefix = "Gamepad ";

// "Mouse1".."Mouse5" -> SDL button number, 0 if it is not a mouse name.
int mouseButtonFromName(std::string_view name) {
    if (name == "Mouse1") return SDL_BUTTON_LEFT;
    if (name == "Mouse2") return SDL_BUTTON_RIGHT;
    if (name == "Mouse3") return SDL_BUTTON_MIDDLE;
    if (name == "Mouse4") return SDL_BUTTON_X1;
    if (name == "Mouse5") return SDL_BUTTON_X2;
    return 0;
}

// "Gamepad a" -> SDL_GAMEPAD_BUTTON_SOUTH; SDL_GAMEPAD_BUTTON_INVALID if it is not a gamepad name.
SDL_GamepadButton gamepadButtonFromName(std::string_view name) {
    if (!name.starts_with(kGamepadPrefix)) {
        return SDL_GAMEPAD_BUTTON_INVALID;
    }
    return SDL_GetGamepadButtonFromString(std::string{name.substr(kGamepadPrefix.size())}.c_str());
}

SDL_SystemCursor toSystemCursor(ECursor cursor) {
    switch (cursor) {
        case ECursor::kArrow: return SDL_SYSTEM_CURSOR_DEFAULT;
        case ECursor::kText: return SDL_SYSTEM_CURSOR_TEXT;
        case ECursor::kWait: return SDL_SYSTEM_CURSOR_WAIT;
        case ECursor::kCrosshair: return SDL_SYSTEM_CURSOR_CROSSHAIR;
        case ECursor::kHand: return SDL_SYSTEM_CURSOR_POINTER;
        case ECursor::kMove: return SDL_SYSTEM_CURSOR_MOVE;
        case ECursor::kNotAllowed: return SDL_SYSTEM_CURSOR_NOT_ALLOWED;
        case ECursor::kResizeHorizontal: return SDL_SYSTEM_CURSOR_EW_RESIZE;
        case ECursor::kResizeVertical: return SDL_SYSTEM_CURSOR_NS_RESIZE;
        case ECursor::kResizeDiagonalDown: return SDL_SYSTEM_CURSOR_NWSE_RESIZE;
        case ECursor::kResizeDiagonalUp: return SDL_SYSTEM_CURSOR_NESW_RESIZE;
    }
    return SDL_SYSTEM_CURSOR_DEFAULT;
}

std::optional<glm::vec3> readSensor(SDL_Sensor* sensor) {
    glm::vec3 value{0.0f};
    if (sensor == nullptr || !SDL_GetSensorData(sensor, &value.x, 3)) {
        return std::nullopt;
    }
    return value;
}

}  // namespace

// --- keys and buttons by name ---

bool CPlatform::keyDownByName(const char* keyName) const {
    if (const int button = mouseButtonFromName(keyName); button != 0) {
        return (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_MASK(button)) != 0;
    }
    if (const SDL_GamepadButton button = gamepadButtonFromName(keyName); button != SDL_GAMEPAD_BUTTON_INVALID) {
        SDL_Gamepad* gamepad = firstGamepad();
        return gamepad != nullptr && SDL_GetGamepadButton(gamepad, button);
    }
    const SDL_Scancode scancode = SDL_GetScancodeFromName(keyName);
    return m_initialized && scancode != SDL_SCANCODE_UNKNOWN && SDL_GetKeyboardState(nullptr)[scancode];
}

bool CPlatform::keyPressedByName(const char* keyName) const {
    if (const int button = mouseButtonFromName(keyName); button != 0) {
        return m_mousePressed.test(static_cast<size_t>(button));
    }
    if (const SDL_GamepadButton button = gamepadButtonFromName(keyName); button != SDL_GAMEPAD_BUTTON_INVALID) {
        return m_padPressed.test(static_cast<size_t>(button));
    }
    const SDL_Scancode scancode = SDL_GetScancodeFromName(keyName);
    return scancode != SDL_SCANCODE_UNKNOWN && m_keysPressed.test(scancode);
}

bool CPlatform::keyReleasedByName(const char* keyName) const {
    if (const int button = mouseButtonFromName(keyName); button != 0) {
        return m_mouseReleased.test(static_cast<size_t>(button));
    }
    if (const SDL_GamepadButton button = gamepadButtonFromName(keyName); button != SDL_GAMEPAD_BUTTON_INVALID) {
        return m_padReleased.test(static_cast<size_t>(button));
    }
    const SDL_Scancode scancode = SDL_GetScancodeFromName(keyName);
    return scancode != SDL_SCANCODE_UNKNOWN && m_keysReleased.test(scancode);
}

// --- text input ---

void CPlatform::startTextInput() {
    if (m_window != nullptr) SDL_StartTextInput(m_window);
}

void CPlatform::stopTextInput() {
    if (m_window != nullptr) SDL_StopTextInput(m_window);
}

bool CPlatform::textInputActive() const {
    return m_window != nullptr && SDL_TextInputActive(m_window);
}

bool CPlatform::screenKeyboardShown() const {
    return m_window != nullptr && SDL_ScreenKeyboardShown(m_window);
}

// --- mouse ---

glm::vec2 CPlatform::mousePosition() const {
    glm::vec2 position{0.0f};
    SDL_GetMouseState(&position.x, &position.y);
    return position * pixelDensity();
}

void CPlatform::warpMouse(glm::vec2 position) {
    if (m_window != nullptr) {
        const glm::vec2 points = position / pixelDensity();
        SDL_WarpMouseInWindow(m_window, points.x, points.y);
    }
}

void CPlatform::setRelativeMouse(bool enabled) {
    if (m_window != nullptr) {
        SDL_SetWindowRelativeMouseMode(m_window, enabled);
    }
}

bool CPlatform::relativeMouse() const {
    return m_window != nullptr && SDL_GetWindowRelativeMouseMode(m_window);
}

void CPlatform::setMouseGrab(bool grabbed) {
    if (m_window != nullptr) {
        SDL_SetWindowMouseGrab(m_window, grabbed);
    }
}

void CPlatform::setCursorVisible(bool visible) {
    if (!m_initialized) {
        return;
    }
    if (visible) {
        SDL_ShowCursor();
    } else {
        SDL_HideCursor();
    }
}

void CPlatform::setCursor(ECursor cursor) {
    if (!m_initialized) {
        return;
    }
    SDL_Cursor*& slot = m_cursors[static_cast<size_t>(cursor)];
    if (slot == nullptr) {
        slot = SDL_CreateSystemCursor(toSystemCursor(cursor));
    }
    if (slot != nullptr) {
        SDL_SetCursor(slot);
    }
}

// --- gamepads ---

void CPlatform::openGamepad(GamepadId_t id) {
    if (m_gamepads.contains(id)) {
        return;
    }
    SDL_Gamepad* gamepad = SDL_OpenGamepad(id);
    if (gamepad == nullptr) {
        ZIGZAG_LOG_WARN("platform", "gamepad {} could not be opened: {}", id, SDL_GetError());
        return;
    }
    m_gamepads.emplace(id, gamepad);
    m_gamepadOrder.push_back(id);
    ZIGZAG_LOG_INFO("platform", "gamepad connected: {}", gamepadName(id));
}

void CPlatform::closeGamepads() {
    for (const auto& [id, gamepad] : m_gamepads) {
        SDL_CloseGamepad(gamepad);
    }
    m_gamepads.clear();
    m_gamepadOrder.clear();
}

SDL_Gamepad* CPlatform::firstGamepad() const {
    return m_gamepadOrder.empty() ? nullptr : m_gamepads.at(m_gamepadOrder.front());
}

std::vector<GamepadId_t> CPlatform::gamepads() const {
    return m_gamepadOrder;
}

std::string CPlatform::gamepadName(GamepadId_t gamepad) const {
    const auto found = m_gamepads.find(gamepad);
    const char* name = found != m_gamepads.end() ? SDL_GetGamepadName(found->second) : nullptr;
    return name != nullptr ? name : "";
}

bool CPlatform::gamepadButton(GamepadId_t gamepad, EGamepadButton button) const {
    const auto found = m_gamepads.find(gamepad);
    return found != m_gamepads.end() && SDL_GetGamepadButton(found->second, static_cast<SDL_GamepadButton>(button));
}

float CPlatform::gamepadAxis(GamepadId_t gamepad, EGamepadAxis axis) const {
    const auto found = m_gamepads.find(gamepad);
    if (found == m_gamepads.end()) {
        return 0.0f;
    }
    const float value = static_cast<float>(SDL_GetGamepadAxis(found->second, static_cast<SDL_GamepadAxis>(axis)));
    return std::clamp(value / static_cast<float>(SDL_JOYSTICK_AXIS_MAX), -1.0f, 1.0f);
}

bool CPlatform::rumbleGamepad(GamepadId_t gamepad, float low, float high, float seconds) {
    const auto found = m_gamepads.find(gamepad);
    if (found == m_gamepads.end()) {
        return false;
    }
    const auto strength = [](float value) { return static_cast<Uint16>(std::clamp(value, 0.0f, 1.0f) * 65535.0f); };
    return SDL_RumbleGamepad(found->second, strength(low), strength(high), static_cast<Uint32>(std::max(seconds, 0.0f) * 1000.0f));
}

// --- touch and sensors ---

std::vector<TouchPoint_t> CPlatform::touches() const {
    return m_touches;
}

// SDL reports fingers as 0..1 of the window; everything else here is in pixels.
glm::vec2 CPlatform::fingerPosition(float x, float y) const {
    return glm::vec2{x, y} * glm::vec2{drawableSize()};
}

void CPlatform::openSensors() {
    int count = 0;
    SDL_SensorID* ids = SDL_GetSensors(&count);
    for (int i = 0; ids != nullptr && i < count; ++i) {
        const SDL_SensorType type = SDL_GetSensorTypeForID(ids[i]);
        if (type == SDL_SENSOR_ACCEL && m_accelerometer == nullptr) {
            m_accelerometer = SDL_OpenSensor(ids[i]);
        } else if (type == SDL_SENSOR_GYRO && m_gyroscope == nullptr) {
            m_gyroscope = SDL_OpenSensor(ids[i]);
        }
    }
    SDL_free(ids);
}

void CPlatform::closeSensors() {
    if (m_accelerometer != nullptr) SDL_CloseSensor(m_accelerometer);
    if (m_gyroscope != nullptr) SDL_CloseSensor(m_gyroscope);
    m_accelerometer = nullptr;
    m_gyroscope = nullptr;
}

std::optional<glm::vec3> CPlatform::accelerometer() const {
    return readSensor(m_accelerometer);
}

std::optional<glm::vec3> CPlatform::gyroscope() const {
    return readSensor(m_gyroscope);
}

}  // namespace zigzag
