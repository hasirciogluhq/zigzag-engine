#include "engine/replication/replication_system.hpp"

#include "engine/interface/i_vars.hpp"

#include <algorithm>

namespace zigzag {

// --- shared ---

bool validComponent(const ComponentDesc_t& desc) {
    if (desc.size == 0 || desc.sendInterval == 0) {
        return false;
    }
    return std::ranges::all_of(desc.fields, [&desc](const FieldDesc_t& field) {
        const std::size_t size = field.type == EFieldType::kVec3 ? 12 : field.type == EFieldType::kQuat ? 16 : 4;
        return field.offset + size <= desc.size;
    });
}

void defineReplicationVars(IVars* vars) {
    if (vars == nullptr) {
        return;
    }
    const EVarFlags saved = EVarFlags::kArchive;
    vars->define({.name = "net_delta", .description = "send only what changed since the acknowledged snapshot", .defaultValue = true});
    vars->define({.name = "net_max_packet_bytes", .description = "budget of one snapshot packet", .defaultValue = 1150,
                  .minimum = 64.0f, .maximum = 60000.0f});
    vars->define({.name = "net_snapshot_history", .description = "snapshots kept per side", .defaultValue = 64,
                  .minimum = 4.0f, .maximum = 1024.0f});
    vars->define({.name = "net_interpolate", .description = "blend between snapshots", .defaultValue = true, .flags = saved});
    vars->define({.name = "net_interp_delay", .description = "seconds the picture stays behind the newest snapshot",
                  .defaultValue = 0.1f, .flags = saved, .minimum = 0.0f, .maximum = 1.0f});
    vars->define({.name = "net_extrapolate_max", .description = "seconds a kExtrapolate component keeps moving without news",
                  .defaultValue = 0.25f, .flags = saved, .minimum = 0.0f, .maximum = 2.0f});
    vars->define({.name = "net_predict", .description = "client-side prediction", .defaultValue = true, .flags = saved});
    vars->define({.name = "net_predict_max_inputs", .description = "unconfirmed inputs kept for replay", .defaultValue = 128,
                  .minimum = 1.0f, .maximum = 4096.0f});

    vars->defineProfile("lan", "local network: small delay", {{"net_interp_delay", "0.05"}, {"net_extrapolate_max", "0.1"},
                        {"net_fake_lag_ms", "0"}, {"net_fake_jitter_ms", "0"}, {"net_fake_loss", "0"}});
    vars->defineProfile("wan", "internet: the defaults", {{"net_interp_delay", "0.1"}, {"net_extrapolate_max", "0.25"},
                        {"net_fake_lag_ms", "0"}, {"net_fake_jitter_ms", "0"}, {"net_fake_loss", "0"}});
    vars->defineProfile("bad", "testing: a slow, lossy connection", {{"net_interp_delay", "0.2"}, {"net_extrapolate_max", "0.5"},
                        {"net_fake_lag_ms", "150"}, {"net_fake_jitter_ms", "40"}, {"net_fake_loss", "0.05"}});
}

int varInt(const IVars* vars, const char* name, int fallback) {
    return vars != nullptr ? vars->getInt(name) : fallback;
}

float varFloat(const IVars* vars, const char* name, float fallback) {
    return vars != nullptr ? vars->getFloat(name) : fallback;
}

bool varBool(const IVars* vars, const char* name, bool fallback) {
    return vars != nullptr ? vars->getBool(name) : fallback;
}

// --- server ---

CReplicationServer::CReplicationServer(const ReplicationDesc_t& desc) : m_desc(desc) {
    defineReplicationVars(desc.vars);
}

bool CReplicationServer::defineComponent(const ComponentDesc_t& desc) {
    return validComponent(desc) && m_components.emplace(desc.id, desc).second;
}

void CReplicationServer::addPeer(uint32_t peer) {
    m_peers.try_emplace(peer);
}

void CReplicationServer::removePeer(uint32_t peer) {
    m_peers.erase(peer);
}

void CReplicationServer::resetPeer(uint32_t peer) {
    if (const auto found = m_peers.find(peer); found != m_peers.end()) {
        found->second.sent.clear();
        found->second.acked.reset();
        found->second.hasClientTime = false;
    }
}

bool CReplicationServer::set(NetEntity_t entity, ComponentId_t component, std::span<const uint8_t> data) {
    const auto desc = m_components.find(component);
    if (desc == m_components.end() || data.size() != desc->second.size) {
        return false;
    }
    m_world[recordKey(entity, component)].assign(data.begin(), data.end());
    return true;
}

void CReplicationServer::remove(NetEntity_t entity, ComponentId_t component) {
    m_world.erase(recordKey(entity, component));
}

void CReplicationServer::removeEntity(NetEntity_t entity) {
    m_world.erase(m_world.lower_bound(recordKey(entity, 0)), m_world.upper_bound(recordKey(entity, 0xFFFF)));
}

void CReplicationServer::setEntityVisible(uint32_t peer, NetEntity_t entity, bool visible) {
    const auto found = m_peers.find(peer);
    if (found == m_peers.end()) {
        return;
    }
    if (visible) {
        found->second.hidden.erase(entity);
    } else {
        found->second.hidden.insert(entity);
    }
}

std::vector<uint8_t> CReplicationServer::buildPacket(uint32_t peerId, uint32_t tick) {
    const auto found = m_peers.find(peerId);
    if (found == m_peers.end()) {
        return {};
    }
    Peer_t& peer = found->second;
    m_tick = tick;

    // The baseline is the newest snapshot the client told us it has. `view` starts as that and becomes what the
    // client will hold after this packet; it is remembered so it can be a baseline later.
    const bool delta = varBool(m_desc.vars, "net_delta", true);
    const auto baseline = delta && peer.acked ? peer.sent.find(*peer.acked) : peer.sent.end();
    const bool hasBaseline = baseline != peer.sent.end();
    Records_t view = hasBaseline ? baseline->second : Records_t{};

    const auto visible = [&](RecordKey_t key) { return !peer.hidden.contains(entityOf(key)); };

    std::vector<RecordKey_t> removed;
    for (const auto& [key, data] : view) {
        if (!m_world.contains(key) || !visible(key)) {
            removed.push_back(key);
        }
    }
    for (const RecordKey_t key : removed) {
        view.erase(key);
    }

    // What changed for this client, most important first.
    struct Change_t {
        RecordKey_t key = 0;
        const std::vector<uint8_t>* data = nullptr;
        uint8_t priority = 0;
    };
    std::vector<Change_t> changes;
    for (const auto& [key, data] : m_world) {
        if (!visible(key)) {
            continue;
        }
        const ComponentDesc_t& desc = m_components.at(componentOf(key));
        const auto known = view.find(key);
        if (known != view.end() && (known->second == data || tick % desc.sendInterval != 0)) {
            continue;  // the client has it, or it is not this component's turn (a new record never waits)
        }
        changes.push_back({.key = key, .data = &data, .priority = desc.priority});
    }
    std::ranges::stable_sort(changes, std::greater{}, &Change_t::priority);

    const auto budget = static_cast<std::size_t>(varInt(m_desc.vars, "net_max_packet_bytes", 1150));
    std::size_t used = kSnapshotHeaderSize + removed.size() * kRecordHeaderSize;
    std::vector<uint8_t> body;
    uint16_t written = 0;
    uint32_t deferred = 0;
    for (const Change_t& change : changes) {
        const std::size_t cost = kRecordHeaderSize + change.data->size();
        if (used + cost > budget || written == 0xFFFF) {
            ++deferred;
            continue;
        }
        used += cost;
        ++written;
        put<uint32_t>(body, entityOf(change.key));
        put<uint16_t>(body, componentOf(change.key));
        body.insert(body.end(), change.data->begin(), change.data->end());
        view[change.key] = *change.data;
    }

    std::vector<uint8_t> packet;
    packet.reserve(used);
    put<uint8_t>(packet, kSnapshotPacket);
    put<uint32_t>(packet, tick);
    put<uint8_t>(packet, (hasBaseline ? kFlagBaseline : 0) | (peer.hasClientTime ? kFlagEcho : 0));
    put<uint32_t>(packet, hasBaseline ? *peer.acked : 0);
    put<uint32_t>(packet, peer.clientMs);
    // The ack was read during the tick after clientMsTick, so whole ticks beyond that one are time it sat here.
    const uint32_t held = tick > peer.clientMsTick + 1 ? tick - peer.clientMsTick - 1 : 0;
    put<uint16_t>(packet, std::min<uint32_t>(held, 0xFFFF));
    put<uint16_t>(packet, written);
    put<uint16_t>(packet, removed.size());
    packet.insert(packet.end(), body.begin(), body.end());
    for (const RecordKey_t key : removed) {
        put<uint32_t>(packet, entityOf(key));
        put<uint16_t>(packet, componentOf(key));
    }

    peer.stats = {.tick = tick, .bytes = static_cast<uint32_t>(packet.size()), .records = written,
                  .removed = static_cast<uint32_t>(removed.size()), .deferred = deferred, .full = !hasBaseline};

    peer.sent[tick] = std::move(view);
    const auto history = static_cast<std::size_t>(varInt(m_desc.vars, "net_snapshot_history", 64));
    while (peer.sent.size() > history) {
        peer.sent.erase(peer.sent.begin());  // if the acknowledged one goes, the next packet is a full one
    }
    return packet;
}

bool CReplicationServer::receive(uint32_t peerId, std::span<const uint8_t> packet) {
    CReader reader{packet};
    const auto kind = reader.take<uint8_t>();
    const auto flags = reader.take<uint8_t>();
    const auto tick = reader.take<uint32_t>();
    const auto clientMs = reader.take<uint32_t>();
    const auto found = m_peers.find(peerId);
    if (!reader.ok() || kind != kAckPacket || found == m_peers.end()) {
        return false;
    }
    Peer_t& peer = found->second;
    peer.hasClientTime = true;
    peer.clientMs = clientMs;
    peer.clientMsTick = m_tick;

    // Acknowledgements can arrive out of order: only move forward, and only to something we still remember.
    if ((flags & kFlagHasTick) == 0) {
        peer.acked.reset();  // the client has nothing (it started over): the next packet must be a full one
    } else if ((!peer.acked || tick > *peer.acked) && peer.sent.contains(tick)) {
        peer.acked = tick;
        peer.sent.erase(peer.sent.begin(), peer.sent.find(tick));  // older ones will never be a baseline again
    }
    return true;
}

ReplicationStats_t CReplicationServer::stats(uint32_t peer) const {
    const auto found = m_peers.find(peer);
    return found != m_peers.end() ? found->second.stats : ReplicationStats_t{};
}

}  // namespace zigzag
