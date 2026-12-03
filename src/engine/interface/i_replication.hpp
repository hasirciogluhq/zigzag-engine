#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace zigzag {

class IVars;

// replication.dll interface: keeps a server's state and every client's picture of it in step.
//
// The engine does not know what the state means. State is a set of RECORDS: (entity, component) -> a fixed number
// of bytes the user wrote (a plain struct). The user describes each component once (ComponentDesc_t): its size, how
// often it is sent, how important it is and which bytes can be blended between two snapshots.
//
// No sockets here: the server makes packets, the client reads them and makes acknowledgements; how the bytes travel
// is the caller's business (IEngineToServer / IEngineToClient do it over network.dll, unreliable).
//
// Variables (defined on the IVars given in ReplicationDesc_t; without one the defaults are used):
//   net_delta 1                 send only what changed since the snapshot the client acknowledged
//   net_max_packet_bytes 1150   budget of one snapshot packet (fits an unreliable packet); what does not fit waits,
//                               higher priority first
//   net_snapshot_history 64     snapshots kept per side (delta baselines, interpolation)
//   net_interpolate 1           client: blend between snapshots (0 = always show the newest)
//   net_interp_delay 0.1        client: how far behind the newest snapshot the picture is, seconds
//   net_extrapolate_max 0.25    client: how long kExtrapolate components keep moving without news, seconds
//   net_predict 1               prediction: 0 = show only what the server confirmed
//   net_predict_max_inputs 128  prediction: unconfirmed inputs kept
// Profiles: lan, wan, bad (also sets network.dll's net_fake_* variables).

using NetEntity_t = uint32_t;
using ComponentId_t = uint16_t;

enum class EInterpolation : uint8_t {
    kSnap,         // no blending: the older snapshot's value until the newer one is reached
    kLinear,       // blend the fields between two snapshots
    kExtrapolate,  // kLinear, and keep going along the last change when snapshots stop arriving
};

// A blendable part of a component. Everything not covered by a field is copied as it is.
enum class EFieldType : uint8_t {
    kFloat,  // 4 bytes
    kVec3,   // 12 bytes
    kQuat,   // 16 bytes: x, y, z, w (glm::quat memory order); blended with slerp
    kAngle,  // 4 bytes, radians: blended the short way around
};
struct FieldDesc_t {
    uint16_t offset = 0;
    EFieldType type = EFieldType::kFloat;
};

// Per-component policy. Server and client must define the same components.
struct ComponentDesc_t {
    ComponentId_t id = 0;
    std::string name;
    uint16_t size = 0;                // bytes of one record
    std::vector<FieldDesc_t> fields;  // what kLinear / kExtrapolate blend
    uint16_t sendInterval = 1;        // in ticks: 1 = every tick, 4 = every fourth (a new record is sent at once)
    uint8_t priority = 0;             // when the packet is full: higher first
    EInterpolation interpolation = EInterpolation::kLinear;
};

struct ReplicationDesc_t {
    float tickSeconds = 1.0f / 64.0f;
    IVars* vars = nullptr;  // optional
};

struct ReplicationStats_t {
    uint32_t tick = 0;      // of the last packet made for this peer
    uint32_t bytes = 0;
    uint32_t records = 0;   // records written
    uint32_t removed = 0;   // removals written
    uint32_t deferred = 0;  // changed records that did not fit
    bool full = false;      // no baseline: everything was sent
};

struct ReplicatedRecord_t {
    NetEntity_t entity = 0;
    ComponentId_t component = 0;
    std::vector<uint8_t> data;
};

class IReplicationServer {
public:
    virtual ~IReplicationServer() = default;

    // false: bad description (size 0, a field outside the record) or the id is taken.
    virtual bool defineComponent(const ComponentDesc_t& desc) = 0;

    virtual void addPeer(uint32_t peer) = 0;
    virtual void removePeer(uint32_t peer) = 0;
    // The peer lost what it had (it reconnected): the next packet is a full one. Its visibility settings stay.
    virtual void resetPeer(uint32_t peer) = 0;

    // The state. Call set() whenever a value changes (or every tick: unchanged bytes cost nothing on the wire).
    // false: unknown component or wrong size.
    virtual bool set(NetEntity_t entity, ComponentId_t component, std::span<const uint8_t> data) = 0;
    virtual void remove(NetEntity_t entity, ComponentId_t component) = 0;
    virtual void removeEntity(NetEntity_t entity) = 0;
    // A hidden entity does not exist for that peer (relevance, fog of war, team-only data). Default: visible.
    virtual void setEntityVisible(uint32_t peer, NetEntity_t entity, bool visible) = 0;

    // Once per tick, after the state was updated: the snapshot packet for one peer (empty: unknown peer).
    [[nodiscard]] virtual std::vector<uint8_t> buildPacket(uint32_t peer, uint32_t tick) = 0;
    // An acknowledgement made by IReplicationClient::buildAck. false: malformed.
    virtual bool receive(uint32_t peer, std::span<const uint8_t> packet) = 0;

    [[nodiscard]] virtual ReplicationStats_t stats(uint32_t peer) const = 0;
};

class IReplicationClient {
public:
    virtual ~IReplicationClient() = default;

    virtual bool defineComponent(const ComponentDesc_t& desc) = 0;

    // localTime: the client's own clock in seconds (any origin, must only go forward).
    // false: the packet was not used (older than what we have, built on a snapshot we do not have, malformed).
    virtual bool receive(std::span<const uint8_t> packet, double localTime) = 0;
    // Tells the server what arrived, so it can send less. Send it after receive(), or every frame.
    [[nodiscard]] virtual std::vector<uint8_t> buildAck(double localTime) = 0;

    // The state to draw at this moment: net_interp_delay behind the newest snapshot, blended per component policy.
    virtual void sample(double localTime, std::vector<ReplicatedRecord_t>& out) const = 0;

    [[nodiscard]] virtual bool hasSnapshot() const = 0;
    [[nodiscard]] virtual uint32_t latestTick() const = 0;
    // Best guess of the server's clock (its tick * tickSeconds) right now.
    [[nodiscard]] virtual double serverTime(double localTime) const = 0;
    // Round trip time, smoothed; 0 until measured.
    [[nodiscard]] virtual float rttSeconds() const = 0;
    virtual void reset() = 0;
};

// Client-side prediction of something the client controls (its own character).
// The user owns the meaning: `state` and `input` are its own structs as bytes, `step` is its own simulation, the
// same one the server runs. The engine keeps the unconfirmed inputs and replays them when the server disagrees.
using PredictStepFn = void (*)(std::span<uint8_t> state, std::span<const uint8_t> input, void* user);
// Optional: "close enough" comparison (floats drift). Default: byte-for-byte.
using PredictEqualFn = bool (*)(std::span<const uint8_t> predicted, std::span<const uint8_t> server, void* user);

struct PredictionResult_t {
    bool corrected = false;  // the server disagreed: state was reset and the inputs replayed
    uint32_t replayed = 0;
};

class IPrediction {
public:
    virtual ~IPrediction() = default;

    virtual void reset(std::span<const uint8_t> state) = 0;
    virtual void setStep(PredictStepFn step, void* user) = 0;
    virtual void setEqual(PredictEqualFn equal, void* user) = 0;

    // Applies an input now and remembers it. Returns its sequence number (1, 2, 3...): send it to the server with
    // the input, and have the server say which sequence its state includes.
    virtual uint32_t predict(std::span<const uint8_t> input) = 0;
    // The server's state after it applied input `sequence`.
    virtual PredictionResult_t reconcile(uint32_t sequence, std::span<const uint8_t> serverState) = 0;

    [[nodiscard]] virtual std::span<const uint8_t> state() const = 0;
    [[nodiscard]] virtual uint32_t pendingInputs() const = 0;
};

// One instance per user; the factory owns them until the module exits.
class IReplicationFactory {
public:
    virtual ~IReplicationFactory() = default;
    [[nodiscard]] virtual IReplicationServer* createServer(const ReplicationDesc_t& desc) = 0;
    [[nodiscard]] virtual IReplicationClient* createClient(const ReplicationDesc_t& desc) = 0;
    [[nodiscard]] virtual IPrediction* createPrediction(IVars* vars) = 0;
};

inline constexpr char kReplicationFactoryInterface[] = "ReplicationFactory001";

}  // namespace zigzag
