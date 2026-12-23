#pragma once

#include "engine/interface/i_physics.hpp"
#include "engine/interface/i_replication.hpp"
#include "engine/interface/i_vars.hpp"
#include "shared/protocol.hpp"

#include <span>
#include <string_view>
#include <vector>

#include <glm/vec4.hpp>

// Rules both sides run: the maps, the movement and the variables that describe them.
namespace game {

// A map is one world: its boxes and its rules. The server picks it with sv_map (replicated).
enum class EMap : uint8_t { kArena, kMoon };
[[nodiscard]] EMap mapFromName(std::string_view name);

struct Box_t {
    glm::vec3 center{0.0f};
    glm::vec3 halfExtents{0.5f};
    glm::vec4 color{1.0f};  // sRGB
};

// A character's capsule, feet to top: physics, hit tests and drawing use the same size.
inline constexpr float kCharacterRadius = 0.3f;
inline constexpr float kCharacterHeight = 1.8f;

namespace level {

inline constexpr float kGroundHalfExtent = 40.0f;

[[nodiscard]] std::span<const Box_t> boxes(EMap map);
// The ground (top at y = 0) and the map's boxes.
void buildPhysics(zigzag::IPhysics& physics, EMap map);
// Spawn places on a ring around the middle, a little above the ground.
[[nodiscard]] glm::vec3 spawnPoint(uint32_t index);

}  // namespace level

// Movement tuning (metres, seconds): the sv_move_* variables. They are replicated, so prediction on the client
// uses the server's values.
// The feel is a modern military shooter's: quick to start and stop, sprint only forward, a slide out of a sprint,
// little control in the air, and jumping again and again gets you nowhere (no bunnyhop).
struct MovementSettings_t {
    float runSpeed = 5.0f;            // normal speed
    float sprintSpeed = 7.2f;         // sprint key held while moving forward
    float crouchScale = 0.5f;         // speed multiplier while crouching
    float backScale = 0.8f;           // speed multiplier while moving backward
    float jumpSpeed = 5.6f;           // vertical take-off speed
    float gravity = 20.0f;
    float groundAccelerate = 60.0f;   // m/s^2 toward the wanted velocity
    float groundDecelerate = 45.0f;   // m/s^2 when slowing down or stopping
    float airControl = 6.0f;          // m/s^2 of steering in the air; it never adds speed
    float jumpFatigue = 1.0f;         // seconds after a jump during which the next one is lower
    float landSlowdown = 0.65f;       // horizontal speed kept on landing
    bool slide = true;
    float slideSpeed = 8.6f;          // speed a slide starts with
    float slideMinSpeed = 6.0f;       // a slide starts only above this speed (so: out of a sprint)
    float slideDuration = 0.8f;       // seconds
    float slideDecelerate = 5.0f;     // m/s^2 lost while sliding
};

// sv_map and sv_move_*: defined the same way on the server's and on the client's variables.
void defineSharedVars(zigzag::IVars& vars);
// The committed values, with the map's own rules applied (the moon has low gravity).
[[nodiscard]] MovementSettings_t movementSettings(const zigzag::IVars& vars);

// The replicated components, the same on both ends.
[[nodiscard]] std::vector<zigzag::ComponentDesc_t> componentDescs();

namespace movement {

// One tick of a character: the server runs it for every pawn, the client for its own (prediction).
// The body is moved to state.position first, so the caller may replay from any state.
// physics == nullptr: only the y = 0 ground.
void step(zigzag::IPhysics* physics, zigzag::CharacterHandle_t body, MoveState_t& state, const Input_t& input,
          const MovementSettings_t& settings, float dt);

[[nodiscard]] glm::vec3 lookDirection(float yaw, float pitch);

}  // namespace movement
}  // namespace game
