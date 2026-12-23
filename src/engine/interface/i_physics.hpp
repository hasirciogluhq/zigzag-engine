#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

namespace zigzag {

class IVars;

// physics.dll interface (Jolt): 3D rigid bodies, character capsules, queries, events, state for rollback.
// The same world type serves an offline game, a server and a client's prediction. No thread of its own.
//
// Units: metres, seconds, kilograms, radians; +y is up.
// Everything works on arrays: the game keeps its own and hands in spans. Where a call takes two spans, only the
// shorter length is processed; the rest of the longer one is ignored (left as it was).
// The order of an input span is the order of simulation: equal calls on an equal saved state give equal results on
// the same machine and build (not across platforms or builds).
// Handles carry a generation: 0 is invalid, and a stale handle is skipped (its output element is a default value).
// Two worlds that create and destroy the same things in the same order give out the same handles.
// A world is not thread-safe, and worlds are created and destroyed on one thread.

using BodyHandle_t = uint64_t;
using CharacterHandle_t = uint64_t;

inline constexpr uint32_t kPhysicsAllLayers = ~0u;

// ---- bodies ----

enum class EBodyType : uint8_t {
    kStatic,     // never moves by itself
    kKinematic,  // moves with the velocity it is given; nothing pushes it
    kDynamic,
};
enum class EBodyShape : uint8_t { kBox, kSphere, kCapsule, kHeightField };

// A height with this value is a hole: nothing collides with the triangles that use the sample.
inline constexpr float kHeightFieldHole = std::numeric_limits<float>::max();
inline constexpr uint32_t kMaxHeightFieldSamples = 4096;  // per side

// Terrain: a grid of heights, a surface without thickness (nothing is "inside" it). Static bodies only, no sensors.
// Sample (x, z) is heights[z * samplesX + x] and lies at (x * spacing, height, z * spacing) from the body's position,
// turned by its rotation: sample (0, 0) is at the position, a row runs along +x, the next row is further along +z.
// Each cell is two triangles that meet on the line from sample (x, z) to sample (x + 1, z + 1).
struct HeightField_t {
    uint32_t samplesX = 0;  // 2..kMaxHeightFieldSamples; samplesZ may differ
    uint32_t samplesZ = 0;
    float spacing = 1.0f;            // between neighbouring samples, along x and z
    std::span<const float> heights;  // samplesX * samplesZ; copied when the body is created
};

// The shape is centred on the position (kHeightField: see HeightField_t). Two things collide when (a.layer & b.mask) != 0 and (b.layer & a.mask) != 0.
struct BodyDesc_t {
    EBodyType type = EBodyType::kStatic;
    EBodyShape shape = EBodyShape::kBox;
    glm::vec3 halfExtents{0.5f};  // kBox
    float radius = 0.5f;          // kSphere, kCapsule
    float height = 2.0f;          // kCapsule: along y, end to end, at least 2 * radius
    HeightField_t heightField;    // kHeightField
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};  // w, x, y, z
    glm::vec3 linearVelocity{0.0f};
    glm::vec3 angularVelocity{0.0f};
    float density = 1000.0f;  // kg/m^3 (water)
    float friction = 0.6f;    // of a pair: sqrt(a * b)
    float restitution = 0.0f;  // of a pair: the larger one
    float linearDamping = 0.0f;
    float angularDamping = 0.05f;
    float gravityScale = 1.0f;
    // Reports what is inside it (sensor events: dynamic and kinematic bodies, characters), never pushes, never
    // returned by queries. Sensors do not see each other.
    bool sensor = false;
    bool bullet = false;  // continuous collision (fast projectiles)
    uint32_t layer = 1;   // the layers it is on (bits)
    uint32_t mask = kPhysicsAllLayers;  // the layers it collides with
    uint64_t userData = 0;  // the game's (an entity id); read back with bodyUserData()
};

struct BodyState_t {
    BodyHandle_t body = 0;
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 linearVelocity{0.0f};
    glm::vec3 angularVelocity{0.0f};
    bool awake = false;
};

// Changes the velocity at once. A push at a world point p is linear = j, angular = cross(p - position, j).
struct BodyImpulse_t {
    BodyHandle_t body = 0;
    glm::vec3 linear{0.0f};   // N*s, at the centre
    glm::vec3 angular{0.0f};  // N*m*s
};

// Acts over the next step().
struct BodyForce_t {
    BodyHandle_t body = 0;
    glm::vec3 force{0.0f};   // N, at the centre
    glm::vec3 torque{0.0f};  // N*m
};

// ---- characters ----

// An upright capsule that moves only when told to (move and slide). Its position is at the feet.
struct CharacterDesc_t {
    glm::vec3 position{0.0f};  // feet
    float radius = 0.3f;
    float height = 1.8f;          // feet to top, at least 2 * radius
    float maxSlope = 0.8726646f;  // radians (50 degrees): steeper ground is a wall
    float maxStep = 0.0f;         // metres: walks up steps this high when on the ground; 0: a step is a wall
    uint32_t layer = 1;
    uint32_t mask = kPhysicsAllLayers;
    uint64_t userData = 0;  // read back with characterUserData()
};

struct CharacterMove_t {
    CharacterHandle_t character = 0;
    glm::vec3 velocity{0.0f};  // gravity is the caller's: put it in here
};

struct CharacterResult_t {
    glm::vec3 position{0.0f};  // feet, after the move
    glm::vec3 velocity{0.0f};  // the given velocity without the parts into what it touched
    bool onGround = false;     // on ground no steeper than maxSlope
    glm::vec3 groundNormal{0.0f, 1.0f, 0.0f};
    BodyHandle_t groundBody = 0;  // what it stands on (0 in the air or on another character)
};

struct CharacterState_t {
    CharacterHandle_t character = 0;
    glm::vec3 position{0.0f};  // feet
    glm::vec3 velocity{0.0f};  // of the last move
};

struct CharacterSize_t {
    CharacterHandle_t character = 0;
    float radius = 0.3f;
    float height = 1.8f;
};

// ---- queries ----

// Sees bodies, not characters (test those with rayCapsule in engine/core/ray.hpp) and not sensors.
struct RayQuery_t {
    glm::vec3 origin{0.0f};
    glm::vec3 direction{0.0f, 0.0f, -1.0f};  // any length but 0
    float maxDistance = 1000.0f;
    uint32_t mask = kPhysicsAllLayers;  // only bodies on these layers
};

struct RayHit_t {
    bool hit = false;
    float distance = 0.0f;  // 0 when the ray starts inside the body
    glm::vec3 point{0.0f};
    glm::vec3 normal{0.0f};  // of a height field: its upper side, also when the ray comes from below
    BodyHandle_t body = 0;
};

// ---- events (collected over every step() since the last takeEvents()) ----

// Bodies that touch and then fall asleep still touch: no end event. bodyA < bodyB.
struct ContactBegin_t {
    BodyHandle_t bodyA = 0;
    BodyHandle_t bodyB = 0;
    glm::vec3 point{0.0f};
    glm::vec3 normal{0.0f};  // from A to B
};

// An end event also comes when one side was destroyed; that handle is then stale.
struct ContactEnd_t {
    BodyHandle_t bodyA = 0;
    BodyHandle_t bodyB = 0;
};

// Exactly one of body and character is set. Characters are tested where they stand at the end of step().
struct SensorEvent_t {
    BodyHandle_t sensor = 0;
    BodyHandle_t body = 0;
    CharacterHandle_t character = 0;
};

// Ordered by step, then by handles.
struct PhysicsEvents_t {
    std::vector<ContactBegin_t> contactBegins;
    std::vector<ContactEnd_t> contactEnds;
    std::vector<SensorEvent_t> sensorBegins;
    std::vector<SensorEvent_t> sensorEnds;
};

struct PhysicsStats_t {
    uint32_t bodies = 0;
    uint32_t awakeBodies = 0;
    uint32_t characters = 0;
    uint32_t contacts = 0;  // touching body pairs, sensors included
    uint64_t steps = 0;
    double lastStepMs = 0.0;
};

class IPhysics {
public:
    virtual ~IPhysics() = default;

    // --- bodies ---
    // out[i] = 0: bad description (size, density, a height field that is not static or whose heights do not fit its
    // size, a number that is not finite) or the world is full.
    virtual void createBodies(std::span<const BodyDesc_t> descs, std::span<BodyHandle_t> out) = 0;
    // Wakes what touched them.
    virtual void destroyBodies(std::span<const BodyHandle_t> bodies) = 0;
    virtual void readStates(std::span<const BodyHandle_t> bodies, std::span<BodyState_t> out) const = 0;
    // Teleports: a server snapshot, a respawn. Also how a kinematic body gets its velocity. A static body takes only
    // the position and rotation. States with numbers that are not finite are skipped.
    virtual void writeStates(std::span<const BodyState_t> states) = 0;
    // What a server replicates, sorted by handle (out is replaced): every awake body, and once, with awake = false,
    // each body that fell asleep in the last step(), so that the receiver gets its resting place.
    virtual void awakeStates(std::vector<BodyState_t>& out) const = 0;
    // Dynamic bodies only; they wake up.
    virtual void applyImpulses(std::span<const BodyImpulse_t> impulses) = 0;
    virtual void applyForces(std::span<const BodyForce_t> forces) = 0;
    [[nodiscard]] virtual uint64_t bodyUserData(BodyHandle_t body) const = 0;

    // Advances the bodies by dt (nothing happens when dt <= 0). Variables are read here. Characters do not move.
    virtual void step(float dt) = 0;

    // --- characters ---
    // out[i] = 0: bad description.
    virtual void createCharacters(std::span<const CharacterDesc_t> descs, std::span<CharacterHandle_t> out) = 0;
    virtual void destroyCharacters(std::span<const CharacterHandle_t> characters) = 0;
    // Moves each one by velocity * dt, one after the other, sliding along what blocks it and pushing dynamic bodies.
    virtual void moveCharacters(std::span<const CharacterMove_t> moves, float dt, std::span<CharacterResult_t> out) = 0;
    virtual void readCharacters(std::span<const CharacterHandle_t> characters, std::span<CharacterState_t> out) const = 0;
    // Teleports (a client's correction, a respawn).
    virtual void writeCharacters(std::span<const CharacterState_t> states) = 0;
    // Crouch and stand up; the feet stay. accepted[i] = false: stale handle, bad size, or the larger capsule would be
    // inside something (the old size stays).
    virtual void resizeCharacters(std::span<const CharacterSize_t> sizes, std::span<bool> accepted) = 0;
    [[nodiscard]] virtual uint64_t characterUserData(CharacterHandle_t character) const = 0;
    // On: characters block each other (layers and masks apply). Default: off.
    virtual void setCharacterCollisions(bool enabled) = 0;

    // --- queries ---
    // Closest hit of each ray.
    virtual void castRays(std::span<const RayQuery_t> rays, std::span<RayHit_t> out) const = 0;
    // Bodies on the layers in `mask` that touch the volume, sorted by handle (out is replaced). No sensors, no characters.
    virtual void overlapSphere(const glm::vec3& center, float radius, uint32_t mask, std::vector<BodyHandle_t>& out) const = 0;
    virtual void overlapBox(const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation, uint32_t mask,
                            std::vector<BodyHandle_t>& out) const = 0;

    // Moves every event since the last call into out (its old contents are replaced, its memory is reused).
    virtual void takeEvents(PhysicsEvents_t& out) = 0;

    // --- rollback ---
    // The whole dynamic state: bodies, contacts, characters and their sizes (out is replaced). For memory of the same
    // process and build, not for the network: send BodyState_t and CharacterState_t there.
    virtual void saveState(std::vector<std::byte>& out) const = 0;
    // false, and nothing changed: damaged bytes, or the world does not have exactly the bodies and characters it had
    // at the save. On success events not taken yet are dropped (the steps are simulated again).
    [[nodiscard]] virtual bool restoreState(std::span<const std::byte> state) = 0;

    [[nodiscard]] virtual PhysicsStats_t stats() const = 0;

    // --- one element ---
    [[nodiscard]] BodyHandle_t createBody(const BodyDesc_t& desc) {
        BodyHandle_t body = 0;
        createBodies({&desc, 1}, {&body, 1});
        return body;
    }
    [[nodiscard]] CharacterHandle_t createCharacter(const CharacterDesc_t& desc) {
        CharacterHandle_t character = 0;
        createCharacters({&desc, 1}, {&character, 1});
        return character;
    }
    CharacterResult_t moveCharacter(CharacterHandle_t character, const glm::vec3& velocity, float dt) {
        const CharacterMove_t move{character, velocity};
        CharacterResult_t result;
        moveCharacters({&move, 1}, dt, {&result, 1});
        return result;
    }
    [[nodiscard]] RayHit_t raycast(const RayQuery_t& ray) const {
        RayHit_t hit;
        castRays({&ray, 1}, {&hit, 1});
        return hit;
    }
};

// Variables (defined on `vars` when given; worlds sharing one IVars share them):
//   phys_gravity_x, phys_gravity_y, phys_gravity_z (m/s^2, default 0, -9.81, 0),
//   phys_substeps (1, 1..16: collision steps per step()), phys_sleep (on).
struct PhysicsWorldDesc_t {
    IVars* vars = nullptr;          // nullptr: the defaults above
    uint32_t maxBodies = 2048;      // more are refused
    uint32_t maxBodyPairs = 8192;   // pairs near each other in one step; more fall through each other
    uint32_t maxContacts = 4096;    // touching pairs in one step; more fall through each other
};

// One world per map, server or client prediction. The factory owns them; destroyWorld frees one early, otherwise they
// live until the module is unloaded.
class IPhysicsFactory {
public:
    virtual ~IPhysicsFactory() = default;
    // Ready to use; nullptr when a limit is 0 or above what Jolt supports.
    [[nodiscard]] virtual IPhysics* createWorld(const PhysicsWorldDesc_t& desc) = 0;
    virtual void destroyWorld(IPhysics* world) = 0;
};

inline constexpr char kPhysicsFactoryInterface[] = "PhysicsFactory001";

}  // namespace zigzag
