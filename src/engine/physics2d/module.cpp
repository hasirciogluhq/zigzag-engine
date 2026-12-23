#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_physics2d.hpp"
#include "engine/interface/i_profiler.hpp"
#include "engine/interface/i_vars.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <memory>
#include <numbers>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <box2d/box2d.h>
#include <glm/geometric.hpp>
#include <glm/vec2.hpp>

namespace zigzag {

namespace {

static_assert(sizeof(void*) == sizeof(uint64_t), "user data is kept in Box2D's void* slots");

constexpr char kGravityX[] = "phys2d_gravity_x";
constexpr char kGravityY[] = "phys2d_gravity_y";
constexpr char kSubsteps[] = "phys2d_substeps";
constexpr char kHitSpeed[] = "phys2d_hit_speed";
constexpr char kRestitutionSpeed[] = "phys2d_restitution_speed";
constexpr char kSleep[] = "phys2d_sleep";
constexpr char kContinuous[] = "phys2d_continuous";

constexpr glm::vec2 kDefaultGravity{0.0f, -10.0f};
constexpr int kDefaultSubsteps = 4;
constexpr int kMaxSubsteps = 16;
constexpr float kMinSize = 0.005f;  // Box2D's linear slop: anything smaller is degenerate
constexpr int kMoverIterations = 5;
constexpr float kMoverTolerance = 0.001f;
constexpr float kRiseSpeed = 0.01f;           // moving up faster than this is never "on ground"
constexpr float kMoverOneWayTolerance = 0.05f;  // feet this far below a one-way top still land on it
constexpr float kOneWayLeaveSpeed = 0.01f;      // m/s: a body moving up off a one-way shape faster than this passes
constexpr float kOneWayNormalY = 0.5f;           // a one-way shape holds only what touches it from above
constexpr float kCeilingNormalY = -0.5f;
constexpr int kCircleSegments = 16;

// Bits kept in a Box2D shape's userData.
constexpr uintptr_t kShapeOneWay = 1;

// ---- conversions ----

b2Vec2 toB2(const glm::vec2& v) { return {v.x, v.y}; }
glm::vec2 toGlm(b2Vec2 v) { return {v.x, v.y}; }

// Box2D ids (index, world, generation) as one integer; 0 stays the null id.
template <typename Id>
uint64_t pack(Id id) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(id.index1)) << 32) | (static_cast<uint64_t>(id.world0) << 16) |
           static_cast<uint64_t>(id.generation);
}

template <typename Id>
Id unpack(uint64_t handle) {
    Id id{};
    id.index1 = static_cast<int32_t>(handle >> 32);
    id.world0 = static_cast<uint16_t>(handle >> 16);
    id.generation = static_cast<uint16_t>(handle);
    return id;
}

b2Filter filterOf(uint32_t layer, uint32_t mask) {
    b2Filter filter = b2DefaultFilter();
    filter.categoryBits = layer;
    filter.maskBits = mask;
    filter.groupIndex = 0;
    return filter;
}

// Queries see every shape whose layer is in `mask`, whatever the shape's own mask says.
b2QueryFilter queryFilterOf(uint32_t mask) { return {~uint64_t{0}, mask}; }

bool isOneWay(b2ShapeId shape) {
    return (reinterpret_cast<uintptr_t>(b2Shape_GetUserData(shape)) & kShapeOneWay) != 0;
}

Body2DHandle_t bodyOfShape(b2ShapeId shape) { return b2Shape_IsValid(shape) ? pack(b2Shape_GetBody(shape)) : 0; }

b2BodyType bodyTypeOf(EBody2DType type) {
    switch (type) {
        case EBody2DType::kKinematic: return b2_kinematicBody;
        case EBody2DType::kDynamic: return b2_dynamicBody;
        case EBody2DType::kStatic: break;
    }
    return b2_staticBody;
}

float angleOf(b2Rot rotation) { return std::atan2(rotation.s, rotation.c); }

// ---- one-way shapes for bodies (Box2D pre-solve; runs inside b2World_Step on this thread) ----

bool preSolveOneWay(b2ShapeId shapeA, b2ShapeId shapeB, b2Manifold* manifold, void* /*context*/) {
    const bool oneWayA = isOneWay(shapeA);
    if (!oneWayA && !isOneWay(shapeB)) {
        return true;
    }
    // Keep the contact only when the other shape is above (the normal, from the platform to it, points up) and not
    // moving away along that normal. A shape rising through is below the platform (normal down) or still moving up.
    // (Overlap depth cannot tell them apart: a body landing at speed overlaps as deep as one passing up.)
    const b2Vec2 normal = oneWayA ? manifold->normal : b2Vec2{-manifold->normal.x, -manifold->normal.y};
    if (normal.y <= kOneWayNormalY) {
        return false;
    }
    const b2ShapeId platform = oneWayA ? shapeA : shapeB;
    const b2ShapeId other = oneWayA ? shapeB : shapeA;
    const glm::vec2 relative = toGlm(b2Body_GetLinearVelocity(b2Shape_GetBody(other))) -
                               toGlm(b2Body_GetLinearVelocity(b2Shape_GetBody(platform)));
    return glm::dot(relative, toGlm(normal)) <= kOneWayLeaveSpeed;
}

// ---- tile outlines ----

struct GridEdge_t {
    glm::ivec2 from{0};
    glm::ivec2 to{0};
};

constexpr uint32_t kNoEdge = ~0u;

uint64_t pointKey(const glm::ivec2& p) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(p.x)) << 32) | static_cast<uint32_t>(p.y);
}

// Every side of a solid cell that faces an empty cell (or the outside), directed so the solid is on its left.
std::vector<GridEdge_t> boundaryEdges(const TileGrid2D_t& grid) {
    const int width = static_cast<int>(grid.width);
    const int height = static_cast<int>(grid.height);
    auto solidAt = [&](int x, int y) {
        return x >= 0 && y >= 0 && x < width && y < height && grid.solid[static_cast<std::size_t>(y * width + x)] != 0;
    };
    std::vector<GridEdge_t> edges;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (!solidAt(x, y)) {
                continue;
            }
            if (!solidAt(x, y - 1)) edges.push_back({{x, y}, {x + 1, y}});
            if (!solidAt(x + 1, y)) edges.push_back({{x + 1, y}, {x + 1, y + 1}});
            if (!solidAt(x, y + 1)) edges.push_back({{x + 1, y + 1}, {x, y + 1}});
            if (!solidAt(x - 1, y)) edges.push_back({{x, y + 1}, {x, y}});
        }
    }
    return edges;
}

// At a vertex shared by two regions that touch only at a corner, turning left keeps the walk on its own region.
uint32_t nextEdge(const std::vector<GridEdge_t>& edges, const std::vector<uint32_t>& candidates, const std::vector<bool>& used,
                  uint32_t current, uint32_t start) {
    const glm::ivec2 direction = edges[current].to - edges[current].from;
    const glm::ivec2 left{-direction.y, direction.x};
    uint32_t best = kNoEdge;
    int bestRank = 3;
    for (const uint32_t candidate : candidates) {
        if (used[candidate] && candidate != start) {
            continue;
        }
        const glm::ivec2 d = edges[candidate].to - edges[candidate].from;
        const int rank = d == left ? 0 : (d == direction ? 1 : 2);
        if (rank < bestRank) {
            bestRank = rank;
            best = candidate;
        }
    }
    return best;
}

// Keeps only the corners of a closed outline.
std::vector<glm::ivec2> cornersOf(const std::vector<glm::ivec2>& loop) {
    std::vector<glm::ivec2> corners;
    const std::size_t count = loop.size();
    for (std::size_t i = 0; i < count; ++i) {
        const glm::ivec2 in = loop[i] - loop[(i + count - 1) % count];
        const glm::ivec2 out = loop[(i + 1) % count] - loop[i];
        if (in.x * out.y - in.y * out.x != 0) {
            corners.push_back(loop[i]);
        }
    }
    return corners;
}

// Closed outlines (in cell units) of every solid region and hole, solid on the left: counter-clockwise around solid.
std::vector<std::vector<glm::ivec2>> tileOutlines(const TileGrid2D_t& grid) {
    const std::vector<GridEdge_t> edges = boundaryEdges(grid);
    std::unordered_map<uint64_t, std::vector<uint32_t>> outgoing;
    for (uint32_t i = 0; i < edges.size(); ++i) {
        outgoing[pointKey(edges[i].from)].push_back(i);
    }
    std::vector<bool> used(edges.size(), false);
    std::vector<std::vector<glm::ivec2>> outlines;
    for (uint32_t start = 0; start < edges.size(); ++start) {
        if (used[start]) {
            continue;
        }
        std::vector<glm::ivec2> loop;
        uint32_t current = start;
        used[start] = true;
        while (true) {
            loop.push_back(edges[current].from);
            const uint32_t next = nextEdge(edges, outgoing[pointKey(edges[current].to)], used, current, start);
            if (next == start || next == kNoEdge) {
                break;
            }
            used[next] = true;
            current = next;
        }
        outlines.push_back(cornersOf(loop));
    }
    return outlines;
}

// ---- character mover helpers ----

struct MoverPlaneInfo_t {
    glm::vec2 normal{0.0f};  // as Box2D gave it (before a steep slope becomes a wall)
    Body2DHandle_t body = 0;
};

struct MoverQuery_t {
    b2ShapeId self{};  // the character's own capsule
    float feetY = 0.0f;
    bool movingDown = false;
    float cosMaxSlope = 0.0f;
    bool probe = false;  // ground probe: keep the planes as they are
    std::vector<b2CollisionPlane>* planes = nullptr;
    std::vector<MoverPlaneInfo_t>* infos = nullptr;
    float fraction = 1.0f;  // casts
};

// What blocks a mover: not itself, not sensors, one-way shapes only from above while not moving up.
bool blocksMover(const MoverQuery_t& query, b2ShapeId shape, const glm::vec2& point, const glm::vec2& normal) {
    if (B2_ID_EQUALS(shape, query.self) || b2Shape_IsSensor(shape)) {
        return false;
    }
    if (isOneWay(shape)) {
        return query.movingDown && normal.y > kOneWayNormalY && point.y <= query.feetY + kMoverOneWayTolerance;
    }
    return true;
}

// Ground steeper than the max slope pushes sideways only, like a wall, so the mover cannot climb it.
b2Plane wallIfTooSteep(b2Plane plane, float cosMaxSlope) {
    const b2Vec2 n = plane.normal;
    if (n.y > 0.0f && n.y < cosMaxSlope && std::abs(n.x) > 1e-4f) {
        plane.offset /= std::max(std::abs(n.x), 0.1f);
        plane.normal = {n.x > 0.0f ? 1.0f : -1.0f, 0.0f};
    }
    return plane;
}

bool onMoverPlane(b2ShapeId shape, const b2PlaneResult* result, void* context) {
    auto* query = static_cast<MoverQuery_t*>(context);
    // The plane point is in the shape's body space.
    const b2Transform transform = b2Body_GetTransform(b2Shape_GetBody(shape));
    const glm::vec2 point = toGlm(b2TransformPoint(transform, result->point));
    if (!blocksMover(*query, shape, point, toGlm(result->plane.normal))) {
        return true;
    }
    query->infos->push_back({toGlm(result->plane.normal), pack(b2Shape_GetBody(shape))});
    const b2Plane plane = query->probe ? result->plane : wallIfTooSteep(result->plane, query->cosMaxSlope);
    query->planes->push_back({plane, FLT_MAX, 0.0f, true});
    return true;
}

float onMoverCast(b2ShapeId shape, b2Vec2 point, b2Vec2 normal, float fraction, void* context) {
    auto* query = static_cast<MoverQuery_t*>(context);
    if (fraction <= 0.0f || !blocksMover(*query, shape, toGlm(point), toGlm(normal))) {
        return -1.0f;  // already touching (the planes handle it) or not in the way
    }
    query->fraction = std::min(query->fraction, fraction);
    return fraction;
}

// ---- query helpers ----

struct ClosestHit_t {
    Ray2DHit_t hit;
};

float onClosestHit(b2ShapeId shape, b2Vec2 point, b2Vec2 normal, float fraction, void* context) {
    if (b2Shape_IsSensor(shape)) {
        return -1.0f;
    }
    auto* closest = static_cast<ClosestHit_t*>(context);
    if (!closest->hit.hit || fraction < closest->hit.fraction) {
        closest->hit = {true, pack(shape), pack(b2Shape_GetBody(shape)), toGlm(point), toGlm(normal), fraction};
    }
    return fraction;
}

float onAnyHit(b2ShapeId shape, b2Vec2 point, b2Vec2 normal, float fraction, void* context) {
    if (b2Shape_IsSensor(shape)) {
        return -1.0f;
    }
    auto* hits = static_cast<std::vector<Ray2DHit_t>*>(context);
    hits->push_back({true, pack(shape), pack(b2Shape_GetBody(shape)), toGlm(point), toGlm(normal), fraction});
    return 1.0f;
}

bool onOverlap(b2ShapeId shape, void* context) {
    if (!b2Shape_IsSensor(shape)) {
        static_cast<std::vector<Shape2DRef_t>*>(context)->push_back({pack(shape), pack(b2Shape_GetBody(shape))});
    }
    return true;
}

struct PointQuery_t {
    b2Vec2 point{};
    std::vector<Shape2DRef_t>* out = nullptr;
};

bool onPointOverlap(b2ShapeId shape, void* context) {
    auto* query = static_cast<PointQuery_t*>(context);
    if (!b2Shape_IsSensor(shape) && b2Shape_TestPoint(shape, query->point)) {
        query->out->push_back({pack(shape), pack(b2Shape_GetBody(shape))});
    }
    return true;
}

void sortByShape(std::vector<Shape2DRef_t>& refs) {
    std::ranges::sort(refs, {}, &Shape2DRef_t::shape);
}

// ---- debug draw: Box2D's callbacks turned into lines ----

std::vector<DebugLine2D_t>& linesOf(void* context) { return *static_cast<std::vector<DebugLine2D_t>*>(context); }

void addLine(void* context, b2Vec2 a, b2Vec2 b, b2HexColor color) {
    linesOf(context).push_back({toGlm(a), toGlm(b), static_cast<uint32_t>(color)});
}

void addCircle(void* context, b2Vec2 center, float radius, b2HexColor color) {
    constexpr float kStep = 2.0f * std::numbers::pi_v<float> / static_cast<float>(kCircleSegments);
    b2Vec2 previous{center.x + radius, center.y};
    for (int i = 1; i <= kCircleSegments; ++i) {
        const float a = kStep * static_cast<float>(i);
        const b2Vec2 next{center.x + radius * std::cos(a), center.y + radius * std::sin(a)};
        addLine(context, previous, next, color);
        previous = next;
    }
}

void drawPolygon(const b2Vec2* vertices, int count, b2HexColor color, void* context) {
    for (int i = 0; i < count; ++i) {
        addLine(context, vertices[i], vertices[(i + 1) % count], color);
    }
}

void drawSolidPolygon(b2Transform transform, const b2Vec2* vertices, int count, float /*radius*/, b2HexColor color, void* context) {
    for (int i = 0; i < count; ++i) {
        addLine(context, b2TransformPoint(transform, vertices[i]), b2TransformPoint(transform, vertices[(i + 1) % count]), color);
    }
}

void drawCircle(b2Vec2 center, float radius, b2HexColor color, void* context) { addCircle(context, center, radius, color); }

void drawSolidCircle(b2Transform transform, float radius, b2HexColor color, void* context) {
    addCircle(context, transform.p, radius, color);
    addLine(context, transform.p, b2TransformPoint(transform, {radius, 0.0f}), color);  // shows the rotation
}

void drawSolidCapsule(b2Vec2 p1, b2Vec2 p2, float radius, b2HexColor color, void* context) {
    addCircle(context, p1, radius, color);
    addCircle(context, p2, radius, color);
    const glm::vec2 axis = toGlm(p2) - toGlm(p1);
    const float length = glm::length(axis);
    if (length > 0.0f) {
        const glm::vec2 side = glm::vec2{-axis.y, axis.x} * (radius / length);
        addLine(context, toB2(toGlm(p1) + side), toB2(toGlm(p2) + side), color);
        addLine(context, toB2(toGlm(p1) - side), toB2(toGlm(p2) - side), color);
    }
}

void drawSegment(b2Vec2 p1, b2Vec2 p2, b2HexColor color, void* context) { addLine(context, p1, p2, color); }

void drawTransform(b2Transform transform, void* context) {
    constexpr float kAxis = 0.2f;
    addLine(context, transform.p, b2TransformPoint(transform, {kAxis, 0.0f}), b2_colorRed);
    addLine(context, transform.p, b2TransformPoint(transform, {0.0f, kAxis}), b2_colorGreen);
}

void drawPoint(b2Vec2 p, float /*size*/, b2HexColor color, void* context) {
    constexpr float kHalf = 0.05f;
    addLine(context, {p.x - kHalf, p.y}, {p.x + kHalf, p.y}, color);
    addLine(context, {p.x, p.y - kHalf}, {p.x, p.y + kHalf}, color);
}

void defineVariables(IVars& vars) {
    vars.define({.name = kGravityX, .description = "2D physics: gravity along x (m/s^2)", .defaultValue = kDefaultGravity.x,
                 .flags = EVarFlags::kReplicated});
    vars.define({.name = kGravityY, .description = "2D physics: gravity along y (m/s^2, +y is up)", .defaultValue = kDefaultGravity.y,
                 .flags = EVarFlags::kReplicated});
    vars.define({.name = kSubsteps,
                 .description = "2D physics: solver substeps per step (more = stiffer stacks and joints, slower)",
                 .defaultValue = kDefaultSubsteps,
                 .flags = EVarFlags::kReplicated,
                 .minimum = 1.0f,
                 .maximum = static_cast<float>(kMaxSubsteps)});
    vars.define({.name = kHitSpeed, .description = "2D physics: slowest approach speed that gives a hit event (m/s)",
                 .defaultValue = 1.0f, .minimum = 0.0f});
    vars.define({.name = kRestitutionSpeed, .description = "2D physics: slower impacts than this do not bounce (m/s)",
                 .defaultValue = 1.0f, .minimum = 0.0f});
    vars.define({.name = kSleep, .description = "2D physics: let bodies at rest sleep", .defaultValue = true});
    vars.define({.name = kContinuous, .description = "2D physics: continuous collision of dynamic bodies against static ones",
                 .defaultValue = true});
}

}  // namespace

// Interface: IPhysics2D. One Box2D world (single-threaded: Box2D gets no task system). Bodies, shapes, chains and
// joints are Box2D ids packed into integers (Box2D refuses stale ones by generation); characters live in our slots.
class CPhysics2DWorld final : public IPhysics2D {
public:
    explicit CPhysics2DWorld(IVars* vars) : m_vars(vars) {
        if (m_vars != nullptr) {
            defineVariables(*m_vars);
        }
        b2WorldDef def = b2DefaultWorldDef();
        def.gravity = toB2(kDefaultGravity);
        m_world = b2CreateWorld(&def);
        b2World_SetPreSolveCallback(m_world, &preSolveOneWay, nullptr);
        applyVariables();
    }

    ~CPhysics2DWorld() override { b2DestroyWorld(m_world); }

    CPhysics2DWorld(const CPhysics2DWorld&) = delete;
    CPhysics2DWorld& operator=(const CPhysics2DWorld&) = delete;

    void step(float dt) override;

    // --- bodies ---
    [[nodiscard]] Body2DHandle_t createBody(const Body2DDesc_t& desc) override;
    bool destroyBody(Body2DHandle_t handle) override;
    [[nodiscard]] bool isBody(Body2DHandle_t handle) const override { return B2_IS_NON_NULL(body(handle)); }

    [[nodiscard]] glm::vec2 position(Body2DHandle_t handle) const override {
        const b2BodyId id = body(handle);
        return B2_IS_NULL(id) ? glm::vec2{0.0f} : toGlm(b2Body_GetPosition(id));
    }
    [[nodiscard]] float angle(Body2DHandle_t handle) const override {
        const b2BodyId id = body(handle);
        return B2_IS_NULL(id) ? 0.0f : angleOf(b2Body_GetRotation(id));
    }
    [[nodiscard]] glm::vec2 worldCenter(Body2DHandle_t handle) const override {
        const b2BodyId id = body(handle);
        return B2_IS_NULL(id) ? glm::vec2{0.0f} : toGlm(b2Body_GetWorldCenterOfMass(id));
    }
    [[nodiscard]] glm::vec2 linearVelocity(Body2DHandle_t handle) const override {
        const b2BodyId id = body(handle);
        return B2_IS_NULL(id) ? glm::vec2{0.0f} : toGlm(b2Body_GetLinearVelocity(id));
    }
    [[nodiscard]] float angularVelocity(Body2DHandle_t handle) const override {
        const b2BodyId id = body(handle);
        return B2_IS_NULL(id) ? 0.0f : b2Body_GetAngularVelocity(id);
    }
    [[nodiscard]] float mass(Body2DHandle_t handle) const override {
        const b2BodyId id = body(handle);
        return B2_IS_NULL(id) ? 0.0f : b2Body_GetMass(id);
    }
    [[nodiscard]] bool isAwake(Body2DHandle_t handle) const override {
        const b2BodyId id = body(handle);
        return B2_IS_NON_NULL(id) && b2Body_IsAwake(id);
    }
    [[nodiscard]] uint64_t bodyUserData(Body2DHandle_t handle) const override {
        const b2BodyId id = body(handle);
        return B2_IS_NULL(id) ? 0 : static_cast<uint64_t>(reinterpret_cast<uintptr_t>(b2Body_GetUserData(id)));
    }

    bool setTransform(Body2DHandle_t handle, const glm::vec2& position, float angle) override {
        return withBody(handle, [&](b2BodyId id) {
            b2Body_SetTransform(id, toB2(position), b2MakeRot(angle));
            // Box2D does not wake it: a sleeping body would keep its old contacts (and never report their end).
            if (b2Body_GetType(id) != b2_staticBody) {
                b2Body_SetAwake(id, true);
            }
        });
    }
    bool setLinearVelocity(Body2DHandle_t handle, const glm::vec2& velocity) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_SetLinearVelocity(id, toB2(velocity)); });
    }
    bool setAngularVelocity(Body2DHandle_t handle, float velocity) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_SetAngularVelocity(id, velocity); });
    }
    bool setType(Body2DHandle_t handle, EBody2DType type) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_SetType(id, bodyTypeOf(type)); });
    }
    bool setLinearDamping(Body2DHandle_t handle, float damping) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_SetLinearDamping(id, damping); });
    }
    bool setAngularDamping(Body2DHandle_t handle, float damping) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_SetAngularDamping(id, damping); });
    }
    bool setGravityScale(Body2DHandle_t handle, float scale) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_SetGravityScale(id, scale); });
    }
    bool setFixedRotation(Body2DHandle_t handle, bool fixed) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_SetFixedRotation(id, fixed); });
    }
    bool setBullet(Body2DHandle_t handle, bool bullet) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_SetBullet(id, bullet); });
    }
    bool setEnabled(Body2DHandle_t handle, bool enabled) override {
        return withBody(handle, [&](b2BodyId id) {
            if (enabled) {
                b2Body_Enable(id);
            } else {
                b2Body_Disable(id);
            }
        });
    }
    bool setAwake(Body2DHandle_t handle, bool awake) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_SetAwake(id, awake); });
    }
    bool setBodyUserData(Body2DHandle_t handle, uint64_t userData) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_SetUserData(id, reinterpret_cast<void*>(static_cast<uintptr_t>(userData))); });
    }

    bool applyForce(Body2DHandle_t handle, const glm::vec2& force, const glm::vec2& point) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_ApplyForce(id, toB2(force), toB2(point), true); });
    }
    bool applyForceToCenter(Body2DHandle_t handle, const glm::vec2& force) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_ApplyForceToCenter(id, toB2(force), true); });
    }
    bool applyImpulse(Body2DHandle_t handle, const glm::vec2& impulse, const glm::vec2& point) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_ApplyLinearImpulse(id, toB2(impulse), toB2(point), true); });
    }
    bool applyImpulseToCenter(Body2DHandle_t handle, const glm::vec2& impulse) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_ApplyLinearImpulseToCenter(id, toB2(impulse), true); });
    }
    bool applyTorque(Body2DHandle_t handle, float torque) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_ApplyTorque(id, torque, true); });
    }
    bool applyAngularImpulse(Body2DHandle_t handle, float impulse) override {
        return withBody(handle, [&](b2BodyId id) { b2Body_ApplyAngularImpulse(id, impulse, true); });
    }

    // --- shapes ---
    [[nodiscard]] Shape2DHandle_t addBox(Body2DHandle_t handle, const glm::vec2& halfExtents, const glm::vec2& center, float angle,
                                         const Shape2DDesc_t& desc) override;
    [[nodiscard]] Shape2DHandle_t addCircle(Body2DHandle_t handle, const glm::vec2& center, float radius, const Shape2DDesc_t& desc) override;
    [[nodiscard]] Shape2DHandle_t addCapsule(Body2DHandle_t handle, const glm::vec2& center1, const glm::vec2& center2, float radius,
                                             const Shape2DDesc_t& desc) override;
    [[nodiscard]] Shape2DHandle_t addPolygon(Body2DHandle_t handle, std::span<const glm::vec2> points, float radius,
                                             const Shape2DDesc_t& desc) override;
    [[nodiscard]] Shape2DHandle_t addSegment(Body2DHandle_t handle, const glm::vec2& a, const glm::vec2& b, const Shape2DDesc_t& desc) override;
    bool removeShape(Shape2DHandle_t handle) override;
    [[nodiscard]] bool isShape(Shape2DHandle_t handle) const override { return B2_IS_NON_NULL(shape(handle)); }
    [[nodiscard]] Body2DHandle_t shapeBody(Shape2DHandle_t handle) const override {
        const b2ShapeId id = shape(handle);
        return B2_IS_NULL(id) ? 0 : pack(b2Shape_GetBody(id));
    }
    bool setShapeLayer(Shape2DHandle_t handle, uint32_t layer, uint32_t mask) override {
        return withShape(handle, [&](b2ShapeId id) { b2Shape_SetFilter(id, filterOf(layer, mask)); });
    }
    bool setFriction(Shape2DHandle_t handle, float friction) override {
        return withShape(handle, [&](b2ShapeId id) { b2Shape_SetFriction(id, friction); });
    }
    bool setRestitution(Shape2DHandle_t handle, float restitution) override {
        return withShape(handle, [&](b2ShapeId id) { b2Shape_SetRestitution(id, restitution); });
    }

    [[nodiscard]] Chain2DHandle_t addChain(Body2DHandle_t handle, const Chain2DDesc_t& desc) override;
    bool removeChain(Chain2DHandle_t handle) override;
    [[nodiscard]] Body2DHandle_t addTileColliders(const TileGrid2D_t& grid) override;

    // --- joints ---
    [[nodiscard]] Joint2DHandle_t createJoint(const Joint2DDesc_t& desc) override;
    bool destroyJoint(Joint2DHandle_t handle) override {
        const b2JointId id = joint(handle);
        if (B2_IS_NULL(id)) {
            return false;
        }
        b2DestroyJoint(id);
        return true;
    }
    [[nodiscard]] bool isJoint(Joint2DHandle_t handle) const override { return B2_IS_NON_NULL(joint(handle)); }
    bool setMouseTarget(Joint2DHandle_t handle, const glm::vec2& target) override;
    bool setMotorSpeed(Joint2DHandle_t handle, float speed) override;

    // --- character mover ---
    [[nodiscard]] Character2DHandle_t createCharacter(const Character2DDesc_t& desc) override;
    bool destroyCharacter(Character2DHandle_t handle) override;
    [[nodiscard]] Character2DResult_t moveCharacter(Character2DHandle_t handle, const glm::vec2& velocity, float dt) override;
    bool setCharacterPosition(Character2DHandle_t handle, const glm::vec2& feet) override;
    [[nodiscard]] glm::vec2 characterPosition(Character2DHandle_t handle) const override {
        const Character_t* character = findCharacter(handle);
        return character == nullptr ? glm::vec2{0.0f} : character->position;
    }
    [[nodiscard]] Body2DHandle_t characterBody(Character2DHandle_t handle) const override {
        const Character_t* character = findCharacter(handle);
        return character == nullptr ? 0 : pack(character->body);
    }

    // --- queries ---
    [[nodiscard]] Ray2DHit_t rayCast(const glm::vec2& origin, const glm::vec2& translation, uint32_t mask) const override;
    void rayCastAll(const glm::vec2& origin, const glm::vec2& translation, uint32_t mask, std::vector<Ray2DHit_t>& out) const override;
    [[nodiscard]] Ray2DHit_t shapeCast(std::span<const glm::vec2> points, float radius, const glm::vec2& translation,
                                       uint32_t mask) const override;
    void overlapPoint(const glm::vec2& point, uint32_t mask, std::vector<Shape2DRef_t>& out) const override;
    void overlapBox(const glm::vec2& center, const glm::vec2& halfExtents, float angle, uint32_t mask,
                    std::vector<Shape2DRef_t>& out) const override;
    void overlapCircle(const glm::vec2& center, float radius, uint32_t mask, std::vector<Shape2DRef_t>& out) const override;

    // --- events, debug, stats ---
    void takeEvents(Physics2DEvents_t& out) override {
        out = std::move(m_events);
        m_events = {};
    }
    void debugDraw(const DebugDraw2DOptions_t& options, std::vector<DebugLine2D_t>& out) const override;
    [[nodiscard]] Physics2DStats_t stats() const override;

private:
    struct Character_t {
        Character2DDesc_t desc;
        glm::vec2 position{0.0f};
        float cosMaxSlope = 0.0f;
        b2BodyId body{};
        b2ShapeId shape{};
        uint32_t generation = 1;
        bool alive = false;
    };

    [[nodiscard]] bool ours(uint16_t world0) const { return world0 == m_world.index1 - 1; }

    [[nodiscard]] b2BodyId body(Body2DHandle_t handle) const {
        const auto id = unpack<b2BodyId>(handle);
        return handle != 0 && ours(id.world0) && b2Body_IsValid(id) ? id : b2_nullBodyId;
    }
    [[nodiscard]] b2ShapeId shape(Shape2DHandle_t handle) const {
        const auto id = unpack<b2ShapeId>(handle);
        return handle != 0 && ours(id.world0) && b2Shape_IsValid(id) ? id : b2_nullShapeId;
    }
    [[nodiscard]] b2ChainId chain(Chain2DHandle_t handle) const {
        const auto id = unpack<b2ChainId>(handle);
        return handle != 0 && ours(id.world0) && b2Chain_IsValid(id) ? id : b2_nullChainId;
    }
    [[nodiscard]] b2JointId joint(Joint2DHandle_t handle) const {
        const auto id = unpack<b2JointId>(handle);
        return handle != 0 && ours(id.world0) && b2Joint_IsValid(id) ? id : b2_nullJointId;
    }

    template <typename Fn>
    bool withBody(Body2DHandle_t handle, Fn&& fn) {
        const b2BodyId id = body(handle);
        if (B2_IS_NULL(id)) {
            return false;
        }
        fn(id);
        return true;
    }

    template <typename Fn>
    bool withShape(Shape2DHandle_t handle, Fn&& fn) {
        const b2ShapeId id = shape(handle);
        if (B2_IS_NULL(id)) {
            return false;
        }
        fn(id);
        return true;
    }

    [[nodiscard]] Shape2DHandle_t finishShape(b2ShapeId id) const { return B2_IS_NULL(id) ? 0 : pack(id); }
    [[nodiscard]] b2BodyId groundBody();
    [[nodiscard]] bool isInternalBody(b2BodyId id) const;
    [[nodiscard]] bool isCharacterShape(b2ShapeId id) const;

    [[nodiscard]] Character_t* findCharacter(Character2DHandle_t handle);
    [[nodiscard]] const Character_t* findCharacter(Character2DHandle_t handle) const;
    [[nodiscard]] static b2Capsule capsuleAt(const Character_t& character, const glm::vec2& feet);
    [[nodiscard]] MoverQuery_t moverQuery(const Character_t& character, float feetY, bool movingDown, bool probe);
    void collectPlanes(const Character_t& character, const glm::vec2& feet, MoverQuery_t& query);
    [[nodiscard]] float castMover(const Character_t& character, const glm::vec2& translation, float velocityY);
    void slide(Character_t& character, const glm::vec2& velocity, float dt, Character2DResult_t& result);
    void probeGround(const Character_t& character, const glm::vec2& velocity, Character2DResult_t& result);

    void applyVariables();
    void collectEvents();
    [[nodiscard]] float contactImpulse(b2ShapeId shapeA, b2ShapeId shapeB);

    IVars* m_vars = nullptr;
    b2WorldId m_world{};
    b2BodyId m_ground{};  // static body for mouse joints, made on first use

    glm::vec2 m_gravity = kDefaultGravity;
    int m_substeps = kDefaultSubsteps;
    float m_hitSpeed = 1.0f;
    float m_restitutionSpeed = 1.0f;
    bool m_sleep = true;
    bool m_continuous = true;

    std::vector<Character_t> m_characters;
    std::vector<uint32_t> m_freeCharacters;
    std::vector<b2CollisionPlane> m_planes;
    std::vector<MoverPlaneInfo_t> m_planeInfos;
    std::vector<b2ContactData> m_contactData;

    Physics2DEvents_t m_events;
    uint64_t m_steps = 0;
    double m_lastStepMs = 0.0;
};

// ---------------------------------------------------------------------------------------------------------------------
// step, variables, events

void CPhysics2DWorld::step(float dt) {
    ZIGZAG_PROFILE_SCOPE("physics2d step");
    applyVariables();
    const auto start = std::chrono::steady_clock::now();
    b2World_Step(m_world, std::max(dt, 0.0f), m_substeps);
    m_lastStepMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    ++m_steps;
    // A character's body moved to where its mover is; it waits there for the next moveCharacter.
    for (const Character_t& character : m_characters) {
        if (character.alive) {
            b2Body_SetLinearVelocity(character.body, b2Vec2_zero);
        }
    }
    collectEvents();
}

void CPhysics2DWorld::applyVariables() {
    if (m_vars == nullptr) {
        return;
    }
    const glm::vec2 gravity{m_vars->getFloat(kGravityX), m_vars->getFloat(kGravityY)};
    if (gravity != m_gravity) {
        m_gravity = gravity;
        b2World_SetGravity(m_world, toB2(gravity));
    }
    m_substeps = std::clamp(m_vars->getInt(kSubsteps), 1, kMaxSubsteps);
    const float hitSpeed = m_vars->getFloat(kHitSpeed);
    if (hitSpeed != m_hitSpeed) {
        m_hitSpeed = hitSpeed;
        b2World_SetHitEventThreshold(m_world, hitSpeed);
    }
    const float restitutionSpeed = m_vars->getFloat(kRestitutionSpeed);
    if (restitutionSpeed != m_restitutionSpeed) {
        m_restitutionSpeed = restitutionSpeed;
        b2World_SetRestitutionThreshold(m_world, restitutionSpeed);
    }
    const bool sleep = m_vars->getBool(kSleep);
    if (sleep != m_sleep) {
        m_sleep = sleep;
        b2World_EnableSleeping(m_world, sleep);
    }
    const bool continuous = m_vars->getBool(kContinuous);
    if (continuous != m_continuous) {
        m_continuous = continuous;
        b2World_EnableContinuous(m_world, continuous);
    }
}

float CPhysics2DWorld::contactImpulse(b2ShapeId shapeA, b2ShapeId shapeB) {
    if (!b2Shape_IsValid(shapeA) || !b2Shape_IsValid(shapeB)) {
        return 0.0f;
    }
    m_contactData.resize(static_cast<std::size_t>(b2Shape_GetContactCapacity(shapeA)));
    const int count = b2Shape_GetContactData(shapeA, m_contactData.data(), static_cast<int>(m_contactData.size()));
    float impulse = 0.0f;
    for (int i = 0; i < count; ++i) {
        const b2ContactData& data = m_contactData[static_cast<std::size_t>(i)];
        const bool samePair = (B2_ID_EQUALS(data.shapeIdA, shapeA) && B2_ID_EQUALS(data.shapeIdB, shapeB)) ||
                              (B2_ID_EQUALS(data.shapeIdA, shapeB) && B2_ID_EQUALS(data.shapeIdB, shapeA));
        if (!samePair) {
            continue;
        }
        for (int p = 0; p < data.manifold.pointCount; ++p) {
            impulse += data.manifold.points[p].totalNormalImpulse;
        }
    }
    return impulse;
}

void CPhysics2DWorld::collectEvents() {
    const b2ContactEvents contacts = b2World_GetContactEvents(m_world);
    for (int i = 0; i < contacts.beginCount; ++i) {
        const b2ContactBeginTouchEvent& e = contacts.beginEvents[i];
        glm::vec2 point{0.0f};
        for (int p = 0; p < e.manifold.pointCount; ++p) {
            point += toGlm(e.manifold.points[p].point) / static_cast<float>(e.manifold.pointCount);
        }
        m_events.contactBegins.push_back(
            {pack(e.shapeIdA), pack(e.shapeIdB), bodyOfShape(e.shapeIdA), bodyOfShape(e.shapeIdB), point, toGlm(e.manifold.normal)});
    }
    for (int i = 0; i < contacts.endCount; ++i) {
        const b2ContactEndTouchEvent& e = contacts.endEvents[i];
        m_events.contactEnds.push_back({pack(e.shapeIdA), pack(e.shapeIdB), bodyOfShape(e.shapeIdA), bodyOfShape(e.shapeIdB)});
    }
    for (int i = 0; i < contacts.hitCount; ++i) {
        const b2ContactHitEvent& e = contacts.hitEvents[i];
        m_events.hits.push_back({pack(e.shapeIdA), pack(e.shapeIdB), bodyOfShape(e.shapeIdA), bodyOfShape(e.shapeIdB), toGlm(e.point),
                                 toGlm(e.normal), e.approachSpeed, contactImpulse(e.shapeIdA, e.shapeIdB)});
    }
    const b2SensorEvents sensors = b2World_GetSensorEvents(m_world);
    for (int i = 0; i < sensors.beginCount; ++i) {
        const b2SensorBeginTouchEvent& e = sensors.beginEvents[i];
        m_events.sensorBegins.push_back(
            {pack(e.sensorShapeId), pack(e.visitorShapeId), bodyOfShape(e.sensorShapeId), bodyOfShape(e.visitorShapeId)});
    }
    for (int i = 0; i < sensors.endCount; ++i) {
        const b2SensorEndTouchEvent& e = sensors.endEvents[i];
        m_events.sensorEnds.push_back(
            {pack(e.sensorShapeId), pack(e.visitorShapeId), bodyOfShape(e.sensorShapeId), bodyOfShape(e.visitorShapeId)});
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// bodies

Body2DHandle_t CPhysics2DWorld::createBody(const Body2DDesc_t& desc) {
    b2BodyDef def = b2DefaultBodyDef();
    def.type = bodyTypeOf(desc.type);
    def.position = toB2(desc.position);
    def.rotation = b2MakeRot(desc.angle);
    def.linearVelocity = toB2(desc.linearVelocity);
    def.angularVelocity = desc.angularVelocity;
    def.linearDamping = desc.linearDamping;
    def.angularDamping = desc.angularDamping;
    def.gravityScale = desc.gravityScale;
    def.fixedRotation = desc.fixedRotation;
    def.isBullet = desc.bullet;
    def.isEnabled = desc.enabled;
    def.enableSleep = desc.allowSleep;
    def.userData = reinterpret_cast<void*>(static_cast<uintptr_t>(desc.userData));
    return pack(b2CreateBody(m_world, &def));
}

bool CPhysics2DWorld::isInternalBody(b2BodyId id) const {
    if (B2_ID_EQUALS(id, m_ground)) {
        return true;
    }
    return std::ranges::any_of(m_characters, [&](const Character_t& c) { return c.alive && B2_ID_EQUALS(c.body, id); });
}

bool CPhysics2DWorld::isCharacterShape(b2ShapeId id) const {
    return std::ranges::any_of(m_characters, [&](const Character_t& c) { return c.alive && B2_ID_EQUALS(c.shape, id); });
}

bool CPhysics2DWorld::destroyBody(Body2DHandle_t handle) {
    const b2BodyId id = body(handle);
    if (B2_IS_NULL(id) || isInternalBody(id)) {
        return false;
    }
    b2DestroyBody(id);
    return true;
}

b2BodyId CPhysics2DWorld::groundBody() {
    if (B2_IS_NULL(m_ground) || !b2Body_IsValid(m_ground)) {
        const b2BodyDef def = b2DefaultBodyDef();
        m_ground = b2CreateBody(m_world, &def);
    }
    return m_ground;
}

// ---------------------------------------------------------------------------------------------------------------------
// shapes

namespace {

b2ShapeDef shapeDefOf(const Shape2DDesc_t& desc) {
    b2ShapeDef def = b2DefaultShapeDef();
    def.density = desc.density;
    def.material.friction = desc.friction;
    def.material.restitution = desc.restitution;
    def.isSensor = desc.sensor;
    def.filter = filterOf(desc.layer, desc.mask);
    def.enableSensorEvents = true;
    def.enableContactEvents = true;
    def.enableHitEvents = true;
    def.enablePreSolveEvents = desc.oneWay;
    def.userData = reinterpret_cast<void*>(desc.oneWay ? kShapeOneWay : uintptr_t{0});
    return def;
}

}  // namespace

Shape2DHandle_t CPhysics2DWorld::addBox(Body2DHandle_t handle, const glm::vec2& halfExtents, const glm::vec2& center, float angle,
                                        const Shape2DDesc_t& desc) {
    const b2BodyId id = body(handle);
    if (B2_IS_NULL(id) || halfExtents.x < kMinSize || halfExtents.y < kMinSize) {
        return 0;
    }
    const b2ShapeDef def = shapeDefOf(desc);
    const b2Polygon box = b2MakeOffsetBox(halfExtents.x, halfExtents.y, toB2(center), b2MakeRot(angle));
    return finishShape(b2CreatePolygonShape(id, &def, &box));
}

Shape2DHandle_t CPhysics2DWorld::addCircle(Body2DHandle_t handle, const glm::vec2& center, float radius, const Shape2DDesc_t& desc) {
    const b2BodyId id = body(handle);
    if (B2_IS_NULL(id) || radius < kMinSize) {
        return 0;
    }
    const b2ShapeDef def = shapeDefOf(desc);
    const b2Circle circle{toB2(center), radius};
    return finishShape(b2CreateCircleShape(id, &def, &circle));
}

Shape2DHandle_t CPhysics2DWorld::addCapsule(Body2DHandle_t handle, const glm::vec2& center1, const glm::vec2& center2, float radius,
                                            const Shape2DDesc_t& desc) {
    const b2BodyId id = body(handle);
    if (B2_IS_NULL(id) || radius < kMinSize) {
        return 0;
    }
    const b2ShapeDef def = shapeDefOf(desc);
    const b2Capsule capsule{toB2(center1), toB2(center2), radius};
    return finishShape(b2CreateCapsuleShape(id, &def, &capsule));
}

Shape2DHandle_t CPhysics2DWorld::addPolygon(Body2DHandle_t handle, std::span<const glm::vec2> points, float radius,
                                            const Shape2DDesc_t& desc) {
    const b2BodyId id = body(handle);
    if (B2_IS_NULL(id) || points.size() < 3 || points.size() > B2_MAX_POLYGON_VERTICES || radius < 0.0f) {
        return 0;
    }
    std::array<b2Vec2, B2_MAX_POLYGON_VERTICES> converted{};
    for (std::size_t i = 0; i < points.size(); ++i) {
        converted[i] = toB2(points[i]);
    }
    const b2Hull hull = b2ComputeHull(converted.data(), static_cast<int>(points.size()));
    if (hull.count == 0) {
        ZIGZAG_LOG_WARN("physics2d", "addPolygon: the points have no convex hull (collinear or too close)");
        return 0;
    }
    const b2ShapeDef def = shapeDefOf(desc);
    const b2Polygon polygon = b2MakePolygon(&hull, radius);
    return finishShape(b2CreatePolygonShape(id, &def, &polygon));
}

Shape2DHandle_t CPhysics2DWorld::addSegment(Body2DHandle_t handle, const glm::vec2& a, const glm::vec2& b, const Shape2DDesc_t& desc) {
    const b2BodyId id = body(handle);
    if (B2_IS_NULL(id) || glm::length(b - a) < kMinSize) {
        return 0;
    }
    const b2ShapeDef def = shapeDefOf(desc);
    const b2Segment segment{toB2(a), toB2(b)};
    return finishShape(b2CreateSegmentShape(id, &def, &segment));
}

bool CPhysics2DWorld::removeShape(Shape2DHandle_t handle) {
    const b2ShapeId id = shape(handle);
    // Chain segments go with their chain (removeChain); a character's capsule with the character.
    if (B2_IS_NULL(id) || b2Shape_GetType(id) == b2_chainSegmentShape || isCharacterShape(id)) {
        return false;
    }
    b2DestroyShape(id, true);
    return true;
}

Chain2DHandle_t CPhysics2DWorld::addChain(Body2DHandle_t handle, const Chain2DDesc_t& desc) {
    const b2BodyId id = body(handle);
    if (B2_IS_NULL(id) || desc.points.size() < 4) {
        return 0;
    }
    std::vector<b2Vec2> points;
    points.reserve(desc.points.size());
    for (const glm::vec2& p : desc.points) {
        points.push_back(toB2(p));
    }
    b2SurfaceMaterial material = b2DefaultSurfaceMaterial();
    material.friction = desc.friction;
    material.restitution = desc.restitution;
    b2ChainDef def = b2DefaultChainDef();
    def.points = points.data();
    def.count = static_cast<int>(points.size());
    def.materials = &material;
    def.materialCount = 1;
    def.filter = filterOf(desc.layer, desc.mask);
    def.isLoop = desc.loop;
    def.enableSensorEvents = true;
    const b2ChainId chainId = b2CreateChain(id, &def);
    return B2_IS_NULL(chainId) ? 0 : pack(chainId);
}

bool CPhysics2DWorld::removeChain(Chain2DHandle_t handle) {
    const b2ChainId id = chain(handle);
    if (B2_IS_NULL(id)) {
        return false;
    }
    b2DestroyChain(id);
    return true;
}

Body2DHandle_t CPhysics2DWorld::addTileColliders(const TileGrid2D_t& grid) {
    const std::size_t cells = static_cast<std::size_t>(grid.width) * grid.height;
    if (cells == 0 || grid.solid.size() != cells || grid.tileSize.x < kMinSize || grid.tileSize.y < kMinSize) {
        return 0;
    }
    b2BodyDef bodyDef = b2DefaultBodyDef();
    bodyDef.position = toB2(grid.origin);
    const b2BodyId id = b2CreateBody(m_world, &bodyDef);
    for (const std::vector<glm::ivec2>& outline : tileOutlines(grid)) {
        std::vector<glm::vec2> points;
        points.reserve(outline.size());
        for (const glm::ivec2& corner : outline) {
            points.push_back(glm::vec2{corner} * grid.tileSize);
        }
        const Chain2DDesc_t chainDesc{.points = points,
                                      .loop = true,
                                      .friction = grid.friction,
                                      .restitution = grid.restitution,
                                      .layer = grid.layer,
                                      .mask = grid.mask};
        std::ignore = addChain(pack(id), chainDesc);
    }
    return pack(id);
}

// ---------------------------------------------------------------------------------------------------------------------
// joints

Joint2DHandle_t CPhysics2DWorld::createJoint(const Joint2DDesc_t& desc) {
    const b2BodyId b = body(desc.bodyB);
    if (B2_IS_NULL(b)) {
        return 0;
    }
    if (desc.type == EJoint2DType::kMouse) {
        b2MouseJointDef def = b2DefaultMouseJointDef();
        def.bodyIdA = groundBody();
        def.bodyIdB = b;
        def.target = toB2(desc.anchorA);
        def.hertz = desc.hertz;
        def.dampingRatio = desc.dampingRatio;
        def.maxForce = desc.maxForce;
        def.collideConnected = desc.collideConnected;
        return pack(b2CreateMouseJoint(m_world, &def));
    }

    const b2BodyId a = body(desc.bodyA);
    if (B2_IS_NULL(a) || B2_ID_EQUALS(a, b)) {
        return 0;
    }
    const b2Vec2 localA = b2Body_GetLocalPoint(a, toB2(desc.anchorA));
    const b2Vec2 localB = b2Body_GetLocalPoint(b, toB2(desc.anchorA));
    const float referenceAngle = angleOf(b2Body_GetRotation(b)) - angleOf(b2Body_GetRotation(a));
    const float axisLength = glm::length(desc.axis);
    const b2Vec2 localAxis = axisLength > 0.0f ? b2Body_GetLocalVector(a, toB2(desc.axis / axisLength)) : b2Vec2{1.0f, 0.0f};

    switch (desc.type) {
        case EJoint2DType::kRevolute: {
            b2RevoluteJointDef def = b2DefaultRevoluteJointDef();
            def.bodyIdA = a;
            def.bodyIdB = b;
            def.localAnchorA = localA;
            def.localAnchorB = localB;
            def.referenceAngle = referenceAngle;
            def.enableSpring = desc.enableSpring;
            def.hertz = desc.hertz;
            def.dampingRatio = desc.dampingRatio;
            def.enableLimit = desc.enableLimit;
            def.lowerAngle = desc.lower;
            def.upperAngle = desc.upper;
            def.enableMotor = desc.enableMotor;
            def.maxMotorTorque = desc.maxMotorForce;
            def.motorSpeed = desc.motorSpeed;
            def.collideConnected = desc.collideConnected;
            return pack(b2CreateRevoluteJoint(m_world, &def));
        }
        case EJoint2DType::kPrismatic: {
            if (axisLength <= 0.0f) {
                return 0;
            }
            b2PrismaticJointDef def = b2DefaultPrismaticJointDef();
            def.bodyIdA = a;
            def.bodyIdB = b;
            def.localAnchorA = localA;
            def.localAnchorB = localB;
            def.localAxisA = localAxis;
            def.referenceAngle = referenceAngle;
            def.enableSpring = desc.enableSpring;
            def.hertz = desc.hertz;
            def.dampingRatio = desc.dampingRatio;
            def.enableLimit = desc.enableLimit;
            def.lowerTranslation = desc.lower;
            def.upperTranslation = desc.upper;
            def.enableMotor = desc.enableMotor;
            def.maxMotorForce = desc.maxMotorForce;
            def.motorSpeed = desc.motorSpeed;
            def.collideConnected = desc.collideConnected;
            return pack(b2CreatePrismaticJoint(m_world, &def));
        }
        case EJoint2DType::kDistance: {
            b2DistanceJointDef def = b2DefaultDistanceJointDef();
            def.bodyIdA = a;
            def.bodyIdB = b;
            def.localAnchorA = localA;
            def.localAnchorB = b2Body_GetLocalPoint(b, toB2(desc.anchorB));
            def.length = desc.length >= 0.0f ? desc.length : glm::length(desc.anchorB - desc.anchorA);
            def.enableSpring = desc.enableSpring;
            def.hertz = desc.hertz;
            def.dampingRatio = desc.dampingRatio;
            def.enableLimit = desc.enableLimit;
            if (desc.enableLimit) {
                def.minLength = desc.lower;
                def.maxLength = desc.upper;
            }
            def.enableMotor = desc.enableMotor;
            def.maxMotorForce = desc.maxMotorForce;
            def.motorSpeed = desc.motorSpeed;
            def.collideConnected = desc.collideConnected;
            return pack(b2CreateDistanceJoint(m_world, &def));
        }
        case EJoint2DType::kWeld: {
            b2WeldJointDef def = b2DefaultWeldJointDef();
            def.bodyIdA = a;
            def.bodyIdB = b;
            def.localAnchorA = localA;
            def.localAnchorB = localB;
            def.referenceAngle = referenceAngle;
            def.linearHertz = desc.enableSpring ? desc.hertz : 0.0f;
            def.angularHertz = desc.enableSpring ? desc.hertz : 0.0f;
            def.linearDampingRatio = desc.dampingRatio;
            def.angularDampingRatio = desc.dampingRatio;
            def.collideConnected = desc.collideConnected;
            return pack(b2CreateWeldJoint(m_world, &def));
        }
        case EJoint2DType::kWheel: {
            if (axisLength <= 0.0f) {
                return 0;
            }
            b2WheelJointDef def = b2DefaultWheelJointDef();
            def.bodyIdA = a;
            def.bodyIdB = b;
            def.localAnchorA = localA;
            def.localAnchorB = localB;
            def.localAxisA = localAxis;
            def.enableSpring = desc.enableSpring;
            def.hertz = desc.hertz;
            def.dampingRatio = desc.dampingRatio;
            def.enableLimit = desc.enableLimit;
            def.lowerTranslation = desc.lower;
            def.upperTranslation = desc.upper;
            def.enableMotor = desc.enableMotor;
            def.maxMotorTorque = desc.maxMotorForce;
            def.motorSpeed = desc.motorSpeed;
            def.collideConnected = desc.collideConnected;
            return pack(b2CreateWheelJoint(m_world, &def));
        }
        case EJoint2DType::kMouse: break;
    }
    return 0;
}

bool CPhysics2DWorld::setMouseTarget(Joint2DHandle_t handle, const glm::vec2& target) {
    const b2JointId id = joint(handle);
    if (B2_IS_NULL(id) || b2Joint_GetType(id) != b2_mouseJoint) {
        return false;
    }
    b2MouseJoint_SetTarget(id, toB2(target));
    b2Joint_WakeBodies(id);
    return true;
}

bool CPhysics2DWorld::setMotorSpeed(Joint2DHandle_t handle, float speed) {
    const b2JointId id = joint(handle);
    if (B2_IS_NULL(id)) {
        return false;
    }
    switch (b2Joint_GetType(id)) {
        case b2_revoluteJoint: b2RevoluteJoint_SetMotorSpeed(id, speed); break;
        case b2_prismaticJoint: b2PrismaticJoint_SetMotorSpeed(id, speed); break;
        case b2_wheelJoint: b2WheelJoint_SetMotorSpeed(id, speed); break;
        case b2_distanceJoint: b2DistanceJoint_SetMotorSpeed(id, speed); break;
        default: return false;
    }
    b2Joint_WakeBodies(id);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// character mover

CPhysics2DWorld::Character_t* CPhysics2DWorld::findCharacter(Character2DHandle_t handle) {
    return const_cast<Character_t*>(std::as_const(*this).findCharacter(handle));
}

const CPhysics2DWorld::Character_t* CPhysics2DWorld::findCharacter(Character2DHandle_t handle) const {
    const uint32_t index = static_cast<uint32_t>(handle >> 32);
    const uint32_t generation = static_cast<uint32_t>(handle);
    if (index >= m_characters.size()) {
        return nullptr;
    }
    const Character_t& character = m_characters[index];
    return character.alive && character.generation == generation ? &character : nullptr;
}

b2Capsule CPhysics2DWorld::capsuleAt(const Character_t& character, const glm::vec2& feet) {
    const float radius = character.desc.radius;
    const float top = std::max(character.desc.height - radius, radius + kMinSize);
    return {toB2(feet + glm::vec2{0.0f, radius}), toB2(feet + glm::vec2{0.0f, top}), radius};
}

Character2DHandle_t CPhysics2DWorld::createCharacter(const Character2DDesc_t& desc) {
    if (desc.radius < 2.0f * kMinSize || desc.height < 2.0f * desc.radius) {
        return 0;
    }
    uint32_t index = 0;
    if (m_freeCharacters.empty()) {
        index = static_cast<uint32_t>(m_characters.size());
        m_characters.emplace_back();
    } else {
        index = m_freeCharacters.back();
        m_freeCharacters.pop_back();
    }
    Character_t& character = m_characters[index];
    character.desc = desc;
    character.position = desc.position;
    character.cosMaxSlope = std::cos(std::clamp(desc.maxSlope, 0.0f, 0.5f * std::numbers::pi_v<float>));
    character.alive = true;

    b2BodyDef bodyDef = b2DefaultBodyDef();
    bodyDef.type = b2_kinematicBody;
    bodyDef.position = toB2(desc.position);
    bodyDef.fixedRotation = true;
    bodyDef.enableSleep = false;
    bodyDef.userData = reinterpret_cast<void*>(static_cast<uintptr_t>(desc.userData));
    character.body = b2CreateBody(m_world, &bodyDef);

    b2ShapeDef shapeDef = shapeDefOf({.friction = 0.0f, .layer = desc.layer, .mask = desc.mask});
    const b2Capsule capsule = capsuleAt(character, {0.0f, 0.0f});
    character.shape = b2CreateCapsuleShape(character.body, &shapeDef, &capsule);
    return (static_cast<uint64_t>(index) << 32) | character.generation;
}

bool CPhysics2DWorld::destroyCharacter(Character2DHandle_t handle) {
    Character_t* character = findCharacter(handle);
    if (character == nullptr) {
        return false;
    }
    b2DestroyBody(character->body);
    character->alive = false;
    character->generation = character->generation + 1 == 0 ? 1 : character->generation + 1;
    m_freeCharacters.push_back(static_cast<uint32_t>(character - m_characters.data()));
    return true;
}

bool CPhysics2DWorld::setCharacterPosition(Character2DHandle_t handle, const glm::vec2& feet) {
    Character_t* character = findCharacter(handle);
    if (character == nullptr) {
        return false;
    }
    character->position = feet;
    b2Body_SetTransform(character->body, toB2(feet), b2Rot_identity);
    b2Body_SetLinearVelocity(character->body, b2Vec2_zero);
    return true;
}

MoverQuery_t CPhysics2DWorld::moverQuery(const Character_t& character, float feetY, bool movingDown, bool probe) {
    MoverQuery_t query;
    query.self = character.shape;
    query.feetY = feetY;
    query.movingDown = movingDown;
    query.cosMaxSlope = character.cosMaxSlope;
    query.probe = probe;
    query.planes = &m_planes;
    query.infos = &m_planeInfos;
    return query;
}

void CPhysics2DWorld::collectPlanes(const Character_t& character, const glm::vec2& feet, MoverQuery_t& query) {
    m_planes.clear();
    m_planeInfos.clear();
    const b2Capsule capsule = capsuleAt(character, feet);
    const b2QueryFilter filter{character.desc.layer, character.desc.mask};
    b2World_CollideMover(m_world, &capsule, filter, &onMoverPlane, &query);
}

float CPhysics2DWorld::castMover(const Character_t& character, const glm::vec2& translation, float velocityY) {
    if (glm::dot(translation, translation) <= 0.0f) {
        return 1.0f;
    }
    const b2Capsule capsule = capsuleAt(character, character.position);
    const std::array<b2Vec2, 2> centers{capsule.center1, capsule.center2};
    const b2ShapeProxy proxy = b2MakeProxy(centers.data(), 2, capsule.radius);
    MoverQuery_t query = moverQuery(character, character.position.y, translation.y < 0.0f && velocityY <= 0.0f, false);
    const b2QueryFilter filter{character.desc.layer, character.desc.mask};
    b2World_CastShape(m_world, &proxy, toB2(translation), filter, &onMoverCast, &query);
    return query.fraction;
}

// Box2D's mover loop: gather the planes touching the capsule, solve for the furthest allowed move toward the target,
// sweep there (stopping at anything new in the way), repeat.
void CPhysics2DWorld::slide(Character_t& character, const glm::vec2& velocity, float dt, Character2DResult_t& result) {
    const glm::vec2 target = character.position + velocity * dt;
    for (int iteration = 0; iteration < kMoverIterations; ++iteration) {
        MoverQuery_t query = moverQuery(character, character.position.y, velocity.y <= 0.0f, false);
        collectPlanes(character, character.position, query);
        const b2PlaneSolverResult solved = b2SolvePlanes(toB2(target - character.position), m_planes.data(), static_cast<int>(m_planes.size()));
        for (const b2CollisionPlane& plane : m_planes) {
            if (plane.push <= 0.0f || plane.plane.normal.y >= character.cosMaxSlope) {
                continue;
            }
            if (plane.plane.normal.y <= kCeilingNormalY) {
                result.hitCeiling = true;
            } else {
                result.hitWall = true;
            }
        }
        const glm::vec2 delta = castMover(character, toGlm(solved.translation), velocity.y) * toGlm(solved.translation);
        character.position += delta;
        if (glm::dot(delta, delta) < kMoverTolerance * kMoverTolerance) {
            break;
        }
    }
    result.velocity = toGlm(b2ClipVector(toB2(velocity), m_planes.data(), static_cast<int>(m_planes.size())));
}

// Ground = the most upward-facing surface within groundProbe below the feet, if it is not too steep.
void CPhysics2DWorld::probeGround(const Character_t& character, const glm::vec2& velocity, Character2DResult_t& result) {
    MoverQuery_t query = moverQuery(character, character.position.y, velocity.y <= 0.0f, true);
    collectPlanes(character, character.position - glm::vec2{0.0f, character.desc.groundProbe}, query);
    const MoverPlaneInfo_t* best = nullptr;
    for (const MoverPlaneInfo_t& info : m_planeInfos) {
        if (best == nullptr || info.normal.y > best->normal.y) {
            best = &info;
        }
    }
    if (best != nullptr && best->normal.y >= character.cosMaxSlope && velocity.y <= kRiseSpeed) {
        result.onGround = true;
        result.groundNormal = best->normal;
        result.groundBody = best->body;
    }
}

Character2DResult_t CPhysics2DWorld::moveCharacter(Character2DHandle_t handle, const glm::vec2& velocity, float dt) {
    Character_t* character = findCharacter(handle);
    if (character == nullptr) {
        return {};
    }
    Character2DResult_t result;
    result.velocity = velocity;
    if (dt > 0.0f) {
        slide(*character, velocity, dt, result);
        // The body follows during the next step (and pushes dynamic bodies on the way).
        const glm::vec2 bodyPosition = toGlm(b2Body_GetPosition(character->body));
        b2Body_SetLinearVelocity(character->body, toB2((character->position - bodyPosition) / dt));
    }
    probeGround(*character, velocity, result);
    result.position = character->position;
    return result;
}

// ---------------------------------------------------------------------------------------------------------------------
// queries

Ray2DHit_t CPhysics2DWorld::rayCast(const glm::vec2& origin, const glm::vec2& translation, uint32_t mask) const {
    ClosestHit_t closest;
    if (glm::dot(translation, translation) > 0.0f) {
        b2World_CastRay(m_world, toB2(origin), toB2(translation), queryFilterOf(mask), &onClosestHit, &closest);
    }
    return closest.hit;
}

void CPhysics2DWorld::rayCastAll(const glm::vec2& origin, const glm::vec2& translation, uint32_t mask, std::vector<Ray2DHit_t>& out) const {
    out.clear();
    if (glm::dot(translation, translation) > 0.0f) {
        b2World_CastRay(m_world, toB2(origin), toB2(translation), queryFilterOf(mask), &onAnyHit, &out);
    }
    std::ranges::sort(out, {}, &Ray2DHit_t::fraction);
}

Ray2DHit_t CPhysics2DWorld::shapeCast(std::span<const glm::vec2> points, float radius, const glm::vec2& translation, uint32_t mask) const {
    ClosestHit_t closest;
    if (points.empty() || points.size() > B2_MAX_POLYGON_VERTICES || radius < 0.0f) {
        return closest.hit;
    }
    std::array<b2Vec2, B2_MAX_POLYGON_VERTICES> converted{};
    for (std::size_t i = 0; i < points.size(); ++i) {
        converted[i] = toB2(points[i]);
    }
    const b2ShapeProxy proxy = b2MakeProxy(converted.data(), static_cast<int>(points.size()), radius);
    b2World_CastShape(m_world, &proxy, toB2(translation), queryFilterOf(mask), &onClosestHit, &closest);
    return closest.hit;
}

void CPhysics2DWorld::overlapPoint(const glm::vec2& point, uint32_t mask, std::vector<Shape2DRef_t>& out) const {
    out.clear();
    constexpr float kExtent = 0.001f;
    const b2AABB box{{point.x - kExtent, point.y - kExtent}, {point.x + kExtent, point.y + kExtent}};
    PointQuery_t query{toB2(point), &out};
    b2World_OverlapAABB(m_world, box, queryFilterOf(mask), &onPointOverlap, &query);
    sortByShape(out);
}

void CPhysics2DWorld::overlapBox(const glm::vec2& center, const glm::vec2& halfExtents, float angle, uint32_t mask,
                                 std::vector<Shape2DRef_t>& out) const {
    out.clear();
    if (halfExtents.x <= 0.0f || halfExtents.y <= 0.0f) {
        return;
    }
    const std::array<b2Vec2, 4> corners{b2Vec2{-halfExtents.x, -halfExtents.y}, b2Vec2{halfExtents.x, -halfExtents.y},
                                        b2Vec2{halfExtents.x, halfExtents.y}, b2Vec2{-halfExtents.x, halfExtents.y}};
    const b2ShapeProxy proxy = b2MakeOffsetProxy(corners.data(), 4, 0.0f, toB2(center), b2MakeRot(angle));
    b2World_OverlapShape(m_world, &proxy, queryFilterOf(mask), &onOverlap, &out);
    sortByShape(out);
}

void CPhysics2DWorld::overlapCircle(const glm::vec2& center, float radius, uint32_t mask, std::vector<Shape2DRef_t>& out) const {
    out.clear();
    if (radius <= 0.0f) {
        return;
    }
    const b2Vec2 point = toB2(center);
    const b2ShapeProxy proxy = b2MakeProxy(&point, 1, radius);
    b2World_OverlapShape(m_world, &proxy, queryFilterOf(mask), &onOverlap, &out);
    sortByShape(out);
}

// ---------------------------------------------------------------------------------------------------------------------
// debug draw, stats

void CPhysics2DWorld::debugDraw(const DebugDraw2DOptions_t& options, std::vector<DebugLine2D_t>& out) const {
    out.clear();
    b2DebugDraw draw = b2DefaultDebugDraw();
    draw.DrawPolygonFcn = &drawPolygon;
    draw.DrawSolidPolygonFcn = &drawSolidPolygon;
    draw.DrawCircleFcn = &drawCircle;
    draw.DrawSolidCircleFcn = &drawSolidCircle;
    draw.DrawSolidCapsuleFcn = &drawSolidCapsule;
    draw.DrawSegmentFcn = &drawSegment;
    draw.DrawTransformFcn = &drawTransform;
    draw.DrawPointFcn = &drawPoint;
    draw.drawShapes = options.shapes;
    draw.drawJoints = options.joints;
    draw.drawBounds = options.bounds;
    draw.drawContacts = options.contacts;
    draw.drawMass = options.mass;
    draw.context = &out;
    b2World_Draw(m_world, &draw);
}

Physics2DStats_t CPhysics2DWorld::stats() const {
    const b2Counters counters = b2World_GetCounters(m_world);
    Physics2DStats_t stats;
    stats.bodies = static_cast<uint32_t>(counters.bodyCount);
    stats.awakeBodies = static_cast<uint32_t>(b2World_GetAwakeBodyCount(m_world));
    stats.shapes = static_cast<uint32_t>(counters.shapeCount);
    stats.contacts = static_cast<uint32_t>(counters.contactCount);
    stats.joints = static_cast<uint32_t>(counters.jointCount);
    stats.characters = static_cast<uint32_t>(std::ranges::count_if(m_characters, &Character_t::alive));
    stats.steps = m_steps;
    stats.lastStepMs = m_lastStepMs;
    return stats;
}

// ---------------------------------------------------------------------------------------------------------------------

// Interface: IPhysics2DFactory (Physics2DFactory001). Owns every world it created.
class CPhysics2DFactory final : public IPhysics2DFactory {
public:
    [[nodiscard]] IPhysics2D* createWorld(const Physics2DWorldDesc_t& desc) override {
        m_worlds.push_back(std::make_unique<CPhysics2DWorld>(desc.vars));
        return m_worlds.back().get();
    }

    void destroyWorld(IPhysics2D* world) override {
        std::erase_if(m_worlds, [world](const std::unique_ptr<CPhysics2DWorld>& owned) { return owned.get() == world; });
    }

private:
    std::vector<std::unique_ptr<CPhysics2DWorld>> m_worlds;
};

ZIGZAG_EXPOSE_INTERFACE(CPhysics2DFactory, IPhysics2DFactory, kPhysics2DFactoryInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
