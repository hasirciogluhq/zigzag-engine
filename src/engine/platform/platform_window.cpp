#include "engine/platform/platform.hpp"

#include <SDL3/SDL.h>

#include "engine/interface/i_log.hpp"

#include <algorithm>

namespace zigzag {
namespace {

// Phones need these the moment they happen (the app may be frozen before the next frame), so they do not wait in the queue.
bool lifecycleWatch(void* user, SDL_Event* event) {
    static_cast<CPlatform*>(user)->onLifecycleEvent(*event);
    return true;
}

DisplayMode_t toMode(const SDL_DisplayMode& mode) {
    return {.width = mode.w, .height = mode.h, .refreshRate = mode.refresh_rate, .pixelDensity = mode.pixel_density};
}

Rect_t toRect(const SDL_Rect& rect) {
    return {.position = {rect.x, rect.y}, .size = {rect.w, rect.h}};
}

EOrientation toOrientation(SDL_DisplayOrientation orientation) {
    switch (orientation) {
        case SDL_ORIENTATION_LANDSCAPE: return EOrientation::kLandscape;
        case SDL_ORIENTATION_LANDSCAPE_FLIPPED: return EOrientation::kLandscapeFlipped;
        case SDL_ORIENTATION_PORTRAIT: return EOrientation::kPortrait;
        case SDL_ORIENTATION_PORTRAIT_FLIPPED: return EOrientation::kPortraitFlipped;
        default: return EOrientation::kUnknown;
    }
}

// SDL's display ids in the order SDL lists them: index 0 is the primary display.
std::vector<SDL_DisplayID> displayIds() {
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    std::vector<SDL_DisplayID> result(ids, ids + (ids != nullptr ? count : 0));
    SDL_free(ids);
    return result;
}

SDL_DisplayID displayIdAt(int index) {
    const std::vector<SDL_DisplayID> ids = displayIds();
    return index >= 0 && index < static_cast<int>(ids.size()) ? ids[static_cast<size_t>(index)] : SDL_GetPrimaryDisplay();
}

}  // namespace

CPlatform::~CPlatform() {
    shutdown();
}

bool CPlatform::initialize() {
    if (m_initialized) {
        return true;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        ZIGZAG_LOG_ERROR("platform", "SDL_Init failed: {}", SDL_GetError());
        return false;
    }
    // Gamepads and sensors are optional: a machine without them is normal.
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        ZIGZAG_LOG_WARN("platform", "gamepads are not available: {}", SDL_GetError());
    }
    if (!SDL_InitSubSystem(SDL_INIT_SENSOR)) {
        ZIGZAG_LOG_DEBUG("platform", "sensors are not available: {}", SDL_GetError());
    }
    SDL_AddEventWatch(&lifecycleWatch, this);
    m_initialized = true;
    openSensors();
    ZIGZAG_LOG_INFO("platform", "SDL {}.{}.{} on {}", SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION, SDL_GetPlatform());
    return true;
}

void CPlatform::shutdown() {
    if (!m_initialized) {
        return;
    }
    destroyWindow();
    closeGamepads();
    closeSensors();
    for (SDL_Cursor*& cursor : m_cursors) {
        if (cursor != nullptr) {
            SDL_DestroyCursor(cursor);
            cursor = nullptr;
        }
    }
    SDL_RemoveEventWatch(&lifecycleWatch, this);
    SDL_Quit();
    m_initialized = false;
}

bool CPlatform::createWindow(const WindowDesc_t& desc) {
    if (m_window != nullptr) {
        return true;
    }
    if (!initialize()) {
        return false;
    }
    // Created hidden so it can be placed on its display before anyone sees it.
    SDL_WindowFlags flags = SDL_WINDOW_HIDDEN;
    if (desc.highPixelDensity) flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (desc.resizable || isMobile()) flags |= SDL_WINDOW_RESIZABLE;  // phones: the window follows screen rotation
    if (!desc.decorated) flags |= SDL_WINDOW_BORDERLESS;
    if (desc.alwaysOnTop) flags |= SDL_WINDOW_ALWAYS_ON_TOP;
    if (desc.maximized) flags |= SDL_WINDOW_MAXIMIZED;
    if (isMobile()) flags |= SDL_WINDOW_FULLSCREEN;

    // The position is part of the creation: a window made at the default place and moved afterwards shows up in the
    // corner for a moment on systems that move windows asynchronously (macOS).
    const SDL_PropertiesID properties = SDL_CreateProperties();
    SDL_SetStringProperty(properties, SDL_PROP_WINDOW_CREATE_TITLE_STRING, desc.title);
    SDL_SetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, desc.width);
    SDL_SetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, desc.height);
    SDL_SetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, static_cast<Sint64>(flags));
    if (!isMobile()) {
        const SDL_DisplayID display = displayIdAt(desc.display);
        SDL_SetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
        SDL_SetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    }
    m_window = SDL_CreateWindowWithProperties(properties);
    SDL_DestroyProperties(properties);
    if (m_window == nullptr) {
        ZIGZAG_LOG_ERROR("platform", "SDL_CreateWindow failed: {}", SDL_GetError());
        return false;
    }
    if (!isMobile()) {
        setMinimumSize(desc.minimumSize);
        if (desc.mode != EWindowMode::kWindowed) {
            setWindowMode(desc.mode, std::nullopt);
        }
    }
    if (!desc.hidden) {
        SDL_SyncWindow(m_window);  // size, place and mode are applied before the first pixel is seen
        SDL_ShowWindow(m_window);
    }
    return true;
}

void CPlatform::destroyWindow() {
    if (m_window != nullptr) {
        SDL_DestroyWindow(m_window);
        m_window = nullptr;
        m_touches.clear();
    }
}

bool CPlatform::hasWindow() const {
    return m_window != nullptr;
}

void* CPlatform::nativeWindow() const {
    return m_window;
}

glm::ivec2 CPlatform::windowSize() const {
    glm::ivec2 size{0};
    if (m_window != nullptr) {
        SDL_GetWindowSize(m_window, &size.x, &size.y);
    }
    return size;
}

glm::ivec2 CPlatform::drawableSize() const {
    glm::ivec2 size{0};
    if (m_window != nullptr) {
        SDL_GetWindowSizeInPixels(m_window, &size.x, &size.y);
    }
    return size;
}

float CPlatform::pixelDensity() const {
    const float density = m_window != nullptr ? SDL_GetWindowPixelDensity(m_window) : 0.0f;
    return density > 0.0f ? density : 1.0f;
}

float CPlatform::displayScale() const {
    const float scale = m_window != nullptr ? SDL_GetWindowDisplayScale(m_window) : 0.0f;
    return scale > 0.0f ? scale : 1.0f;
}

Rect_t CPlatform::safeArea() const {
    SDL_Rect area{};
    if (m_window == nullptr || !SDL_GetWindowSafeArea(m_window, &area)) {
        return {.position = {0, 0}, .size = drawableSize()};
    }
    const float density = pixelDensity();
    return {.position = glm::ivec2{glm::vec2{area.x, area.y} * density}, .size = glm::ivec2{glm::vec2{area.w, area.h} * density}};
}

void CPlatform::setWindowSize(glm::ivec2 size) {
    if (m_window != nullptr) {
        SDL_SetWindowSize(m_window, size.x, size.y);
        SDL_SyncWindow(m_window);
    }
}

void CPlatform::setMinimumSize(glm::ivec2 size) {
    if (m_window != nullptr) {
        SDL_SetWindowMinimumSize(m_window, size.x, size.y);
    }
}

glm::ivec2 CPlatform::windowPosition() const {
    glm::ivec2 position{0};
    if (m_window != nullptr) {
        SDL_GetWindowPosition(m_window, &position.x, &position.y);
    }
    return position;
}

void CPlatform::setWindowPosition(glm::ivec2 position) {
    if (m_window != nullptr) {
        SDL_SetWindowPosition(m_window, position.x, position.y);
        SDL_SyncWindow(m_window);
    }
}

EWindowMode CPlatform::windowMode() const {
    if (m_window == nullptr || (SDL_GetWindowFlags(m_window) & SDL_WINDOW_FULLSCREEN) == 0) {
        return EWindowMode::kWindowed;
    }
    return SDL_GetWindowFullscreenMode(m_window) != nullptr ? EWindowMode::kFullscreen : EWindowMode::kBorderless;
}

bool CPlatform::setWindowMode(EWindowMode mode, const std::optional<DisplayMode_t>& displayMode) {
    if (m_window == nullptr) {
        return false;
    }
    bool ok = true;
    if (mode == EWindowMode::kWindowed) {
        ok = SDL_SetWindowFullscreen(m_window, false);
    } else if (mode == EWindowMode::kBorderless) {
        ok = SDL_SetWindowFullscreenMode(m_window, nullptr) && SDL_SetWindowFullscreen(m_window, true);
    } else {
        // Exclusive: SDL picks the real mode nearest to what was asked (or to the desktop mode).
        const SDL_DisplayID display = SDL_GetDisplayForWindow(m_window);
        const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display);
        const DisplayMode_t wanted = displayMode ? *displayMode : (desktop != nullptr ? toMode(*desktop) : DisplayMode_t{});
        SDL_DisplayMode closest{};
        ok = SDL_GetClosestFullscreenDisplayMode(display, wanted.width, wanted.height, wanted.refreshRate, true, &closest) &&
             SDL_SetWindowFullscreenMode(m_window, &closest) && SDL_SetWindowFullscreen(m_window, true);
    }
    if (!ok) {
        ZIGZAG_LOG_WARN("platform", "window mode could not be changed: {}", SDL_GetError());
        return false;
    }
    SDL_SyncWindow(m_window);
    return true;
}

void CPlatform::setResizable(bool resizable) {
    if (m_window != nullptr) {
        SDL_SetWindowResizable(m_window, resizable);
    }
}

void CPlatform::setDecorated(bool decorated) {
    if (m_window != nullptr) {
        SDL_SetWindowBordered(m_window, decorated);
    }
}

void CPlatform::setAlwaysOnTop(bool onTop) {
    if (m_window != nullptr) {
        SDL_SetWindowAlwaysOnTop(m_window, onTop);
    }
}

void CPlatform::setOpacity(float opacity) {
    if (m_window != nullptr) {
        SDL_SetWindowOpacity(m_window, std::clamp(opacity, 0.0f, 1.0f));
    }
}

void CPlatform::setTitle(const char* title) {
    if (m_window != nullptr) {
        SDL_SetWindowTitle(m_window, title);
    }
}

void CPlatform::setIcon(int width, int height, std::span<const std::byte> rgba) {
    if (m_window == nullptr || width <= 0 || height <= 0 || rgba.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4) {
        return;
    }
    // SDL copies the pixels in SDL_SetWindowIcon; the surface only borrows them (it never writes).
    SDL_Surface* surface = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_RGBA32, const_cast<std::byte*>(rgba.data()), width * 4);
    if (surface != nullptr) {
        SDL_SetWindowIcon(m_window, surface);
        SDL_DestroySurface(surface);
    }
}

void CPlatform::showWindow() {
    if (m_window != nullptr) SDL_ShowWindow(m_window);
}

void CPlatform::hideWindow() {
    if (m_window != nullptr) SDL_HideWindow(m_window);
}

void CPlatform::minimizeWindow() {
    if (m_window != nullptr) SDL_MinimizeWindow(m_window);
}

void CPlatform::maximizeWindow() {
    if (m_window != nullptr) SDL_MaximizeWindow(m_window);
}

void CPlatform::restoreWindow() {
    if (m_window != nullptr) SDL_RestoreWindow(m_window);
}

void CPlatform::raiseWindow() {
    if (m_window != nullptr) SDL_RaiseWindow(m_window);
}

void CPlatform::flashWindow() {
    if (m_window != nullptr) SDL_FlashWindow(m_window, SDL_FLASH_UNTIL_FOCUSED);
}

bool CPlatform::windowFocused() const {
    return m_window != nullptr && (SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

bool CPlatform::windowMinimized() const {
    return m_window != nullptr && (SDL_GetWindowFlags(m_window) & SDL_WINDOW_MINIMIZED) != 0;
}

bool CPlatform::windowVisible() const {
    return m_window != nullptr && (SDL_GetWindowFlags(m_window) & SDL_WINDOW_HIDDEN) == 0;
}

std::vector<DisplayInfo_t> CPlatform::displays() const {
    std::vector<DisplayInfo_t> result;
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    for (const SDL_DisplayID id : displayIds()) {
        DisplayInfo_t info;
        const char* name = SDL_GetDisplayName(id);
        info.name = name != nullptr ? name : "";
        SDL_Rect rect{};
        if (SDL_GetDisplayBounds(id, &rect)) info.bounds = toRect(rect);
        if (SDL_GetDisplayUsableBounds(id, &rect)) info.usableBounds = toRect(rect);
        const float scale = SDL_GetDisplayContentScale(id);
        info.contentScale = scale > 0.0f ? scale : 1.0f;
        if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(id)) info.desktopMode = toMode(*mode);
        info.orientation = toOrientation(SDL_GetCurrentDisplayOrientation(id));
        info.primary = id == primary;
        result.push_back(std::move(info));
    }
    return result;
}

std::vector<DisplayMode_t> CPlatform::displayModes(int display) const {
    std::vector<DisplayMode_t> result;
    int count = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(displayIdAt(display), &count);
    for (int i = 0; modes != nullptr && i < count; ++i) {
        result.push_back(toMode(*modes[i]));
    }
    SDL_free(modes);
    return result;
}

int CPlatform::windowDisplay() const {
    if (m_window == nullptr) {
        return 0;
    }
    const std::vector<SDL_DisplayID> ids = displayIds();
    const auto found = std::ranges::find(ids, SDL_GetDisplayForWindow(m_window));
    return found != ids.end() ? static_cast<int>(found - ids.begin()) : 0;
}

void CPlatform::setAllowedOrientations(bool landscape, bool portrait) {
    std::string value;
    if (landscape) value += "LandscapeLeft LandscapeRight ";
    if (portrait) value += "Portrait PortraitUpsideDown";
    SDL_SetHint(SDL_HINT_ORIENTATIONS, value.c_str());
}

}  // namespace zigzag
