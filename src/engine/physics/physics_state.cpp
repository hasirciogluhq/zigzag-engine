// CPhysicsSystem: saveState / restoreState.
// Bytes: magic, checksum of the rest, then: which bodies and characters exist, touches, character slots, Jolt's world,
// Jolt's characters.
#include "engine/physics/physics_system.hpp"

#include <Jolt/Core/HashCombine.h>

#include <algorithm>
#include <cfloat>
#include <cstring>
#include <tuple>

namespace zigzag {

// Jolt's recorder over a byte vector (writing) or a span (reading). Reading past the end fails and gives zeros.
class CStateStream final : public JPH::StateRecorder {
public:
    explicit CStateStream(std::vector<std::byte>& out) : m_out(&out) {}
    explicit CStateStream(std::span<const std::byte> in) : m_in(in) {}

    void WriteBytes(const void* data, size_t size) override {
        const auto* bytes = static_cast<const std::byte*>(data);
        m_out->insert(m_out->end(), bytes, bytes + size);
    }

    void ReadBytes(void* data, size_t size) override {
        if (size > m_in.size()) {
            m_failed = true;
            m_in = {};
            std::memset(data, 0, size);
            return;
        }
        std::memcpy(data, m_in.data(), size);
        m_in = m_in.subspan(size);
    }

    [[nodiscard]] bool IsEOF() const override { return m_in.empty(); }
    [[nodiscard]] bool IsFailed() const override { return m_failed; }

    template <typename T>
    [[nodiscard]] T next() {
        T value{};
        Read(value);
        return value;
    }

private:
    std::vector<std::byte>* m_out = nullptr;
    std::span<const std::byte> m_in;
    bool m_failed = false;
};

namespace {

constexpr uint32_t kMagic = 0x5359485A;  // "ZHYS"
constexpr std::size_t kHeaderSize = sizeof(uint32_t) + sizeof(uint64_t);

uint64_t checksum(std::span<const std::byte> bytes) {
    return JPH::HashBytes(bytes.data(), static_cast<JPH::uint>(bytes.size()));
}

bool isUndamaged(std::span<const std::byte> state) {
    if (state.size() < kHeaderSize) {
        return false;
    }
    CStateStream header(state.first(kHeaderSize));
    const auto magic = header.next<uint32_t>();
    const auto sum = header.next<uint64_t>();
    return magic == kMagic && sum == checksum(state.subspan(kHeaderSize));
}

// The live slots as (handle, signature), closed by a 0 handle.
template <typename Slots>
void writeContents(CStateStream& out, const Slots& slots) {
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (slots[i].body != nullptr) {
            out.Write(makeHandle(static_cast<uint32_t>(i), slots[i].generation));
            out.Write(slots[i].signature);
        }
    }
    out.Write(uint64_t{0});
}

template <typename Slots>
bool matchesContents(CStateStream& in, const Slots& slots) {
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (slots[i].body == nullptr) {
            continue;
        }
        const auto handle = in.next<uint64_t>();
        const auto signature = in.next<uint64_t>();
        if (handle != makeHandle(static_cast<uint32_t>(i), slots[i].generation) || signature != slots[i].signature) {
            return false;
        }
    }
    return in.next<uint64_t>() == 0 && !in.IsFailed();
}

}  // namespace

void CPhysicsSystem::saveState(std::vector<std::byte>& out) const {
    out.clear();
    CStateStream stream(out);
    stream.Write(kMagic);
    stream.Write(uint64_t{0});  // the checksum, filled in below
    writeContents(stream, m_bodies);
    writeContents(stream, m_characters);

    stream.Write(static_cast<uint32_t>(m_touches.size()));
    for (const Touch_t& touch : m_touches) {
        stream.Write(touch.a);
        stream.Write(touch.b);
        stream.Write(touch.dormant);
    }
    stream.Write(static_cast<uint32_t>(m_characterTouches.size()));
    for (const CharacterTouch_t& touch : m_characterTouches) {
        stream.Write(touch.sensor);
        stream.Write(touch.character);
    }
    for (const CharacterSlot_t& slot : m_characters) {
        if (slot.body != nullptr) {
            stream.Write(slot.radius);
            stream.Write(slot.height);
            stream.Write(slot.velocity);
        }
    }
    m_system.SaveState(stream);
    for (const CharacterSlot_t& slot : m_characters) {
        if (slot.body != nullptr) {
            slot.body->SaveState(stream);
        }
    }
    const uint64_t sum = checksum(std::span(out).subspan(kHeaderSize));
    std::memcpy(out.data() + sizeof(uint32_t), &sum, sizeof(sum));
}

bool CPhysicsSystem::sameContents(CStateStream& in) const {
    return matchesContents(in, m_bodies) && matchesContents(in, m_characters);
}

// Handles are looked up one by one, so a wrong count or handle stops here.
bool CPhysicsSystem::readTouches(CStateStream& in) {
    m_touches.clear();
    m_characterTouches.clear();
    const auto touches = in.next<uint32_t>();
    for (uint32_t i = 0; i < touches; ++i) {
        const auto a = in.next<BodyHandle_t>();
        const auto b = in.next<BodyHandle_t>();
        const bool dormant = in.next<uint8_t>() != 0;
        if (findBody(a) == nullptr || findBody(b) == nullptr) {
            return false;
        }
        m_touches.push_back({a, b, dormant});
    }
    const auto characterTouches = in.next<uint32_t>();
    for (uint32_t i = 0; i < characterTouches; ++i) {
        const auto sensor = in.next<BodyHandle_t>();
        const auto character = in.next<CharacterHandle_t>();
        if (in.IsFailed()) {  // the handles themselves may be stale: their end event is still to come
            return false;
        }
        m_characterTouches.push_back({sensor, character});
    }
    return !in.IsFailed();
}

bool CPhysicsSystem::readCharacterSlots(CStateStream& in) {
    for (CharacterSlot_t& slot : m_characters) {
        if (slot.body == nullptr) {
            continue;
        }
        const auto radius = in.next<float>();
        const auto height = in.next<float>();
        slot.velocity = in.next<glm::vec3>();
        if (in.IsFailed() || !(radius > 0.0f) || !(height >= 2.0f * radius)) {
            return false;
        }
        if ((radius != slot.radius || height != slot.height) && !setCapsule(slot, radius, height, FLT_MAX)) {
            return false;
        }
    }
    return true;
}

bool CPhysicsSystem::applyState(std::span<const std::byte> payload) {
    CStateStream in(payload);
    if (!sameContents(in) || !readTouches(in) || !readCharacterSlots(in) || !m_system.RestoreState(in)) {
        return false;
    }
    for (const CharacterSlot_t& slot : m_characters) {
        if (slot.body != nullptr) {
            slot.body->RestoreState(in);
        }
    }
    return !in.IsFailed() && in.IsEOF();
}

bool CPhysicsSystem::restoreState(std::span<const std::byte> state) {
    if (!isUndamaged(state)) {
        return false;
    }
    const std::span<const std::byte> payload = state.subspan(kHeaderSize);
    CStateStream contents(payload);
    if (!sameContents(contents)) {
        return false;
    }
    saveState(m_backup);
    if (!applyState(payload)) {
        // Only forged bytes get this far and fail.
        std::ignore = applyState(std::span<const std::byte>(m_backup).subspan(kHeaderSize));
        return false;
    }
    m_events = {};
    m_fellAsleep.clear();
    return true;
}

}  // namespace zigzag
