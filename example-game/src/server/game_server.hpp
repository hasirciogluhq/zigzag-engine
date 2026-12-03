#pragma once

#include "engine/interface/i_engine.hpp"
#include "engine/interface/i_physics.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/i_world.hpp"
#include "shared/shared.hpp"

#include <deque>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace game {

// What the host hands the server: the engine pieces it runs on. The network is not listening yet: a socket one
// for a dedicated server, a loopback one for single player, a combined one for a listen server.
struct ServerDesc_t {
    zigzag::IEngineFactory* engine = nullptr;
    zigzag::INetwork* network = nullptr;
    zigzag::IVars* vars = nullptr;  // the server's own set (config file and launch arguments already read)
    zigzag::IReplicationFactory* replication = nullptr;
    zigzag::IPhysicsFactory* physics = nullptr;
    zigzag::IWorldFactory* worlds = nullptr;
    float tickSeconds = 1.0f / 64.0f;
    uint16_t port = 7777;
};

// The authoritative game: every rule lives here. One tick() per tickSeconds, driven by the host.
// Entities are world.dll entities (pawns and controllers); what they *are* is in the maps below, keyed by entity.
class CGameServer {
public:
    [[nodiscard]] bool start(const ServerDesc_t& desc);
    void tick();
    void stop();
    [[nodiscard]] zigzag::IEngineToServer* session() const { return m_session; }

private:
    using Entity = zigzag::EntityId_t;

    // A player or a bot. It drives at most one pawn (IWorld::possess) and owns a home pawn that respawns.
    struct Controller_t {
        zigzag::ClientId_t client = 0;  // 0 = bot
        std::string name;
        int kills = 0;
        int deaths = 0;
        Entity homePawn = zigzag::kInvalidEntity;
        float respawnIn = 0.0f;
        std::deque<std::pair<uint32_t, Input_t>> inputs;  // player: received, not applied yet
        uint32_t ackedInput = 0;
        uint32_t idleTicks = 0;  // player: ticks without an input
        float botYaw = 0.0f;
        float botSeenFor = 0.0f;  // bot: seconds it has had a target in sight (it needs a moment to react)
        float botShotIn = 0.0f;   // bot: seconds until it may shoot again
    };

    struct Pawn_t {
        zigzag::CharacterHandle_t body = 0;
        MoveState_t move;
        float yaw = 0.0f;
        float pitch = 0.0f;
        int health = kMaxHealth;
        float fireCooldown = 0.0f;
        double spawnedAt = 0.0;  // server time: a fresh character cannot be hurt for sv_spawn_protection seconds
        Entity lastAttacker = zigzag::kInvalidEntity;  // controller
    };

    struct Projectile_t {
        glm::vec3 position{0.0f};
        glm::vec3 velocity{0.0f};
        Entity ownerPawn = zigzag::kInvalidEntity;
        Entity shooter = zigzag::kInvalidEntity;  // controller
        float life = 0.0f;
    };

    struct Prop_t {
        PropRecord_t record;
    };

    // game_server.cpp: session events, commands, publishing
    void defineVars();
    void handleEvent(const zigzag::ServerEvent_t& event);
    void handleCommand(zigzag::ClientId_t client, const std::string& line);
    void addPlayer(zigzag::ClientId_t client);
    void removeController(Entity controller);
    void publish();

    // server_rules.cpp: the simulation
    void spawnBots();
    void spawnProps();
    Entity spawnPawn(const glm::vec3& position);
    void destroyPawn(Entity pawn);
    void runControllers();
    void runRespawns();
    void applyInput(Entity pawnEntity, Pawn_t& pawn, const Input_t& input);
    [[nodiscard]] Input_t botInput(Controller_t& bot, const Pawn_t& pawn);
    void fire(Entity pawnEntity, const Pawn_t& pawn);
    void runProjectiles();
    void runDeaths();
    void runProps();

    ServerDesc_t m_desc;
    zigzag::IEngineToServer* m_session = nullptr;
    zigzag::IVars* m_vars = nullptr;
    zigzag::IWorld* m_world = nullptr;
    zigzag::IPhysics* m_physics = nullptr;
    EMap m_map = EMap::kArena;
    MovementSettings_t m_movement;
    float m_dt = 1.0f / 64.0f;
    uint32_t m_spawnCount = 0;
    std::minstd_rand m_random{12345};  // bot aim error

    std::map<Entity, Controller_t> m_controllers;
    std::map<zigzag::ClientId_t, Entity> m_clients;        // accepted clients -> their controller
    std::map<zigzag::ClientId_t, std::string> m_joining;   // name asked for, until the client is in
    std::map<Entity, Pawn_t> m_pawns;
    std::map<Entity, Projectile_t> m_projectiles;
    std::map<Entity, Prop_t> m_props;
};

}  // namespace game
