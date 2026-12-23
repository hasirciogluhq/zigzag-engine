// The world, its bodies, queries and events. Characters: physics_characters.cpp; rollback: physics_state.cpp.
#include "engine/physics/physics_system.hpp"

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/HashCombine.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/RegisterTypes.h>

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_profiler.hpp"
#include "engine/interface/i_vars.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

#include <glm/geometric.hpp>

namespace zigzag {
namespace {

constexpr char kGravityX[] = "phys_gravity_x";
constexpr char kGravityY[] = "phys_gravity_y";
constexpr char kGravityZ[] = "phys_gravity_z";
constexpr char kSubsteps[] = "phys_substeps";
constexpr char kSleep[] = "phys_sleep";

constexpr glm::vec3 kDefaultGravity{0.0f, -9.81f, 0.0f};
constexpr int kDefaultSubsteps = 1;
constexpr int kMaxSubsteps = 16;
constexpr float kMinSize = 0.001f;
constexpr uint32_t kMaxTempBytes = 256u * 1024u * 1024u;

// Jolt's default Trace crashes; a silent one is required.
void silentTrace(const char*, ...) {}

// Number of live worlds.
std::atomic<int>& joltUsers() {
    static std::atomic<int> users{0};
    return users;
}

// What one step needs at most (contact constraints and body pairs, rounded up). More falls back to malloc.
uint32_t tempBytes(const PhysicsWorldDesc_t& desc) {
    const uint64_t bytes = 1024 * 1024 + uint64_t{desc.maxContacts} * 1024 + uint64_t{desc.maxBodyPairs} * 16 +
                           uint64_t{desc.maxBodies} * 64;
    return static_cast<uint32_t>(std::min<uint64_t>(bytes, kMaxTempBytes));
}

void defineVariables(IVars& vars) {
    vars.define({.name = kGravityX, .description = "3D physics: gravity along x (m/s^2)", .defaultValue = kDefaultGravity.x,
                 .flags = EVarFlags::kReplicated});
    vars.define({.name = kGravityY, .description = "3D physics: gravity along y (m/s^2, +y is up)", .defaultValue = kDefaultGravity.y,
                 .flags = EVarFlags::kReplicated});
    vars.define({.name = kGravityZ, .description = "3D physics: gravity along z (m/s^2)", .defaultValue = kDefaultGravity.z,
                 .flags = EVarFlags::kReplicated});
    vars.define({.name = kSubsteps,
                 .description = "3D physics: collision steps per step (more = stiffer stacks, slower)",
                 .defaultValue = kDefaultSubsteps,
                 .flags = EVarFlags::kReplicated,
                 .minimum = 1.0f,
                 .maximum = static_cast<float>(kMaxSubsteps)});
    vars.define({.name = kSleep, .description = "3D physics: let bodies at rest sleep", .defaultValue = true,
                 .flags = EVarFlags::kReplicated});
}

// ---- body descriptions ----

bool isRotation(const glm::quat& q) {
    const float lengthSquared = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    return std::isfinite(lengthSquared) && lengthSquared > 1e-6f;
}

bool isSize(float value) { return std::isfinite(value) && value >= kMinSize; }

static_assert(kHeightFieldHole == JPH::HeightFieldShapeConstants::cNoCollisionValue);

bool hasGoodHeights(std::span<const float> heights) {
    float lowest = std::numeric_limits<float>::max();
    float highest = std::numeric_limits<float>::lowest();
    for (const float height : heights) {
        if (!std::isfinite(height)) {
            return false;
        }
        if (height != kHeightFieldHole) {
            lowest = std::min(lowest, height);
            highest = std::max(highest, height);
        }
    }
    return lowest > highest || std::isfinite(highest - lowest);  // only holes, or a range Jolt can divide
}

bool isGoodHeightField(const HeightField_t& field) {
    const auto isSide = [](uint32_t samples) { return samples >= 2 && samples <= kMaxHeightFieldSamples; };
    return isSide(field.samplesX) && isSide(field.samplesZ) && isSize(field.spacing) &&
           field.heights.size() == std::size_t{field.samplesX} * field.samplesZ && hasGoodHeights(field.heights);
}

bool hasGoodShape(const BodyDesc_t& desc) {
    switch (desc.shape) {
        case EBodyShape::kBox: return isSize(desc.halfExtents.x) && isSize(desc.halfExtents.y) && isSize(desc.halfExtents.z);
        case EBodyShape::kSphere: return isSize(desc.radius);
        case EBodyShape::kCapsule: return isSize(desc.radius) && std::isfinite(desc.height) && desc.height >= 2.0f * desc.radius;
        case EBodyShape::kHeightField:
            return desc.type == EBodyType::kStatic && !desc.sensor && isGoodHeightField(desc.heightField);
    }
    return false;
}

bool isGood(const BodyDesc_t& desc) {
    const std::array factors{desc.friction, desc.restitution, desc.linearDamping, desc.angularDamping};
    const bool goodFactors = std::ranges::all_of(factors, [](float f) { return std::isfinite(f) && f >= 0.0f; });
    const bool goodDensity = desc.type == EBodyType::kStatic || (std::isfinite(desc.density) && desc.density > 0.0f);
    return hasGoodShape(desc) && goodFactors && goodDensity && std::isfinite(desc.gravityScale) && isFinite(desc.position) &&
           isRotation(desc.rotation) && isFinite(desc.linearVelocity) && isFinite(desc.angularVelocity);
}

// Jolt's height field is square: the samples it has too many are holes.
// nullptr when Jolt refuses it.
JPH::RefConst<JPH::Shape> makeHeightField(const HeightField_t& field) {
    const std::size_t side = std::max({field.samplesX, field.samplesZ, 4u});  // Jolt wants two blocks of 2 samples
    JPH::HeightFieldShapeSettings settings;
    settings.SetEmbedded();  // on the stack: Jolt must not free it
    settings.mScale = JPH::Vec3(field.spacing, 1.0f, field.spacing);
    settings.mSampleCount = static_cast<uint32_t>(side);
    settings.mBitsPerSample = JPH::HeightFieldShapeConstants::cMaxBitsPerSample;
    settings.mHeightSamples.resize(side * side, kHeightFieldHole);
    for (std::size_t z = 0; z < field.samplesZ; ++z) {
        std::ranges::copy(field.heights.subspan(z * field.samplesX, field.samplesX), settings.mHeightSamples.begin() + z * side);
    }
    const JPH::ShapeSettings::ShapeResult result = settings.Create();
    if (result.HasError()) {
        ZIGZAG_LOG_ERROR("physics", "height field: {}", result.GetError().c_str());
        return nullptr;
    }
    return result.Get().GetPtr();
}

// Jolt shapes are reference counted RefTargets: `new` is what its API wants, the RefConst owns them.
JPH::RefConst<JPH::Shape> makeShape(const BodyDesc_t& desc) {
    if (desc.shape == EBodyShape::kHeightField) {
        return makeHeightField(desc.heightField);
    }
    JPH::Ref<JPH::ConvexShape> shape;
    if (desc.shape == EBodyShape::kBox) {
        const float smallest = std::min({desc.halfExtents.x, desc.halfExtents.y, desc.halfExtents.z});
        // The rounding of the edges must fit inside the box.
        shape = new JPH::BoxShape(toJolt(desc.halfExtents), std::min(JPH::cDefaultConvexRadius, 0.5f * smallest));
    } else if (desc.shape == EBodyShape::kCapsule && desc.height > 2.0f * desc.radius) {
        shape = new JPH::CapsuleShape(0.5f * desc.height - desc.radius, desc.radius);
    } else {
        shape = new JPH::SphereShape(desc.radius);
    }
    if (desc.type != EBodyType::kStatic) {
        shape->SetDensity(desc.density);
    }
    return shape.GetPtr();
}

JPH::EMotionType motionOf(EBodyType type) {
    switch (type) {
        case EBodyType::kKinematic: return JPH::EMotionType::Kinematic;
        case EBodyType::kDynamic: return JPH::EMotionType::Dynamic;
        case EBodyType::kStatic: break;
    }
    return JPH::EMotionType::Static;
}

// The part of a description that never changes: two worlds must agree on it to exchange states.
uint64_t signatureOf(const HeightField_t& field) {
    const std::array<uint32_t, 2> size{field.samplesX, field.samplesZ};
    const uint64_t heights = JPH::HashBytes(field.heights.data(), static_cast<JPH::uint>(field.heights.size_bytes()));
    return JPH::HashBytes(size.data(), sizeof(size), JPH::HashBytes(&field.spacing, sizeof(field.spacing), heights));
}

uint64_t signatureOf(const BodyDesc_t& desc) {
    const std::array numbers{desc.halfExtents.x, desc.halfExtents.y,  desc.halfExtents.z,  desc.radius,
                             desc.height,        desc.density,        desc.friction,       desc.restitution,
                             desc.linearDamping, desc.angularDamping, desc.gravityScale};
    const std::array<uint32_t, 6> bits{static_cast<uint32_t>(desc.type), static_cast<uint32_t>(desc.shape), desc.layer, desc.mask,
                                       desc.sensor ? 1u : 0u,            desc.bullet ? 1u : 0u};
    const uint64_t signature = JPH::HashBytes(bits.data(), sizeof(bits), JPH::HashBytes(numbers.data(), sizeof(numbers)));
    if (desc.shape != EBodyShape::kHeightField) {
        return signature;
    }
    const uint64_t field = signatureOf(desc.heightField);
    return JPH::HashBytes(&field, sizeof(field), signature);
}

// ---- queries ----

// Every solid body whose layer is in the mask, whatever the body's own mask says.
class CQueryLayerFilter final : public JPH::ObjectLayerFilter {
public:
    CQueryLayerFilter(const LayerRules_t& rules, uint32_t mask) : m_rules(rules), m_mask(mask) {}
    bool ShouldCollide(JPH::ObjectLayer other) const override {
        return !m_rules[other].sensor && (m_rules[other].layer & m_mask) != 0;
    }

private:
    const LayerRules_t& m_rules;
    uint32_t m_mask;
};

// Collects raw Jolt body ids; overlap() turns them into handles in place.
class CBodyCollector final : public JPH::CollideShapeCollector {
public:
    explicit CBodyCollector(std::vector<BodyHandle_t>& out) : m_out(out) {}
    void AddHit(const JPH::CollideShapeResult& hit) override { m_out.push_back(hit.mBodyID2.GetIndexAndSequenceNumber()); }

private:
    std::vector<BodyHandle_t>& m_out;
};

void sortFrom(std::vector<SensorEvent_t>& events, std::size_t first) {
    std::ranges::sort(std::span(events).subspan(first), {},
                      [](const SensorEvent_t& e) { return std::tuple(e.sensor, e.body, e.character); });
}

}  // namespace

bool isFinite(const glm::vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// ---------------------------------------------------------------------------------------------------------------------
// setup

CJoltUse::CJoltUse() {
    if (joltUsers().fetch_add(1) == 0) {
        JPH::RegisterDefaultAllocator();
        JPH::Trace = silentTrace;
        // Jolt wants its own Factory as a raw pointer (new/delete is required by the Jolt API).
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    }
}

CJoltUse::~CJoltUse() {
    if (joltUsers().fetch_sub(1) == 1) {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
}

CPhysicsSystem::CPhysicsSystem(const PhysicsWorldDesc_t& desc)
    : m_vars(desc.vars), m_temp(tempBytes(desc)), m_jobs(JPH::cMaxPhysicsJobs), m_bodies(desc.maxBodies) {
    m_system.Init(desc.maxBodies, 0, desc.maxBodyPairs, desc.maxContacts, m_broadPhaseLayers, m_objectVsBroadPhase, m_objectPairs);
    m_system.SetContactListener(&m_recorder);
    m_system.SetGravity(toJolt(kDefaultGravity));
    if (m_vars != nullptr) {
        defineVariables(*m_vars);
    }
    applyVariables();
}

CPhysicsSystem::~CPhysicsSystem() {
    for (const BodySlot_t& slot : m_bodies) {
        if (slot.body != nullptr) {
            const JPH::BodyID id = slot.body->GetID();
            m_system.GetBodyInterfaceNoLock().RemoveBody(id);
            m_system.GetBodyInterfaceNoLock().DestroyBody(id);
        }
    }
}

void CPhysicsSystem::applyVariables() {
    if (m_vars == nullptr) {
        return;
    }
    // Always set: restoreState brings back the gravity of the saved state.
    m_system.SetGravity(JPH::Vec3(m_vars->getFloat(kGravityX), m_vars->getFloat(kGravityY), m_vars->getFloat(kGravityZ)));
    m_substeps = std::clamp(m_vars->getInt(kSubsteps), 1, kMaxSubsteps);
    JPH::PhysicsSettings settings = m_system.GetPhysicsSettings();
    const bool sleep = m_vars->getBool(kSleep);
    if (sleep == settings.mAllowSleeping) {
        return;
    }
    settings.mAllowSleeping = sleep;
    m_system.SetPhysicsSettings(settings);
    for (const BodySlot_t& slot : m_bodies) {
        if (!sleep && slot.body != nullptr && !slot.body->IsStatic()) {
            m_system.GetBodyInterfaceNoLock().ActivateBody(slot.body->GetID());
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// bodies

JPH::Body* CPhysicsSystem::findBody(BodyHandle_t handle) const {
    const uint32_t index = indexOf(handle);
    return index < m_bodies.size() && m_bodies[index].generation == generationOf(handle) ? m_bodies[index].body : nullptr;
}

BodyHandle_t CPhysicsSystem::handleOf(const JPH::BodyID& id) const {
    if (id.IsInvalid()) {
        return 0;
    }
    const BodySlot_t& slot = m_bodies[id.GetIndex()];
    return slot.body != nullptr && slot.body->GetID() == id ? makeHandle(id.GetIndex(), slot.generation) : 0;
}

JPH::ObjectLayer CPhysicsSystem::objectLayer(const LayerRule_t& rule) {
    const auto found = std::ranges::find(m_rules, rule);
    const auto index = static_cast<std::size_t>(found - m_rules.begin());
    if (index >= JPH::cObjectLayerInvalid) {
        ZIGZAG_LOG_ERROR("physics", "too many different layer / mask combinations");
        return JPH::cObjectLayerInvalid;
    }
    if (found == m_rules.end()) {
        m_rules.push_back(rule);
    }
    return static_cast<JPH::ObjectLayer>(index);
}

BodyHandle_t CPhysicsSystem::createOne(const BodyDesc_t& desc) {
    if (!isGood(desc)) {
        return 0;
    }
    const JPH::ObjectLayer layer = objectLayer({desc.layer, desc.mask, desc.type != EBodyType::kStatic, desc.sensor});
    if (layer == JPH::cObjectLayerInvalid) {
        return 0;
    }
    const JPH::RefConst<JPH::Shape> shape = makeShape(desc);
    if (shape == nullptr) {
        return 0;
    }
    JPH::BodyCreationSettings settings(shape, toJolt(desc.position), toJolt(desc.rotation), motionOf(desc.type), layer);
    settings.mLinearVelocity = toJolt(desc.linearVelocity);
    settings.mAngularVelocity = toJolt(desc.angularVelocity);
    settings.mFriction = desc.friction;
    settings.mRestitution = desc.restitution;
    settings.mLinearDamping = desc.linearDamping;
    settings.mAngularDamping = desc.angularDamping;
    settings.mGravityFactor = desc.gravityScale;
    settings.mIsSensor = desc.sensor;
    settings.mMotionQuality = desc.bullet ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete;
    settings.mUserData = desc.userData;
    JPH::Body* body = m_system.GetBodyInterfaceNoLock().CreateBody(settings);
    if (body == nullptr) {
        ZIGZAG_LOG_WARN("physics", "the world is full ({} bodies)", m_bodies.size());
        return 0;
    }
    BodySlot_t& slot = m_bodies[body->GetID().GetIndex()];
    slot.body = body;
    slot.signature = signatureOf(desc);
    m_sensorCount += desc.sensor ? 1 : 0;
    m_newBodies.push_back(body->GetID());
    return makeHandle(body->GetID().GetIndex(), slot.generation);
}

void CPhysicsSystem::createBodies(std::span<const BodyDesc_t> descs, std::span<BodyHandle_t> out) {
    m_newBodies.clear();
    for (std::size_t i = 0; i < std::min(descs.size(), out.size()); ++i) {
        out[i] = createOne(descs[i]);
    }
    if (m_newBodies.empty()) {
        return;
    }
    // One batch gives the broad phase a well-built tree. Static bodies ignore the activation.
    JPH::BodyInterface& bodies = m_system.GetBodyInterfaceNoLock();
    const int count = static_cast<int>(m_newBodies.size());
    const JPH::BodyInterface::AddState state = bodies.AddBodiesPrepare(m_newBodies.data(), count);
    bodies.AddBodiesFinalize(m_newBodies.data(), count, state, JPH::EActivation::Activate);
}

void CPhysicsSystem::destroyOne(BodyHandle_t handle) {
    const JPH::Body* body = findBody(handle);
    if (body == nullptr) {
        return;
    }
    const JPH::BodyID id = body->GetID();
    endTouchesOf(handle);
    m_sensorCount -= body->IsSensor() ? 1 : 0;
    m_system.GetBodyInterfaceNoLock().RemoveBody(id);
    m_system.GetBodyInterfaceNoLock().DestroyBody(id);
    BodySlot_t& slot = m_bodies[id.GetIndex()];
    slot = {.generation = nextGeneration(slot.generation)};
}

void CPhysicsSystem::destroyBodies(std::span<const BodyHandle_t> bodies) {
    for (const BodyHandle_t handle : bodies) {
        destroyOne(handle);
    }
}

BodyState_t CPhysicsSystem::stateOf(BodyHandle_t handle, const JPH::Body& body) {
    BodyState_t state{.body = handle, .position = toGlm(body.GetPosition()), .rotation = toGlm(body.GetRotation())};
    if (!body.IsStatic()) {
        state.linearVelocity = toGlm(body.GetLinearVelocity());
        state.angularVelocity = toGlm(body.GetAngularVelocity());
        state.awake = body.IsActive();
    }
    return state;
}

void CPhysicsSystem::readStates(std::span<const BodyHandle_t> bodies, std::span<BodyState_t> out) const {
    for (std::size_t i = 0; i < std::min(bodies.size(), out.size()); ++i) {
        const JPH::Body* body = findBody(bodies[i]);
        out[i] = body != nullptr ? stateOf(bodies[i], *body) : BodyState_t{};
    }
}

void CPhysicsSystem::writeOne(const BodyState_t& state) {
    const JPH::Body* body = findBody(state.body);
    if (body == nullptr || !isFinite(state.position) || !isRotation(state.rotation) || !isFinite(state.linearVelocity) ||
        !isFinite(state.angularVelocity)) {
        return;
    }
    JPH::BodyInterface& bodies = m_system.GetBodyInterfaceNoLock();
    const JPH::BodyID id = body->GetID();
    bodies.SetPositionAndRotation(id, toJolt(state.position), toJolt(state.rotation), JPH::EActivation::DontActivate);
    if (body->IsStatic()) {
        return;
    }
    bodies.SetLinearAndAngularVelocity(id, toJolt(state.linearVelocity), toJolt(state.angularVelocity));
    if (state.awake) {
        bodies.ActivateBody(id);
    } else {
        bodies.DeactivateBody(id);
    }
}

void CPhysicsSystem::writeStates(std::span<const BodyState_t> states) {
    for (const BodyState_t& state : states) {
        writeOne(state);
    }
}

void CPhysicsSystem::awakeStates(std::vector<BodyState_t>& out) const {
    out.clear();
    const std::span active(m_system.GetActiveBodiesUnsafe(JPH::EBodyType::RigidBody),
                           m_system.GetNumActiveBodies(JPH::EBodyType::RigidBody));
    for (const JPH::BodyID& id : active) {
        out.push_back(stateOf(handleOf(id), *m_bodies[id.GetIndex()].body));
    }
    for (const BodyHandle_t handle : m_fellAsleep) {
        const JPH::Body* body = findBody(handle);
        if (body != nullptr && !body->IsActive()) {  // it may have been destroyed or woken since
            out.push_back(stateOf(handle, *body));
        }
    }
    std::ranges::sort(out, {}, &BodyState_t::body);
}

void CPhysicsSystem::applyImpulses(std::span<const BodyImpulse_t> impulses) {
    for (const BodyImpulse_t& impulse : impulses) {
        const JPH::Body* body = findBody(impulse.body);
        if (body != nullptr && body->IsDynamic() && isFinite(impulse.linear) && isFinite(impulse.angular)) {
            m_system.GetBodyInterfaceNoLock().AddImpulse(body->GetID(), toJolt(impulse.linear));
            m_system.GetBodyInterfaceNoLock().AddAngularImpulse(body->GetID(), toJolt(impulse.angular));
        }
    }
}

void CPhysicsSystem::applyForces(std::span<const BodyForce_t> forces) {
    for (const BodyForce_t& force : forces) {
        const JPH::Body* body = findBody(force.body);
        if (body != nullptr && body->IsDynamic() && isFinite(force.force) && isFinite(force.torque)) {
            m_system.GetBodyInterfaceNoLock().AddForceAndTorque(body->GetID(), toJolt(force.force), toJolt(force.torque));
        }
    }
}

uint64_t CPhysicsSystem::bodyUserData(BodyHandle_t handle) const {
    const JPH::Body* body = findBody(handle);
    return body != nullptr ? body->GetUserData() : 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// step

void CPhysicsSystem::step(float dt) {
    ZIGZAG_PROFILE_SCOPE("physics step");
    if (!(dt > 0.0f) || !std::isfinite(dt)) {
        return;
    }
    applyVariables();
    const auto start = std::chrono::steady_clock::now();
    rememberAwake();
    m_recorder.records.clear();
    const JPH::EPhysicsUpdateError error = m_system.Update(dt, m_substeps, &m_temp, &m_jobs);
    if (error != JPH::EPhysicsUpdateError::None) {
        ZIGZAG_LOG_WARN("physics", "step: out of room for contacts (error bits {}), raise maxBodyPairs / maxContacts",
                        static_cast<uint32_t>(error));
    }
    collectContacts();
    collectFallenAsleep();
    m_lastStepMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    ++m_steps;
}

void CPhysicsSystem::rememberAwake() {
    const std::span active(m_system.GetActiveBodiesUnsafe(JPH::EBodyType::RigidBody),
                           m_system.GetNumActiveBodies(JPH::EBodyType::RigidBody));
    m_awakeBefore.assign(active.begin(), active.end());
    for (const JPH::BodyID& id : m_awakeBefore) {
        m_bodies[id.GetIndex()].wasAwake = true;
    }
}

void CPhysicsSystem::collectFallenAsleep() {
    m_fellAsleep.clear();
    for (const JPH::BodyID& id : m_awakeBefore) {
        BodySlot_t& slot = m_bodies[id.GetIndex()];
        slot.wasAwake = false;
        if (!slot.body->IsActive()) {
            m_fellAsleep.push_back(handleOf(id));
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// events

void CContactRecorder::OnContactAdded(const JPH::Body& body1, const JPH::Body& body2, const JPH::ContactManifold& manifold,
                                      JPH::ContactSettings& /*settings*/) {
    JPH::Vec3 sum = JPH::Vec3::sZero();
    for (const JPH::Vec3& point : manifold.mRelativeContactPointsOn1) {
        sum += point;
    }
    const float count = static_cast<float>(std::max<std::size_t>(manifold.mRelativeContactPointsOn1.size(), 1));
    records.push_back({.body1 = body1.GetID(),
                       .body2 = body2.GetID(),
                       .begin = true,
                       .point = toGlm(manifold.mBaseOffset + sum / count),
                       .normal = toGlm(manifold.mWorldSpaceNormal)});
}

void CContactRecorder::OnContactRemoved(const JPH::SubShapeIDPair& pair) {
    records.push_back({.body1 = pair.GetBody1ID(), .body2 = pair.GetBody2ID()});
}

void CPhysicsSystem::resolveRecord(ContactRecord_t& record, uint32_t order) const {
    record.order = order;
    record.a = handleOf(record.body1);
    record.b = handleOf(record.body2);
    if (record.a > record.b) {
        std::swap(record.a, record.b);
        record.normal = -record.normal;
    }
}

// Jolt reports in the order of its own work. Sorted by pair (and by time within a pair) the order is stable.
void CPhysicsSystem::collectContacts() {
    std::vector<ContactRecord_t>& records = m_recorder.records;
    for (std::size_t i = 0; i < records.size(); ++i) {
        resolveRecord(records[i], static_cast<uint32_t>(i));
    }
    std::ranges::sort(records, {}, [](const ContactRecord_t& r) { return std::tuple(r.a, r.b, r.order); });

    const std::size_t firstEnd = m_events.contactEnds.size();
    const std::size_t firstSensorBegin = m_events.sensorBegins.size();
    const std::size_t firstSensorEnd = m_events.sensorEnds.size();
    for (const ContactRecord_t& record : records) {
        if (record.a != 0) {  // 0: destroyed since the last step, its end event is already out
            applyRecord(record);
        }
    }
    endDormantTouches();
    collectCharacterSensors();
    std::ranges::sort(std::span(m_events.contactEnds).subspan(firstEnd), {},
                      [](const ContactEnd_t& e) { return std::tuple(e.bodyA, e.bodyB); });
    sortFrom(m_events.sensorBegins, firstSensorBegin);
    sortFrom(m_events.sensorEnds, firstSensorEnd);
}

void CPhysicsSystem::applyRecord(const ContactRecord_t& record) {
    const auto key = [](const Touch_t& t) { return std::tuple(t.a, t.b); };
    const auto place = std::ranges::lower_bound(m_touches, std::tuple(record.a, record.b), {}, key);
    const bool known = place != m_touches.end() && place->a == record.a && place->b == record.b;
    if (record.begin) {
        if (known) {
            place->dormant = false;  // awake again and still touching
        } else {
            beginTouch(*m_touches.insert(place, {record.a, record.b}), record);
        }
    } else if (known && !isAwake(record.a) && !isAwake(record.b)) {
        place->dormant = true;  // Jolt forgets contacts between sleeping bodies
    } else if (known) {
        endTouch(*place);
        m_touches.erase(place);
    }
}

// A body that was awake for the whole step would have reported the contact again if it still touched.
void CPhysicsSystem::endDormantTouches() {
    std::erase_if(m_touches, [this](const Touch_t& touch) {
        const bool over = touch.dormant && (m_bodies[indexOf(touch.a)].wasAwake || m_bodies[indexOf(touch.b)].wasAwake) &&
                          (isAwake(touch.a) || isAwake(touch.b));
        if (over) {
            endTouch(touch);
        }
        return over;
    });
}

// The body is about to go: whatever rested on it must not sleep on in the air.
void CPhysicsSystem::endTouchesOf(BodyHandle_t handle) {
    std::erase_if(m_touches, [this, handle](const Touch_t& touch) {
        if (touch.a != handle && touch.b != handle) {
            return false;
        }
        endTouch(touch);
        const JPH::Body* other = findBody(touch.a == handle ? touch.b : touch.a);
        if (other != nullptr && !other->IsStatic()) {
            m_system.GetBodyInterfaceNoLock().ActivateBody(other->GetID());
        }
        return true;
    });
}

void CPhysicsSystem::beginTouch(const Touch_t& touch, const ContactRecord_t& record) {
    if (isSensor(touch.a) || isSensor(touch.b)) {
        m_events.sensorBegins.push_back(sensorEvent(touch));
    } else {
        m_events.contactBegins.push_back({touch.a, touch.b, record.point, record.normal});
    }
}

void CPhysicsSystem::endTouch(const Touch_t& touch) {
    if (isSensor(touch.a) || isSensor(touch.b)) {
        m_events.sensorEnds.push_back(sensorEvent(touch));
    } else {
        m_events.contactEnds.push_back({touch.a, touch.b});
    }
}

SensorEvent_t CPhysicsSystem::sensorEvent(const Touch_t& touch) const {
    return isSensor(touch.a) ? SensorEvent_t{.sensor = touch.a, .body = touch.b} : SensorEvent_t{.sensor = touch.b, .body = touch.a};
}

bool CPhysicsSystem::isSensor(BodyHandle_t handle) const {
    const JPH::Body* body = findBody(handle);
    return body != nullptr && body->IsSensor();
}

bool CPhysicsSystem::isAwake(BodyHandle_t handle) const {
    const JPH::Body* body = findBody(handle);
    return body != nullptr && body->IsActive();
}

void CPhysicsSystem::takeEvents(PhysicsEvents_t& out) {
    std::swap(out, m_events);
    m_events.contactBegins.clear();
    m_events.contactEnds.clear();
    m_events.sensorBegins.clear();
    m_events.sensorEnds.clear();
}

// ---------------------------------------------------------------------------------------------------------------------
// queries, stats

RayHit_t CPhysicsSystem::castOne(const RayQuery_t& ray) const {
    const float length = glm::length(ray.direction);
    if (!isFinite(ray.origin) || !std::isfinite(length) || length <= 0.0f || !std::isfinite(ray.maxDistance) ||
        ray.maxDistance <= 0.0f) {
        return {};
    }
    const JPH::RRayCast cast(toJolt(ray.origin), toJolt(ray.direction * (ray.maxDistance / length)));
    JPH::RayCastResult result;
    if (!m_system.GetNarrowPhaseQueryNoLock().CastRay(cast, result, {}, CQueryLayerFilter(m_rules, ray.mask))) {
        return {};
    }
    const JPH::RVec3 point = cast.GetPointOnRay(result.mFraction);
    const JPH::Body& body = *m_bodies[result.mBodyID.GetIndex()].body;
    return {.hit = true,
            .distance = result.mFraction * ray.maxDistance,
            .point = toGlm(point),
            .normal = toGlm(body.GetWorldSpaceSurfaceNormal(result.mSubShapeID2, point)),
            .body = handleOf(result.mBodyID)};
}

void CPhysicsSystem::castRays(std::span<const RayQuery_t> rays, std::span<RayHit_t> out) const {
    for (std::size_t i = 0; i < std::min(rays.size(), out.size()); ++i) {
        out[i] = castOne(rays[i]);
    }
}

void CPhysicsSystem::overlap(const JPH::Shape& shape, JPH::RMat44Arg transform, const JPH::ObjectLayerFilter& layers,
                             std::vector<BodyHandle_t>& out) const {
    out.clear();
    CBodyCollector collector(out);
    JPH::CollideShapeSettings settings;
    settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;  // a volume may touch a height field from below
    m_system.GetNarrowPhaseQueryNoLock().CollideShape(&shape, JPH::Vec3::sOne(), transform, settings, transform.GetTranslation(),
                                                      collector, {}, layers);
    for (BodyHandle_t& found : out) {
        found = handleOf(JPH::BodyID(static_cast<uint32_t>(found)));
    }
    std::ranges::sort(out);
    out.erase(std::ranges::unique(out).begin(), out.end());
}

void CPhysicsSystem::overlapSphere(const glm::vec3& center, float radius, uint32_t mask, std::vector<BodyHandle_t>& out) const {
    out.clear();
    if (!isFinite(center) || !isSize(radius)) {
        return;
    }
    JPH::SphereShape shape(radius);
    shape.SetEmbedded();  // on the stack: Jolt must not free it
    overlap(shape, JPH::RMat44::sTranslation(toJolt(center)), CQueryLayerFilter(m_rules, mask), out);
}

void CPhysicsSystem::overlapBox(const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation, uint32_t mask,
                                std::vector<BodyHandle_t>& out) const {
    out.clear();
    if (!isFinite(center) || !isRotation(rotation) || !isSize(halfExtents.x) || !isSize(halfExtents.y) || !isSize(halfExtents.z)) {
        return;
    }
    JPH::BoxShape shape(toJolt(halfExtents), 0.0f);
    shape.SetEmbedded();  // on the stack: Jolt must not free it
    overlap(shape, JPH::RMat44::sRotationTranslation(toJolt(rotation), toJolt(center)), CQueryLayerFilter(m_rules, mask), out);
}

PhysicsStats_t CPhysicsSystem::stats() const {
    return {.bodies = m_system.GetNumBodies(),
            .awakeBodies = m_system.GetNumActiveBodies(JPH::EBodyType::RigidBody),
            .characters = static_cast<uint32_t>(m_characters.size() - m_freeCharacters.size()),
            .contacts = static_cast<uint32_t>(m_touches.size()),
            .steps = m_steps,
            .lastStepMs = m_lastStepMs};
}

}  // namespace zigzag
