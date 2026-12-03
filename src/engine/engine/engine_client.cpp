#include "engine/engine/session.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/wire.hpp"

#include <algorithm>
#include <tuple>
#include <utility>

namespace zigzag {
namespace {

constexpr double kKeepAliveSeconds = 1.0;

std::vector<uint8_t> begin(ESessionMessage type) {
    return {static_cast<uint8_t>(type)};
}

}  // namespace

// --- connection ---

bool CEngineClient::initialize(const EngineClientDesc_t& desc) {
    if (m_state != EClientState::kDisconnected || desc.network == nullptr || desc.vars == nullptr || desc.replication == nullptr) {
        return false;
    }
    m_desc = desc;
    defineSharedVars(m_desc.vars);
    IVars* vars = m_desc.vars;
    vars->define({.name = "cl_timeout", .description = "seconds of silence before the connection counts as lost",
                  .defaultValue = 10.0f, .minimum = 0.1f, .maximum = 600.0f});
    vars->define({.name = "cl_reconnect", .description = "reconnect by itself when the connection breaks", .defaultValue = true});
    vars->define({.name = "cl_reconnect_attempts", .description = "tries before the session is given up", .defaultValue = 10,
                  .minimum = 1.0f, .maximum = 1000.0f});
    vars->define({.name = "cl_reconnect_delay", .description = "seconds between tries", .defaultValue = 1.0f, .minimum = 0.0f,
                  .maximum = 60.0f});
    m_desc.network->bindVars(m_desc.vars);
    m_events.clear();
    return true;
}

bool CEngineClient::connect(const std::string& host, uint16_t port, std::span<const uint8_t> connectData) {
    if (m_state != EClientState::kDisconnected || m_desc.network == nullptr) {
        return false;
    }
    m_desc.replication->reset();
    m_reliable.reset();
    m_host = host;
    m_port = port;
    m_connectData.assign(connectData.begin(), connectData.end());
    m_clientId = 0;
    m_token = 0;
    m_introduced = false;
    m_ackedInput = 0;
    m_ackDue = false;
    m_attempts = 0;
    m_events.clear();
    if (!m_desc.network->connect(host, port)) {
        ZIGZAG_LOG_WARN("session", "could not reach {}:{}", host, port);
        return false;
    }
    m_transportUp = true;
    m_heardStale = true;  // connect() does not know the time: the silence clock starts at the next update()
    m_state = EClientState::kConnecting;
    return true;
}

void CEngineClient::setConnectData(std::span<const uint8_t> connectData) {
    m_connectData.assign(connectData.begin(), connectData.end());
}

bool CEngineClient::reconnect() {
    if (m_state != EClientState::kReconnecting) {
        return false;
    }
    m_attempts = 0;
    m_nextAttempt = m_now;
    if (!m_transportUp) {
        tryReconnect();
    }
    return m_state == EClientState::kReconnecting;
}

void CEngineClient::disconnect() {
    if (m_state == EClientState::kDisconnected) {
        return;
    }
    if (m_introduced) {
        // Say goodbye, so the server does not keep our place for a comeback.
        std::ignore = m_desc.network->send(kServerPeer, begin(ESessionMessage::kLeave), EDeliver::kReliable);
        m_desc.network->disconnect(kServerPeer);
    }
    finish(EDisconnectReason::kLeft, "disconnected");
}

void CEngineClient::finish(EDisconnectReason reason, const std::string& text) {
    m_desc.network->shutdown();
    m_state = EClientState::kDisconnected;
    m_transportUp = false;
    m_introduced = false;
    m_clientId = 0;
    m_token = 0;
    m_reliable.reset();
    m_desc.vars->clearSource(EVarSource::kServer);  // the server's values leave with the server...
    m_desc.replication->reset();                    // ...and so does its picture of the world
    m_events.push_back({.type = EClientEvent::kDisconnected, .reason = reason, .text = text});
    ZIGZAG_LOG_INFO("session", "disconnected: {}", text);
}

// --- every frame ---

void CEngineClient::update(double localTime) {
    if (m_desc.vars == nullptr) {
        return;
    }
    m_now = localTime;
    if (std::exchange(m_heardStale, false)) {
        m_lastHeard = localTime;
    }
    m_desc.vars->commit();
    m_desc.vars->setCheatsAllowed(m_desc.vars->getBool("sv_cheats"));
    if (m_state == EClientState::kDisconnected) {
        return;
    }

    m_desc.network->pump();
    while (const std::optional<NetEvent_t> event = m_desc.network->nextEvent()) {
        switch (event->type) {
            case ENetEvent::kConnected: onTransportUp(); break;
            case ENetEvent::kPacket: onPacket(event->data, localTime); break;
            case ENetEvent::kDisconnected: onTransportDown(); break;
        }
        if (m_state == EClientState::kDisconnected) {
            return;
        }
    }
    checkSilence();
    if (m_state == EClientState::kReconnecting && !m_transportUp && m_desc.vars->getBool("cl_reconnect")) {
        tryReconnect();
    }
    if (m_state != EClientState::kConnected) {
        return;
    }

    if (std::exchange(m_ackDue, false)) {
        std::vector<uint8_t> ack = begin(ESessionMessage::kAck);
        wire::put<uint32_t>(ack, m_reliable.received());
        wire::putBytes(ack, m_desc.replication->buildAck(localTime));
        std::ignore = m_desc.network->send(kServerPeer, ack, EDeliver::kUnreliable);
    }
    if (localTime - m_lastKeepAlive >= kKeepAliveSeconds) {
        m_lastKeepAlive = localTime;
        std::vector<uint8_t> packet = begin(ESessionMessage::kKeepAlive);
        wire::put<uint32_t>(packet, m_reliable.received());
        std::ignore = m_desc.network->send(kServerPeer, packet, EDeliver::kReliable);
    }
}

void CEngineClient::onTransportUp() {
    // The transport is up: say who we are. A new session shows the game's connect data and waits for the game's
    // verdict; a broken one shows its token and continues.
    std::vector<uint8_t> info = begin(ESessionMessage::kClientInfo);
    wire::put<uint32_t>(info, m_desc.protocol);
    wire::put<uint8_t>(info, m_token != 0 ? 1 : 0);
    wire::put<uint64_t>(info, m_token);
    wire::put<uint32_t>(info, m_reliable.received());
    wire::putBytes(info, m_connectData);
    m_introduced = m_desc.network->send(kServerPeer, info, EDeliver::kReliable);
    m_lastHeard = m_now;
}

void CEngineClient::onTransportDown() {
    m_transportUp = false;
    m_introduced = false;
    if (m_token == 0) {
        finish(EDisconnectReason::kConnectionLost, "connection lost");  // never got in: nothing to resume
        return;
    }
    if (m_state == EClientState::kConnected) {
        m_state = EClientState::kReconnecting;
        m_attempts = 0;
        m_nextAttempt = m_now;  // the first try is immediate
        m_events.push_back({.type = EClientEvent::kConnectionLost});
        ZIGZAG_LOG_WARN("session", "connection lost: resuming");
    } else {
        m_nextAttempt = m_now + m_desc.vars->getFloat("cl_reconnect_delay");
    }
}

void CEngineClient::checkSilence() {
    if (!m_transportUp || m_now - m_lastHeard <= m_desc.vars->getFloat("cl_timeout")) {
        return;
    }
    // Nothing from the server for too long: the connection is dead even if the transport has not noticed.
    m_desc.network->shutdown();
    if (m_state == EClientState::kConnecting) {
        finish(EDisconnectReason::kTimedOut, "the server does not answer");
    } else {
        onTransportDown();
    }
}

void CEngineClient::tryReconnect() {
    if (m_now < m_nextAttempt) {
        return;
    }
    if (m_attempts >= m_desc.vars->getInt("cl_reconnect_attempts")) {
        finish(EDisconnectReason::kConnectionLost, "could not reconnect");
        return;
    }
    ++m_attempts;
    m_nextAttempt = m_now + m_desc.vars->getFloat("cl_reconnect_delay");
    if (m_desc.network->connect(m_host, m_port)) {
        m_transportUp = true;
        m_lastHeard = m_now;
    }
}

void CEngineClient::onHello(std::span<const uint8_t> body) {
    wire::CReader reader{body};
    const auto id = reader.take<uint32_t>();
    const auto token = reader.take<uint64_t>();
    reader.take<uint32_t>();  // the server's tick: snapshots carry it too
    const bool resumed = reader.take<uint8_t>() != 0;
    const auto received = reader.take<uint32_t>();
    if (!reader.ok() || (m_state != EClientState::kConnecting && m_state != EClientState::kReconnecting)) {
        return;
    }
    m_clientId = id;
    m_token = token;
    m_state = EClientState::kConnected;
    m_attempts = 0;
    m_lastKeepAlive = m_now;
    if (!resumed) {
        m_events.push_back({.type = EClientEvent::kConnected});
        ZIGZAG_LOG_INFO("session", "connected as client {}", id);
        return;
    }
    // Everything reliable the server has not seen, in order: what was in flight and what was sent while away.
    m_reliable.acknowledge(received);
    for (const CReliableChannel::Packet_t& packet : m_reliable.waiting()) {
        std::ignore = m_desc.network->send(kServerPeer, packet.bytes, EDeliver::kReliable);
    }
    m_events.push_back({.type = EClientEvent::kReconnected});
    ZIGZAG_LOG_INFO("session", "session resumed");
}

void CEngineClient::onPacket(std::span<const uint8_t> packet, double localTime) {
    if (packet.empty()) {
        return;
    }
    m_lastHeard = m_now;
    wire::CReader reader{packet.subspan(1)};
    switch (static_cast<ESessionMessage>(packet[0])) {
        case ESessionMessage::kHello:
            onHello(packet.subspan(1));
            break;
        case ESessionMessage::kAuth:
            if (m_state != EClientState::kConnected) {
                const std::span<const uint8_t> data = reader.rest();
                m_events.push_back({.type = EClientEvent::kAuth, .data = {data.begin(), data.end()}});
            }
            break;
        case ESessionMessage::kRefuse: {
            const auto reason = static_cast<EDisconnectReason>(reader.take<uint8_t>());
            finish(reason, reader.takeText());  // the server's word is final: no resume
            break;
        }
        case ESessionMessage::kKeepAlive:
            m_reliable.acknowledge(reader.take<uint32_t>());
            break;
        case ESessionMessage::kSnapshot: {
            const auto acked = reader.take<uint32_t>();
            const auto received = reader.take<uint32_t>();
            if (!reader.ok() || m_state != EClientState::kConnected) {
                break;
            }
            m_reliable.acknowledge(received);
            if (m_desc.replication->receive(reader.rest(), localTime)) {
                m_ackedInput = std::max(m_ackedInput, acked);
            }
            m_ackDue = true;  // even for a packet we could not use: the ack tells the server what we do have
            break;
        }
        case ESessionMessage::kDatagram: {
            const auto channel = reader.take<uint16_t>();
            const std::span<const uint8_t> data = reader.rest();
            if (reader.ok()) {
                m_events.push_back({.type = EClientEvent::kMessage, .channel = channel, .data = {data.begin(), data.end()}});
            }
            break;
        }
        case ESessionMessage::kReliable:
            onReliable(packet.subspan(1));
            break;
        default:
            break;
    }
}

void CEngineClient::onReliable(std::span<const uint8_t> body) {
    wire::CReader reader{body};
    const auto sequence = reader.take<uint32_t>();
    const auto inner = static_cast<ESessionMessage>(reader.take<uint8_t>());
    if (!reader.ok() || !m_reliable.receive(sequence)) {
        return;
    }
    if (inner == ESessionMessage::kMessage) {
        const auto channel = reader.take<uint16_t>();
        const std::span<const uint8_t> data = reader.rest();
        if (reader.ok()) {
            m_events.push_back({.type = EClientEvent::kMessage, .channel = channel, .data = {data.begin(), data.end()}});
        }
    } else if (inner == ESessionMessage::kPrint) {
        m_events.push_back({.type = EClientEvent::kPrint, .text = reader.takeText()});
    } else if (inner == ESessionMessage::kVars) {
        m_desc.vars->applyReplicated(reader.rest());  // takes effect at the next update()
    }
}

std::optional<ClientEvent_t> CEngineClient::nextEvent() {
    if (m_events.empty()) {
        return std::nullopt;
    }
    ClientEvent_t event = std::move(m_events.front());
    m_events.pop_front();
    return event;
}

bool CEngineClient::sendAuth(std::span<const uint8_t> data) {
    if (m_state == EClientState::kConnected || !m_introduced) {
        return false;  // only while the server's game code is still deciding (joining, or a resume it wants to check)
    }
    std::vector<uint8_t> packet = begin(ESessionMessage::kAuth);
    wire::putBytes(packet, data);
    return m_desc.network->send(kServerPeer, packet, EDeliver::kReliable);
}

// --- traffic to the server ---

bool CEngineClient::sendReliable(ESessionMessage inner, std::span<const uint8_t> payload) {
    if (m_state != EClientState::kConnected && m_state != EClientState::kReconnecting) {
        return false;
    }
    const std::vector<uint8_t>& packet = m_reliable.push(inner, payload);
    if (m_state == EClientState::kConnected) {
        std::ignore = m_desc.network->send(kServerPeer, packet, EDeliver::kReliable);
    }
    if (m_reliable.waiting().size() > static_cast<std::size_t>(m_desc.vars->getInt("net_reliable_buffer"))) {
        finish(EDisconnectReason::kOverflow, "too many unconfirmed reliable messages");
        return false;
    }
    return true;
}

bool CEngineClient::sendMessage(uint16_t channel, std::span<const uint8_t> data, EDeliver deliver) {
    std::vector<uint8_t> payload;
    wire::put<uint16_t>(payload, channel);
    wire::putBytes(payload, data);
    if (deliver == EDeliver::kReliable) {
        return sendReliable(ESessionMessage::kMessage, payload);
    }
    if (m_state != EClientState::kConnected) {
        return false;
    }
    std::vector<uint8_t> packet = begin(ESessionMessage::kDatagram);
    wire::putBytes(packet, payload);
    return m_desc.network->send(kServerPeer, packet, EDeliver::kUnreliable);
}

bool CEngineClient::sendInput(uint32_t sequence, std::span<const uint8_t> data) {
    if (m_state != EClientState::kConnected) {
        return false;
    }
    std::vector<uint8_t> packet = begin(ESessionMessage::kInput);
    wire::put<uint32_t>(packet, sequence);
    wire::putBytes(packet, data);
    return m_desc.network->send(kServerPeer, packet, EDeliver::kUnreliable);
}

bool CEngineClient::serverCommand(const std::string& line) {
    std::vector<uint8_t> payload;
    wire::putText(payload, line);
    return sendReliable(ESessionMessage::kCommand, payload);
}

// --- replicated state ---

bool CEngineClient::defineComponent(const ComponentDesc_t& desc) {
    return m_desc.replication != nullptr && m_desc.replication->defineComponent(desc);
}

void CEngineClient::sample(double localTime, std::vector<ReplicatedRecord_t>& out) const {
    out.clear();
    if (m_desc.replication != nullptr) {
        m_desc.replication->sample(localTime, out);
    }
}

bool CEngineClient::hasSnapshot() const {
    return m_desc.replication != nullptr && m_desc.replication->hasSnapshot();
}

uint32_t CEngineClient::latestTick() const {
    return m_desc.replication != nullptr ? m_desc.replication->latestTick() : 0;
}

double CEngineClient::serverTime(double localTime) const {
    return m_desc.replication != nullptr ? m_desc.replication->serverTime(localTime) : localTime;
}

float CEngineClient::rttSeconds() const {
    return m_desc.replication != nullptr ? m_desc.replication->rttSeconds() : 0.0f;
}

// --- console ---

std::string CEngineClient::execute(const std::string& line) {
    return m_desc.vars != nullptr ? m_desc.vars->execute(line) : std::string{};
}

}  // namespace zigzag
