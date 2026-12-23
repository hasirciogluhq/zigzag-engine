#include "server/game_server.hpp"

#include "engine/interface/i_log.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <format>
#include <sstream>

namespace game {
namespace {

std::string cleanName(std::span<const uint8_t> data, zigzag::ClientId_t client) {
    std::string name;
    for (const uint8_t byte : data.first(std::min(data.size(), kMaxNameLength))) {
        if (byte > 32 && byte < 127) {
            name.push_back(static_cast<char>(byte));
        }
    }
    return name.empty() ? std::format("player{}", client) : name;
}

std::vector<std::string> words(const std::string& line) {
    std::istringstream stream{line};
    std::vector<std::string> out;
    for (std::string word; stream >> word;) {
        out.push_back(word);
    }
    return out;
}

}  // namespace

void CGameServer::defineVars() {
    using zigzag::VarValue_t;
    defineSharedVars(*m_vars);
    m_vars->define({.name = "sv_bots", .description = "Bots added at start", .defaultValue = VarValue_t{6}, .minimum = 0.0f, .maximum = 64.0f});
    m_vars->define({.name = "sv_bot_turn_rate", .description = "How fast a patrolling bot turns (rad/s)", .defaultValue = VarValue_t{0.6f}});
    m_vars->define({.name = "sv_bot_sight", .description = "How far a bot sees players (m); 0 = bots never fight", .defaultValue = VarValue_t{14.0f}});
    m_vars->define({.name = "sv_bot_reaction", .description = "Seconds a bot needs before its first shot at a target", .defaultValue = VarValue_t{0.9f}});
    m_vars->define({.name = "sv_bot_fire_interval", .description = "Seconds between two shots of a bot", .defaultValue = VarValue_t{0.9f}});
    m_vars->define({.name = "sv_bot_spread", .description = "How badly a bot aims (radians of random error)", .defaultValue = VarValue_t{0.09f}});
    m_vars->define({.name = "sv_spawn_protection", .description = "Seconds a fresh character cannot be hurt", .defaultValue = VarValue_t{3.0f}});
    m_vars->define({.name = "sv_test_scene", .description = "Spawn the animated test props", .defaultValue = VarValue_t{false}});
    m_vars->define({.name = "sv_player_collisions", .description = "Characters block each other", .defaultValue = VarValue_t{true}});
    m_vars->define({.name = "sv_respawn_time", .description = "Seconds before a dead character comes back", .defaultValue = VarValue_t{3.0f}});
    m_vars->define({.name = "sv_fire_interval", .description = "Seconds between two shots", .defaultValue = VarValue_t{0.25f}, .minimum = 0.02f});
    m_vars->define({.name = "sv_projectile_speed", .description = "Projectile speed (m/s)", .defaultValue = VarValue_t{40.0f}});
    m_vars->define({.name = "sv_projectile_life", .description = "Seconds a projectile flies", .defaultValue = VarValue_t{3.0f}});
    m_vars->define({.name = "sv_projectile_damage", .description = "Damage of one hit", .defaultValue = VarValue_t{20}});
}

bool CGameServer::start(const ServerDesc_t& desc) {
    if (desc.engine == nullptr || desc.network == nullptr || desc.vars == nullptr || desc.replication == nullptr ||
        desc.physics == nullptr || desc.worlds == nullptr) {
        ZIGZAG_LOG_ERROR("server", "an engine module is missing");
        return false;
    }
    m_desc = desc;
    m_vars = desc.vars;
    m_dt = desc.tickSeconds;
    defineVars();
    m_vars->commitLatched();

    m_session = desc.engine->createServer();
    zigzag::IReplicationServer* replication = desc.replication->createServer({.tickSeconds = m_dt, .vars = m_vars});
    if (!m_session->start({.network = desc.network, .vars = m_vars, .replication = replication, .tickSeconds = m_dt, .protocol = kProtocol},
                          desc.port)) {
        ZIGZAG_LOG_ERROR("server", "could not start on port {}", desc.port);
        return false;
    }
    for (const zigzag::ComponentDesc_t& component : componentDescs()) {
        m_session->defineComponent(component);
    }

    m_world = desc.worlds->createWorld();
    m_physics = desc.physics->createWorld({.vars = m_vars});
    if (m_physics == nullptr) {
        ZIGZAG_LOG_ERROR("server", "physics could not start");
        return false;
    }
    m_physics->setCharacterCollisions(m_vars->getBool("sv_player_collisions"));
    m_map = mapFromName(m_vars->getString("sv_map"));
    level::buildPhysics(*m_physics, m_map);
    m_movement = movementSettings(*m_vars);

    spawnBots();
    if (m_vars->getBool("sv_test_scene")) {
        spawnProps();
    }
    ZIGZAG_LOG_INFO("server", "running: map {}, port {}, {} bots, tick {:.1f} ms", m_vars->getString("sv_map"), desc.port,
                    m_controllers.size(), m_dt * 1000.0f);
    return true;
}

void CGameServer::stop() {
    if (m_session != nullptr && m_session->running()) {
        m_session->stop();
    }
    if (m_physics != nullptr) {
        m_desc.physics->destroyWorld(m_physics);
        m_physics = nullptr;
    }
    if (m_world != nullptr) {
        m_desc.worlds->destroyWorld(m_world);
        m_world = nullptr;
    }
}

void CGameServer::tick() {
    m_session->beginTick();  // variables commit, the network is read
    m_movement = movementSettings(*m_vars);
    while (const auto event = m_session->nextEvent()) {
        handleEvent(*event);
    }
    runRespawns();
    runControllers();
    runProjectiles();
    runDeaths();
    runProps();
    while (m_world->nextEvent()) {
        // Nothing listens: the maps above are kept in step where entities are made and destroyed.
    }
    publish();
    m_session->endTick();  // snapshots go out
}

void CGameServer::handleEvent(const zigzag::ServerEvent_t& event) {
    using zigzag::EServerEvent;
    switch (event.type) {
        case EServerEvent::kClientConnecting:
            // Identity is the game's: this test game lets everybody in and takes the connect data as a name.
            m_joining[event.client] = cleanName(event.data, event.client);
            if (!m_session->accept(event.client)) {
                m_joining.erase(event.client);
            }
            break;
        case EServerEvent::kClientConnected:
            addPlayer(event.client);
            break;
        case EServerEvent::kClientSuspended:
            // The character stays and stands still until its player is back (or the grace period ends).
            if (const auto found = m_clients.find(event.client); found != m_clients.end()) {
                m_controllers[found->second].inputs.clear();
            }
            break;
        case EServerEvent::kClientDisconnected:
            m_joining.erase(event.client);
            if (const auto found = m_clients.find(event.client); found != m_clients.end()) {
                m_session->broadcastPrint(std::format("{} left ({})", m_controllers[found->second].name, event.text));
                removeController(found->second);
                m_clients.erase(found);
            }
            break;
        case EServerEvent::kInput:
            if (const auto found = m_clients.find(event.client); found != m_clients.end()) {
                if (const auto input = fromBytes<Input_t>(event.data)) {
                    auto& inputs = m_controllers[found->second].inputs;
                    inputs.emplace_back(event.sequence, *input);
                    while (inputs.size() > 8) {
                        inputs.pop_front();  // a burst after a stall: the oldest are dropped
                    }
                }
            }
            break;
        case EServerEvent::kCommand:
            handleCommand(event.client, event.text);
            break;
        case EServerEvent::kAuth:
        case EServerEvent::kClientResumed:
        case EServerEvent::kMessage:
            break;
    }
}

void CGameServer::addPlayer(zigzag::ClientId_t client) {
    const Entity controller = m_world->createController(true);  // nobody takes a player's pawn over
    Controller_t& data = m_controllers[controller];
    data.client = client;
    data.name = m_joining[client];
    m_joining.erase(client);
    m_clients[client] = controller;
    m_session->setClientName(client, data.name);
    m_session->broadcastPrint(std::format("{} joined", data.name));
    ZIGZAG_LOG_INFO("server", "client {} joined as {}", client, data.name);
}

void CGameServer::removeController(Entity controller) {
    const auto found = m_controllers.find(controller);
    if (found == m_controllers.end()) {
        return;
    }
    m_world->unpossess(controller);  // a pawn it took over goes back to its bot
    if (m_pawns.contains(found->second.homePawn)) {
        destroyPawn(found->second.homePawn);
    }
    m_session->removeEntity(controller);
    m_world->destroy(controller, zigzag::EDestroyChildren::kDestroy);
    m_controllers.erase(found);
}

// Console lines a client sent (IEngineToClient::serverCommand). Only these are allowed.
void CGameServer::handleCommand(zigzag::ClientId_t client, const std::string& line) {
    const auto found = m_clients.find(client);
    const std::vector<std::string> args = words(line);
    if (found == m_clients.end() || args.empty()) {
        return;
    }
    const Entity controller = found->second;
    Controller_t& data = m_controllers[controller];

    if (args[0] == "pawns") {
        for (const auto& [entity, pawn] : m_pawns) {
            const auto driver = m_controllers.find(m_world->controllerOf(entity));
            m_session->print(client, std::format("{}: {} hp, {}", entity, pawn.health,
                                                 driver != m_controllers.end() ? driver->second.name : std::string{"nobody"}));
        }
    } else if (args[0] == "spectate") {
        // With an id: that pawn. Without: the next pawn after the one watched now.
        Entity target = zigzag::kInvalidEntity;
        if (args.size() > 1) {
            std::from_chars(args[1].data(), args[1].data() + args[1].size(), target);
        } else if (!m_pawns.empty()) {
            const auto next = m_pawns.upper_bound(m_world->viewTarget(controller));
            target = next != m_pawns.end() ? next->first : m_pawns.begin()->first;
        }
        if (!m_pawns.contains(target)) {
            m_session->print(client, "no such pawn");
            return;
        }
        m_world->unpossess(controller);
        m_world->setViewTarget(controller, target);
        m_session->print(client, std::format("watching pawn {}", target));
    } else if (args[0] == "takeover") {
        // Only the watched pawn, and only when a bot (or nobody) drives it.
        const Entity target = m_world->viewTarget(controller);
        const auto driver = m_controllers.find(m_world->controllerOf(target));
        const bool free = driver == m_controllers.end() || driver->second.client == 0;
        if (m_world->pawnOf(controller) != zigzag::kInvalidEntity || !m_pawns.contains(target) || !free ||
            !m_world->possess(controller, target)) {
            m_session->print(client, "nothing to take over: spectate a bot first");
            return;
        }
        m_session->print(client, std::format("you drive pawn {}", target));
    } else if (args[0] == "release") {
        m_world->unpossess(controller);
        m_world->clearViewTarget(controller);  // runRespawns() gives the home pawn back
    } else if (args[0] == "name" && args.size() > 1) {
        const std::span<const uint8_t> bytes{reinterpret_cast<const uint8_t*>(args[1].data()), args[1].size()};
        data.name = cleanName(bytes, client);
        m_session->setClientName(client, data.name);
    } else {
        m_session->print(client, "server commands: pawns, spectate [pawn], takeover, release, name <name>");
    }
}

// The replicated state: one record per thing. Unchanged bytes cost nothing on the wire.
void CGameServer::publish() {
    for (const auto& [entity, pawn] : m_pawns) {
        const PawnRecord_t record{.position = pawn.move.position,
                                  .yaw = pawn.yaw,
                                  .pitch = pawn.pitch,
                                  .health = pawn.health,
                                  .controller = m_world->controllerOf(entity)};
        m_session->setState(entity, kComponentPawn, bytesOf(record));
    }
    for (const auto& [entity, projectile] : m_projectiles) {
        const ProjectileRecord_t record{.position = projectile.position, .velocity = projectile.velocity};
        m_session->setState(entity, kComponentProjectile, bytesOf(record));
    }
    for (const auto& [entity, prop] : m_props) {
        m_session->setState(entity, kComponentProp, bytesOf(prop.record));
    }
    for (const auto& [entity, controller] : m_controllers) {
        PlayerRecord_t record{.client = controller.client,
                              .pawn = m_world->pawnOf(entity),
                              .viewTarget = m_world->viewTarget(entity),
                              .kills = controller.kills,
                              .deaths = controller.deaths};
        std::memcpy(record.name, controller.name.data(), std::min(controller.name.size(), kMaxNameLength));
        m_session->setState(entity, kComponentPlayer, bytesOf(record));
    }
}

}  // namespace game
