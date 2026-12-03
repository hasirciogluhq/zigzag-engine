#pragma once

#include "engine/interface/i_replication.hpp"
#include "engine/interface/wire.hpp"

#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>

namespace zigzag {

// --- shared by the server and the client side ---

// (entity, component) packed so that a std::map keeps an entity's records together.
using RecordKey_t = uint64_t;
[[nodiscard]] constexpr RecordKey_t recordKey(NetEntity_t entity, ComponentId_t component) {
    return (static_cast<RecordKey_t>(entity) << 16) | component;
}
[[nodiscard]] constexpr NetEntity_t entityOf(RecordKey_t key) {
    return static_cast<NetEntity_t>(key >> 16);
}
[[nodiscard]] constexpr ComponentId_t componentOf(RecordKey_t key) {
    return static_cast<ComponentId_t>(key & 0xFFFF);
}
using Records_t = std::map<RecordKey_t, std::vector<uint8_t>>;
using Components_t = std::unordered_map<ComponentId_t, ComponentDesc_t>;

// Wire (little-endian):
//  snapshot: [u8 1][u32 tick][u8 flags][u32 baseline tick][u32 echoed client ms][u16 ticks the echo was held]
//            [u16 changed][u16 removed] then changed x {[u32 entity][u16 component][bytes]}, removed x {[u32][u16]}
//  ack:      [u8 2][u8 flags][u32 newest tick received][u32 client ms]
inline constexpr uint8_t kSnapshotPacket = 1;
inline constexpr uint8_t kAckPacket = 2;
inline constexpr uint8_t kFlagBaseline = 1;  // snapshot: built on `baseline tick`
inline constexpr uint8_t kFlagEcho = 2;      // snapshot: carries an echoed client time
inline constexpr uint8_t kFlagHasTick = 1;   // ack: at least one snapshot arrived
inline constexpr std::size_t kSnapshotHeaderSize = 20;
inline constexpr std::size_t kRecordHeaderSize = 6;

using wire::CReader;
using wire::put;

[[nodiscard]] bool validComponent(const ComponentDesc_t& desc);
void defineReplicationVars(IVars* vars);
// The variable's value, or the fallback when no IVars was given.
[[nodiscard]] int varInt(const IVars* vars, const char* name, int fallback);
[[nodiscard]] float varFloat(const IVars* vars, const char* name, float fallback);
[[nodiscard]] bool varBool(const IVars* vars, const char* name, bool fallback);

// --- server ---

class CReplicationServer final : public IReplicationServer {
public:
    explicit CReplicationServer(const ReplicationDesc_t& desc);

    bool defineComponent(const ComponentDesc_t& desc) override;
    void addPeer(uint32_t peer) override;
    void removePeer(uint32_t peer) override;
    void resetPeer(uint32_t peer) override;
    bool set(NetEntity_t entity, ComponentId_t component, std::span<const uint8_t> data) override;
    void remove(NetEntity_t entity, ComponentId_t component) override;
    void removeEntity(NetEntity_t entity) override;
    void setEntityVisible(uint32_t peer, NetEntity_t entity, bool visible) override;
    [[nodiscard]] std::vector<uint8_t> buildPacket(uint32_t peer, uint32_t tick) override;
    bool receive(uint32_t peer, std::span<const uint8_t> packet) override;
    [[nodiscard]] ReplicationStats_t stats(uint32_t peer) const override;

private:
    struct Peer_t {
        std::map<uint32_t, Records_t> sent;  // tick -> what the client holds once it has applied that packet
        std::optional<uint32_t> acked;
        std::set<NetEntity_t> hidden;
        bool hasClientTime = false;
        uint32_t clientMs = 0;      // newest client clock value received...
        uint32_t clientMsTick = 0;  // ...and the tick it arrived in
        ReplicationStats_t stats;
    };

    ReplicationDesc_t m_desc;
    Components_t m_components;
    Records_t m_world;
    std::unordered_map<uint32_t, Peer_t> m_peers;
    uint32_t m_tick = 0;
};

// --- client ---

class CReplicationClient final : public IReplicationClient {
public:
    explicit CReplicationClient(const ReplicationDesc_t& desc);

    bool defineComponent(const ComponentDesc_t& desc) override;
    bool receive(std::span<const uint8_t> packet, double localTime) override;
    [[nodiscard]] std::vector<uint8_t> buildAck(double localTime) override;
    void sample(double localTime, std::vector<ReplicatedRecord_t>& out) const override;
    [[nodiscard]] bool hasSnapshot() const override { return !m_snapshots.empty(); }
    [[nodiscard]] uint32_t latestTick() const override { return m_snapshots.empty() ? 0 : m_snapshots.back().tick; }
    [[nodiscard]] double serverTime(double localTime) const override;
    [[nodiscard]] float rttSeconds() const override { return m_rtt; }
    void reset() override;

private:
    struct Snapshot_t {
        uint32_t tick = 0;
        Records_t records;
    };

    [[nodiscard]] double timeOf(const Snapshot_t& snapshot) const { return snapshot.tick * static_cast<double>(m_desc.tickSeconds); }
    // server clock - local clock, measured on the packets that travelled fastest.
    [[nodiscard]] double clockOffset() const;
    void blend(const Snapshot_t& from, const Snapshot_t& to, float alpha, bool beyond, std::vector<ReplicatedRecord_t>& out) const;

    ReplicationDesc_t m_desc;
    Components_t m_components;
    std::deque<Snapshot_t> m_snapshots;  // oldest first
    std::deque<double> m_offsets;        // recent (snapshot time - arrival time) samples
    float m_rtt = 0.0f;
    bool m_hasRtt = false;
};

// --- prediction ---

class CPrediction final : public IPrediction {
public:
    explicit CPrediction(IVars* vars);

    void reset(std::span<const uint8_t> state) override;
    void setStep(PredictStepFn step, void* user) override;
    void setEqual(PredictEqualFn equal, void* user) override;
    uint32_t predict(std::span<const uint8_t> input) override;
    PredictionResult_t reconcile(uint32_t sequence, std::span<const uint8_t> serverState) override;
    [[nodiscard]] std::span<const uint8_t> state() const override { return m_state; }
    [[nodiscard]] uint32_t pendingInputs() const override { return static_cast<uint32_t>(m_pending.size()); }

private:
    struct Input_t {
        uint32_t sequence = 0;
        std::vector<uint8_t> input;
        std::vector<uint8_t> stateAfter;  // what we predicted the state to be after this input
    };

    IVars* m_vars = nullptr;
    std::vector<uint8_t> m_state;
    std::deque<Input_t> m_pending;  // inputs the server has not confirmed yet, oldest first
    uint32_t m_sequence = 0;
    uint32_t m_confirmed = 0;  // newest sequence the server has answered for
    PredictStepFn m_step = nullptr;
    void* m_stepUser = nullptr;
    PredictEqualFn m_equal = nullptr;
    void* m_equalUser = nullptr;
};

// --- factory: ReplicationFactory001 ---

class CReplicationFactory final : public IReplicationFactory {
public:
    [[nodiscard]] IReplicationServer* createServer(const ReplicationDesc_t& desc) override;
    [[nodiscard]] IReplicationClient* createClient(const ReplicationDesc_t& desc) override;
    [[nodiscard]] IPrediction* createPrediction(IVars* vars) override;

private:
    std::vector<std::unique_ptr<CReplicationServer>> m_servers;
    std::vector<std::unique_ptr<CReplicationClient>> m_clients;
    std::vector<std::unique_ptr<CPrediction>> m_predictions;
};

}  // namespace zigzag
