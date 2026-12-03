#include "engine/replication/replication_system.hpp"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace zigzag {
namespace {

constexpr std::size_t kClockSamples = 32;
constexpr float kRttSmoothing = 0.1f;

uint32_t toMs(double seconds) {
    return static_cast<uint32_t>(static_cast<uint64_t>(seconds * 1000.0));
}

template <typename T>
T load(const std::vector<uint8_t>& bytes, std::size_t offset) {
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

template <typename T>
void store(std::vector<uint8_t>& bytes, std::size_t offset, const T& value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(T));
}

// Writes the blend of from/to into `out` for every field. alpha > 1 continues past `to`.
void blendFields(const ComponentDesc_t& desc, const std::vector<uint8_t>& from, const std::vector<uint8_t>& to, float alpha,
                 std::vector<uint8_t>& out) {
    for (const FieldDesc_t& field : desc.fields) {
        switch (field.type) {
            case EFieldType::kFloat: {
                const auto a = load<float>(from, field.offset);
                store(out, field.offset, a + (load<float>(to, field.offset) - a) * alpha);
                break;
            }
            case EFieldType::kVec3: {
                const auto a = load<glm::vec3>(from, field.offset);
                store(out, field.offset, a + (load<glm::vec3>(to, field.offset) - a) * alpha);
                break;
            }
            case EFieldType::kAngle: {
                const auto a = load<float>(from, field.offset);
                const float turn = std::remainder(load<float>(to, field.offset) - a, 2.0f * std::numbers::pi_v<float>);
                store(out, field.offset, a + turn * alpha);
                break;
            }
            case EFieldType::kQuat: {
                const auto a = load<glm::quat>(from, field.offset);
                const auto b = load<glm::quat>(to, field.offset);
                store(out, field.offset, glm::normalize(glm::slerp(a, b, alpha)));
                break;
            }
        }
    }
}

void emit(const Records_t& records, std::vector<ReplicatedRecord_t>& out) {
    for (const auto& [key, data] : records) {
        out.push_back({.entity = entityOf(key), .component = componentOf(key), .data = data});
    }
}

}  // namespace

CReplicationClient::CReplicationClient(const ReplicationDesc_t& desc) : m_desc(desc) {
    defineReplicationVars(desc.vars);
}

bool CReplicationClient::defineComponent(const ComponentDesc_t& desc) {
    return validComponent(desc) && m_components.emplace(desc.id, desc).second;
}

void CReplicationClient::reset() {
    m_snapshots.clear();
    m_offsets.clear();
    m_rtt = 0.0f;
    m_hasRtt = false;
}

bool CReplicationClient::receive(std::span<const uint8_t> packet, double localTime) {
    CReader reader{packet};
    const auto kind = reader.take<uint8_t>();
    const auto tick = reader.take<uint32_t>();
    const auto flags = reader.take<uint8_t>();
    const auto baselineTick = reader.take<uint32_t>();
    const auto echoMs = reader.take<uint32_t>();
    const auto heldTicks = reader.take<uint16_t>();
    const auto changed = reader.take<uint16_t>();
    const auto removed = reader.take<uint16_t>();
    if (!reader.ok() || kind != kSnapshotPacket || (!m_snapshots.empty() && tick <= m_snapshots.back().tick)) {
        return false;  // malformed, or older than what we already have (UDP reorders)
    }

    Snapshot_t snapshot{.tick = tick};
    if ((flags & kFlagBaseline) != 0) {
        const auto baseline = std::ranges::find(m_snapshots, baselineTick, &Snapshot_t::tick);
        if (baseline == m_snapshots.end()) {
            return false;  // we do not have what it was built on; our next ack makes the server pick another
        }
        snapshot.records = baseline->records;
    }
    for (uint16_t i = 0; i < changed; ++i) {
        const auto entity = reader.take<uint32_t>();
        const auto component = reader.take<uint16_t>();
        const auto desc = m_components.find(component);
        if (!reader.ok() || desc == m_components.end()) {
            return false;
        }
        const std::span<const uint8_t> data = reader.takeBytes(desc->second.size);
        snapshot.records[recordKey(entity, component)].assign(data.begin(), data.end());
    }
    for (uint16_t i = 0; i < removed; ++i) {
        const auto entity = reader.take<uint32_t>();
        snapshot.records.erase(recordKey(entity, reader.take<uint16_t>()));
    }
    if (!reader.ok()) {
        return false;
    }

    // Clock: the packets that took the shortest way give the largest (snapshot time - arrival time).
    m_offsets.push_back(timeOf(snapshot) - localTime);
    if (m_offsets.size() > kClockSamples) {
        m_offsets.pop_front();
    }
    if ((flags & kFlagEcho) != 0) {
        const float trip = static_cast<float>(toMs(localTime) - echoMs) / 1000.0f - static_cast<float>(heldTicks) * m_desc.tickSeconds;
        const float sample = std::max(trip, 0.0f);
        m_rtt = m_hasRtt ? m_rtt + (sample - m_rtt) * kRttSmoothing : sample;
        m_hasRtt = true;
    }

    m_snapshots.push_back(std::move(snapshot));
    const auto history = static_cast<std::size_t>(varInt(m_desc.vars, "net_snapshot_history", 64));
    while (m_snapshots.size() > history) {
        m_snapshots.pop_front();
    }
    return true;
}

std::vector<uint8_t> CReplicationClient::buildAck(double localTime) {
    std::vector<uint8_t> packet;
    put<uint8_t>(packet, kAckPacket);
    put<uint8_t>(packet, m_snapshots.empty() ? 0 : kFlagHasTick);
    put<uint32_t>(packet, latestTick());
    put<uint32_t>(packet, toMs(localTime));
    return packet;
}

double CReplicationClient::clockOffset() const {
    return m_offsets.empty() ? 0.0 : std::ranges::max(m_offsets);
}

double CReplicationClient::serverTime(double localTime) const {
    // The offset is measured at arrival, so it is behind the server by the one-way trip.
    return localTime + clockOffset() + static_cast<double>(m_rtt) * 0.5;
}

void CReplicationClient::sample(double localTime, std::vector<ReplicatedRecord_t>& out) const {
    out.clear();
    if (m_snapshots.empty()) {
        return;
    }
    const Snapshot_t& newest = m_snapshots.back();
    if (!varBool(m_desc.vars, "net_interpolate", true) || m_snapshots.size() == 1) {
        emit(newest.records, out);
        return;
    }

    const double time = localTime + clockOffset() - static_cast<double>(varFloat(m_desc.vars, "net_interp_delay", 0.1f));
    const auto after = std::ranges::find_if(m_snapshots, [&](const Snapshot_t& snapshot) { return timeOf(snapshot) > time; });
    if (after == m_snapshots.begin()) {
        emit(m_snapshots.front().records, out);  // we are asked about a time before our oldest snapshot
        return;
    }
    if (after != m_snapshots.end()) {
        const Snapshot_t& from = *(after - 1);
        const auto alpha = static_cast<float>((time - timeOf(from)) / (timeOf(*after) - timeOf(from)));
        blend(from, *after, alpha, false, out);
        return;
    }
    // Past the newest snapshot: news stopped coming. Extrapolating components continue for a while, the rest hold.
    const Snapshot_t& previous = m_snapshots[m_snapshots.size() - 2];
    const double limit = timeOf(newest) + static_cast<double>(varFloat(m_desc.vars, "net_extrapolate_max", 0.25f));
    const auto alpha = static_cast<float>((std::min(time, limit) - timeOf(previous)) / (timeOf(newest) - timeOf(previous)));
    blend(previous, newest, alpha, true, out);
}

// beyond = false: the state at `from`, with fields moved toward `to` (0 <= alpha < 1). A record missing in `to` is
// about to be removed and is still shown; one that only `to` has does not exist yet.
// beyond = true: the state at `to`, with kExtrapolate fields pushed past it (alpha >= 1).
void CReplicationClient::blend(const Snapshot_t& from, const Snapshot_t& to, float alpha, bool beyond,
                               std::vector<ReplicatedRecord_t>& out) const {
    const Records_t& base = beyond ? to.records : from.records;
    const Records_t& other = beyond ? from.records : to.records;
    for (const auto& [key, data] : base) {
        ReplicatedRecord_t record{.entity = entityOf(key), .component = componentOf(key), .data = data};
        const ComponentDesc_t& desc = m_components.at(record.component);
        const auto match = other.find(key);
        const bool blended = beyond ? desc.interpolation == EInterpolation::kExtrapolate : desc.interpolation != EInterpolation::kSnap;
        if (blended && match != other.end()) {
            blendFields(desc, beyond ? match->second : data, beyond ? data : match->second, alpha, record.data);
        }
        out.push_back(std::move(record));
    }
}

// --- prediction ---

CPrediction::CPrediction(IVars* vars) : m_vars(vars) {
    defineReplicationVars(vars);
}

void CPrediction::reset(std::span<const uint8_t> state) {
    m_state.assign(state.begin(), state.end());
    m_pending.clear();
}

void CPrediction::setStep(PredictStepFn step, void* user) {
    m_step = step;
    m_stepUser = user;
}

void CPrediction::setEqual(PredictEqualFn equal, void* user) {
    m_equal = equal;
    m_equalUser = user;
}

uint32_t CPrediction::predict(std::span<const uint8_t> input) {
    if (m_step != nullptr && varBool(m_vars, "net_predict", true)) {
        m_step(m_state, input, m_stepUser);
    }
    m_pending.push_back({.sequence = ++m_sequence, .input = {input.begin(), input.end()}, .stateAfter = m_state});
    const auto limit = static_cast<std::size_t>(varInt(m_vars, "net_predict_max_inputs", 128));
    while (m_pending.size() > limit) {
        m_pending.pop_front();
    }
    return m_sequence;
}

PredictionResult_t CPrediction::reconcile(uint32_t sequence, std::span<const uint8_t> serverState) {
    if (sequence <= m_confirmed || sequence > m_sequence) {
        return {};  // old news (packets arrive out of order), or an answer to an input we never sent
    }
    m_confirmed = sequence;

    // What did we think the state would be after this input?
    std::optional<std::vector<uint8_t>> predicted;
    while (!m_pending.empty() && m_pending.front().sequence <= sequence) {
        if (m_pending.front().sequence == sequence) {
            predicted = std::move(m_pending.front().stateAfter);
        }
        m_pending.pop_front();
    }

    const bool predicting = m_step != nullptr && varBool(m_vars, "net_predict", true);
    if (predicting && predicted) {
        const bool same = m_equal != nullptr ? m_equal(*predicted, serverState, m_equalUser)
                                             : std::ranges::equal(*predicted, serverState);
        if (same) {
            return {};
        }
    }
    // The server is right. Start from its state and apply again everything it has not seen yet.
    m_state.assign(serverState.begin(), serverState.end());
    if (!predicting) {
        return {};
    }
    for (Input_t& pending : m_pending) {
        m_step(m_state, pending.input, m_stepUser);
        pending.stateAfter = m_state;
    }
    return {.corrected = true, .replayed = static_cast<uint32_t>(m_pending.size())};
}

// --- factory ---

IReplicationServer* CReplicationFactory::createServer(const ReplicationDesc_t& desc) {
    m_servers.push_back(std::make_unique<CReplicationServer>(desc));
    return m_servers.back().get();
}

IReplicationClient* CReplicationFactory::createClient(const ReplicationDesc_t& desc) {
    m_clients.push_back(std::make_unique<CReplicationClient>(desc));
    return m_clients.back().get();
}

IPrediction* CReplicationFactory::createPrediction(IVars* vars) {
    m_predictions.push_back(std::make_unique<CPrediction>(vars));
    return m_predictions.back().get();
}

}  // namespace zigzag
