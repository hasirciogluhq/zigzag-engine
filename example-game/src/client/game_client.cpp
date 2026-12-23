#include "client/game_client.hpp"

#include "engine/interface/i_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

#include <glm/geometric.hpp>
#include <imgui.h>

namespace game {
namespace {

constexpr float kMouseRadiansPerCount = 0.0022f;
constexpr float kErrorFadeSeconds = 0.1f;   // how fast a prediction correction is blended away
constexpr float kErrorSnapDistance = 2.0f;  // larger corrections (a teleport, a respawn) are shown at once
constexpr float kCrouchEyeHeight = 1.0f;
constexpr float kFreeCamSpeed = 10.0f;
constexpr std::size_t kFeedLines = 6;

struct Bind_t {
    const char* name;
    const char* key;
    const char* description;
};

// Every action and its default key (platform key names). Rebind in the console: `bind_jump "Left Alt"`.
constexpr std::array kBinds{
    Bind_t{"bind_forward", "W", "Move forward"},
    Bind_t{"bind_back", "S", "Move backward"},
    Bind_t{"bind_left", "A", "Strafe left"},
    Bind_t{"bind_right", "D", "Strafe right"},
    Bind_t{"bind_attack", "Mouse1", "Fire"},
    Bind_t{"bind_jump", "Space", "Jump (also ends a slide)"},
    Bind_t{"bind_crouch", "C", "Crouch; out of a sprint: slide"},
    Bind_t{"bind_sprint", "Left Shift", "Sprint (forward only)"},
    Bind_t{"bind_scoreboard", "Tab", "Show the scoreboard while held"},
    Bind_t{"bind_freecam", "F", "Toggle the free camera"},
    Bind_t{"bind_console", "`", "Toggle the developer UI (console, variables)"},
    Bind_t{"bind_spectate", "V", "Watch the next character"},
    Bind_t{"bind_takeover", "T", "Take over the watched bot"},
    Bind_t{"bind_release", "R", "Go back to the own character"},
};

}  // namespace

void CGameClient::defineVars() {
    using zigzag::EVarFlags;
    using zigzag::VarValue_t;
    defineSharedVars(*m_vars);  // the server's values arrive in the kServer layer
    for (const Bind_t& bind : kBinds) {
        m_vars->define({.name = bind.name, .description = bind.description, .defaultValue = VarValue_t{std::string{bind.key}},
                        .flags = EVarFlags::kArchive});
    }
    m_vars->define({.name = "cl_name", .description = "Player name shown to the server", .defaultValue = VarValue_t{std::string{"player"}},
                    .flags = EVarFlags::kArchive});
    m_vars->define({.name = "cl_sensitivity", .description = "Mouse sensitivity", .defaultValue = VarValue_t{1.0f},
                    .flags = EVarFlags::kArchive, .minimum = 0.05f, .maximum = 20.0f});
    m_vars->define({.name = "cl_fov", .description = "Vertical field of view (degrees)", .defaultValue = VarValue_t{75.0f},
                    .flags = EVarFlags::kArchive, .minimum = 40.0f, .maximum = 120.0f});
    m_vars->define({.name = "cl_nametags", .description = "Draw names above characters", .defaultValue = VarValue_t{true},
                    .flags = EVarFlags::kArchive});

    // Console commands. The ones the server judges are only passed on (IEngineToClient::serverCommand).
    m_vars->defineCommand("spectate", "Watch a pawn: spectate [pawn]", [](std::span<const std::string> args, void* user) {
        return static_cast<CGameClient*>(user)->forward("spectate", args);
    }, this);
    m_vars->defineCommand("takeover", "Drive the watched bot", [](std::span<const std::string> args, void* user) {
        return static_cast<CGameClient*>(user)->forward("takeover", args);
    }, this);
    m_vars->defineCommand("release", "Back to the own character", [](std::span<const std::string> args, void* user) {
        return static_cast<CGameClient*>(user)->forward("release", args);
    }, this);
    m_vars->defineCommand("pawns", "List the characters", [](std::span<const std::string> args, void* user) {
        return static_cast<CGameClient*>(user)->forward("pawns", args);
    }, this);
    m_vars->defineCommand("name", "Change the player name: name <name>", [](std::span<const std::string> args, void* user) {
        return static_cast<CGameClient*>(user)->forward("name", args);
    }, this);
    m_vars->defineCommand("disconnect", "Leave the server", [](std::span<const std::string>, void* user) {
        static_cast<CGameClient*>(user)->m_session->disconnect();
        return std::string{"disconnected"};
    }, this);
    m_vars->defineCommand("quit", "Leave the game", [](std::span<const std::string>, void* user) {
        static_cast<CGameClient*>(user)->m_quit = true;
        return std::string{};
    }, this);
}

std::string CGameClient::forward(const char* command, std::span<const std::string> args) {
    std::string line{command};
    for (const std::string& arg : args) {
        line += ' ' + arg;
    }
    return m_session->serverCommand(line) ? std::string{} : std::string{"not connected"};
}

bool CGameClient::start(const ClientDesc_t& desc) {
    m_desc = desc;
    m_vars = desc.vars;
    m_tick = desc.tickSeconds;
    defineVars();
    m_vars->commit();

    m_session = desc.engine->createClient();
    zigzag::IReplicationClient* replication = desc.replication->createClient({.tickSeconds = m_tick, .vars = m_vars});
    if (!m_session->initialize({.network = desc.network, .vars = m_vars, .replication = replication, .protocol = kProtocol})) {
        ZIGZAG_LOG_ERROR("client", "the session could not be set up");
        return false;
    }
    for (const zigzag::ComponentDesc_t& component : componentDescs()) {
        m_session->defineComponent(component);
    }
    m_prediction = desc.replication->createPrediction(m_vars);
    m_prediction->setStep(&CGameClient::predictStep, this);
    m_prediction->setEqual(&CGameClient::predictEqual, this);

    loadScene();
    buildUi();
    desc.debugui->registerPanel("Game", &CGameClient::drawDebugPanel, this);
    desc.platform->setRelativeMouse(true);
    return true;
}

bool CGameClient::connect(const std::string& host, uint16_t port) {
    // Who we are is the game's business: this one only sends a name. The server answers accept or reject.
    const std::string name = m_vars->getString("cl_name");
    const std::span<const uint8_t> connectData{reinterpret_cast<const uint8_t*>(name.data()), name.size()};
    return m_session->connect(host, port, connectData);
}

void CGameClient::stop() {
    if (m_session != nullptr && m_session->state() != zigzag::EClientState::kDisconnected) {
        m_session->disconnect();
    }
    m_desc.debugui->unregisterPanel("Game");
    for (auto& [entity, visual] : m_propVisuals) {
        m_desc.animation->destroyAnimator(visual.animator);
    }
    m_propVisuals.clear();
    if (m_physics != nullptr) {
        m_desc.physics->destroyWorld(m_physics);
        m_physics = nullptr;
    }
}

bool CGameClient::frame(float dt, const zigzag::PlatformEvents_t& events) {
    m_time += static_cast<double>(dt);
    m_session->update(m_time);  // variables commit, the network is read, snapshots are acknowledged
    handleEvents();
    syncMap();
    updateUi(dt, events);
    updateInput(dt, events);
    m_session->sample(m_time, m_records);  // everyone else, interpolated by the engine
    readRecords();
    updateCamera(dt);
    updateEffects(dt);
    drawScene(dt);
    return !m_quit;
}

void CGameClient::handleEvents() {
    using zigzag::EClientEvent;
    while (const auto event = m_session->nextEvent()) {
        switch (event->type) {
            case EClientEvent::kConnected:
                ZIGZAG_LOG_INFO("client", "connected as client {}", m_session->clientId());
                break;
            case EClientEvent::kConnectionLost:
                ZIGZAG_LOG_WARN("client", "connection lost, reconnecting");
                break;
            case EClientEvent::kDisconnected:
                ZIGZAG_LOG_WARN("client", "disconnected: {}", event->text);
                m_feed.push_back("disconnected: " + event->text);
                m_me = {};
                m_predictedPawn = 0;
                break;
            case EClientEvent::kMessage:
                if (event->channel == kChannelMove) {
                    if (const auto message = fromBytes<MoveMessage_t>(event->data)) {
                        handleMove(*message);
                    }
                } else if (event->channel == kChannelHit) {
                    if (const auto message = fromBytes<HitMessage_t>(event->data)) {
                        for (int i = 0; i < 14; ++i) {
                            const auto f = static_cast<float>(i);
                            const glm::vec3 velocity{std::sin(f * 2.4f) * 2.5f, 2.0f + std::cos(f * 1.7f) * 1.5f, std::cos(f * 2.4f) * 2.5f};
                            m_desc.particles->emit(message->point, velocity, 0.5f);
                        }
                        if (m_desc.audio != nullptr && message->pawn != 0) {
                            m_desc.audio->playTone(message->pawn == m_me.pawn ? 180.0f : 660.0f, 0.06f, 0.2f);
                        }
                    }
                }
                break;
            case EClientEvent::kPrint:
                m_feed.push_back(event->text);
                break;
            case EClientEvent::kAuth:
            case EClientEvent::kReconnected:
                break;
        }
    }
    while (m_feed.size() > kFeedLines) {
        m_feed.pop_front();
    }
}

// The server's word on our pawn after input `sequence`. The engine compares it with what we predicted for that
// input and, when they differ, resets to the server's state and replays the inputs sent since.
void CGameClient::handleMove(const MoveMessage_t& message) {
    if (message.pawn != m_predictedPawn) {
        m_predictedPawn = message.pawn;  // a new character (respawn, take over): nothing to compare with
        m_prediction->reset(bytesOf(message.state));
        m_previousMove = m_currentMove = message.state;
        m_errorOffset = glm::vec3{0.0f};
        return;
    }
    const glm::vec3 before = m_currentMove.position;
    const zigzag::PredictionResult_t result = m_prediction->reconcile(message.sequence, bytesOf(message.state));
    if (!result.corrected) {
        return;
    }
    ++m_corrections;
    m_currentMove = fromBytes<MoveState_t>(m_prediction->state()).value_or(message.state);
    m_previousMove = m_currentMove;
    const glm::vec3 moved = before - m_currentMove.position;
    m_errorOffset = glm::length(moved) < kErrorSnapDistance ? m_errorOffset + moved : glm::vec3{0.0f};
}

void CGameClient::predictStep(std::span<uint8_t> state, std::span<const uint8_t> input, void* user) {
    auto* self = static_cast<CGameClient*>(user);
    auto move = fromBytes<MoveState_t>(state);
    const auto in = fromBytes<Input_t>(input);
    if (!move || !in) {
        return;
    }
    movement::step(self->m_physics, self->m_body, *move, *in, self->m_movement, self->m_tick);  // the server's own code
    std::memcpy(state.data(), &*move, sizeof(MoveState_t));
}

// Floats drift a little between two machines: close enough is equal.
bool CGameClient::predictEqual(std::span<const uint8_t> predicted, std::span<const uint8_t> server, void*) {
    const auto a = fromBytes<MoveState_t>(predicted);
    const auto b = fromBytes<MoveState_t>(server);
    return a && b && glm::distance(a->position, b->position) < 0.02f && glm::distance(a->velocity, b->velocity) < 0.2f;
}

// The map and the movement numbers are replicated variables: when the server's values arrive (or change), the
// level and the physics world prediction runs in are rebuilt.
void CGameClient::syncMap() {
    m_movement = movementSettings(*m_vars);
    const std::string map = m_vars->getString("sv_map");
    if (map == m_mapName && m_physics != nullptr) {
        return;
    }
    m_mapName = map;
    if (m_physics != nullptr) {
        m_desc.physics->destroyWorld(m_physics);
    }
    m_physics = m_desc.physics->createWorld({.vars = m_vars});
    m_body = 0;
    if (m_physics != nullptr) {
        level::buildPhysics(*m_physics, mapFromName(map));
        m_body = m_physics->createCharacter({.position = {0.0f, 1.0f, 0.0f}, .radius = kCharacterRadius, .height = kCharacterHeight});
    } else {
        ZIGZAG_LOG_ERROR("client", "prediction physics could not start");
    }
    buildLevel();
}

void CGameClient::readRecords() {
    m_pawns.clear();
    m_projectiles.clear();
    m_props.clear();
    m_players.clear();
    for (const zigzag::ReplicatedRecord_t& record : m_records) {
        switch (record.component) {
            case kComponentPawn:
                if (const auto value = fromBytes<PawnRecord_t>(record.data)) m_pawns[record.entity] = *value;
                break;
            case kComponentProjectile:
                if (const auto value = fromBytes<ProjectileRecord_t>(record.data)) m_projectiles[record.entity] = *value;
                break;
            case kComponentProp:
                if (const auto value = fromBytes<PropRecord_t>(record.data)) m_props[record.entity] = *value;
                break;
            case kComponentPlayer:
                if (const auto value = fromBytes<PlayerRecord_t>(record.data)) m_players[record.entity] = *value;
                break;
            default:
                break;
        }
    }
    m_me = {};
    const zigzag::ClientId_t id = m_session->clientId();
    for (const auto& [entity, player] : m_players) {
        if (id != 0 && player.client == id) {
            m_me = player;
        }
    }
}

bool CGameClient::keyDown(const char* bind) const {
    return m_desc.platform->keyDownByName(m_vars->getString(bind).c_str());
}

bool CGameClient::keyPressed(const char* bind) const {
    return m_desc.platform->keyPressedByName(m_vars->getString(bind).c_str());
}

bool CGameClient::drivesPredictedPawn() const {
    return m_me.pawn != 0 && m_me.pawn == m_predictedPawn;
}

Input_t CGameClient::sampleInput() const {
    Input_t input{.yaw = m_yaw, .pitch = m_pitch};
    if (!m_inputEnabled || m_freeCam) {
        return input;  // the view still turns; the character stands
    }
    input.forward = (keyDown("bind_forward") ? 1.0f : 0.0f) - (keyDown("bind_back") ? 1.0f : 0.0f);
    input.side = (keyDown("bind_right") ? 1.0f : 0.0f) - (keyDown("bind_left") ? 1.0f : 0.0f);
    input.buttons = (keyDown("bind_attack") ? kButtonAttack : 0u) | (keyDown("bind_jump") ? kButtonJump : 0u) |
                    (keyDown("bind_crouch") ? kButtonCrouch : 0u) | (keyDown("bind_sprint") ? kButtonSprint : 0u);
    return input;
}

void CGameClient::updateInput(float dt, const zigzag::PlatformEvents_t& events) {
    if (m_inputEnabled) {
        const float scale = kMouseRadiansPerCount * m_vars->getFloat("cl_sensitivity");
        m_yaw += events.mouseDeltaX * scale;
        m_pitch -= events.mouseDeltaY * scale;
        zigzag::clampViewAngles(m_yaw, m_pitch);
        if (keyPressed("bind_freecam")) {
            m_freeCam = !m_freeCam;
        }
        if (keyPressed("bind_spectate")) {
            m_session->serverCommand("spectate");
        }
        if (keyPressed("bind_takeover")) {
            m_session->serverCommand("takeover");
        }
        if (keyPressed("bind_release")) {
            m_session->serverCommand("release");
        }
    }
    if (m_session->state() != zigzag::EClientState::kConnected) {
        return;
    }
    // One input per tick, whatever the frame rate: predicted here at once, sent to the server, replayed on a correction.
    m_accumulator = std::min(m_accumulator + dt, 0.25f);
    while (m_accumulator >= m_tick) {
        m_accumulator -= m_tick;
        const Input_t input = sampleInput();
        const bool wasFiring = m_currentMove.buttons & kButtonAttack;
        const uint32_t sequence = m_prediction->predict(bytesOf(input));
        m_session->sendInput(sequence, bytesOf(input));
        m_previousMove = m_currentMove;
        m_currentMove = fromBytes<MoveState_t>(m_prediction->state()).value_or(m_currentMove);
        if (m_desc.audio != nullptr && drivesPredictedPawn() && (input.buttons & kButtonAttack) != 0 && !wasFiring) {
            m_desc.audio->playTone(440.0f, 0.04f, 0.15f);
        }
    }
}

// Own pawn: first person on the predicted state. Watching a pawn: its eyes. Neither: a slow orbit above the map.
void CGameClient::updateCamera(float dt) {
    m_errorOffset *= std::exp(-dt / kErrorFadeSeconds);
    float fov = m_vars->getFloat("cl_fov");
    float eye = kEyeHeight;
    m_hiddenPawn = 0;

    if (m_freeCam) {
        const glm::vec3 forward = movement::lookDirection(m_yaw, m_pitch);
        const glm::vec3 right{std::cos(m_yaw), 0.0f, std::sin(m_yaw)};
        const float ahead = (keyDown("bind_forward") ? 1.0f : 0.0f) - (keyDown("bind_back") ? 1.0f : 0.0f);
        const float side = (keyDown("bind_right") ? 1.0f : 0.0f) - (keyDown("bind_left") ? 1.0f : 0.0f);
        if (m_inputEnabled) {
            m_camera.setPosition(m_camera.position() + (forward * ahead + right * side) * (kFreeCamSpeed * dt));
        }
        m_camera.setAngles(m_yaw, m_pitch);
    } else if (drivesPredictedPawn()) {
        const float alpha = std::clamp(m_accumulator / m_tick, 0.0f, 1.0f);
        const glm::vec3 feet = glm::mix(m_previousMove.position, m_currentMove.position, alpha) + m_errorOffset;
        const bool low = (m_currentMove.buttons & kButtonCrouch) != 0 || m_currentMove.slideTime > 0.0f;
        const bool sprinting = (m_currentMove.buttons & kButtonSprint) != 0 && glm::length(m_currentMove.velocity) > m_movement.runSpeed + 0.5f;
        eye = low ? kCrouchEyeHeight : kEyeHeight;
        fov += sprinting || m_currentMove.slideTime > 0.0f ? 7.0f : 0.0f;  // the view opens up at speed
        m_eyeHeight += (eye - m_eyeHeight) * std::min(dt * 12.0f, 1.0f);
        m_camera.setPosition(feet + glm::vec3{0.0f, m_eyeHeight, 0.0f});
        m_camera.setAngles(m_yaw, m_pitch);
        m_hiddenPawn = m_me.pawn;
    } else if (const auto watched = m_pawns.find(m_me.pawn != 0 ? m_me.pawn : m_me.viewTarget); watched != m_pawns.end()) {
        m_camera.setPosition(watched->second.position + glm::vec3{0.0f, kEyeHeight, 0.0f});
        m_camera.setAngles(watched->second.yaw, watched->second.pitch);
        m_hiddenPawn = watched->first;
    } else {
        const auto angle = static_cast<float>(m_time) * 0.15f;
        m_camera.setPosition(glm::vec3{std::cos(angle) * 22.0f, 14.0f, std::sin(angle) * 22.0f});
        m_camera.setAngles(angle - zigzag::kPi * 0.5f, -0.5f);  // looking at the middle
    }
    m_fov += (fov - m_fov) * std::min(dt * 8.0f, 1.0f);
    const glm::ivec2 size = m_desc.platform->drawableSize();
    m_camera.setPerspective(m_fov, static_cast<float>(size.x) / static_cast<float>(std::max(size.y, 1)), 0.05f, 300.0f);
}

std::string CGameClient::status() const {
    switch (m_session->state()) {
        case zigzag::EClientState::kDisconnected: return "Not connected";
        case zigzag::EClientState::kConnecting: return "Connecting...";
        case zigzag::EClientState::kReconnecting: return "Connection lost, reconnecting...";
        case zigzag::EClientState::kConnected: break;
    }
    if (m_freeCam) {
        return "Free camera";
    }
    if (m_me.client == 0 || m_me.pawn != 0) {
        return {};
    }
    if (const auto watched = m_pawns.find(m_me.viewTarget); watched != m_pawns.end()) {
        const auto driver = m_players.find(watched->second.controller);
        return std::format("Watching {}  [{}] take over  [{}] next  [{}] back", driver != m_players.end() ? driver->second.name : "an empty pawn",
                           m_vars->getString("bind_takeover"), m_vars->getString("bind_spectate"), m_vars->getString("bind_release"));
    }
    return "You are dead. Respawning...";
}

// A panel of the developer UI (debugui.dll, Dear ImGui): what the netcode is doing.
void CGameClient::drawDebugPanel(void* user) {
    const auto* self = static_cast<const CGameClient*>(user);
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(self->m_desc.debugui->context()));
    const zigzag::RenderStats_t& stats = self->m_desc.renderer->stats();
    ImGui::Text("client %u, tick %u, rtt %.0f ms", self->m_session->clientId(), self->m_session->latestTick(),
                static_cast<double>(self->m_session->rttSeconds()) * 1000.0);
    ImGui::Text("acked input %u, unconfirmed %u, corrections %u", self->m_session->ackedInput(), self->m_prediction->pendingInputs(),
                self->m_corrections);
    ImGui::Text("pawns %zu, projectiles %zu, props %zu, players %zu", self->m_pawns.size(), self->m_projectiles.size(),
                self->m_props.size(), self->m_players.size());
    ImGui::Text("speed %.2f m/s, slide %.2f s, %s", static_cast<double>(glm::length(glm::vec2{self->m_currentMove.velocity.x, self->m_currentMove.velocity.z})),
                static_cast<double>(self->m_currentMove.slideTime), self->m_currentMove.onGround != 0 ? "ground" : "air");
    ImGui::Text("draws %u, batches %u, triangles %u, culled %u", stats.drawCalls, stats.batches, stats.triangles, stats.culled);
}

}  // namespace game
