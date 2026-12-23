#include "server/game_server.hpp"

#include "engine/core/camera.hpp"
#include "engine/core/ray.hpp"
#include "engine/interface/i_log.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <random>

#include <glm/geometric.hpp>

// The simulation: characters, bots, weapons, projectiles, death and respawn, animated props.
namespace game {
namespace {

constexpr uint32_t kMaxInputsPerTick = 3;   // a client that fell behind catches up at most this fast
constexpr uint32_t kIdleAfterTicks = 16;    // a silent player's character starts standing (and falling) by itself
constexpr float kFallLimit = -30.0f;        // below this a character is dead
constexpr float kBotAimRate = 4.0f;         // rad/s a bot turns toward its target
constexpr float kPropLookRadius = 10.0f;
constexpr float kPropGreetEnter = 4.0f;
constexpr float kPropGreetExit = 6.0f;      // farther than enter: no flicker at the border

float yawToward(const glm::vec3& from, const glm::vec3& to) {
    return std::atan2(to.x - from.x, -(to.z - from.z));  // yaw 0 looks toward -Z
}

float turnToward(float current, float target, float maxStep) {
    const float delta = std::remainder(target - current, 2.0f * zigzag::kPi);
    return current + std::clamp(delta, -maxStep, maxStep);
}

}  // namespace

void CGameServer::spawnBots() {
    const int count = m_vars->getInt("sv_bots");
    for (int i = 0; i < count; ++i) {
        const Entity controller = m_world->createController(false);  // a player may take its pawn over
        Controller_t& bot = m_controllers[controller];
        bot.name = std::format("bot{}", i + 1);
        bot.botYaw = static_cast<float>(i) * 1.7f;
    }
}

void CGameServer::spawnProps() {
    constexpr int kPropCount = 8;
    std::mt19937 random{std::random_device{}()};
    std::uniform_real_distribution<float> offset{-15.0f, 15.0f};
    std::uniform_real_distribution<float> angle{0.0f, 2.0f * zigzag::kPi};
    for (int i = 0; i < kPropCount; ++i) {
        m_props[m_world->create()].record = {.position = {offset(random), 0.0f, offset(random)},
                                             .yaw = angle(random),
                                             .model = static_cast<uint32_t>(i % 2 == 0 ? EModel::kRobot : EModel::kDancer),
                                             .state = static_cast<uint32_t>(EAnimState::kIdle)};
    }
}

CGameServer::Entity CGameServer::spawnPawn(const glm::vec3& position) {
    const Entity entity = m_world->create();
    m_world->makePawn(entity);
    Pawn_t& pawn = m_pawns[entity];
    pawn.move.position = position;
    pawn.body = m_physics->createCharacter({.position = position, .radius = kCharacterRadius, .height = kCharacterHeight, .userData = entity});
    pawn.spawnedAt = m_session->time();
    pawn.yaw = yawToward(position, glm::vec3{0.0f});  // facing the middle of the map
    return entity;
}

void CGameServer::destroyPawn(Entity entity) {
    const auto found = m_pawns.find(entity);
    if (found == m_pawns.end()) {
        return;
    }
    m_physics->destroyCharacters({&found->second.body, 1});
    m_session->removeEntity(entity);
    m_world->destroy(entity, zigzag::EDestroyChildren::kDestroy);  // also ends possession and spectating of it
    m_pawns.erase(found);
}

// A controller whose home pawn is gone gets a new one after sv_respawn_time. A controller that drives nothing
// and watches nothing goes back to its home pawn (after a release, or when the pawn it took over died).
void CGameServer::runRespawns() {
    for (auto& [entity, controller] : m_controllers) {
        if (!m_pawns.contains(controller.homePawn)) {
            controller.respawnIn -= m_dt;
            if (controller.respawnIn > 0.0f) {
                continue;
            }
            controller.homePawn = spawnPawn(level::spawnPoint(m_spawnCount++));
            controller.respawnIn = m_vars->getFloat("sv_respawn_time");
        }
        const bool spectating = m_world->viewTarget(entity) != zigzag::kInvalidEntity;
        if (m_world->pawnOf(entity) == zigzag::kInvalidEntity && !spectating && m_world->controllerOf(controller.homePawn) == zigzag::kInvalidEntity) {
            m_world->possess(entity, controller.homePawn);
        }
    }
}

void CGameServer::runControllers() {
    for (auto& [entity, controller] : m_controllers) {
        const Entity pawnEntity = m_world->pawnOf(entity);
        const auto found = m_pawns.find(pawnEntity);
        Pawn_t* pawn = found != m_pawns.end() ? &found->second : nullptr;

        if (controller.client == 0) {
            if (pawn != nullptr) {
                applyInput(pawnEntity, *pawn, botInput(controller, *pawn));
            }
            continue;
        }
        // A player's character moves only by the inputs that arrived: its state after input N is exactly what the
        // client predicted for input N, so prediction has nothing to correct on a good connection.
        uint32_t applied = 0;
        for (; applied < kMaxInputsPerTick && !controller.inputs.empty(); ++applied) {
            const auto [sequence, input] = controller.inputs.front();
            controller.inputs.pop_front();
            controller.ackedInput = std::max(controller.ackedInput, sequence);
            if (pawn != nullptr) {
                applyInput(pawnEntity, *pawn, input);
            }
        }
        controller.idleTicks = applied > 0 ? 0 : controller.idleTicks + 1;
        if (pawn == nullptr) {
            m_session->ackInput(controller.client, controller.ackedInput);
            continue;
        }
        if (controller.idleTicks > kIdleAfterTicks) {
            applyInput(pawnEntity, *pawn, Input_t{.yaw = pawn->yaw, .pitch = pawn->pitch});
        }
        m_session->ackInput(controller.client, controller.ackedInput);
        const MoveMessage_t message{.sequence = controller.ackedInput, .pawn = pawnEntity, .state = pawn->move};
        m_session->sendMessage(controller.client, kChannelMove, bytesOf(message), zigzag::EDeliver::kUnreliable);
    }
    // Pawns nobody drives (their player is spectating) still stand in the world.
    for (auto& [entity, pawn] : m_pawns) {
        if (m_world->controllerOf(entity) == zigzag::kInvalidEntity) {
            applyInput(entity, pawn, Input_t{.yaw = pawn.yaw, .pitch = pawn.pitch});
        }
    }
}

void CGameServer::applyInput(Entity pawnEntity, Pawn_t& pawn, const Input_t& input) {
    Input_t clean = input;
    zigzag::clampViewAngles(clean.yaw, clean.pitch);  // never trust what a client sends
    clean.forward = std::clamp(clean.forward, -1.0f, 1.0f);
    clean.side = std::clamp(clean.side, -1.0f, 1.0f);
    pawn.yaw = clean.yaw;
    pawn.pitch = clean.pitch;
    movement::step(m_physics, pawn.body, pawn.move, clean, m_movement, m_dt);

    pawn.fireCooldown = std::max(pawn.fireCooldown - m_dt, 0.0f);
    if ((clean.buttons & kButtonAttack) != 0 && pawn.fireCooldown <= 0.0f) {
        pawn.fireCooldown = m_vars->getFloat("sv_fire_interval");
        fire(pawnEntity, pawn);
    }
    if (pawn.move.position.y < kFallLimit) {
        pawn.health = 0;
    }
}

// Patrol in a circle; when a player's character is in sight, turn to it, close in and shoot. A bot is no aimbot:
// it needs a moment to react, shoots slower than a player may, and every shot is off by a random error.
Input_t CGameServer::botInput(Controller_t& bot, const Pawn_t& pawn) {
    const float sight = m_vars->getFloat("sv_bot_sight");
    const Pawn_t* target = nullptr;
    float nearest = sight;
    for (const auto& [entity, other] : m_pawns) {
        const auto driver = m_controllers.find(m_world->controllerOf(entity));
        const float distance = glm::distance(other.move.position, pawn.move.position);
        if (driver != m_controllers.end() && driver->second.client != 0 && distance < nearest) {
            nearest = distance;
            target = &other;
        }
    }
    bot.botShotIn = std::max(bot.botShotIn - m_dt, 0.0f);
    if (target == nullptr) {
        bot.botSeenFor = 0.0f;
        bot.botYaw += m_vars->getFloat("sv_bot_turn_rate") * m_dt;
        return {.forward = 0.6f, .yaw = bot.botYaw};
    }
    bot.botSeenFor += m_dt;
    const float wanted = yawToward(pawn.move.position, target->move.position);
    bot.botYaw = turnToward(bot.botYaw, wanted, kBotAimRate * m_dt);
    const bool aimed = std::abs(std::remainder(wanted - bot.botYaw, 2.0f * zigzag::kPi)) < 0.15f;
    const float height = target->move.position.y - pawn.move.position.y;
    Input_t input{.forward = nearest > 6.0f ? 1.0f : 0.0f, .yaw = bot.botYaw, .pitch = std::atan2(height, std::max(nearest, 0.1f))};
    if (aimed && bot.botShotIn <= 0.0f && bot.botSeenFor >= m_vars->getFloat("sv_bot_reaction")) {
        const float spread = m_vars->getFloat("sv_bot_spread");
        std::uniform_real_distribution<float> error{-spread, spread};
        input.yaw += error(m_random);  // only this shot is off; the bot keeps facing its target
        input.pitch += error(m_random);
        input.buttons = kButtonAttack;
        bot.botShotIn = m_vars->getFloat("sv_bot_fire_interval");
    }
    return input;
}

void CGameServer::fire(Entity pawnEntity, const Pawn_t& pawn) {
    const glm::vec3 direction = movement::lookDirection(pawn.yaw, pawn.pitch);
    const glm::vec3 eye = pawn.move.position + glm::vec3{0.0f, kEyeHeight, 0.0f};
    m_projectiles[m_world->create()] = {.position = eye + direction * 0.4f,
                                        .velocity = direction * m_vars->getFloat("sv_projectile_speed"),
                                        .ownerPawn = pawnEntity,
                                        .shooter = m_world->controllerOf(pawnEntity),
                                        .life = m_vars->getFloat("sv_projectile_life")};
}

// A projectile is traced from where it is to where it will be: against the static world (physics) and against
// every character's capsule (the nearest hit wins). No rewinding: hits are judged against the present.
void CGameServer::runProjectiles() {
    const int damage = m_vars->getInt("sv_projectile_damage");
    std::vector<Entity> finished;
    for (auto& [entity, projectile] : m_projectiles) {
        const float distance = glm::length(projectile.velocity) * m_dt;
        const glm::vec3 direction = glm::normalize(projectile.velocity);
        float nearest = distance;
        bool hit = false;
        Entity hitPawn = zigzag::kInvalidEntity;
        if (const zigzag::RayHit_t world = m_physics->raycast({.origin = projectile.position, .direction = direction, .maxDistance = distance});
            world.hit) {
            nearest = world.distance;
            hit = true;
        }
        for (const auto& [pawnEntity, pawn] : m_pawns) {
            if (pawnEntity == projectile.ownerPawn) {
                continue;
            }
            const auto at =
                zigzag::rayCapsule(projectile.position, direction, nearest, pawn.move.position, kCharacterRadius, kCharacterHeight);
            if (at) {
                nearest = *at;
                hit = true;
                hitPawn = pawnEntity;
            }
        }
        projectile.life -= m_dt;
        if (!hit) {
            projectile.position += direction * distance;
            if (projectile.life <= 0.0f) {
                finished.push_back(entity);
            }
            continue;
        }
        const double protectedUntil = m_session->time() - static_cast<double>(m_vars->getFloat("sv_spawn_protection"));
        if (const auto victim = m_pawns.find(hitPawn); victim != m_pawns.end() && victim->second.spawnedAt <= protectedUntil) {
            victim->second.health = std::max(victim->second.health - damage, 0);
            victim->second.lastAttacker = projectile.shooter;
        }
        const HitMessage_t message{.point = projectile.position + direction * nearest, .pawn = hitPawn};
        m_session->broadcastMessage(kChannelHit, bytesOf(message), zigzag::EDeliver::kUnreliable);
        finished.push_back(entity);
    }
    for (const Entity entity : finished) {
        m_projectiles.erase(entity);
        m_session->removeEntity(entity);
        m_world->destroy(entity, zigzag::EDestroyChildren::kDestroy);
    }
}

void CGameServer::runDeaths() {
    std::vector<Entity> dead;
    for (const auto& [entity, pawn] : m_pawns) {
        if (pawn.health <= 0) {
            dead.push_back(entity);
        }
    }
    for (const Entity entity : dead) {
        const Entity victim = m_world->controllerOf(entity);
        const Entity killer = m_pawns[entity].lastAttacker;
        if (const auto found = m_controllers.find(victim); found != m_controllers.end()) {
            ++found->second.deaths;
        }
        if (const auto found = m_controllers.find(killer); found != m_controllers.end() && killer != victim) {
            ++found->second.kills;
            const auto lost = m_controllers.find(victim);
            m_session->broadcastPrint(std::format("{} killed {}", found->second.name,
                                                  lost != m_controllers.end() ? lost->second.name : std::string{"an empty pawn"}));
        }
        destroyPawn(entity);
    }
}

// The "brain" of the animated props: turn toward the nearest character and greet it when it is close.
// Only the state is replicated; the clients play the clips.
void CGameServer::runProps() {
    for (auto& [entity, prop] : m_props) {
        PropRecord_t& record = prop.record;
        float nearest = kPropLookRadius;
        const Pawn_t* target = nullptr;
        for (const auto& [pawnEntity, pawn] : m_pawns) {
            const float distance = glm::distance(pawn.move.position, record.position);
            if (distance < nearest) {
                nearest = distance;
                target = &pawn;
            }
        }
        const bool greeting = record.state == static_cast<uint32_t>(EAnimState::kGreet);
        const bool greet = target != nullptr && nearest < (greeting ? kPropGreetExit : kPropGreetEnter);
        record.state = static_cast<uint32_t>(greet ? EAnimState::kGreet : EAnimState::kIdle);
        if (target != nullptr) {
            record.yaw = turnToward(record.yaw, yawToward(record.position, target->move.position), 3.0f * m_dt);
        }
    }
}

}  // namespace game
