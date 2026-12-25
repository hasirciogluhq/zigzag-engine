#include "engine/interface/i_debug_ui.hpp"
#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_platform.hpp"
#include "engine/interface/i_profiler.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

// The tests play the keyboard and mouse: they put SDL events into the queue platform.dll reads, and debugui gets
// them through the platform's event hook. Panels call ImGui directly with debugui's context, like a game would.
#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <tuple>
#include <vector>

namespace {

using namespace zigzag;

// Remembers what debugui hands to draw2d; no GPU.
class CRecordingDraw2D final : public IDraw2D {
public:
    bool initialize(const Draw2DDesc_t&) override { return true; }
    void shutdown() override {}
    [[nodiscard]] const std::string& lastError() const override { return m_error; }

    [[nodiscard]] Draw2DTexture_t createTexture(const Draw2DTextureDesc_t& desc, std::span<const std::byte> pixels) override {
        ++created;
        lastFormat = desc.format;
        EXPECT_EQ(pixels.size(), static_cast<std::size_t>(desc.width) * desc.height * 4u);
        return ++m_next;
    }
    bool updateTexture(Draw2DTexture_t, uint32_t, uint32_t, uint32_t, uint32_t, std::span<const std::byte>) override {
        ++updated;
        return true;
    }
    void destroyTexture(Draw2DTexture_t) override { ++destroyed; }
    [[nodiscard]] Draw2DTexture_t wrapTexture(uint64_t, uint32_t, uint32_t) override { return ++m_next; }

    void submit(const Draw2DList_t& list) override {
        ++submits;
        vertices.assign(list.vertices.begin(), list.vertices.end());
        indices.assign(list.indices.begin(), list.indices.end());
        commands.assign(list.commands.begin(), list.commands.end());
    }
    void flush(uint64_t, uint32_t, uint32_t) override {}
    [[nodiscard]] Draw2DStats_t stats() const override { return {}; }

    void forgetFrame() {
        submits = 0;
        vertices.clear();
        indices.clear();
        commands.clear();
    }

    int created = 0;
    int updated = 0;
    int destroyed = 0;
    EDraw2DFormat lastFormat = EDraw2DFormat::kR8;
    int submits = 0;  // since forgetFrame()
    std::vector<Draw2DVertex_t> vertices;
    std::vector<uint32_t> indices;
    std::vector<Draw2DCommand_t> commands;

private:
    std::string m_error;
    Draw2DTexture_t m_next = kNoDraw2DTexture;
};

// A panel that writes one line of text and remembers where ImGui put it.
struct Probe_t {
    int calls = 0;
    ImVec2 textMin{0.0f, 0.0f};
    ImVec2 textMax{0.0f, 0.0f};
};

void drawProbe(void* user) {
    auto& probe = *static_cast<Probe_t*>(user);
    ++probe.calls;
    ImGui::TextUnformatted("probe text");
    probe.textMin = ImGui::GetItemRectMin();
    probe.textMax = ImGui::GetItemRectMax();
}

// platform.dll (a real, hidden window: a hidden window never has the focus, so the backend does not replace the
// posted mouse position with the real one) + debugui.dll + a fresh IVars.
class DebugUI : public testing::Test {
protected:
    void SetUp() override {
        platform = e2e::interfaceOf<IPlatform>("platform", kPlatformInterface);
        debugUI = e2e::interfaceOf<IDebugUI>("debugui", kDebugUIInterface);
        auto* varsFactory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        ASSERT_NE(platform, nullptr);
        ASSERT_NE(debugUI, nullptr);
        ASSERT_NE(varsFactory, nullptr);
        if (!platform->createWindow({.title = "zigzag debugui test", .width = 400, .height = 300, .hidden = true})) {
            GTEST_SKIP() << "no display: window could not be created";
        }
        hasWindow = true;
        std::ignore = platform->pollEvents();  // drop the events of the window opening

        // The layout file goes to a fresh write root.
        ASSERT_NE(e2e::files(), nullptr);
        previousRoot = e2e::files()->writeRoot();
        root = std::filesystem::temp_directory_path() / "zigzag_debugui_test";
        std::filesystem::remove_all(root);
        ASSERT_TRUE(e2e::files()->setWriteRoot(root));

        vars = varsFactory->createVars();
        ASSERT_TRUE(vars->define({.name = "aaa_name", .description = "sorted first", .defaultValue = std::string{"old"}}));
        ASSERT_TRUE(start());
    }

    void TearDown() override {
        if (!hasWindow) {
            return;
        }
        debugUI->shutdown();
        ImGui::SetCurrentContext(nullptr);
        platform->shutdown();
        if (!previousRoot.empty()) {
            std::ignore = e2e::files()->setWriteRoot(previousRoot);
        }
        std::filesystem::remove_all(root);
    }

    [[nodiscard]] bool start() {
        if (!debugUI->initialize({.platform = platform, .draw2d = &draw2d, .vars = vars, .log = e2e::log(), .threads = e2e::threads()})) {
            ADD_FAILURE() << debugUI->lastError();
            return false;
        }
        debugUI->setVisible(true);
        // This executable has its own copy of ImGui: point it at debugui's context and allocator.
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(debugUI->context()));
        void* alloc = nullptr;
        void* free = nullptr;
        void* user = nullptr;
        debugUI->allocatorFunctions(&alloc, &free, &user);
        ImGui::SetAllocatorFunctions(reinterpret_cast<ImGuiMemAllocFunc>(alloc), reinterpret_cast<ImGuiMemFreeFunc>(free), user);
        return true;
    }

    void frame() {
        draw2d.forgetFrame();
        std::ignore = platform->pollEvents();
        debugUI->beginFrame(1.0f / 60.0f);
        debugUI->endFrame();
    }

    void frames(int count) {
        for (int i = 0; i < count; ++i) {
            frame();
        }
    }

    [[nodiscard]] SDL_WindowID windowId() const { return SDL_GetWindowID(static_cast<SDL_Window*>(platform->nativeWindow())); }

    static void push(SDL_Event event) { ASSERT_TRUE(SDL_PushEvent(&event)) << SDL_GetError(); }

    void moveMouse(float x, float y) const {
        SDL_Event event{};
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = windowId();
        event.motion.x = x;
        event.motion.y = y;
        push(event);
    }

    // Down in one frame, up in the next, as a person types.
    void pressKey(SDL_Scancode scancode, SDL_Keycode key) {
        for (const bool down : {true, false}) {
            SDL_Event event{};
            event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            event.key.windowID = windowId();
            event.key.scancode = scancode;
            event.key.key = key;
            event.key.down = down;
            push(event);
            frame();
        }
    }

    // text must stay alive until the event is read: string literals only.
    void typeText(const char* text) {
        SDL_Event event{};
        event.type = SDL_EVENT_TEXT_INPUT;
        event.text.windowID = windowId();
        event.text.text = text;
        push(event);
        frame();
    }

    [[nodiscard]] std::string layoutText() const {
        const TextResult_t text = files::readTextFile(root / "debugui_layout.ini");
        return text ? *text : std::string{};
    }

    IPlatform* platform = nullptr;
    IDebugUI* debugUI = nullptr;
    IVars* vars = nullptr;
    CRecordingDraw2D draw2d;
    std::filesystem::path root;
    std::filesystem::path previousRoot;
    bool hasWindow = false;
};

TEST_F(DebugUI, AFrameWithNoPanelsDrawsOnlyTheMenuBar) {
    frames(2);
    ASSERT_EQ(draw2d.submits, 1);
    ASSERT_FALSE(draw2d.commands.empty());
    ASSERT_FALSE(draw2d.vertices.empty());
    const float menuBarBottom = ImGui::GetFrameHeight() + 1.0f;  // ImGui points, like the vertices
    for (const Draw2DVertex_t& vertex : draw2d.vertices) {
        EXPECT_LE(vertex.position.y, menuBarBottom + 0.01f);  // float rounding differs between compilers
    }
    for (const Draw2DCommand_t& command : draw2d.commands) {
        EXPECT_NE(command.texture, kNoDraw2DTexture);  // the font atlas (it also holds the white pixel)
        EXPECT_GT(command.scissor.width, 0.0f);
        ASSERT_LE(command.firstIndex + command.indexCount, draw2d.indices.size());
        for (uint32_t i = command.firstIndex; i < command.firstIndex + command.indexCount; ++i) {
            ASSERT_LT(command.baseVertex + draw2d.indices[i], draw2d.vertices.size());
        }
    }
}

TEST_F(DebugUI, ARegisteredPanelIsCalledAndItsWidgetsAreDrawn) {
    Probe_t probe;
    ASSERT_TRUE(debugUI->registerPanel("Probe", &drawProbe, &probe));
    EXPECT_FALSE(debugUI->registerPanel("Probe", &drawProbe, &probe));  // names are unique
    frame();
    EXPECT_EQ(probe.calls, 0);  // registered, not shown

    debugUI->setPanelShown("Probe", true);
    EXPECT_TRUE(debugUI->panelShown("Probe"));
    frames(2);
    EXPECT_EQ(probe.calls, 2);
    ASSERT_EQ(draw2d.submits, 1);
    ASSERT_GT(probe.textMax.x, probe.textMin.x);
    const bool textDrawn = std::ranges::any_of(draw2d.vertices, [&](const Draw2DVertex_t& vertex) {
        return vertex.position.x >= probe.textMin.x && vertex.position.x <= probe.textMax.x && vertex.position.y >= probe.textMin.y &&
               vertex.position.y <= probe.textMax.y;
    });
    EXPECT_TRUE(textDrawn);

    debugUI->unregisterPanel("Probe");
    frame();
    EXPECT_EQ(probe.calls, 2);
}

TEST_F(DebugUI, HiddenOrDisabledSubmitsNothing) {
    debugUI->setVisible(false);
    EXPECT_FALSE(debugUI->visible());
    frames(2);
    EXPECT_EQ(draw2d.submits, 0);
    EXPECT_FALSE(debugUI->wantsMouse());
    EXPECT_FALSE(debugUI->wantsKeyboard());

    debugUI->setVisible(true);
    ASSERT_TRUE(vars->set("debugui_enable", false).has_value());
    vars->commit();
    frames(2);
    EXPECT_EQ(draw2d.submits, 0);

    ASSERT_TRUE(vars->set("debugui_enable", true).has_value());
    vars->commit();
    frame();
    EXPECT_EQ(draw2d.submits, 1);
}

TEST_F(DebugUI, InputCaptureFollowsPostedEvents) {
    frame();
    moveMouse(10.0f, 5.0f);  // over the menu bar
    frames(3);
    EXPECT_TRUE(debugUI->wantsMouse());

    moveMouse(390.0f, 290.0f);  // empty corner
    frames(3);
    EXPECT_FALSE(debugUI->wantsMouse());

    EXPECT_FALSE(debugUI->wantsKeyboard());
    debugUI->setPanelShown("Console", true);  // its input line takes the keyboard when it appears
    frames(3);
    EXPECT_TRUE(debugUI->wantsKeyboard());

    debugUI->setVisible(false);
    EXPECT_FALSE(debugUI->wantsKeyboard());
}

TEST_F(DebugUI, VariablesPanelChangesAVariable) {
    debugUI->setPanelShown("Variables", true);
    frames(3);  // the filter box has the keyboard
    pressKey(SDL_SCANCODE_TAB, SDLK_TAB);  // to the first value: aaa_name
    typeText("typed");
    pressKey(SDL_SCANCODE_RETURN, SDLK_RETURN);
    vars->commit();
    EXPECT_EQ(vars->getString("aaa_name"), "typed");
}

TEST_F(DebugUI, ConsoleExecutesALine) {
    debugUI->setPanelShown("Console", true);
    frames(3);
    typeText("aaa_name console");
    pressKey(SDL_SCANCODE_RETURN, SDLK_RETURN);
    vars->commit();
    EXPECT_EQ(vars->getString("aaa_name"), "console");
}

TEST_F(DebugUI, LayoutIsSavedAndLoaded) {
    Probe_t probe;
    ASSERT_TRUE(debugUI->registerPanel("Probe", &drawProbe, &probe));
    debugUI->setPanelShown("Probe", true);
    frames(2);
    ASSERT_TRUE(debugUI->saveLayout());
    const std::string layout = layoutText();
    EXPECT_NE(layout.find("[Window][Probe]"), std::string::npos) << layout;
    EXPECT_NE(layout.find("[DebugUI][Panels]"), std::string::npos) << layout;
    EXPECT_NE(layout.find("Probe=1"), std::string::npos) << layout;
    EXPECT_NE(layout.find("Variables=0"), std::string::npos) << layout;

    // A new session: the show flag waits for the panel to be registered again.
    debugUI->shutdown();
    ASSERT_TRUE(start());
    EXPECT_FALSE(debugUI->panelShown("Probe"));
    ASSERT_TRUE(debugUI->registerPanel("Probe", &drawProbe, &probe));
    EXPECT_TRUE(debugUI->panelShown("Probe"));
    EXPECT_FALSE(debugUI->panelShown("Variables"));
    probe.calls = 0;
    frame();
    EXPECT_EQ(probe.calls, 1);
}

TEST_F(DebugUI, TheProfilerPanelDrawsScopesAndCounters) {
    IProfiler* profiler = e2e::host().profiler();
    ASSERT_NE(profiler, nullptr);
    ASSERT_TRUE(profiler->attachDebugUI(debugUI));
    debugUI->setPanelShown("Profiler", true);
    profiler->clear();
    frame();
    ImGui::SetWindowSize("Profiler", ImVec2{390.0f, 800.0f});  // nothing is scrolled out
    frames(2);
    const std::size_t emptyPanel = draw2d.vertices.size();

    profiler->setRecording(true);
    ZIGZAG_PROFILE_FRAME();
    {
        ZIGZAG_PROFILE_SCOPE("outer");
        ZIGZAG_PROFILE_SCOPE("inner");
        ZIGZAG_PROFILE_COUNTER("things", 3);
    }
    ZIGZAG_PROFILE_FRAME();
    frames(3);
    EXPECT_GT(draw2d.vertices.size(), emptyPanel);
    profiler->setRecording(false);
    frames(2);  // paused: the frame slider
    EXPECT_GT(draw2d.vertices.size(), emptyPanel);

    ASSERT_TRUE(profiler->attachDebugUI(nullptr));
    EXPECT_FALSE(debugUI->panelShown("Profiler"));
    profiler->clear();
}

TEST_F(DebugUI, FontAtlasTextureIsCreatedOnce) {
    debugUI->setPanelShown("Threads", true);
    frames(5);
    EXPECT_EQ(draw2d.created, 1);
    EXPECT_EQ(draw2d.lastFormat, EDraw2DFormat::kRgba8);
    debugUI->shutdown();
    EXPECT_EQ(draw2d.destroyed, draw2d.created);
}

}  // namespace
