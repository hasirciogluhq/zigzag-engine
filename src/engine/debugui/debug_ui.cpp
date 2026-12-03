#include "engine/debugui/debug_ui.hpp"

#include <SDL3/SDL.h>
#include <backends/imgui_impl_sdl3.h>
#include <imgui.h>
#include <imgui_internal.h>  // ImGuiSettingsHandler, MarkIniSettingsDirty: the show flags live in the layout file

#include "engine/interface/i_files.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_platform.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"

#include <algorithm>
#include <cstring>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <utility>

#include <glm/mat3x2.hpp>

namespace zigzag {

namespace {

constexpr char kSettingsType[] = "DebugUI";
constexpr char kSettingsEntry[] = "Panels";
constexpr float kMinScale = 0.5f;
constexpr float kMaxScale = 4.0f;

void onPlatformEvent(const void* event, void* user) {
    static_cast<CDebugUI*>(user)->processEvent(event);
}

// "[DebugUI][Panels]" in the layout file: one "name=0/1" line per panel.
void* settingsReadOpen(ImGuiContext*, ImGuiSettingsHandler* handler, const char* name) {
    return std::strcmp(name, kSettingsEntry) == 0 ? handler->UserData : nullptr;
}

void settingsReadLine(ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line) {
    static_cast<CDebugUI*>(entry)->readPanelLine(line);
}

void settingsWriteAll(ImGuiContext*, ImGuiSettingsHandler* handler, ImGuiTextBuffer* out) {
    const std::string lines = static_cast<CDebugUI*>(handler->UserData)->writePanelLines();
    out->appendf("[%s][%s]\n", kSettingsType, kSettingsEntry);
    out->append(lines.c_str());
    out->append("\n");
}

void defineVariables(IVars* vars) {
    if (vars == nullptr) {
        return;
    }
    const bool enable = vars->define({.name = "debugui_enable",
                                      .description = "Use the debug UI at all (input and drawing). setVisible() is the runtime toggle.",
                                      .defaultValue = true,
                                      .flags = EVarFlags::kArchive});
    const bool scale = vars->define({.name = "debugui_scale",
                                     .description = "Size of the debug UI: fonts and spacing.",
                                     .defaultValue = 1.0f,
                                     .flags = EVarFlags::kArchive,
                                     .minimum = kMinScale,
                                     .maximum = kMaxScale});
    if (!enable || !scale) {
        ZIGZAG_LOG_WARN("debugui", "variables could not be defined (taken with another type?)");
    }
}

[[nodiscard]] std::span<const uint8_t> asBytes(const char* text, std::size_t size) {
    return {reinterpret_cast<const uint8_t*>(text), size};
}

}  // namespace

// The host calls shutdown(). At process exit the platform module may already be gone, so nothing is touched here.
CDebugUI::~CDebugUI() = default;

bool CDebugUI::fail(std::string error) {
    m_error = std::move(error);
    ZIGZAG_LOG_ERROR("debugui", "{}", m_error);
    return false;
}

bool CDebugUI::initialize(const DebugUIDesc_t& desc) {
    if (m_context != nullptr) {
        return true;
    }
    if (desc.platform == nullptr || desc.draw2d == nullptr) {
        return fail("platform and draw2d are required");
    }
    auto* window = static_cast<SDL_Window*>(desc.platform->nativeWindow());
    if (window == nullptr) {
        return fail("the platform has no window");
    }
    m_desc = desc;

    IMGUI_CHECKVERSION();
    m_context = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // the layout goes through files.dll, never straight to disk
    io.LogFilename = nullptr;
#ifdef IMGUI_HAS_DOCK
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
#endif
    io.BackendRendererName = "zigzag_draw2d";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures;
    io.Fonts->TexDesiredFormat = ImTextureFormat_RGBA32;  // drawn with EDraw2DMode::kColor like every other texture
    if (!ImGui_ImplSDL3_InitForOther(window)) {
        ImGui::DestroyContext(m_context);
        m_context = nullptr;
        return fail("imgui SDL3 backend could not be started");
    }

    ImGuiSettingsHandler handler;
    handler.TypeName = kSettingsType;
    handler.TypeHash = ImHashStr(kSettingsType);
    handler.ReadOpenFn = &settingsReadOpen;
    handler.ReadLineFn = &settingsReadLine;
    handler.WriteAllFn = &settingsWriteAll;
    handler.UserData = this;
    ImGui::AddSettingsHandler(&handler);

    defineVariables(desc.vars);
    m_builtin = BuiltinPanels_t{};
    m_builtin.desc = desc;
    debugui::registerBuiltinPanels(*this, m_builtin);
    m_appliedScale = 0.0f;
    loadLayout();  // no file yet is fine

    desc.platform->setEventHook(&onPlatformEvent, this);
    m_error.clear();
    return true;
}

void CDebugUI::shutdown() {
    if (m_context == nullptr) {
        return;
    }
    m_desc.platform->setEventHook(nullptr, nullptr);
    saveLayout();
    destroyTextures();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext(m_context);
    m_context = nullptr;
    m_panels.clear();
    m_savedShown.clear();
    m_visible = false;
    m_wasActive = false;
}

bool CDebugUI::active() const {
    if (m_context == nullptr || !m_visible) {
        return false;
    }
    return m_desc.vars == nullptr || m_desc.vars->getBool("debugui_enable");
}

void CDebugUI::processEvent(const void* event) {
    // Hidden: ImGui does not see the input, so nobody clicks an invisible button.
    if (active()) {
        ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(event));
    }
}

void CDebugUI::applyScale() {
    const float wanted = m_desc.vars != nullptr ? m_desc.vars->getFloat("debugui_scale") : 1.0f;
    const float scale = std::clamp(wanted, kMinScale, kMaxScale);
    if (scale == m_appliedScale) {
        return;
    }
    // ScaleAllSizes multiplies, so it always starts from a fresh style.
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
    ImGui::GetStyle() = style;
    m_appliedScale = scale;
}

void CDebugUI::beginFrame(float dt) {
    if (m_context == nullptr) {
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    const bool isActive = active();
    if (isActive && !m_wasActive) {
        io.ClearInputKeys();  // keys released while hidden never reached ImGui
        io.ClearInputMouse();
    }
    m_wasActive = isActive;
    // Hidden: leave the cursor to the game.
    if (isActive) {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    } else {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    }
    applyScale();
    ImGui_ImplSDL3_NewFrame();
    if (dt > 0.0f) {
        io.DeltaTime = dt;
    }
    ImGui::NewFrame();
}

void CDebugUI::endFrame() {
    if (m_context == nullptr) {
        return;
    }
    const bool isActive = active();
    if (isActive) {
        drawMenuBar();
        drawPanels();
    }
    ImGui::Render();
    ImDrawData* drawData = ImGui::GetDrawData();
    if (drawData != nullptr && updateTextures(*drawData) && isActive) {
        submit(*drawData);
    }
    if (ImGui::GetIO().WantSaveIniSettings) {
        saveLayoutInBackground();
    }
}

bool CDebugUI::wantsMouse() const {
    return active() && ImGui::GetIO().WantCaptureMouse;
}

bool CDebugUI::wantsKeyboard() const {
    return active() && ImGui::GetIO().WantCaptureKeyboard;
}

void* CDebugUI::context() const {
    return m_context;
}

void CDebugUI::allocatorFunctions(void** alloc, void** free, void** user) const {
    ImGuiMemAllocFunc allocFn = nullptr;
    ImGuiMemFreeFunc freeFn = nullptr;
    ImGui::GetAllocatorFunctions(&allocFn, &freeFn, user);
    *alloc = reinterpret_cast<void*>(allocFn);
    *free = reinterpret_cast<void*>(freeFn);
}

// --- panels ---

bool CDebugUI::registerPanel(std::string_view name, DebugPanelFn draw, void* user) {
    if (name.empty() || draw == nullptr) {
        return false;
    }
    if (std::ranges::any_of(m_panels, [name](const Panel_t& panel) { return panel.name == name; })) {
        return false;
    }
    const auto saved = m_savedShown.find(name);
    m_panels.push_back({.name = std::string{name}, .draw = draw, .user = user, .shown = saved != m_savedShown.end() && saved->second});
    return true;
}

void CDebugUI::unregisterPanel(std::string_view name) {
    std::erase_if(m_panels, [name](const Panel_t& panel) { return panel.name == name; });
}

void CDebugUI::setPanelShown(std::string_view name, bool shown) {
    m_savedShown.insert_or_assign(std::string{name}, shown);  // also for a panel registered later
    for (Panel_t& panel : m_panels) {
        if (panel.name == name) {
            panel.shown = shown;
        }
    }
    if (m_context != nullptr) {
        ImGui::MarkIniSettingsDirty();
    }
}

bool CDebugUI::panelShown(std::string_view name) const {
    return std::ranges::any_of(m_panels, [name](const Panel_t& panel) { return panel.name == name && panel.shown; });
}

void CDebugUI::drawMenuBar() {
    if (!ImGui::BeginMainMenuBar()) {
        return;
    }
    if (ImGui::BeginMenu("Panels")) {
        for (std::size_t i = 0; i < m_panels.size(); ++i) {
            bool shown = m_panels[i].shown;
            if (ImGui::MenuItem(m_panels[i].name.c_str(), nullptr, &shown)) {
                setPanelShown(std::string{m_panels[i].name}, shown);
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Layout")) {
        if (ImGui::MenuItem("Save")) {
            saveLayout();
        }
        if (ImGui::MenuItem("Load")) {
            loadLayout();
        }
        ImGui::EndMenu();
    }
    ImGui::EndMainMenuBar();
}

void CDebugUI::drawPanels() {
    // By index and by copy: a panel function may register or unregister panels.
    for (std::size_t i = 0; i < m_panels.size(); ++i) {
        if (!m_panels[i].shown) {
            continue;
        }
        const Panel_t panel = m_panels[i];
        bool open = true;
        ImGui::SetNextWindowSize(ImVec2{520.0f, 360.0f}, ImGuiCond_FirstUseEver);
        if (ImGui::Begin(panel.name.c_str(), &open)) {
            panel.draw(panel.user);
        }
        ImGui::End();
        if (!open) {
            setPanelShown(panel.name, false);
        }
    }
}

// --- textures: ImGui asks, draw2d does ---

bool CDebugUI::updateTextures(ImDrawData& drawData) {
    bool ready = true;
    if (drawData.Textures == nullptr) {
        return ready;
    }
    for (ImTextureData* texture : *drawData.Textures) {
        if (texture->Status != ImTextureStatus_OK) {
            ready = updateTexture(*texture) && ready;
        }
    }
    return ready;
}

bool CDebugUI::updateTexture(ImTextureData& texture) {
    IDraw2D& draw2d = *m_desc.draw2d;
    const auto id = static_cast<Draw2DTexture_t>(texture.TexID);
    if (texture.Status == ImTextureStatus_WantCreate) {
        const Draw2DTextureDesc_t desc{.width = static_cast<uint32_t>(texture.Width),
                                       .height = static_cast<uint32_t>(texture.Height),
                                       .format = EDraw2DFormat::kRgba8,
                                       .name = "debugui texture " + std::to_string(texture.UniqueID)};
        const std::span pixels{static_cast<const std::byte*>(texture.GetPixels()), static_cast<std::size_t>(texture.GetSizeInBytes())};
        const Draw2DTexture_t created = draw2d.createTexture(desc, pixels);
        if (created == kNoDraw2DTexture) {
            ZIGZAG_LOG_ERROR("debugui", "texture could not be created: {}", draw2d.lastError());
            return false;  // stays WantCreate: tried again next frame
        }
        texture.SetTexID(static_cast<ImTextureID>(created));
        texture.SetStatus(ImTextureStatus_OK);
    } else if (texture.Status == ImTextureStatus_WantUpdates) {
        // One box around every changed rectangle, copied into tightly packed rows.
        const ImTextureRect& rect = texture.UpdateRect;
        const std::size_t rowBytes = static_cast<std::size_t>(rect.w) * static_cast<std::size_t>(texture.BytesPerPixel);
        std::vector<std::byte> pixels(rowBytes * rect.h);
        for (int row = 0; row < rect.h; ++row) {
            std::memcpy(pixels.data() + static_cast<std::size_t>(row) * rowBytes, texture.GetPixelsAt(rect.x, rect.y + row), rowBytes);
        }
        draw2d.updateTexture(id, rect.x, rect.y, rect.w, rect.h, pixels);
        texture.SetStatus(ImTextureStatus_OK);
    } else if (texture.Status == ImTextureStatus_WantDestroy) {
        draw2d.destroyTexture(id);
        texture.SetTexID(ImTextureID_Invalid);
        texture.SetStatus(ImTextureStatus_Destroyed);
    }
    return true;
}

void CDebugUI::destroyTextures() {
    for (ImTextureData* texture : ImGui::GetPlatformIO().Textures) {
        if (texture->RefCount == 1 && texture->TexID != ImTextureID_Invalid) {
            m_desc.draw2d->destroyTexture(static_cast<Draw2DTexture_t>(texture->TexID));
            texture->SetTexID(ImTextureID_Invalid);
            texture->SetStatus(ImTextureStatus_Destroyed);
        }
    }
}

// --- drawing: ImGui's draw lists become one Draw2DList_t ---

void CDebugUI::submit(const ImDrawData& drawData) {
    m_vertices.clear();
    m_indices.clear();
    m_commands.clear();
    // ImGui works in window points from DisplayPos; draw2d in target pixels from the top-left corner.
    const ImVec2 scale = drawData.FramebufferScale;
    const ImVec2 origin = drawData.DisplayPos;
    const glm::mat3x2 transform{glm::vec2{scale.x, 0.0f}, glm::vec2{0.0f, scale.y},
                                glm::vec2{-origin.x * scale.x, -origin.y * scale.y}};
    const float targetWidth = drawData.DisplaySize.x * scale.x;
    const float targetHeight = drawData.DisplaySize.y * scale.y;
    const ImDrawCallback resetCallback = ImGui::GetPlatformIO().DrawCallback_ResetRenderState;

    for (const ImDrawList* list : drawData.CmdLists) {
        const auto vertexBase = static_cast<uint32_t>(m_vertices.size());
        const auto indexBase = static_cast<uint32_t>(m_indices.size());
        for (const ImDrawVert& vertex : list->VtxBuffer) {
            m_vertices.push_back({.position = {vertex.pos.x, vertex.pos.y}, .uv = {vertex.uv.x, vertex.uv.y}, .color = vertex.col});
        }
        for (const ImDrawIdx index : list->IdxBuffer) {
            m_indices.push_back(index);  // 16-bit in ImGui, 32-bit in draw2d
        }
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.UserCallback != nullptr) {
                // Nothing to reset: draw2d keeps no state between commands. Other callbacks run (they cannot draw).
                if (cmd.UserCallback != resetCallback) {
                    cmd.UserCallback(list, &cmd);
                }
                continue;
            }
            const float x0 = std::max((cmd.ClipRect.x - origin.x) * scale.x, 0.0f);
            const float y0 = std::max((cmd.ClipRect.y - origin.y) * scale.y, 0.0f);
            const float x1 = std::min((cmd.ClipRect.z - origin.x) * scale.x, targetWidth);
            const float y1 = std::min((cmd.ClipRect.w - origin.y) * scale.y, targetHeight);
            if (x1 <= x0 || y1 <= y0 || cmd.ElemCount == 0) {
                continue;
            }
            m_commands.push_back({.texture = static_cast<Draw2DTexture_t>(cmd.GetTexID()),
                                  .scissor = {.x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0},
                                  .transform = transform,
                                  .firstIndex = indexBase + cmd.IdxOffset,
                                  .indexCount = cmd.ElemCount,
                                  .baseVertex = vertexBase + cmd.VtxOffset});
        }
    }
    if (!m_commands.empty()) {
        m_desc.draw2d->submit({.vertices = m_vertices, .indices = m_indices, .commands = m_commands});
    }
}

// --- layout ---

void CDebugUI::readPanelLine(const char* line) {
    const std::string_view text{line};
    const std::size_t equals = text.rfind('=');
    if (equals == std::string_view::npos || equals == 0) {
        return;
    }
    const std::string name{text.substr(0, equals)};
    const bool shown = text.substr(equals + 1) == "1";
    m_savedShown.insert_or_assign(name, shown);
    for (Panel_t& panel : m_panels) {
        if (panel.name == name) {
            panel.shown = shown;
        }
    }
}

std::string CDebugUI::writePanelLines() const {
    std::map<std::string, bool, std::less<>> shown = m_savedShown;  // panels not registered right now keep their flag
    for (const Panel_t& panel : m_panels) {
        shown.insert_or_assign(panel.name, panel.shown);
    }
    std::string lines;
    for (const auto& [name, value] : shown) {
        lines += std::format("{}={}\n", name, value ? 1 : 0);
    }
    return lines;
}

bool CDebugUI::saveLayout() {
    IFiles* fileSystem = files::get();
    if (m_context == nullptr || fileSystem == nullptr || fileSystem->writeRoot().empty()) {
        return false;
    }
    if (m_saveJob != 0 && threading::get() != nullptr) {
        threading::get()->wait(m_saveJob);  // one writer at a time: both use the same temporary file
        m_saveJob = 0;
    }
    std::size_t size = 0;
    const char* text = ImGui::SaveIniSettingsToMemory(&size);
    ImGui::GetIO().WantSaveIniSettings = false;
    const std::expected<void, std::string> written = fileSystem->write(debugui::kLayoutFile, asBytes(text, size));
    if (!written) {
        ZIGZAG_LOG_WARN("debugui", "layout not saved: {}", written.error());
        return false;
    }
    return true;
}

void CDebugUI::saveLayoutInBackground() {
    ImGuiIO& io = ImGui::GetIO();
    io.WantSaveIniSettings = false;
    if (files::get() == nullptr || files::get()->writeRoot().empty()) {
        return;
    }
    if (m_saveJob != 0 && threading::get() != nullptr && !threading::get()->done(m_saveJob)) {
        io.WantSaveIniSettings = true;  // try again next frame
        return;
    }
    std::size_t size = 0;
    const char* text = ImGui::SaveIniSettingsToMemory(&size);
    const std::span<const uint8_t> bytes = asBytes(text, size);
    m_saveJob = threading::run([layout = std::vector<uint8_t>(bytes.begin(), bytes.end())] {
        const std::expected<void, std::string> written = files::get()->write(debugui::kLayoutFile, layout);
        if (!written) {
            ZIGZAG_LOG_WARN("debugui", "layout not saved: {}", written.error());
        }
    });
}

bool CDebugUI::loadLayout() {
    IFiles* fileSystem = files::get();
    if (m_context == nullptr || fileSystem == nullptr || fileSystem->writeRoot().empty()) {
        return false;
    }
    // The write root is not necessarily mounted for reading: the file is read from its real path.
    const TextResult_t text = files::readTextFile(fileSystem->writeRoot() / debugui::kLayoutFile);
    if (!text) {
        return false;
    }
    ImGui::LoadIniSettingsFromMemory(text->data(), text->size());
    return true;
}

}  // namespace zigzag
