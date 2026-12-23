#pragma once

#include <Jolt/Jolt.h>

#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorder.h>

#include "engine/interface/i_physics.hpp"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace zigzag {

// ---- conversions and handles ----

inline JPH::Vec3 toJolt(const glm::vec3& v) { return {v.x, v.y, v.z}; }
inline glm::vec3 toGlm(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
inline JPH::Quat toJolt(const glm::quat& q) {
    const JPH::Quat rotation(q.x, q.y, q.z, q.w);
    return rotation.IsNormalized() ? rotation : rotation.Normalized();  // untouched when already good: bits are kept
}
inline glm::quat toGlm(JPH::QuatArg q) { return {q.GetW(), q.GetX(), q.GetY(), q.GetZ()}; }

[[nodiscard]] bool isFinite(const glm::vec3& v);

// Slot index in the high half (so handles sort by slot), generation in the low half (never 0).
[[nodiscard]] constexpr uint64_t makeHandle(uint32_t index, uint32_t generation) {
    return (static_cast<uint64_t>(index) << 32) | generation;
}
[[nodiscard]] constexpr uint32_t indexOf(uint64_t handle) { return static_cast<uint32_t>(handle >> 32); }
[[nodiscard]] constexpr uint32_t generationOf(uint64_t handle) { return static_cast<uint32_t>(handle); }
[[nodiscard]] constexpr uint32_t nextGeneration(uint32_t generation) { return generation == ~0u ? 1 : generation + 1; }

// ---- layers ----

// Jolt compares 16-bit object layers. Each distinct combination in use gets one, so the 32-bit layer / mask rule is
// decided in the broad phase, for bodies, sensors, characters and queries alike.
struct LayerRule_t {
    uint32_t layer = 1;
    uint32_t mask = kPhysicsAllLayers;
    bool moving = false;
    bool sensor = false;
    bool operator==(const LayerRule_t&) const = default;
};
using LayerRules_t = std::vector<LayerRule_t>;  // index = JPH::ObjectLayer; rules are never removed

class CBroadPhaseLayers final : public JPH::BroadPhaseLayerInterface {
public:
    explicit CBroadPhaseLayers(const LayerRules_t& rules) : m_rules(rules) {}
    JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return JPH::BroadPhaseLayer(m_rules[layer].moving ? 1 : 0);
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        return layer == JPH::BroadPhaseLayer(0) ? "static" : "moving";
    }
#endif

private:
    const LayerRules_t& m_rules;
};

class CObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    explicit CObjectVsBroadPhase(const LayerRules_t& rules) : m_rules(rules) {}
    bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer other) const override {
        return m_rules[layer].moving || other != JPH::BroadPhaseLayer(0);
    }

private:
    const LayerRules_t& m_rules;
};

class CObjectPairs final : public JPH::ObjectLayerPairFilter {
public:
    explicit CObjectPairs(const LayerRules_t& rules) : m_rules(rules) {}
    bool ShouldCollide(JPH::ObjectLayer first, JPH::ObjectLayer second) const override {
        const LayerRule_t& a = m_rules[first];
        const LayerRule_t& b = m_rules[second];
        return (a.layer & b.mask) != 0 && (b.layer & a.mask) != 0 && !(a.sensor && b.sensor);
    }

private:
    const LayerRules_t& m_rules;
};

// What a character meets: solid bodies when it moves, sensors when it looks for them.
class CCharacterLayerFilter final : public JPH::ObjectLayerFilter {
public:
    CCharacterLayerFilter(const LayerRules_t& rules, uint32_t layer, uint32_t mask, bool sensors)
        : m_rules(rules), m_layer(layer), m_mask(mask), m_sensors(sensors) {}
    bool ShouldCollide(JPH::ObjectLayer other) const override {
        const LayerRule_t& rule = m_rules[other];
        return rule.sensor == m_sensors && (m_layer & rule.mask) != 0 && (rule.layer & m_mask) != 0;
    }

private:
    const LayerRules_t& m_rules;
    uint32_t m_layer;
    uint32_t m_mask;
    bool m_sensors;
};

// ---- contacts ----

struct ContactRecord_t {
    JPH::BodyID body1;
    JPH::BodyID body2;
    bool begin = false;
    glm::vec3 point{0.0f};
    glm::vec3 normal{0.0f};  // from 1 to 2; from a to b once resolved
    // Filled in after the step: the handles (a < b; 0 when a body is gone) and the time order, to sort by.
    BodyHandle_t a = 0;
    BodyHandle_t b = 0;
    uint32_t order = 0;
};

// Called by Jolt inside step(), with every body locked: only writes down what happened.
class CContactRecorder final : public JPH::ContactListener {
public:
    void OnContactAdded(const JPH::Body& body1, const JPH::Body& body2, const JPH::ContactManifold& manifold,
                        JPH::ContactSettings& settings) override;
    void OnContactRemoved(const JPH::SubShapeIDPair& pair) override;

    std::vector<ContactRecord_t> records;
};

// Two bodies in contact, a < b.
struct Touch_t {
    BodyHandle_t a = 0;
    BodyHandle_t b = 0;
    bool dormant = false;  // Jolt dropped the contact because both sleep; they still touch
};

struct CharacterTouch_t {
    BodyHandle_t sensor = 0;
    CharacterHandle_t character = 0;
    auto operator<=>(const CharacterTouch_t&) const = default;
};

// Jolt's process-wide setup, shared by every world: done by the first one, undone by the last one.
class CJoltUse {
public:
    CJoltUse();
    ~CJoltUse();
    CJoltUse(const CJoltUse&) = delete;
    CJoltUse& operator=(const CJoltUse&) = delete;
};

class CStateStream;

// Interface: IPhysics. One Jolt world. Bodies live in slots indexed by Jolt's own body index, characters in slots of
// ours. Every vector that a per-frame call fills is a member, so it stops allocating once warm.
class CPhysicsSystem final : public IPhysics {
public:
    explicit CPhysicsSystem(const PhysicsWorldDesc_t& desc);
    ~CPhysicsSystem() override;

    CPhysicsSystem(const CPhysicsSystem&) = delete;
    CPhysicsSystem& operator=(const CPhysicsSystem&) = delete;

    // physics_system.cpp
    void createBodies(std::span<const BodyDesc_t> descs, std::span<BodyHandle_t> out) override;
    void destroyBodies(std::span<const BodyHandle_t> bodies) override;
    void readStates(std::span<const BodyHandle_t> bodies, std::span<BodyState_t> out) const override;
    void writeStates(std::span<const BodyState_t> states) override;
    void awakeStates(std::vector<BodyState_t>& out) const override;
    void applyImpulses(std::span<const BodyImpulse_t> impulses) override;
    void applyForces(std::span<const BodyForce_t> forces) override;
    [[nodiscard]] uint64_t bodyUserData(BodyHandle_t body) const override;
    void step(float dt) override;
    void castRays(std::span<const RayQuery_t> rays, std::span<RayHit_t> out) const override;
    void overlapSphere(const glm::vec3& center, float radius, uint32_t mask, std::vector<BodyHandle_t>& out) const override;
    void overlapBox(const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation, uint32_t mask,
                    std::vector<BodyHandle_t>& out) const override;
    void takeEvents(PhysicsEvents_t& out) override;
    [[nodiscard]] PhysicsStats_t stats() const override;

    // physics_characters.cpp
    void createCharacters(std::span<const CharacterDesc_t> descs, std::span<CharacterHandle_t> out) override;
    void destroyCharacters(std::span<const CharacterHandle_t> characters) override;
    void moveCharacters(std::span<const CharacterMove_t> moves, float dt, std::span<CharacterResult_t> out) override;
    void readCharacters(std::span<const CharacterHandle_t> characters, std::span<CharacterState_t> out) const override;
    void writeCharacters(std::span<const CharacterState_t> states) override;
    void resizeCharacters(std::span<const CharacterSize_t> sizes, std::span<bool> accepted) override;
    [[nodiscard]] uint64_t characterUserData(CharacterHandle_t character) const override;
    void setCharacterCollisions(bool enabled) override { m_characterCollisions = enabled; }

    // physics_state.cpp
    void saveState(std::vector<std::byte>& out) const override;
    [[nodiscard]] bool restoreState(std::span<const std::byte> state) override;

private:
    struct BodySlot_t {
        JPH::Body* body = nullptr;  // nullptr: free
        uint64_t signature = 0;     // hash of the fixed part of the description
        uint32_t generation = 1;
        bool wasAwake = false;      // at the start of the current step
    };

    struct CharacterSlot_t {
        JPH::Ref<JPH::CharacterVirtual> body;  // nullptr: free
        uint64_t signature = 0;
        uint64_t userData = 0;
        uint32_t generation = 1;
        uint32_t layer = 1;
        uint32_t mask = kPhysicsAllLayers;
        float radius = 0.0f;
        float height = 0.0f;
        float maxStep = 0.0f;
        glm::vec3 velocity{0.0f};  // the result of the last move
    };

    [[nodiscard]] JPH::Body* findBody(BodyHandle_t handle) const;
    [[nodiscard]] BodyHandle_t handleOf(const JPH::BodyID& id) const;
    [[nodiscard]] CharacterSlot_t* findCharacter(CharacterHandle_t handle);
    [[nodiscard]] const CharacterSlot_t* findCharacter(CharacterHandle_t handle) const;
    [[nodiscard]] CharacterHandle_t handleOf(const CharacterSlot_t& slot) const;

    [[nodiscard]] JPH::ObjectLayer objectLayer(const LayerRule_t& rule);  // cObjectLayerInvalid when all are used
    [[nodiscard]] BodyHandle_t createOne(const BodyDesc_t& desc);
    void destroyOne(BodyHandle_t handle);
    void writeOne(const BodyState_t& state);
    [[nodiscard]] static BodyState_t stateOf(BodyHandle_t handle, const JPH::Body& body);
    [[nodiscard]] RayHit_t castOne(const RayQuery_t& ray) const;
    void overlap(const JPH::Shape& shape, JPH::RMat44Arg transform, const JPH::ObjectLayerFilter& layers,
                 std::vector<BodyHandle_t>& out) const;

    void applyVariables();
    void rememberAwake();
    void collectContacts();
    void resolveRecord(ContactRecord_t& record, uint32_t order) const;
    void applyRecord(const ContactRecord_t& record);
    void endDormantTouches();
    void endTouchesOf(BodyHandle_t handle);
    void beginTouch(const Touch_t& touch, const ContactRecord_t& record);
    void endTouch(const Touch_t& touch);
    [[nodiscard]] SensorEvent_t sensorEvent(const Touch_t& touch) const;
    [[nodiscard]] bool isSensor(BodyHandle_t handle) const;
    [[nodiscard]] bool isAwake(BodyHandle_t handle) const;
    void collectCharacterSensors();
    void collectFallenAsleep();

    [[nodiscard]] CharacterHandle_t createOne(const CharacterDesc_t& desc);
    [[nodiscard]] CharacterResult_t moveOne(const CharacterMove_t& move, float dt);
    [[nodiscard]] bool stepUp(const CharacterSlot_t& slot, const glm::vec3& start, const glm::vec3& velocity, float dt);
    [[nodiscard]] bool resizeOne(const CharacterSize_t& size);
    [[nodiscard]] bool setCapsule(CharacterSlot_t& slot, float radius, float height, float maxPenetration);
    void gatherOpponents(const CharacterSlot_t& slot);

    [[nodiscard]] bool sameContents(CStateStream& in) const;
    [[nodiscard]] bool applyState(std::span<const std::byte> payload);
    [[nodiscard]] bool readTouches(CStateStream& in);
    [[nodiscard]] bool readCharacterSlots(CStateStream& in);

    CJoltUse m_jolt;  // first member: Jolt objects cannot be made before it nor outlive it
    IVars* m_vars = nullptr;
    LayerRules_t m_rules;
    CBroadPhaseLayers m_broadPhaseLayers{m_rules};
    CObjectVsBroadPhase m_objectVsBroadPhase{m_rules};
    CObjectPairs m_objectPairs{m_rules};
    CContactRecorder m_recorder;
    JPH::TempAllocatorImplWithMallocFallback m_temp;
    JPH::JobSystemSingleThreaded m_jobs;
    JPH::PhysicsSystem m_system;
    int m_substeps = 1;

    std::vector<BodySlot_t> m_bodies;  // fixed size: maxBodies
    uint32_t m_sensorCount = 0;
    std::vector<JPH::BodyID> m_newBodies;
    std::vector<JPH::BodyID> m_awakeBefore;
    std::vector<BodyHandle_t> m_fellAsleep;

    std::vector<CharacterSlot_t> m_characters;
    std::vector<uint32_t> m_freeCharacters;
    JPH::CharacterVsCharacterCollisionSimple m_opponents;  // who the character being moved may bump into
    bool m_characterCollisions = false;

    std::vector<Touch_t> m_touches;                    // sorted by (a, b)
    std::vector<CharacterTouch_t> m_characterTouches;  // sorted
    std::vector<CharacterTouch_t> m_characterTouchesNow;
    std::vector<BodyHandle_t> m_overlaps;
    PhysicsEvents_t m_events;

    std::vector<std::byte> m_backup;  // restoreState: the state to go back to
    uint64_t m_steps = 0;
    double m_lastStepMs = 0.0;
};

}  // namespace zigzag
