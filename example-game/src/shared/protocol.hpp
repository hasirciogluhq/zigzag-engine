#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

#include <glm/vec3.hpp>

// Everything the game's client and server send each other. The engine carries these structs as bytes
// (IEngineToServer / IEngineToClient): inputs, replicated records and game messages. All are plain 4-byte-aligned
// structs without padding, so the bytes are the same on both ends.
namespace game {

// Clients with another number are refused by the engine.
inline constexpr uint32_t kProtocol = 2;

inline constexpr float kEyeHeight = 1.6f;
inline constexpr int kMaxHealth = 100;
inline constexpr std::size_t kMaxNameLength = 19;

// --- input (client -> server, IEngineToClient::sendInput) ---

enum EButton : uint32_t {
    kButtonAttack = 1u << 0,
    kButtonJump = 1u << 1,
    kButtonCrouch = 1u << 2,
    kButtonSprint = 1u << 3,
};

struct Input_t {
    float forward = 0.0f;  // W = +1, S = -1
    float side = 0.0f;     // D = +1, A = -1
    float yaw = 0.0f;      // radians; yaw 0 looks toward -Z
    float pitch = 0.0f;
    uint32_t buttons = 0;  // EButton bits held
};
static_assert(sizeof(Input_t) == 20);

// What movement::step reads and writes: the whole state client-side prediction replays.
struct MoveState_t {
    glm::vec3 position{0.0f};  // feet
    glm::vec3 velocity{0.0f};
    float slideTime = 0.0f;    // seconds of slide left
    float jumpFatigue = 0.0f;  // seconds until a jump is at full height again
    uint32_t buttons = 0;  // of the last input: a button is "pressed" when it is held now and was not then
    uint32_t onGround = 0;
};
static_assert(sizeof(MoveState_t) == 40);

// --- replicated records (server -> client, ComponentDesc_t in shared.cpp) ---

enum EComponent : uint16_t {
    kComponentPawn = 1,
    kComponentProjectile = 2,
    kComponentProp = 3,
    kComponentPlayer = 4,
};

// A character. The entity id is the pawn's id on the server.
struct PawnRecord_t {
    glm::vec3 position{0.0f};
    float yaw = 0.0f;
    float pitch = 0.0f;
    int32_t health = kMaxHealth;
    uint32_t controller = 0;  // entity of the PlayerRecord_t that drives it; 0 = nobody
};
static_assert(sizeof(PawnRecord_t) == 28);

struct ProjectileRecord_t {
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
};
static_assert(sizeof(ProjectileRecord_t) == 24);

enum class EModel : uint32_t { kRobot, kDancer };
enum class EAnimState : uint32_t { kIdle, kGreet };

// An animated prop. Only the state travels; every client plays the clip itself.
struct PropRecord_t {
    glm::vec3 position{0.0f};
    float yaw = 0.0f;
    uint32_t model = 0;  // EModel
    uint32_t state = 0;  // EAnimState
};
static_assert(sizeof(PropRecord_t) == 24);

// A player or a bot (a controller on the server): the scoreboard row, and what its camera follows.
struct PlayerRecord_t {
    uint32_t client = 0;      // ClientId_t; 0 = bot
    uint32_t pawn = 0;        // the pawn it drives; 0 = none (dead or spectating)
    uint32_t viewTarget = 0;  // the pawn its camera follows; 0 = none
    int32_t kills = 0;
    int32_t deaths = 0;
    char name[kMaxNameLength + 1]{};  // NOLINT: fixed bytes on the wire
};
static_assert(sizeof(PlayerRecord_t) == 40);

// --- game messages (IEngineTo*::sendMessage; the channel is the message type) ---

enum EChannel : uint16_t {
    kChannelMove = 1,  // server -> one client, unreliable: MoveMessage_t
    kChannelHit = 2,   // server -> everyone, unreliable: HitMessage_t
};

// The server's state of the client's pawn after it applied input `sequence`: what prediction reconciles against.
struct MoveMessage_t {
    uint32_t sequence = 0;
    uint32_t pawn = 0;
    MoveState_t state;
};

struct HitMessage_t {
    glm::vec3 point{0.0f};
    uint32_t pawn = 0;  // the pawn that was hit; 0 = the world
};

template <typename T>
[[nodiscard]] std::span<const uint8_t> bytesOf(const T& value) {
    return {reinterpret_cast<const uint8_t*>(&value), sizeof(T)};
}

template <typename T>
[[nodiscard]] std::optional<T> fromBytes(std::span<const uint8_t> bytes) {
    if (bytes.size() != sizeof(T)) {
        return std::nullopt;
    }
    T value;
    std::memcpy(&value, bytes.data(), sizeof(T));
    return value;
}

}  // namespace game
