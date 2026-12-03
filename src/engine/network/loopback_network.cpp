#include "engine/network/loopback_network.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/network/network_system.hpp"

#include <tuple>
#include <utility>

namespace zigzag {
namespace {

// Who listens on which loopback number. Main thread only, like the networks themselves.
std::unordered_map<uint16_t, CLoopbackNetwork*> g_listeners;

std::optional<NetEvent_t> popEvent(std::deque<NetEvent_t>& events) {
    if (events.empty()) {
        return std::nullopt;
    }
    NetEvent_t event = std::move(events.front());
    events.pop_front();
    return event;
}

void wake(std::coroutine_handle<>& waiter, const std::deque<NetEvent_t>& events) {
    if (waiter && !events.empty()) {
        std::exchange(waiter, {}).resume();
    }
}

}  // namespace

// --- CLoopbackNetwork ---

CLoopbackNetwork::~CLoopbackNetwork() {
    shutdown();
}

void CLoopbackNetwork::bindVars(IVars* vars) {
    m_vars = vars;
    if (vars != nullptr) {
        defineConditionVars(*vars);
    }
}

bool CLoopbackNetwork::listen(uint16_t port) {
    if (port == 0 || m_port != 0 || m_server != nullptr || g_listeners.contains(port)) {
        ZIGZAG_LOG_ERROR("net", "loopback {} could not be opened", port);
        return false;
    }
    g_listeners[port] = this;
    m_port = port;
    return true;
}

bool CLoopbackNetwork::connect(const std::string&, uint16_t port) {
    if (m_port != 0 || m_server != nullptr) {
        return false;
    }
    const auto listener = g_listeners.find(port);
    if (listener == g_listeners.end()) {
        // Like a refused socket: the answer arrives as an event.
        m_inbox.push_back({.type = ENetEvent::kDisconnected, .peer = kServerPeer});
        return true;
    }
    m_server = listener->second;
    m_localPeer = m_server->m_nextPeer++;
    m_server->m_clients[m_localPeer] = this;
    m_server->m_inbox.push_back({.type = ENetEvent::kConnected, .peer = m_localPeer});
    m_inbox.push_back({.type = ENetEvent::kConnected, .peer = kServerPeer});
    return true;
}

void CLoopbackNetwork::shutdown() {
    for (const auto& [id, client] : m_clients) {
        client->m_inbox.push_back({.type = ENetEvent::kDisconnected, .peer = kServerPeer});
        client->forget(kServerPeer);
    }
    if (m_server != nullptr) {
        m_server->m_inbox.push_back({.type = ENetEvent::kDisconnected, .peer = m_localPeer});
        m_server->forget(m_localPeer);
    }
    if (m_port != 0) {
        g_listeners.erase(m_port);
    }
    m_port = 0;
    m_clients.clear();
    m_nextPeer = 1;
    m_server = nullptr;
    m_localPeer = 0;
    m_connected = false;
    m_inbox.clear();
    m_events.clear();
    m_delayed.clear();
    m_waiter = {};
}

void CLoopbackNetwork::disconnect(PeerId_t peer) {
    CLoopbackNetwork* remote = remoteOf(peer);
    if (remote == nullptr) {
        return;
    }
    releaseDelayed(true, peer);  // last words must not be lost
    const PeerId_t idThere = idAt(remote, peer);
    remote->m_inbox.push_back({.type = ENetEvent::kDisconnected, .peer = idThere});
    remote->forget(idThere);
    forget(peer);
    m_events.push_back({.type = ENetEvent::kDisconnected, .peer = peer});
}

void CLoopbackNetwork::forget(PeerId_t peer) {
    std::erase_if(m_delayed, [peer](const Delayed_t& item) { return item.peer == peer; });
    if (peer != kServerPeer) {
        m_clients.erase(peer);
        return;
    }
    m_server = nullptr;
    m_localPeer = 0;
    m_connected = false;
}

CLoopbackNetwork* CLoopbackNetwork::remoteOf(PeerId_t peer) const {
    if (peer == kServerPeer) {
        return m_server;
    }
    const auto client = m_clients.find(peer);
    return client == m_clients.end() ? nullptr : client->second;
}

PeerId_t CLoopbackNetwork::idAt(const CLoopbackNetwork*, PeerId_t peer) const {
    return peer == kServerPeer ? m_localPeer : kServerPeer;
}

bool CLoopbackNetwork::send(PeerId_t peer, std::span<const uint8_t> data, EDeliver deliver) {
    const bool unreliable = deliver == EDeliver::kUnreliable;
    if (remoteOf(peer) == nullptr || (unreliable && data.size() > kMaxUnreliableSize)) {
        return false;
    }
    if (m_conditions.lagMs <= 0.0f && m_conditions.jitterMs <= 0.0f && m_conditions.loss <= 0.0f) {
        this->deliver(peer, data, deliver);
        return true;
    }
    std::uniform_real_distribution<float> chance{0.0f, 1.0f};
    if (unreliable && chance(m_random) < m_conditions.loss) {
        return true;  // "sent", and lost on the way
    }
    const float delayMs = m_conditions.lagMs + (unreliable ? chance(m_random) * m_conditions.jitterMs : 0.0f);
    m_delayed.push_back({.release = std::chrono::steady_clock::now() + std::chrono::microseconds(static_cast<int64_t>(delayMs * 1000.0f)),
                         .peer = peer,
                         .deliver = deliver,
                         .data = {data.begin(), data.end()}});
    return true;
}

void CLoopbackNetwork::deliver(PeerId_t peer, std::span<const uint8_t> data, EDeliver deliver) {
    if (CLoopbackNetwork* remote = remoteOf(peer)) {
        remote->m_inbox.push_back(
            {.type = ENetEvent::kPacket, .peer = idAt(remote, peer), .deliver = deliver, .data = {data.begin(), data.end()}});
    }
}

void CLoopbackNetwork::broadcast(std::span<const uint8_t> data, EDeliver deliver) {
    for (const auto& [id, client] : m_clients) {
        std::ignore = send(id, data, deliver);
    }
}

// all: everything held for `onlyPeer` leaves now; otherwise only what is due, for every peer.
void CLoopbackNetwork::releaseDelayed(bool all, PeerId_t onlyPeer) {
    const auto now = std::chrono::steady_clock::now();
    for (auto item = m_delayed.begin(); item != m_delayed.end();) {
        if (all ? item->peer != onlyPeer : item->release > now) {
            ++item;
            continue;
        }
        deliver(item->peer, item->data, item->deliver);
        item = m_delayed.erase(item);
    }
}

void CLoopbackNetwork::pump() {
    if (m_vars != nullptr) {
        m_conditions = readConditions(*m_vars);
    }
    releaseDelayed(false, 0);
    for (NetEvent_t& event : m_inbox) {
        if (event.type == ENetEvent::kConnected && event.peer == kServerPeer) {
            m_connected = m_server != nullptr;
        }
        m_events.push_back(std::move(event));
    }
    m_inbox.clear();
    wake(m_waiter, m_events);
}

std::optional<NetEvent_t> CLoopbackNetwork::nextEvent() {
    return popEvent(m_events);
}

// --- CCombinedNetwork ---

void CCombinedNetwork::setConditions(const NetConditions_t& conditions) {
    m_local->setConditions(conditions);
    m_remote->setConditions(conditions);
}

void CCombinedNetwork::bindVars(IVars* vars) {
    m_local->bindVars(vars);
    m_remote->bindVars(vars);
}

bool CCombinedNetwork::listen(uint16_t port) {
    if (m_local->listen(port) && m_remote->listen(port)) {
        return true;
    }
    shutdown();
    return false;
}

bool CCombinedNetwork::connect(const std::string&, uint16_t) {
    ZIGZAG_LOG_ERROR("net", "a combined network is a server's: it cannot connect");
    return false;
}

void CCombinedNetwork::shutdown() {
    m_local->shutdown();
    m_remote->shutdown();
    m_events.clear();
    m_waiter = {};
}

void CCombinedNetwork::disconnect(PeerId_t peer) {
    (peer & kLocalPeerBit) != 0 ? m_local->disconnect(peer & ~kLocalPeerBit) : m_remote->disconnect(peer);
}

bool CCombinedNetwork::send(PeerId_t peer, std::span<const uint8_t> data, EDeliver deliver) {
    return (peer & kLocalPeerBit) != 0 ? m_local->send(peer & ~kLocalPeerBit, data, deliver) : m_remote->send(peer, data, deliver);
}

void CCombinedNetwork::broadcast(std::span<const uint8_t> data, EDeliver deliver) {
    m_local->broadcast(data, deliver);
    m_remote->broadcast(data, deliver);
}

void CCombinedNetwork::pump() {
    m_local->pump();
    while (std::optional<NetEvent_t> event = m_local->nextEvent()) {
        event->peer |= kLocalPeerBit;
        m_events.push_back(std::move(*event));
    }
    m_remote->pump();
    while (std::optional<NetEvent_t> event = m_remote->nextEvent()) {
        m_events.push_back(std::move(*event));
    }
    wake(m_waiter, m_events);
}

std::optional<NetEvent_t> CCombinedNetwork::nextEvent() {
    return popEvent(m_events);
}

}  // namespace zigzag
