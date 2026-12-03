#include "engine/platform/platform.hpp"

#include <SDL3/SDL.h>

#include "engine/interface/i_log.hpp"

#include <string_view>

namespace zigzag {
namespace {

void dialogCallback(void* user, const char* const* files, int /*filter*/) {
    static_cast<CPlatform*>(user)->onDialogResult(files);
}

}  // namespace

// --- clipboard ---

std::string CPlatform::clipboardText() const {
    if (!m_initialized) {
        return {};
    }
    char* text = SDL_GetClipboardText();
    std::string result = text != nullptr ? text : "";
    SDL_free(text);
    return result;
}

bool CPlatform::setClipboardText(const char* text) {
    return m_initialized && SDL_SetClipboardText(text);
}

// --- system ---

EPlatform CPlatform::platform() const {
    const std::string_view name = SDL_GetPlatform();
    if (name == "Windows") return EPlatform::kWindows;
    if (name == "macOS") return EPlatform::kMacOS;
    if (name == "Linux") return EPlatform::kLinux;
    if (name == "Android") return EPlatform::kAndroid;
    if (name == "iOS") return EPlatform::kIOS;
    return EPlatform::kUnknown;
}

const char* CPlatform::platformName() const {
    return SDL_GetPlatform();
}

bool CPlatform::isMobile() const {
    const EPlatform current = platform();
    return current == EPlatform::kAndroid || current == EPlatform::kIOS;
}

bool CPlatform::isTablet() const {
    return SDL_IsTablet();
}

ESystemTheme CPlatform::systemTheme() const {
    switch (SDL_GetSystemTheme()) {
        case SDL_SYSTEM_THEME_LIGHT: return ESystemTheme::kLight;
        case SDL_SYSTEM_THEME_DARK: return ESystemTheme::kDark;
        default: return ESystemTheme::kUnknown;
    }
}

std::vector<std::string> CPlatform::preferredLocales() const {
    std::vector<std::string> result;
    int count = 0;
    SDL_Locale** locales = SDL_GetPreferredLocales(&count);
    for (int i = 0; locales != nullptr && i < count; ++i) {
        std::string locale = locales[i]->language != nullptr ? locales[i]->language : "";
        if (locales[i]->country != nullptr) {
            locale += std::string{"-"} + locales[i]->country;
        }
        result.push_back(std::move(locale));
    }
    SDL_free(locales);
    return result;
}

PowerInfo_t CPlatform::powerInfo() const {
    PowerInfo_t info;
    switch (SDL_GetPowerInfo(&info.secondsLeft, &info.percent)) {
        case SDL_POWERSTATE_ON_BATTERY: info.state = EPowerState::kOnBattery; break;
        case SDL_POWERSTATE_NO_BATTERY: info.state = EPowerState::kNoBattery; break;
        case SDL_POWERSTATE_CHARGING: info.state = EPowerState::kCharging; break;
        case SDL_POWERSTATE_CHARGED: info.state = EPowerState::kCharged; break;
        default: info.state = EPowerState::kUnknown; break;
    }
    return info;
}

int CPlatform::cpuCount() const {
    return SDL_GetNumLogicalCPUCores();
}

int CPlatform::systemRamMb() const {
    return SDL_GetSystemRAM();
}

std::string CPlatform::basePath() const {
    const char* path = SDL_GetBasePath();
    return path != nullptr ? path : "";
}

std::string CPlatform::prefPath(const char* organization, const char* application) const {
    char* path = SDL_GetPrefPath(organization, application);
    std::string result = path != nullptr ? path : "";
    SDL_free(path);
    return result;
}

uint64_t CPlatform::ticksNs() const {
    return SDL_GetTicksNS();
}

void CPlatform::setScreenSaverEnabled(bool enabled) {
    if (!m_initialized) {
        return;
    }
    if (enabled) {
        SDL_EnableScreenSaver();
    } else {
        SDL_DisableScreenSaver();
    }
}

bool CPlatform::openUrl(const char* url) {
    return SDL_OpenURL(url);
}

// --- dialogs ---

void CPlatform::showMessageBox(EMessageBox kind, const char* title, const char* text) {
    const SDL_MessageBoxFlags flags = kind == EMessageBox::kError     ? SDL_MESSAGEBOX_ERROR
                                      : kind == EMessageBox::kWarning ? SDL_MESSAGEBOX_WARNING
                                                                      : SDL_MESSAGEBOX_INFORMATION;
    if (!SDL_ShowSimpleMessageBox(flags, title, text, m_window)) {
        ZIGZAG_LOG_WARN("platform", "message box could not be shown: {} ({}: {})", SDL_GetError(), title, text);
    }
}

void CPlatform::showFileDialog(EFileDialog kind, const char* filterName, const char* filterPattern) {
    // SDL reads the filter after this call returns, so the strings must outlive it.
    static std::string name;
    static std::string pattern;
    static SDL_DialogFileFilter filter;
    name = filterName != nullptr ? filterName : "";
    pattern = filterPattern != nullptr ? filterPattern : "";
    filter = {.name = name.c_str(), .pattern = pattern.c_str()};
    const SDL_DialogFileFilter* filters = pattern.empty() ? nullptr : &filter;
    const int filterCount = pattern.empty() ? 0 : 1;

    switch (kind) {
        case EFileDialog::kOpenFile: SDL_ShowOpenFileDialog(&dialogCallback, this, m_window, filters, filterCount, nullptr, false); break;
        case EFileDialog::kOpenFiles: SDL_ShowOpenFileDialog(&dialogCallback, this, m_window, filters, filterCount, nullptr, true); break;
        case EFileDialog::kSaveFile: SDL_ShowSaveFileDialog(&dialogCallback, this, m_window, filters, filterCount, nullptr); break;
        case EFileDialog::kOpenFolder: SDL_ShowOpenFolderDialog(&dialogCallback, this, m_window, nullptr, false); break;
    }
}

// files: nullptr on error, otherwise a null-terminated list (empty = cancelled). May run on another thread.
void CPlatform::onDialogResult(const char* const* files) {
    const std::scoped_lock lock{m_dialogMutex};
    m_dialogClosed = true;
    m_dialogFiles.clear();
    for (; files != nullptr && *files != nullptr; ++files) {
        m_dialogFiles.emplace_back(*files);
    }
}

}  // namespace zigzag
