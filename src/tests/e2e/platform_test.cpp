#include "engine/interface/i_platform.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

// The tests play the part of the devices: they put SDL events into the queue platform.dll reads from.
// (Engine and user code never include SDL; only platform.dll and this file do.)
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <filesystem>

namespace {

using namespace zigzag;

IPlatform* platformModule() {
    return e2e::interfaceOf<IPlatform>("platform", kPlatformInterface);
}

// --- no window needed -------------------------------------------------------------------------------------------

class System : public testing::Test {
protected:
    void SetUp() override {
        platform = platformModule();
        ASSERT_NE(platform, nullptr);
    }

    IPlatform* platform = nullptr;
};

TEST_F(System, KnowsWhatItRunsOn) {
    EXPECT_STRNE(platform->platformName(), "");
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    EXPECT_EQ(platform->platform(), EPlatform::kMacOS);
    EXPECT_FALSE(platform->isMobile());
#elif defined(_WIN32)
    EXPECT_EQ(platform->platform(), EPlatform::kWindows);
    EXPECT_FALSE(platform->isMobile());
#endif
    EXPECT_EQ(platform->isMobile(), platform->platform() == EPlatform::kAndroid || platform->platform() == EPlatform::kIOS);
}

TEST_F(System, ReportsTheMachine) {
    EXPECT_GT(platform->cpuCount(), 0);
    EXPECT_GT(platform->systemRamMb(), 0);
    const PowerInfo_t power = platform->powerInfo();
    EXPECT_GE(power.percent, -1);
    EXPECT_LE(power.percent, 100);
}

TEST_F(System, ClockOnlyGoesForward) {
    const uint64_t first = platform->ticksNs();
    const uint64_t second = platform->ticksNs();
    EXPECT_GE(second, first);
}

TEST_F(System, BasePathExistsAndPrefPathIsCreated) {
    EXPECT_TRUE(std::filesystem::exists(platform->basePath()));

    const std::string pref = platform->prefPath("zigzag", "e2e_tests");
    ASSERT_FALSE(pref.empty());
    EXPECT_TRUE(std::filesystem::is_directory(pref));
    std::filesystem::remove(pref);  // only if empty: leaves nothing behind
}

TEST_F(System, LocalesLookLikeLanguageTags) {
    for (const std::string& locale : platform->preferredLocales()) {
        EXPECT_GE(locale.size(), 2u) << locale;
        EXPECT_FALSE(locale.ends_with("-")) << locale;
    }
}

TEST_F(System, WithoutAWindowQueriesGiveEmptyAnswers) {
    ASSERT_FALSE(platform->hasWindow());
    EXPECT_EQ(platform->nativeWindow(), nullptr);
    EXPECT_EQ(platform->drawableSize(), glm::ivec2{0});
    EXPECT_FLOAT_EQ(platform->pixelDensity(), 1.0f);
    EXPECT_FALSE(platform->windowFocused());
    EXPECT_FALSE(platform->setWindowMode(EWindowMode::kBorderless));
    EXPECT_FALSE(platform->textInputActive());
    platform->setTitle("nobody");  // must not crash
    platform->minimizeWindow();
}

// --- needs the video system (a display) --------------------------------------------------------------------------

class Desktop : public testing::Test {
protected:
    void SetUp() override {
        platform = platformModule();
        ASSERT_NE(platform, nullptr);
        if (!platform->initialize() || platform->displays().empty()) {
            GTEST_SKIP() << "no display";
        }
    }

    void TearDown() override {
        if (platform != nullptr) {
            platform->shutdown();
        }
    }

    IPlatform* platform = nullptr;
};

TEST_F(Desktop, DisplaysAreDescribed) {
    const std::vector<DisplayInfo_t> displays = platform->displays();
    EXPECT_EQ(std::ranges::count(displays, true, &DisplayInfo_t::primary), 1);
    for (const DisplayInfo_t& display : displays) {
        EXPECT_GT(display.bounds.size.x, 0);
        EXPECT_GT(display.bounds.size.y, 0);
        EXPECT_LE(display.usableBounds.size.y, display.bounds.size.y);
        EXPECT_GT(display.contentScale, 0.0f);
        EXPECT_GT(display.desktopMode.width, 0);
        EXPECT_GE(display.desktopMode.pixelDensity, 1.0f);
    }
}

TEST_F(Desktop, DisplayModesHaveSizes) {
    for (const DisplayMode_t& mode : platform->displayModes(0)) {
        EXPECT_GT(mode.width, 0);
        EXPECT_GT(mode.height, 0);
    }
    EXPECT_NO_THROW(std::ignore = platform->displayModes(99));  // unknown index: answered for the primary display
}

TEST_F(Desktop, ClipboardRoundTrip) {
    const std::string before = platform->clipboardText();
    ASSERT_TRUE(platform->setClipboardText("zigzag clipboard ğüş"));
    EXPECT_EQ(platform->clipboardText(), "zigzag clipboard ğüş");
    platform->setClipboardText(before.c_str());  // give the user's clipboard back
}

TEST_F(Desktop, InitializeTwiceIsFine) {
    EXPECT_TRUE(platform->initialize());
}

// --- a real window --------------------------------------------------------------------------------------------

class PlatformWindow : public testing::Test {
protected:
    void SetUp() override {
        platform = platformModule();
        ASSERT_NE(platform, nullptr);
        if (!platform->createWindow({.title = "zigzag platform test", .width = 400, .height = 300, .resizable = true, .hidden = true})) {
            GTEST_SKIP() << "no display: window could not be created";
        }
        std::ignore = platform->pollEvents();  // drop the events of the window opening
    }

    void TearDown() override {
        if (platform != nullptr) {
            platform->setEventHook(nullptr, nullptr);
            platform->setLifecycleHook(nullptr, nullptr);
            platform->shutdown();
        }
    }

    static void push(SDL_Event event) { ASSERT_TRUE(SDL_PushEvent(&event)) << SDL_GetError(); }

    static void pushKey(SDL_Scancode scancode, bool down, bool repeat = false) {
        SDL_Event event{};
        event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        event.key.scancode = scancode;
        event.key.down = down;
        event.key.repeat = repeat;
        push(event);
    }

    static void pushMouseButton(uint8_t button, bool down) {
        SDL_Event event{};
        event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.button = button;
        event.button.down = down;
        push(event);
    }

    static void pushFinger(Uint32 type, SDL_FingerID finger, float x, float y) {
        SDL_Event event{};
        event.type = type;
        event.tfinger.fingerID = finger;
        event.tfinger.x = x;
        event.tfinger.y = y;
        event.tfinger.pressure = 1.0f;
        push(event);
    }

    IPlatform* platform = nullptr;
};

TEST_F(PlatformWindow, SizesAreInPointsAndPixels) {
    EXPECT_TRUE(platform->hasWindow());
    EXPECT_NE(platform->nativeWindow(), nullptr);
    EXPECT_EQ(platform->windowSize(), (glm::ivec2{400, 300}));
    EXPECT_GE(platform->pixelDensity(), 1.0f);
    EXPECT_EQ(glm::vec2{platform->drawableSize()}, glm::vec2{platform->windowSize()} * platform->pixelDensity());
    EXPECT_GE(platform->displayScale(), platform->pixelDensity());
}

TEST_F(PlatformWindow, SafeAreaIsInsideTheDrawable) {
    const Rect_t area = platform->safeArea();
    EXPECT_GE(area.position.x, 0);
    EXPECT_GE(area.position.y, 0);
    EXPECT_GT(area.size.x, 0);
    EXPECT_LE(area.position.x + area.size.x, platform->drawableSize().x);
    EXPECT_LE(area.position.y + area.size.y, platform->drawableSize().y);
}

TEST_F(PlatformWindow, CanBeResizedAndMoved) {
    platform->setWindowSize({500, 350});
    EXPECT_EQ(platform->windowSize(), (glm::ivec2{500, 350}));
    EXPECT_TRUE(platform->pollEvents().resized);

    const glm::ivec2 target = platform->displays().front().usableBounds.position + glm::ivec2{60, 80};
    platform->setWindowPosition(target);
    EXPECT_EQ(platform->windowPosition(), target);
}

TEST_F(PlatformWindow, StartsWindowedOnAKnownDisplay) {
    EXPECT_EQ(platform->windowMode(), EWindowMode::kWindowed);
    EXPECT_GE(platform->windowDisplay(), 0);
    EXPECT_LT(platform->windowDisplay(), static_cast<int>(platform->displays().size()));
}

TEST_F(PlatformWindow, HideAndShow) {
    platform->setOpacity(0.0f);  // shown to the system, not to the user
    platform->showWindow();
    EXPECT_TRUE(platform->windowVisible());
    platform->hideWindow();
    EXPECT_FALSE(platform->windowVisible());
    platform->showWindow();
    EXPECT_TRUE(platform->windowVisible());
}

TEST_F(PlatformWindow, CreatedHiddenStaysHiddenUntilShown) {
    platform->destroyWindow();
    ASSERT_TRUE(platform->createWindow({.width = 200, .height = 100, .hidden = true}));
    EXPECT_FALSE(platform->windowVisible());
    EXPECT_EQ(platform->windowSize(), (glm::ivec2{200, 100}));
}

// The window is made at its place, not made in a corner and moved there (which shows as a jump on screen).
TEST_F(PlatformWindow, IsCentredOnItsDisplayFromTheStart) {
    platform->destroyWindow();
    ASSERT_TRUE(platform->createWindow({.width = 200, .height = 100, .hidden = true}));
    const std::vector<DisplayInfo_t> displays = platform->displays();
    const int index = platform->windowDisplay();
    ASSERT_GE(index, 0);
    ASSERT_LT(static_cast<std::size_t>(index), displays.size());
    const Rect_t& bounds = displays[static_cast<std::size_t>(index)].bounds;
    const glm::ivec2 centre = platform->windowPosition() + platform->windowSize() / 2;
    const glm::ivec2 expected = bounds.position + bounds.size / 2;
    // The system may shift a window by the height of its title bar or menu bar.
    EXPECT_NEAR(centre.x, expected.x, 2);
    EXPECT_NEAR(centre.y, expected.y, 60);
}

TEST_F(PlatformWindow, LookSettingsAreAccepted) {
    platform->setTitle("renamed");
    platform->setOpacity(0.5f);
    platform->setDecorated(false);
    platform->setDecorated(true);
    platform->setAlwaysOnTop(true);
    platform->setAlwaysOnTop(false);
    platform->setMinimumSize({100, 100});
    const std::array<std::byte, 2 * 2 * 4> icon{};
    platform->setIcon(2, 2, icon);
    platform->setIcon(64, 64, icon);  // too few pixels for the size: ignored, not read out of bounds
    for (int i = 0; i <= static_cast<int>(ECursor::kResizeDiagonalUp); ++i) {
        platform->setCursor(static_cast<ECursor>(i));
    }
    platform->setCursorVisible(false);
    platform->setCursorVisible(true);
    SUCCEED();
}

TEST_F(PlatformWindow, KeyEdgesLastOnePoll) {
    pushKey(SDL_SCANCODE_W, true);
    std::ignore = platform->pollEvents();
    EXPECT_TRUE(platform->keyPressedByName("W"));
    EXPECT_FALSE(platform->keyReleasedByName("W"));
    EXPECT_FALSE(platform->keyPressedByName("S"));

    pushKey(SDL_SCANCODE_W, false);
    std::ignore = platform->pollEvents();
    EXPECT_FALSE(platform->keyPressedByName("W"));
    EXPECT_TRUE(platform->keyReleasedByName("W"));

    std::ignore = platform->pollEvents();
    EXPECT_FALSE(platform->keyReleasedByName("W"));
}

TEST_F(PlatformWindow, KeyRepeatIsNotANewPress) {
    pushKey(SDL_SCANCODE_SPACE, true, true);
    std::ignore = platform->pollEvents();
    EXPECT_FALSE(platform->keyPressedByName("Space"));
}

TEST_F(PlatformWindow, UnknownKeyNamesAreNeverDown) {
    EXPECT_FALSE(platform->keyDownByName("NoSuchKey"));
    EXPECT_FALSE(platform->keyPressedByName("NoSuchKey"));
    EXPECT_FALSE(platform->keyDownByName("Gamepad nosuchbutton"));
}

TEST_F(PlatformWindow, MouseButtonsHaveNamesToo) {
    pushMouseButton(SDL_BUTTON_LEFT, true);
    pushMouseButton(SDL_BUTTON_X2, true);
    std::ignore = platform->pollEvents();
    EXPECT_TRUE(platform->keyPressedByName("Mouse1"));
    EXPECT_TRUE(platform->keyPressedByName("Mouse5"));
    EXPECT_FALSE(platform->keyPressedByName("Mouse2"));

    pushMouseButton(SDL_BUTTON_LEFT, false);
    std::ignore = platform->pollEvents();
    EXPECT_TRUE(platform->keyReleasedByName("Mouse1"));
}

TEST_F(PlatformWindow, MouseMotionAndWheelAddUp) {
    for (int i = 0; i < 2; ++i) {
        SDL_Event motion{};
        motion.type = SDL_EVENT_MOUSE_MOTION;
        motion.motion.xrel = 3.0f;
        motion.motion.yrel = -1.5f;
        push(motion);
    }
    SDL_Event wheel{};
    wheel.type = SDL_EVENT_MOUSE_WHEEL;
    wheel.wheel.y = 2.0f;
    push(wheel);

    const PlatformEvents_t events = platform->pollEvents();
    EXPECT_FLOAT_EQ(events.mouseDeltaX, 6.0f);
    EXPECT_FLOAT_EQ(events.mouseDeltaY, -3.0f);
    EXPECT_FLOAT_EQ(events.wheel.y, 2.0f);
    EXPECT_FLOAT_EQ(platform->pollEvents().mouseDeltaX, 0.0f);  // nothing carries over
}

TEST_F(PlatformWindow, TypedTextArrivesAsUtf8) {
    platform->startTextInput();
    EXPECT_TRUE(platform->textInputActive());
    for (const char* piece : {"mer", "haba ğ"}) {
        SDL_Event event{};
        event.type = SDL_EVENT_TEXT_INPUT;
        event.text.text = piece;
        push(event);
    }
    EXPECT_EQ(platform->pollEvents().text, "merhaba ğ");
    platform->stopTextInput();
    EXPECT_FALSE(platform->textInputActive());
}

TEST_F(PlatformWindow, TouchesAreTrackedInPixels) {
    const glm::vec2 size{platform->drawableSize()};
    pushFinger(SDL_EVENT_FINGER_DOWN, 7, 0.5f, 0.25f);
    PlatformEvents_t events = platform->pollEvents();
    ASSERT_EQ(events.touches.size(), 1u);
    EXPECT_EQ(events.touches[0].phase, ETouchPhase::kDown);
    EXPECT_EQ(events.touches[0].point.finger, 7u);
    EXPECT_FLOAT_EQ(events.touches[0].point.position.x, size.x * 0.5f);
    EXPECT_FLOAT_EQ(events.touches[0].point.position.y, size.y * 0.25f);
    ASSERT_EQ(platform->touches().size(), 1u);

    pushFinger(SDL_EVENT_FINGER_DOWN, 8, 0.1f, 0.1f);
    pushFinger(SDL_EVENT_FINGER_MOTION, 7, 0.75f, 0.25f);
    events = platform->pollEvents();
    EXPECT_EQ(events.touches.size(), 2u);
    EXPECT_EQ(platform->touches().size(), 2u);

    pushFinger(SDL_EVENT_FINGER_UP, 7, 0.75f, 0.25f);
    pushFinger(SDL_EVENT_FINGER_CANCELED, 8, 0.1f, 0.1f);
    events = platform->pollEvents();
    EXPECT_EQ(events.touches.back().phase, ETouchPhase::kCancel);
    EXPECT_TRUE(platform->touches().empty());
}

TEST_F(PlatformWindow, WindowAndAppEventsBecomeFlags) {
    for (const Uint32 type : {SDL_EVENT_WINDOW_FOCUS_LOST, SDL_EVENT_WINDOW_MINIMIZED, SDL_EVENT_WINDOW_RESTORED, SDL_EVENT_WINDOW_FOCUS_GAINED,
                              SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED, SDL_EVENT_DID_ENTER_BACKGROUND, SDL_EVENT_DID_ENTER_FOREGROUND,
                              SDL_EVENT_LOW_MEMORY, SDL_EVENT_SYSTEM_THEME_CHANGED}) {
        SDL_Event event{};
        event.type = type;
        push(event);
    }
    const PlatformEvents_t events = platform->pollEvents();
    EXPECT_TRUE(events.focusLost);
    EXPECT_TRUE(events.focusGained);
    EXPECT_TRUE(events.minimized);
    EXPECT_TRUE(events.restored);
    EXPECT_TRUE(events.displayChanged);
    EXPECT_TRUE(events.enteredBackground);
    EXPECT_TRUE(events.enteredForeground);
    EXPECT_TRUE(events.lowMemory);
    EXPECT_TRUE(events.themeChanged);
    EXPECT_FALSE(events.quit);
}

TEST_F(PlatformWindow, QuitAndCloseBothAskToQuit) {
    SDL_Event event{};
    event.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    push(event);
    EXPECT_TRUE(platform->pollEvents().quit);
    event.type = SDL_EVENT_QUIT;
    push(event);
    EXPECT_TRUE(platform->pollEvents().quit);
    EXPECT_FALSE(platform->pollEvents().quit);
}

TEST_F(PlatformWindow, DroppedFilesAreListed) {
    SDL_Event event{};
    event.type = SDL_EVENT_DROP_FILE;
    event.drop.data = "/tmp/dropped.png";
    push(event);
    const PlatformEvents_t events = platform->pollEvents();
    ASSERT_EQ(events.droppedFiles.size(), 1u);
    EXPECT_EQ(events.droppedFiles[0], "/tmp/dropped.png");
}

TEST_F(PlatformWindow, EventHookSeesEveryEvent) {
    int seen = 0;
    platform->setEventHook([](const void* event, void* user) {
        if (static_cast<const SDL_Event*>(event)->type == SDL_EVENT_KEY_DOWN) {
            ++*static_cast<int*>(user);
        }
    }, &seen);
    pushKey(SDL_SCANCODE_A, true);
    pushKey(SDL_SCANCODE_B, true);
    std::ignore = platform->pollEvents();
    EXPECT_EQ(seen, 2);
}

// Phones freeze the app right after these, so the hook runs when the event is posted, not at the next poll.
TEST_F(PlatformWindow, LifecycleHookRunsImmediately) {
    std::vector<EAppEvent> seen;
    platform->setLifecycleHook([](EAppEvent event, void* user) { static_cast<std::vector<EAppEvent>*>(user)->push_back(event); }, &seen);
    for (const Uint32 type : {SDL_EVENT_WILL_ENTER_BACKGROUND, SDL_EVENT_DID_ENTER_FOREGROUND, SDL_EVENT_LOW_MEMORY}) {
        SDL_Event event{};
        event.type = type;
        push(event);
    }
    EXPECT_EQ(seen, (std::vector<EAppEvent>{EAppEvent::kEnteringBackground, EAppEvent::kEnteredForeground, EAppEvent::kLowMemory}));
}

TEST_F(PlatformWindow, RelativeMouseCanBeSwitched) {
    platform->setRelativeMouse(true);
    EXPECT_TRUE(platform->relativeMouse());
    platform->setRelativeMouse(false);
    EXPECT_FALSE(platform->relativeMouse());
}

TEST_F(PlatformWindow, UnknownGamepadIsSilent) {
    constexpr GamepadId_t kNobody = 987654;
    EXPECT_EQ(platform->gamepadName(kNobody), "");
    EXPECT_FALSE(platform->gamepadButton(kNobody, EGamepadButton::kSouth));
    EXPECT_FLOAT_EQ(platform->gamepadAxis(kNobody, EGamepadAxis::kLeftX), 0.0f);
    EXPECT_FALSE(platform->rumbleGamepad(kNobody, 1.0f, 1.0f, 0.1f));
}

// Whatever is plugged into this machine must be described consistently.
TEST_F(PlatformWindow, ConnectedGamepadsAnswer) {
    for (const GamepadId_t gamepad : platform->gamepads()) {
        EXPECT_NE(gamepad, 0u);
        EXPECT_FALSE(platform->gamepadName(gamepad).empty());
        const float axis = platform->gamepadAxis(gamepad, EGamepadAxis::kLeftTrigger);
        EXPECT_GE(axis, 0.0f);
        EXPECT_LE(axis, 1.0f);
    }
}

}  // namespace
