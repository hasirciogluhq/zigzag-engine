// CPhysicsSystem: character capsules (Jolt's CharacterVirtual: no body in the world, moved only by moveCharacters).
#include "engine/physics/physics_system.hpp"

#include <Jolt/Core/HashCombine.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <iterator>
#include <numbers>
#include <utility>

#include <glm/geometric.hpp>

namespace zigzag {
namespace {

constexpr float kMinRadius = 0.01f;
constexpr float kResizePenetration = 0.02f;  // how deep a larger capsule may start inside something
constexpr int kClipIterations = 4;           // enough for a corner: floor and two walls

bool isCapsule(float radius, float height) {
    return std::isfinite(radius) && std::isfinite(height) && radius >= kMinRadius && height >= 2.0f * radius;
}

// The capsule is shifted up so that the origin is at the feet.
// Jolt shapes are reference counted RefTargets: `new` is what its API wants, the RefConst owns them.
JPH::RefConst<JPH::Shape> makeCapsule(float radius, float height) {
    const float cylinderHalf = 0.5f * height - radius;
    JPH::RefConst<JPH::Shape> capsule;
    if (cylinderHalf > 0.0f) {
        capsule = new JPH::CapsuleShape(cylinderHalf, radius);
    } else {
        capsule = new JPH::SphereShape(radius);
    }
    return new JPH::RotatedTranslatedShape(JPH::Vec3(0.0f, 0.5f * height, 0.0f), JPH::Quat::sIdentity(), capsule);
}

uint64_t signatureOf(const CharacterDesc_t& desc) {
    const std::array<uint32_t, 2> bits{desc.layer, desc.mask};
    return JPH::HashBytes(bits.data(), sizeof(bits), JPH::HashBytes(&desc.maxSlope, sizeof(desc.maxSlope)));
}

// The velocity without its parts into the surfaces the character touched.
glm::vec3 clipVelocity(const JPH::CharacterVirtual& character, glm::vec3 velocity) {
    for (int i = 0; i < kClipIterations; ++i) {
        for (const JPH::CharacterContact& contact : character.GetActiveContacts()) {
            if (!contact.mHadCollision || contact.mWasDiscarded) {
                continue;
            }
            const glm::vec3 normal = toGlm(contact.mContactNormal);
            const float into = glm::dot(velocity - toGlm(contact.mLinearVelocity), normal);
            velocity -= std::min(into, 0.0f) * normal;
        }
    }
    return velocity;
}

}  // namespace

CPhysicsSystem::CharacterSlot_t* CPhysicsSystem::findCharacter(CharacterHandle_t handle) {
    return const_cast<CharacterSlot_t*>(std::as_const(*this).findCharacter(handle));
}

const CPhysicsSystem::CharacterSlot_t* CPhysicsSystem::findCharacter(CharacterHandle_t handle) const {
    if (indexOf(handle) >= m_characters.size()) {
        return nullptr;
    }
    const CharacterSlot_t& slot = m_characters[indexOf(handle)];
    return slot.body != nullptr && slot.generation == generationOf(handle) ? &slot : nullptr;
}

CharacterHandle_t CPhysicsSystem::handleOf(const CharacterSlot_t& slot) const {
    return makeHandle(static_cast<uint32_t>(&slot - m_characters.data()), slot.generation);
}

CharacterHandle_t CPhysicsSystem::createOne(const CharacterDesc_t& desc) {
    if (!isCapsule(desc.radius, desc.height) || !isFinite(desc.position) || !std::isfinite(desc.maxSlope)) {
        return 0;
    }
    if (m_freeCharacters.empty()) {
        m_freeCharacters.push_back(static_cast<uint32_t>(m_characters.size()));
        m_characters.emplace_back();
    }
    const uint32_t index = m_freeCharacters.back();
    m_freeCharacters.pop_back();

    JPH::CharacterVirtualSettings settings;
    settings.mID = JPH::CharacterID(index);  // Jolt sorts by it: a process-wide counter would not repeat
    settings.mShape = makeCapsule(desc.radius, desc.height);
    settings.mUp = JPH::Vec3::sAxisY();
    settings.mMaxSlopeAngle = std::clamp(desc.maxSlope, 0.0f, 0.5f * std::numbers::pi_v<float>);
    CharacterSlot_t& slot = m_characters[index];
    // CharacterVirtual is Jolt's RefTarget; Ref<> takes ownership.
    slot.body = new JPH::CharacterVirtual(&settings, toJolt(desc.position), JPH::Quat::sIdentity(), 0, &m_system);
    slot.body->SetCharacterVsCharacterCollision(&m_opponents);
    slot.signature = signatureOf(desc);
    slot.userData = desc.userData;
    slot.layer = desc.layer;
    slot.mask = desc.mask;
    slot.radius = desc.radius;
    slot.height = desc.height;
    return makeHandle(index, slot.generation);
}

void CPhysicsSystem::createCharacters(std::span<const CharacterDesc_t> descs, std::span<CharacterHandle_t> out) {
    for (std::size_t i = 0; i < std::min(descs.size(), out.size()); ++i) {
        out[i] = createOne(descs[i]);
    }
}

void CPhysicsSystem::destroyCharacters(std::span<const CharacterHandle_t> characters) {
    for (const CharacterHandle_t handle : characters) {
        CharacterSlot_t* slot = findCharacter(handle);
        if (slot != nullptr) {
            *slot = {.generation = nextGeneration(slot->generation)};
            m_freeCharacters.push_back(indexOf(handle));
        }
    }
    m_opponents.mCharacters.clear();  // it may still point at one of them
}

// Who the character may bump into: the others whose layers match, in slot order.
void CPhysicsSystem::gatherOpponents(const CharacterSlot_t& slot) {
    m_opponents.mCharacters.clear();
    if (!m_characterCollisions) {
        return;
    }
    for (const CharacterSlot_t& other : m_characters) {
        if (&other != &slot && other.body != nullptr && (slot.layer & other.mask) != 0 && (other.layer & slot.mask) != 0) {
            m_opponents.Add(other.body.GetPtr());
        }
    }
}

CharacterResult_t CPhysicsSystem::moveOne(const CharacterMove_t& move, float dt) {
    CharacterSlot_t* slot = findCharacter(move.character);
    if (slot == nullptr) {
        return {};
    }
    JPH::CharacterVirtual& character = *slot->body;
    if (dt > 0.0f && std::isfinite(dt) && isFinite(move.velocity)) {
        gatherOpponents(*slot);
        character.SetLinearVelocity(toJolt(move.velocity));
        // This gravity only presses on the body it stands on; its own fall is in the velocity.
        character.Update(dt, m_system.GetGravity(), {}, CCharacterLayerFilter(m_rules, slot->layer, slot->mask, false), {}, {}, m_temp);
        slot->velocity = clipVelocity(character, move.velocity);
    }
    CharacterResult_t result{.position = toGlm(character.GetPosition()), .velocity = slot->velocity};
    if (character.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround) {
        result.onGround = true;
        result.groundNormal = toGlm(character.GetGroundNormal());
        result.groundBody = handleOf(character.GetGroundBodyID());
    }
    return result;
}

void CPhysicsSystem::moveCharacters(std::span<const CharacterMove_t> moves, float dt, std::span<CharacterResult_t> out) {
    for (std::size_t i = 0; i < std::min(moves.size(), out.size()); ++i) {
        out[i] = moveOne(moves[i], dt);
    }
}

void CPhysicsSystem::readCharacters(std::span<const CharacterHandle_t> characters, std::span<CharacterState_t> out) const {
    for (std::size_t i = 0; i < std::min(characters.size(), out.size()); ++i) {
        const CharacterSlot_t* slot = findCharacter(characters[i]);
        out[i] = slot != nullptr ? CharacterState_t{characters[i], toGlm(slot->body->GetPosition()), slot->velocity} : CharacterState_t{};
    }
}

void CPhysicsSystem::writeCharacters(std::span<const CharacterState_t> states) {
    for (const CharacterState_t& state : states) {
        CharacterSlot_t* slot = findCharacter(state.character);
        if (slot != nullptr && isFinite(state.position) && isFinite(state.velocity)) {
            slot->body->SetPosition(toJolt(state.position));
            slot->body->SetLinearVelocity(toJolt(state.velocity));
            slot->velocity = state.velocity;
        }
    }
}

bool CPhysicsSystem::setCapsule(CharacterSlot_t& slot, float radius, float height, float maxPenetration) {
    const JPH::RefConst<JPH::Shape> capsule = makeCapsule(radius, height);
    if (!slot.body->SetShape(capsule, maxPenetration, {}, CCharacterLayerFilter(m_rules, slot.layer, slot.mask, false), {}, {}, m_temp)) {
        return false;
    }
    slot.radius = radius;
    slot.height = height;
    return true;
}

bool CPhysicsSystem::resizeOne(const CharacterSize_t& size) {
    CharacterSlot_t* slot = findCharacter(size.character);
    if (slot == nullptr || !isCapsule(size.radius, size.height)) {
        return false;
    }
    if (size.radius <= slot->radius && size.height <= slot->height) {
        return setCapsule(*slot, size.radius, size.height, FLT_MAX);  // smaller always fits: no check
    }
    gatherOpponents(*slot);
    return setCapsule(*slot, size.radius, size.height, kResizePenetration);
}

void CPhysicsSystem::resizeCharacters(std::span<const CharacterSize_t> sizes, std::span<bool> accepted) {
    for (std::size_t i = 0; i < std::min(sizes.size(), accepted.size()); ++i) {
        accepted[i] = resizeOne(sizes[i]);
    }
}

uint64_t CPhysicsSystem::characterUserData(CharacterHandle_t handle) const {
    const CharacterSlot_t* slot = findCharacter(handle);
    return slot != nullptr ? slot->userData : 0;
}

// Characters have no body, so Jolt's contacts never see them: look which sensors each one stands in, compare with
// the last step.
void CPhysicsSystem::collectCharacterSensors() {
    m_characterTouchesNow.clear();
    for (const CharacterSlot_t& slot : m_characters) {
        if (m_sensorCount == 0 || slot.body == nullptr) {
            continue;
        }
        overlap(*slot.body->GetShape(), slot.body->GetCenterOfMassTransform(),
                CCharacterLayerFilter(m_rules, slot.layer, slot.mask, true), m_overlaps);
        for (const BodyHandle_t sensor : m_overlaps) {
            m_characterTouchesNow.push_back({sensor, handleOf(slot)});
        }
    }
    std::ranges::sort(m_characterTouchesNow);
    for (const CharacterTouch_t& touch : m_characterTouchesNow) {
        if (!std::ranges::binary_search(m_characterTouches, touch)) {
            m_events.sensorBegins.push_back({.sensor = touch.sensor, .character = touch.character});
        }
    }
    for (const CharacterTouch_t& touch : m_characterTouches) {
        if (!std::ranges::binary_search(m_characterTouchesNow, touch)) {
            m_events.sensorEnds.push_back({.sensor = touch.sensor, .character = touch.character});
        }
    }
    std::swap(m_characterTouches, m_characterTouchesNow);
}

}  // namespace zigzag
