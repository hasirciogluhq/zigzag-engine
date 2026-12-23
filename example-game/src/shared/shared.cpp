#include "shared/shared.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string>

#include <glm/geometric.hpp>
#include <glm/vec2.hpp>

namespace game {

EMap mapFromName(std::string_view name) {
    return name == "moon" ? EMap::kMoon : EMap::kArena;
}

namespace level {
namespace {

constexpr std::array kArenaBoxes{
    Box_t{{3.5f, 0.5f, -7.0f}, {0.8f, 0.5f, 0.8f}, {0.55f, 0.55f, 0.6f, 1.0f}},  // pedestal
    Box_t{{-8.0f, 0.5f, -2.0f}, {0.5f, 0.5f, 0.5f}, {0.8f, 0.2f, 0.2f, 1.0f}},
    Box_t{{-8.0f, 1.5f, -2.0f}, {0.5f, 0.5f, 0.5f}, {0.2f, 0.7f, 0.3f, 1.0f}},
    Box_t{{-6.8f, 0.5f, -2.3f}, {0.5f, 0.5f, 0.5f}, {0.25f, 0.4f, 0.9f, 1.0f}},
    Box_t{{0.0f, 1.5f, -12.0f}, {5.0f, 1.5f, 0.3f}, {0.7f, 0.7f, 0.65f, 1.0f}},  // wall
};

constexpr std::array kMoonBoxes{
    Box_t{{-6.0f, 2.0f, -6.0f}, {0.5f, 2.0f, 0.5f}, {0.7f, 0.7f, 0.72f, 1.0f}},  // pillars, 4 m tall
    Box_t{{6.0f, 2.0f, -6.0f}, {0.5f, 2.0f, 0.5f}, {0.7f, 0.7f, 0.72f, 1.0f}},
    Box_t{{-6.0f, 2.0f, 6.0f}, {0.5f, 2.0f, 0.5f}, {0.7f, 0.7f, 0.72f, 1.0f}},
    Box_t{{6.0f, 2.0f, 6.0f}, {0.5f, 2.0f, 0.5f}, {0.7f, 0.7f, 0.72f, 1.0f}},
    Box_t{{0.0f, 0.5f, 0.0f}, {2.0f, 0.5f, 2.0f}, {0.4f, 0.45f, 0.5f, 1.0f}},  // low platform in the middle
};

}  // namespace

std::span<const Box_t> boxes(EMap map) {
    if (map == EMap::kMoon) {
        return kMoonBoxes;
    }
    return kArenaBoxes;
}

void buildPhysics(zigzag::IPhysics& physics, EMap map) {
    std::vector<zigzag::BodyDesc_t> bodies{{.halfExtents = {kGroundHalfExtent, 0.5f, kGroundHalfExtent}, .position = {0.0f, -0.5f, 0.0f}}};
    for (const Box_t& box : boxes(map)) {
        bodies.push_back({.halfExtents = box.halfExtents, .position = box.center});
    }
    std::vector<zigzag::BodyHandle_t> handles(bodies.size());  // not kept: the level lives as long as its world
    physics.createBodies(bodies, handles);
}

glm::vec3 spawnPoint(uint32_t index) {
    constexpr float kGoldenAngle = 2.39996323f;  // spreads any number of points around the ring
    const float angle = static_cast<float>(index) * kGoldenAngle;
    const float radius = 5.0f + static_cast<float>(index % 4) * 2.0f;
    return {std::cos(angle) * radius, 2.5f, std::sin(angle) * radius};
}

}  // namespace level

namespace {

constexpr float kMoonGravityScale = 0.15f;

// One row per movement variable: its name, where it lives in MovementSettings_t and what it means.
struct FloatVar_t {
    const char* name;
    float MovementSettings_t::* member;
    const char* description;
};

constexpr std::array kFloatVars{
    FloatVar_t{"sv_move_run_speed", &MovementSettings_t::runSpeed, "Normal speed (m/s)"},
    FloatVar_t{"sv_move_sprint_speed", &MovementSettings_t::sprintSpeed, "Speed with the sprint key held, forward only (m/s)"},
    FloatVar_t{"sv_move_crouch_scale", &MovementSettings_t::crouchScale, "Speed multiplier while crouching"},
    FloatVar_t{"sv_move_back_scale", &MovementSettings_t::backScale, "Speed multiplier while moving backward"},
    FloatVar_t{"sv_move_jump_speed", &MovementSettings_t::jumpSpeed, "Vertical take-off speed (m/s)"},
    FloatVar_t{"sv_move_gravity", &MovementSettings_t::gravity, "Gravity (m/s^2)"},
    FloatVar_t{"sv_move_ground_accelerate", &MovementSettings_t::groundAccelerate, "Ground acceleration (m/s^2)"},
    FloatVar_t{"sv_move_ground_decelerate", &MovementSettings_t::groundDecelerate, "Ground braking (m/s^2)"},
    FloatVar_t{"sv_move_air_control", &MovementSettings_t::airControl, "Steering in the air (m/s^2); never adds speed"},
    FloatVar_t{"sv_move_jump_fatigue", &MovementSettings_t::jumpFatigue, "Seconds after a jump during which the next is lower"},
    FloatVar_t{"sv_move_land_slowdown", &MovementSettings_t::landSlowdown, "Horizontal speed kept on landing (0..1)"},
    FloatVar_t{"sv_move_slide_speed", &MovementSettings_t::slideSpeed, "Speed a slide starts with (m/s)"},
    FloatVar_t{"sv_move_slide_min_speed", &MovementSettings_t::slideMinSpeed, "A slide starts only above this speed (m/s)"},
    FloatVar_t{"sv_move_slide_duration", &MovementSettings_t::slideDuration, "Seconds a slide lasts"},
    FloatVar_t{"sv_move_slide_decelerate", &MovementSettings_t::slideDecelerate, "Speed lost while sliding (m/s^2)"},
};

}  // namespace

void defineSharedVars(zigzag::IVars& vars) {
    using zigzag::EVarFlags;
    using zigzag::VarValue_t;
    // Latched: the map of a running server does not change under its players.
    vars.define({.name = "sv_map",
                 .description = "The map (world) the server runs",
                 .defaultValue = VarValue_t{std::string{"arena"}},
                 .flags = EVarFlags::kReplicated | EVarFlags::kLatched,
                 .choices = {"arena", "moon"}});
    const MovementSettings_t defaults;
    for (const FloatVar_t& var : kFloatVars) {
        vars.define({.name = var.name,
                     .description = var.description,
                     .defaultValue = VarValue_t{defaults.*var.member},
                     .flags = EVarFlags::kReplicated,
                     .minimum = 0.0f});
    }
    vars.define({.name = "sv_move_slide",
                 .description = "Crouching out of a sprint starts a slide",
                 .defaultValue = VarValue_t{defaults.slide},
                 .flags = EVarFlags::kReplicated});
}

MovementSettings_t movementSettings(const zigzag::IVars& vars) {
    MovementSettings_t settings;
    for (const FloatVar_t& var : kFloatVars) {
        settings.*var.member = vars.getFloat(var.name);
    }
    settings.slide = vars.getBool("sv_move_slide");
    if (mapFromName(vars.getString("sv_map")) == EMap::kMoon) {
        settings.gravity *= kMoonGravityScale;
    }
    return settings;
}

std::vector<zigzag::ComponentDesc_t> componentDescs() {
    using zigzag::EFieldType;
    using zigzag::EInterpolation;
    return {
        {.id = kComponentPawn,
         .name = "pawn",
         .size = sizeof(PawnRecord_t),
         .fields = {{.offset = offsetof(PawnRecord_t, position), .type = EFieldType::kVec3},
                    {.offset = offsetof(PawnRecord_t, yaw), .type = EFieldType::kAngle},
                    {.offset = offsetof(PawnRecord_t, pitch), .type = EFieldType::kAngle}},
         .priority = 5,
         .interpolation = EInterpolation::kLinear},
        {.id = kComponentProjectile,
         .name = "projectile",
         .size = sizeof(ProjectileRecord_t),
         .fields = {{.offset = offsetof(ProjectileRecord_t, position), .type = EFieldType::kVec3}},
         .priority = 3,
         .interpolation = EInterpolation::kExtrapolate},
        {.id = kComponentProp, .name = "prop", .size = sizeof(PropRecord_t), .sendInterval = 4, .priority = 1,
         .interpolation = EInterpolation::kSnap},
        {.id = kComponentPlayer, .name = "player", .size = sizeof(PlayerRecord_t), .sendInterval = 4, .priority = 4,
         .interpolation = EInterpolation::kSnap},
    };
}

namespace movement {
namespace {

constexpr float kInputEpsilon = 0.1f;

glm::vec2 horizontal(const glm::vec3& velocity) {
    return {velocity.x, velocity.z};
}

void setHorizontal(glm::vec3& velocity, const glm::vec2& value) {
    velocity.x = value.x;
    velocity.z = value.y;
}

// Moves `from` toward `to` by at most `maxStep`.
glm::vec2 approach(const glm::vec2& from, const glm::vec2& to, float maxStep) {
    const glm::vec2 delta = to - from;
    const float distance = glm::length(delta);
    return distance <= maxStep ? to : from + delta * (maxStep / distance);
}

bool sprinting(const Input_t& input) {
    return (input.buttons & kButtonSprint) != 0 && (input.buttons & kButtonCrouch) == 0 && input.forward > 0.5f;
}

// The horizontal velocity the player asks for: direction from the keys and the view, speed from the stance.
glm::vec2 wishVelocity(const Input_t& input, const MovementSettings_t& settings) {
    // At yaw 0: forward = -Z, right = +X.
    const glm::vec2 forward{std::sin(input.yaw), -std::cos(input.yaw)};
    const glm::vec2 right{std::cos(input.yaw), std::sin(input.yaw)};
    const glm::vec2 raw = forward * input.forward + right * input.side;
    const float length = glm::length(raw);
    if (length < kInputEpsilon) {
        return glm::vec2{0.0f};
    }
    float speed = sprinting(input) ? settings.sprintSpeed : settings.runSpeed;
    if ((input.buttons & kButtonCrouch) != 0) {
        speed *= settings.crouchScale;
    } else if (input.forward < -0.5f) {
        speed *= settings.backScale;
    }
    return raw / length * (speed * std::min(length, 1.0f));
}

// A slide keeps its direction and only loses speed; it ends by itself, or when it has become slower than a crouch walk.
void slideMove(MoveState_t& state, const MovementSettings_t& settings, float dt) {
    const glm::vec2 velocity = horizontal(state.velocity);
    setHorizontal(state.velocity, approach(velocity, glm::vec2{0.0f}, settings.slideDecelerate * dt));
    state.slideTime -= dt;
    if (glm::length(velocity) < settings.runSpeed * settings.crouchScale) {
        state.slideTime = 0.0f;
    }
}

void groundMove(MoveState_t& state, const Input_t& input, uint32_t pressed, const MovementSettings_t& settings, float dt) {
    const glm::vec2 velocity = horizontal(state.velocity);
    const float speed = glm::length(velocity);
    if (settings.slide && state.slideTime <= 0.0f && (pressed & kButtonCrouch) != 0 && speed >= settings.slideMinSpeed) {
        state.slideTime = settings.slideDuration;
        setHorizontal(state.velocity, velocity / speed * std::max(speed, settings.slideSpeed));
        return;
    }
    if (state.slideTime > 0.0f) {
        slideMove(state, settings, dt);
        return;
    }
    // Quick to start, quicker to stop: braking is used when the wanted speed is lower than the current one.
    const glm::vec2 wish = wishVelocity(input, settings);
    const float rate = glm::length(wish) < speed ? settings.groundDecelerate : settings.groundAccelerate;
    setHorizontal(state.velocity, approach(velocity, wish, rate * dt));
}

// In the air the speed is what the jump started with: the keys only bend the direction a little.
void airMove(MoveState_t& state, const Input_t& input, const MovementSettings_t& settings, float dt) {
    const glm::vec2 velocity = horizontal(state.velocity);
    const float cap = std::max(glm::length(velocity), settings.runSpeed * settings.crouchScale);
    glm::vec2 steered = velocity + wishVelocity(input, settings) * (settings.airControl * dt / std::max(settings.runSpeed, 0.01f));
    if (const float speed = glm::length(steered); speed > cap) {
        steered *= cap / speed;
    }
    setHorizontal(state.velocity, steered);
}

}  // namespace

glm::vec3 lookDirection(float yaw, float pitch) {
    return {std::cos(pitch) * std::sin(yaw), std::sin(pitch), -std::cos(pitch) * std::cos(yaw)};
}

void step(zigzag::IPhysics* physics, zigzag::CharacterHandle_t body, MoveState_t& state, const Input_t& input,
          const MovementSettings_t& settings, float dt) {
    const uint32_t pressed = input.buttons & ~state.buttons;
    state.buttons = input.buttons;
    const bool wasOnGround = state.onGround != 0;
    state.jumpFatigue = std::max(state.jumpFatigue - dt, 0.0f);

    if (!wasOnGround) {
        state.slideTime = 0.0f;  // leaving the ground ends a slide
        airMove(state, input, settings, dt);
    } else if ((pressed & kButtonJump) != 0) {
        // A jump right after another is lower (down to half): hopping around is not a way to move.
        const float tired = settings.jumpFatigue > 0.0f ? state.jumpFatigue / settings.jumpFatigue : 0.0f;
        state.velocity.y = settings.jumpSpeed * (1.0f - 0.5f * tired);
        state.jumpFatigue = settings.jumpFatigue;
        state.slideTime = 0.0f;  // jumping cancels a slide and keeps its speed
    } else {
        groundMove(state, input, pressed, settings, dt);
    }
    state.velocity.y -= settings.gravity * dt;  // every tick: ground contact comes back from physics
    const bool falling = state.velocity.y < -1.0f;  // a real fall, not a one-tick loss of contact on an edge

    if (physics != nullptr && body != 0) {
        const zigzag::CharacterState_t start{.character = body, .position = state.position, .velocity = state.velocity};
        physics->writeCharacters({&start, 1});
        const zigzag::CharacterResult_t result = physics->moveCharacter(body, state.velocity, dt);
        state.position = result.position;
        state.onGround = result.onGround ? 1 : 0;
    } else {
        state.position += state.velocity * dt;
        state.onGround = state.position.y <= 0.0f ? 1 : 0;
        state.position.y = std::max(state.position.y, 0.0f);
    }
    if (state.onGround != 0 && state.velocity.y < 0.0f) {
        state.velocity.y = 0.0f;
    }
    if (state.onGround != 0 && !wasOnGround && falling) {
        setHorizontal(state.velocity, horizontal(state.velocity) * settings.landSlowdown);  // landing costs speed
    }
}

}  // namespace movement
}  // namespace game
