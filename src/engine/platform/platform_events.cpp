#include "engine/platform/platform.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <utility>

namespace zigzag {

PlatformEvents_t CPlatform::pollEvents() {
    PlatformEvents_t events;
    m_keysPressed.reset();
    m_keysReleased.reset();
    m_mousePressed.reset();
    m_mouseReleased.reset();
    m_padPressed.reset();
    m_padReleased.reset();

    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (m_hook != nullptr) {
            m_hook(&event, m_hookUser);
        }
        handleEvent(event, events);
    }

    const std::scoped_lock lock{m_dialogMutex};
    events.dialogClosed = std::exchange(m_dialogClosed, false);
    events.dialogFiles = std::exchange(m_dialogFiles, {});
    return events;
}

void CPlatform::handleEvent(const SDL_Event& event, PlatformEvents_t& events) {
    switch (event.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_TERMINATING:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            events.quit = true;
            break;

        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: events.resized = true; break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED: events.focusGained = true; break;
        case SDL_EVENT_WINDOW_FOCUS_LOST: events.focusLost = true; break;
        case SDL_EVENT_WINDOW_MINIMIZED: events.minimized = true; break;
        case SDL_EVENT_WINDOW_RESTORED: events.restored = true; break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        case SDL_EVENT_DISPLAY_ORIENTATION:
            events.displayChanged = true;
            break;

        case SDL_EVENT_DID_ENTER_BACKGROUND: events.enteredBackground = true; break;
        case SDL_EVENT_DID_ENTER_FOREGROUND: events.enteredForeground = true; break;
        case SDL_EVENT_LOW_MEMORY: events.lowMemory = true; break;
        case SDL_EVENT_SYSTEM_THEME_CHANGED: events.themeChanged = true; break;

        case SDL_EVENT_KEY_DOWN:
            if (event.key.scancode < m_keysPressed.size() && !event.key.repeat) {
                m_keysPressed.set(event.key.scancode);
            }
            break;
        case SDL_EVENT_KEY_UP:
            if (event.key.scancode < m_keysReleased.size()) {
                m_keysReleased.set(event.key.scancode);
            }
            break;
        case SDL_EVENT_TEXT_INPUT:
            events.text += event.text.text;
            break;

        case SDL_EVENT_MOUSE_MOTION:
            events.mouseDeltaX += event.motion.xrel;
            events.mouseDeltaY += event.motion.yrel;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            events.wheel += glm::vec2{event.wheel.x, event.wheel.y};
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (event.button.button < m_mousePressed.size()) {
                m_mousePressed.set(event.button.button);
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (event.button.button < m_mouseReleased.size()) {
                m_mouseReleased.set(event.button.button);
            }
            break;

        case SDL_EVENT_GAMEPAD_ADDED:
            openGamepad(event.gdevice.which);
            events.gamepadsChanged = true;
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (const auto found = m_gamepads.find(event.gdevice.which); found != m_gamepads.end()) {
                SDL_CloseGamepad(found->second);
                m_gamepads.erase(found);
                std::erase(m_gamepadOrder, event.gdevice.which);
            }
            events.gamepadsChanged = true;
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: {
            // Edges are kept only for the first gamepad: it is the one the "Gamepad ..." key names talk about.
            const bool first = !m_gamepadOrder.empty() && m_gamepadOrder.front() == event.gbutton.which;
            if (first && event.gbutton.button < m_padPressed.size()) {
                (event.gbutton.down ? m_padPressed : m_padReleased).set(event.gbutton.button);
            }
            break;
        }

        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: {
            const ETouchPhase phase = event.type == SDL_EVENT_FINGER_DOWN     ? ETouchPhase::kDown
                                      : event.type == SDL_EVENT_FINGER_MOTION ? ETouchPhase::kMove
                                      : event.type == SDL_EVENT_FINGER_UP     ? ETouchPhase::kUp
                                                                              : ETouchPhase::kCancel;
            const TouchPoint_t point{.finger = event.tfinger.fingerID,
                                     .position = fingerPosition(event.tfinger.x, event.tfinger.y),
                                     .pressure = event.tfinger.pressure};
            events.touches.push_back({.phase = phase, .point = point, .delta = fingerPosition(event.tfinger.dx, event.tfinger.dy)});

            // The list of fingers that are down right now.
            std::erase_if(m_touches, [&point](const TouchPoint_t& touch) { return touch.finger == point.finger; });
            if (phase == ETouchPhase::kDown || phase == ETouchPhase::kMove) {
                m_touches.push_back(point);
            }
            break;
        }

        case SDL_EVENT_DROP_FILE:
            if (event.drop.data != nullptr) {
                events.droppedFiles.emplace_back(event.drop.data);
            }
            break;

        default:
            break;
    }
}

void CPlatform::setEventHook(PlatformEventFn hook, void* user) {
    m_hook = hook;
    m_hookUser = user;
}

void CPlatform::setLifecycleHook(PlatformLifecycleFn hook, void* user) {
    m_lifecycleHook = hook;
    m_lifecycleUser = user;
}

void CPlatform::onLifecycleEvent(const SDL_Event& event) {
    if (m_lifecycleHook == nullptr) {
        return;
    }
    switch (event.type) {
        case SDL_EVENT_WILL_ENTER_BACKGROUND: m_lifecycleHook(EAppEvent::kEnteringBackground, m_lifecycleUser); break;
        case SDL_EVENT_DID_ENTER_FOREGROUND: m_lifecycleHook(EAppEvent::kEnteredForeground, m_lifecycleUser); break;
        case SDL_EVENT_LOW_MEMORY: m_lifecycleHook(EAppEvent::kLowMemory, m_lifecycleUser); break;
        case SDL_EVENT_TERMINATING: m_lifecycleHook(EAppEvent::kTerminating, m_lifecycleUser); break;
        default: break;
    }
}

}  // namespace zigzag
