#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <glm/vec2.hpp>

namespace zigzag {

class IVars;

// physics2d.dll interface (Box2D v3): 2D rigid bodies, shapes, joints, queries, contact events, a kinematic
// character mover and tilemap colliders. One world per createWorld(). No GPU, no window, no thread of its own.
//
// Units: metres, seconds, kilograms; +y is up; angles in radians, counter-clockwise.
// Handles are plain integers that carry a generation: 0 is invalid, and a handle whose object was destroyed (or that
// belongs to another world) is refused: getters return zero values, setters return false.
// A world is not thread-safe: call it from one thread.
// The engine never decides what a contact means: events and queries hand back data, the game decides.

using Body2DHandle_t = uint64_t;
using Shape2DHandle_t = uint64_t;
using Chain2DHandle_t = uint64_t;
using Joint2DHandle_t = uint64_t;
using Character2DHandle_t = uint64_t;

inline constexpr uint32_t kPhysics2DAllLayers = ~0u;

enum class EBody2DType : uint8_t { kStatic, kKinematic, kDynamic };

struct Body2DDesc_t {
    EBody2DType type = EBody2DType::kStatic;
    glm::vec2 position{0.0f};  // body origin
    float angle = 0.0f;
    glm::vec2 linearVelocity{0.0f};
    float angularVelocity = 0.0f;
    float linearDamping = 0.0f;
    float angularDamping = 0.0f;
    float gravityScale = 1.0f;
    bool fixedRotation = false;
    bool bullet = false;  // continuous collision against dynamic bodies too (fast projectiles)
    bool enabled = true;  // a disabled body is out of the simulation and of every query
    bool allowSleep = true;
    uint64_t userData = 0;  // the game's (an entity id); handed back in events and queries via bodyUserData()
};

// What every shape has. A shape collides with another when (layer & other.mask) != 0 and (other.layer & mask) != 0.
struct Shape2DDesc_t {
    float density = 1.0f;  // kg/m^2
    float friction = 0.6f;
    float restitution = 0.0f;  // bounciness; the larger of the two shapes' values is used
    bool sensor = false;       // reports overlaps (sensor events), never pushes, never returned by queries
    // Collides only with things above it (flat platforms): bodies and character movers pass up through it from
    // below and land on top (a contact counts only when it pushes up and the body is not moving up).
    bool oneWay = false;
    uint32_t layer = 1;                    // the layers this shape is on (bits)
    uint32_t mask = kPhysics2DAllLayers;   // the layers it collides with
};

// One-sided edge chain. Points are in body space. A loop is closed; an open chain does NOT collide on its first and
// last segment (they only give the neighbours a smooth joint). Solid is on the left of the direction of travel:
// counter-clockwise around a solid region.
struct Chain2DDesc_t {
    std::span<const glm::vec2> points;  // at least 4
    bool loop = false;
    float friction = 0.6f;
    float restitution = 0.0f;
    uint32_t layer = 1;
    uint32_t mask = kPhysics2DAllLayers;
};

enum class EJoint2DType : uint8_t { kRevolute, kPrismatic, kDistance, kWeld, kWheel, kMouse };

// Anchors and axis are in world space at creation time.
struct Joint2DDesc_t {
    EJoint2DType type = EJoint2DType::kRevolute;
    Body2DHandle_t bodyA = 0;  // kMouse: ignored (the world's own ground body is used)
    Body2DHandle_t bodyB = 0;  // kMouse: the dragged body
    glm::vec2 anchorA{0.0f};   // the pivot / attachment point; kMouse: the grabbed point (and first target)
    glm::vec2 anchorB{0.0f};   // kDistance only: the point on body B (anchorA is on body A)
    glm::vec2 axis{1.0f, 0.0f};  // kPrismatic, kWheel: the direction body B may move along body A
    bool collideConnected = false;
    // Limits: angle (revolute), translation along the axis (prismatic, wheel), length (distance).
    bool enableLimit = false;
    float lower = 0.0f;
    float upper = 0.0f;
    // Motor: speed in rad/s (revolute, wheel) or m/s (prismatic, distance); max torque or force.
    bool enableMotor = false;
    float motorSpeed = 0.0f;
    float maxMotorForce = 0.0f;
    // Spring: revolute / prismatic toward the start pose, distance toward `length`, wheel suspension, weld softness
    // (off = rigid). kMouse always pulls with hertz / dampingRatio.
    bool enableSpring = false;
    float hertz = 5.0f;
    float dampingRatio = 0.7f;
    float length = -1.0f;    // kDistance: rest length; < 0 = the distance between the anchors at creation
    float maxForce = 1000.0f;  // kMouse: how hard it may pull (N)
};

// ---- character mover ----

// A vertical capsule moved with move-and-slide. Its position is the bottom of the capsule (the feet). It owns a
// kinematic body (characterBody) so sensors see it and it pushes dynamic bodies when the world steps.
struct Character2DDesc_t {
    glm::vec2 position{0.0f};  // feet
    float radius = 0.3f;
    float height = 1.0f;          // feet to top, at least 2 * radius
    float maxSlope = 0.7853982f;  // radians (45°): steeper ground is a wall
    float groundProbe = 0.05f;    // how far below the feet ground still counts as "on ground"
    uint32_t layer = 1;
    uint32_t mask = kPhysics2DAllLayers;  // what blocks it (sensors never do)
    uint64_t userData = 0;                // put on its body
};

struct Character2DResult_t {
    glm::vec2 position{0.0f};  // feet, after the move
    glm::vec2 velocity{0.0f};  // the given velocity with the parts into walls / ground / ceiling removed
    bool onGround = false;     // standing on ground no steeper than maxSlope (and not moving up)
    glm::vec2 groundNormal{0.0f, 1.0f};
    Body2DHandle_t groundBody = 0;  // what it stands on (0 in the air)
    bool hitWall = false;
    bool hitCeiling = false;
};

// ---- tilemap colliders ----

// Plain grid data: cell (x, y) is solid[y * width + x] != 0. Row 0 is the bottom row; `origin` is the lower-left
// corner of cell (0, 0). (Tiled stores rows top-down: flip them before handing them in.)
struct TileGrid2D_t {
    uint32_t width = 0;
    uint32_t height = 0;
    glm::vec2 tileSize{1.0f};
    glm::vec2 origin{0.0f};
    std::span<const uint8_t> solid;
    float friction = 0.6f;
    float restitution = 0.0f;
    uint32_t layer = 1;
    uint32_t mask = kPhysics2DAllLayers;
};

// ---- queries ----

struct Ray2DHit_t {
    bool hit = false;
    Shape2DHandle_t shape = 0;
    Body2DHandle_t body = 0;
    glm::vec2 point{0.0f};
    glm::vec2 normal{0.0f};  // zero for a shape cast that starts overlapping
    float fraction = 0.0f;   // of the translation, 0..1
};

struct Shape2DRef_t {
    Shape2DHandle_t shape = 0;
    Body2DHandle_t body = 0;
};

// ---- events (collected over every step() since the last takeEvents()) ----

struct ContactBegin2D_t {
    Shape2DHandle_t shapeA = 0;
    Shape2DHandle_t shapeB = 0;
    Body2DHandle_t bodyA = 0;
    Body2DHandle_t bodyB = 0;
    glm::vec2 point{0.0f};
    glm::vec2 normal{0.0f};  // from A to B
};

// Shapes may already be destroyed: their body is then 0.
struct ContactEnd2D_t {
    Shape2DHandle_t shapeA = 0;
    Shape2DHandle_t shapeB = 0;
    Body2DHandle_t bodyA = 0;
    Body2DHandle_t bodyB = 0;
};

// Two shapes met faster than phys2d_hit_speed.
struct ContactHit2D_t {
    Shape2DHandle_t shapeA = 0;
    Shape2DHandle_t shapeB = 0;
    Body2DHandle_t bodyA = 0;
    Body2DHandle_t bodyB = 0;
    glm::vec2 point{0.0f};
    glm::vec2 normal{0.0f};      // from A to B
    float approachSpeed = 0.0f;  // m/s, always positive
    float impulse = 0.0f;        // total normal impulse of that step (N*s); 0 if they already separated
};

struct SensorEvent2D_t {
    Shape2DHandle_t sensor = 0;
    Shape2DHandle_t visitor = 0;
    Body2DHandle_t sensorBody = 0;
    Body2DHandle_t visitorBody = 0;  // 0 if the visitor was destroyed
};

struct Physics2DEvents_t {
    std::vector<ContactBegin2D_t> contactBegins;
    std::vector<ContactEnd2D_t> contactEnds;
    std::vector<ContactHit2D_t> hits;
    std::vector<SensorEvent2D_t> sensorBegins;
    std::vector<SensorEvent2D_t> sensorEnds;
};

// ---- debug draw and stats ----

struct DebugLine2D_t {
    glm::vec2 a{0.0f};
    glm::vec2 b{0.0f};
    uint32_t color = 0xFFFFFF;  // 0xRRGGBB
};

struct DebugDraw2DOptions_t {
    bool shapes = true;
    bool joints = true;
    bool bounds = false;
    bool contacts = false;
    bool mass = false;
};

struct Physics2DStats_t {
    uint32_t bodies = 0;
    uint32_t awakeBodies = 0;
    uint32_t shapes = 0;  // a chain counts one per segment
    uint32_t contacts = 0;
    uint32_t joints = 0;
    uint32_t characters = 0;
    uint64_t steps = 0;
    double lastStepMs = 0.0;
};

class IPhysics2D {
public:
    virtual ~IPhysics2D() = default;

    // Advances by dt with phys2d_substeps substeps, then collects events. Variables are read here.
    virtual void step(float dt) = 0;

    // --- bodies ---
    [[nodiscard]] virtual Body2DHandle_t createBody(const Body2DDesc_t& desc) = 0;
    // Also destroys its shapes, chains and joints. false: stale handle, or the body of a character (destroy that).
    virtual bool destroyBody(Body2DHandle_t body) = 0;
    [[nodiscard]] virtual bool isBody(Body2DHandle_t body) const = 0;

    [[nodiscard]] virtual glm::vec2 position(Body2DHandle_t body) const = 0;
    [[nodiscard]] virtual float angle(Body2DHandle_t body) const = 0;
    [[nodiscard]] virtual glm::vec2 worldCenter(Body2DHandle_t body) const = 0;  // centre of mass
    [[nodiscard]] virtual glm::vec2 linearVelocity(Body2DHandle_t body) const = 0;
    [[nodiscard]] virtual float angularVelocity(Body2DHandle_t body) const = 0;
    [[nodiscard]] virtual float mass(Body2DHandle_t body) const = 0;
    [[nodiscard]] virtual bool isAwake(Body2DHandle_t body) const = 0;
    [[nodiscard]] virtual uint64_t bodyUserData(Body2DHandle_t body) const = 0;

    // Teleport: wakes the body, its contacts are rebuilt at the next step.
    virtual bool setTransform(Body2DHandle_t body, const glm::vec2& position, float angle) = 0;
    virtual bool setLinearVelocity(Body2DHandle_t body, const glm::vec2& velocity) = 0;
    virtual bool setAngularVelocity(Body2DHandle_t body, float velocity) = 0;
    virtual bool setType(Body2DHandle_t body, EBody2DType type) = 0;
    virtual bool setLinearDamping(Body2DHandle_t body, float damping) = 0;
    virtual bool setAngularDamping(Body2DHandle_t body, float damping) = 0;
    virtual bool setGravityScale(Body2DHandle_t body, float scale) = 0;
    virtual bool setFixedRotation(Body2DHandle_t body, bool fixed) = 0;
    virtual bool setBullet(Body2DHandle_t body, bool bullet) = 0;
    virtual bool setEnabled(Body2DHandle_t body, bool enabled) = 0;
    virtual bool setAwake(Body2DHandle_t body, bool awake) = 0;
    virtual bool setBodyUserData(Body2DHandle_t body, uint64_t userData) = 0;

    // Forces act over the next step; impulses change the velocity at once. Points are in world space.
    virtual bool applyForce(Body2DHandle_t body, const glm::vec2& force, const glm::vec2& point) = 0;
    virtual bool applyForceToCenter(Body2DHandle_t body, const glm::vec2& force) = 0;
    virtual bool applyImpulse(Body2DHandle_t body, const glm::vec2& impulse, const glm::vec2& point) = 0;
    virtual bool applyImpulseToCenter(Body2DHandle_t body, const glm::vec2& impulse) = 0;
    virtual bool applyTorque(Body2DHandle_t body, float torque) = 0;
    virtual bool applyAngularImpulse(Body2DHandle_t body, float impulse) = 0;

    // --- shapes (body space; 0 on a stale body or bad geometry) ---
    [[nodiscard]] virtual Shape2DHandle_t addBox(Body2DHandle_t body, const glm::vec2& halfExtents, const glm::vec2& center,
                                                 float angle, const Shape2DDesc_t& desc) = 0;
    [[nodiscard]] virtual Shape2DHandle_t addCircle(Body2DHandle_t body, const glm::vec2& center, float radius,
                                                    const Shape2DDesc_t& desc) = 0;
    [[nodiscard]] virtual Shape2DHandle_t addCapsule(Body2DHandle_t body, const glm::vec2& center1, const glm::vec2& center2,
                                                     float radius, const Shape2DDesc_t& desc) = 0;
    // Convex hull of 3..8 points (collinear or duplicate points are dropped); radius rounds the corners.
    [[nodiscard]] virtual Shape2DHandle_t addPolygon(Body2DHandle_t body, std::span<const glm::vec2> points, float radius,
                                                     const Shape2DDesc_t& desc) = 0;
    // A two-sided line segment (no mass).
    [[nodiscard]] virtual Shape2DHandle_t addSegment(Body2DHandle_t body, const glm::vec2& a, const glm::vec2& b,
                                                     const Shape2DDesc_t& desc) = 0;
    virtual bool removeShape(Shape2DHandle_t shape) = 0;
    [[nodiscard]] virtual bool isShape(Shape2DHandle_t shape) const = 0;
    [[nodiscard]] virtual Body2DHandle_t shapeBody(Shape2DHandle_t shape) const = 0;
    virtual bool setShapeLayer(Shape2DHandle_t shape, uint32_t layer, uint32_t mask) = 0;
    virtual bool setFriction(Shape2DHandle_t shape, float friction) = 0;
    virtual bool setRestitution(Shape2DHandle_t shape, float restitution) = 0;

    // Chains belong on static bodies (they have no mass).
    [[nodiscard]] virtual Chain2DHandle_t addChain(Body2DHandle_t body, const Chain2DDesc_t& desc) = 0;
    virtual bool removeChain(Chain2DHandle_t chain) = 0;

    // A new static body holding the outline of every solid region as closed chains: neighbouring cells are merged
    // and straight runs become one segment, so nothing catches on tile borders. Destroy it with destroyBody.
    // 0: empty grid or solid.size() != width * height.
    [[nodiscard]] virtual Body2DHandle_t addTileColliders(const TileGrid2D_t& grid) = 0;

    // --- joints (0 on stale bodies) ---
    [[nodiscard]] virtual Joint2DHandle_t createJoint(const Joint2DDesc_t& desc) = 0;
    virtual bool destroyJoint(Joint2DHandle_t joint) = 0;
    [[nodiscard]] virtual bool isJoint(Joint2DHandle_t joint) const = 0;
    virtual bool setMouseTarget(Joint2DHandle_t joint, const glm::vec2& target) = 0;  // kMouse only
    virtual bool setMotorSpeed(Joint2DHandle_t joint, float speed) = 0;  // revolute, prismatic, wheel, distance

    // --- character mover ---
    [[nodiscard]] virtual Character2DHandle_t createCharacter(const Character2DDesc_t& desc) = 0;
    virtual bool destroyCharacter(Character2DHandle_t character) = 0;
    // Moves by velocity * dt, sliding along what blocks it; climbs slopes up to maxSlope, treats steeper ones as
    // walls, passes up through one-way shapes and lands on them. Gravity is the caller's: put it in the velocity.
    [[nodiscard]] virtual Character2DResult_t moveCharacter(Character2DHandle_t character, const glm::vec2& velocity, float dt) = 0;
    virtual bool setCharacterPosition(Character2DHandle_t character, const glm::vec2& feet) = 0;
    [[nodiscard]] virtual glm::vec2 characterPosition(Character2DHandle_t character) const = 0;
    [[nodiscard]] virtual Body2DHandle_t characterBody(Character2DHandle_t character) const = 0;

    // --- queries: only shapes whose layer is in `mask`; sensors are never returned ---
    // Closest hit along origin -> origin + translation.
    [[nodiscard]] virtual Ray2DHit_t rayCast(const glm::vec2& origin, const glm::vec2& translation, uint32_t mask) const = 0;
    // Every hit, nearest first (out is replaced).
    virtual void rayCastAll(const glm::vec2& origin, const glm::vec2& translation, uint32_t mask, std::vector<Ray2DHit_t>& out) const = 0;
    // Sweeps a convex shape (1..8 world-space points around the hull, rounded by radius: one point + radius = a circle,
    // two = a capsule, four = a box) and returns the closest hit. Starting inside something gives fraction 0.
    [[nodiscard]] virtual Ray2DHit_t shapeCast(std::span<const glm::vec2> points, float radius, const glm::vec2& translation,
                                               uint32_t mask) const = 0;
    // Shapes touching the point / box / circle, sorted by shape handle (out is replaced).
    virtual void overlapPoint(const glm::vec2& point, uint32_t mask, std::vector<Shape2DRef_t>& out) const = 0;
    virtual void overlapBox(const glm::vec2& center, const glm::vec2& halfExtents, float angle, uint32_t mask,
                            std::vector<Shape2DRef_t>& out) const = 0;
    virtual void overlapCircle(const glm::vec2& center, float radius, uint32_t mask, std::vector<Shape2DRef_t>& out) const = 0;

    // --- events, debug, stats ---
    // Moves every event collected since the last call into out (its old contents are replaced).
    virtual void takeEvents(Physics2DEvents_t& out) = 0;
    // The world as lines for a renderer (out is replaced).
    virtual void debugDraw(const DebugDraw2DOptions_t& options, std::vector<DebugLine2D_t>& out) const = 0;
    [[nodiscard]] virtual Physics2DStats_t stats() const = 0;
};

// Variables (defined on `vars` when given; worlds sharing one IVars share them):
//   phys2d_gravity_x, phys2d_gravity_y (m/s^2, default 0, -10), phys2d_substeps (4, 1..16),
//   phys2d_hit_speed (1 m/s: slower meetings give no hit event), phys2d_restitution_speed (1 m/s: slower ones do
//   not bounce), phys2d_sleep (on), phys2d_continuous (on).
struct Physics2DWorldDesc_t {
    IVars* vars = nullptr;  // nullptr: the defaults above
};

// One world per scene (or per server map, or per client prediction). The factory owns them; destroyWorld frees one
// early, otherwise they live until the module is unloaded.
class IPhysics2DFactory {
public:
    virtual ~IPhysics2DFactory() = default;
    [[nodiscard]] virtual IPhysics2D* createWorld(const Physics2DWorldDesc_t& desc) = 0;
    virtual void destroyWorld(IPhysics2D* world) = 0;
};

inline constexpr char kPhysics2DFactoryInterface[] = "Physics2DFactory001";

}  // namespace zigzag
