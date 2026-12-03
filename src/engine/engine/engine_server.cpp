#include "engine/engine/session.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/wire.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <random>
#include <tuple>

namespace zigzag {
namespace {

constexpr std::array<std::string_view, 3> kLinkNames{"joining", "connected", "suspended"};

std::vector<uint8_t> begin(ESessionMessage type) {
    return {static_cast<uint8_t>(type)};
}

std::vector<uint8_t> textPayload(std::string_view text) {
    std::vector<uint8_t> payload;
    wire::putText(payload, text);
    return payload;
}

std::vector<uint8_t> channelPayload(uint16_t channel, std::span<const uint8_t> data) {
    std::vector<uint8_t> payload;
    wire::put<uint16_t>(payload, channel);
    wire::putBytes(payload, data);
    return payload;
}

uint64_t makeToken() {
    std::random_device random;
    const uint64_t token = (static_cast<uint64_t>(random()) << 32) | random();
    return token != 0 ? token : 1;
}

}  // namespace

// --- shared by both ends ---

void defineSharedVars(IVars* vars) {
    vars->define({.name = "sv_cheats", .description = "lets cheat variables be changed (the server's value counts)",
                  .defaultValue = false, .flags = EVarFlags::kReplicated});
    vars->define({.name = "net_reliable_buffer", .description = "reliable messages that may wait for the other end",
                  .defaultValue = 1024, .minimum = 8.0f, .maximum = 65536.0f});
}

void CReliableChannel::reset() {
    m_waiting.clear();
    m_sent = 0;
    m_received = 0;
}

const std::vector<uint8_t>& CReliableChannel::push(ESessionMessage inner, std::span<const uint8_t> payload) {
    Packet_t& packet = m_waiting.emplace_back();
    packet.sequence = ++m_sent;
    packet.bytes = begin(ESessionMessage::kReliable);
    wire::put<uint32_t>(packet.bytes, packet.sequence);
    wire::put<uint8_t>(packet.bytes, static_cast<uint8_t>(inner));
    wire::putBytes(packet.bytes, payload);
    return packet.bytes;
}

void CReliableChannel::acknowledge(uint32_t sequence) {
    while (!m_waiting.empty() && m_waiting.front().sequence <= sequence) {
        m_waiting.pop_front();
    }
}

bool CReliableChannel::receive(uint32_t sequence) {
    if (sequence != m_received + 1) {
        return false;  // a repeat after a resume (the transport itself keeps the order)
    }
    m_received = sequence;
    return true;
}

// --- lifecycle ---

bool CEngineServer::start(const EngineServerDesc_t& desc, uint16_t port) {
    if (m_running || desc.network == nullptr || desc.vars == nullptr || desc.replication == nullptr || desc.tickSeconds <= 0.0f) {
        return false;
    }
    m_desc = desc;
    defineVarsAndCommands();
    m_desc.network->bindVars(m_desc.vars);
    if (!m_desc.network->listen(port)) {
        ZIGZAG_LOG_ERROR("session", "server could not listen on port {}", port);
        return false;
    }
    m_tick = 0;
    m_nextClient = 1;
    m_running = true;
    ZIGZAG_LOG_INFO("session", "server started: port {}, protocol {}", port, desc.protocol);
    return true;
}

void CEngineServer::stop() {
    if (!m_running) {
        return;
    }
    std::vector<PeerId_t> peers;
    for (const auto& [peer, link] : m_links) {
        peers.push_back(peer);
    }
    for (const PeerId_t peer : peers) {
        closeLink(peer, EDisconnectReason::kServerClosed, "server closed");
    }
    for (const auto& [id, client] : m_clients) {
        if (client.link != EClientLink::kJoining) {
            m_desc.replication->removePeer(id);
        }
    }
    m_desc.network->shutdown();
    m_clients.clear();
    m_links.clear();
    m_events.clear();
    m_running = false;
}

void CEngineServer::defineVarsAndCommands() {
    IVars* vars = m_desc.vars;
    defineSharedVars(vars);
    vars->define({.name = "sv_maxclients", .description = "clients at once (suspended ones keep their place)", .defaultValue = 16,
                  .minimum = 1.0f, .maximum = 1024.0f});
    vars->define({.name = "sv_connect_timeout", .description = "seconds a joining client may wait for the game's answer",
                  .defaultValue = 10.0f, .minimum = 0.1f, .maximum = 600.0f});
    vars->define({.name = "sv_timeout", .description = "seconds of silence before a client counts as lost", .defaultValue = 10.0f,
                  .minimum = 0.1f, .maximum = 600.0f});
    vars->define({.name = "sv_reconnect_grace", .description = "seconds a client whose connection broke is kept (0 = not at all)",
                  .defaultValue = 30.0f, .minimum = 0.0f, .maximum = 86400.0f});
    vars->define({.name = "sv_resume_auth", .description = "1 = the game must accept a returning client again", .defaultValue = false});
    vars->define({.name = "sv_snapshot_interval", .description = "a snapshot every N ticks", .defaultValue = 1, .minimum = 1.0f, .maximum = 64.0f});

    vars->defineCommand("status", "status: lists the clients", [](std::span<const std::string>, void* user) {
        return static_cast<CEngineServer*>(user)->status();
    }, this);
    vars->defineCommand("kick", "kick <client id> [reason]", [](std::span<const std::string> args, void* user) {
        ClientId_t id = 0;
        if (args.empty() || std::from_chars(args[0].data(), args[0].data() + args[0].size(), id).ec != std::errc{}) {
            return std::string{"usage: kick <client id> [reason]"};
        }
        auto* self = static_cast<CEngineServer*>(user);
        if (self->accepted(id) == nullptr) {
            return std::format("no client {}", id);
        }
        self->kick(id, args.size() > 1 ? args[1] : "kicked");
        return std::string{};
    }, this);
    vars->defineCommand("say", "say <text>: a line on every client's console", [](std::span<const std::string> args, void* user) {
        std::string text;
        for (const std::string& word : args) {
            text += (text.empty() ? "" : " ") + word;
        }
        static_cast<CEngineServer*>(user)->broadcastPrint(text);
        return std::string{};
    }, this);
}

uint32_t CEngineServer::ticksOf(const char* secondsVariable) const {
    return static_cast<uint32_t>(m_desc.vars->getFloat(secondsVariable) / m_desc.tickSeconds);
}

// --- the tick ---

void CEngineServer::beginTick() {
    if (!m_running) {
        return;
    }
    ++m_tick;

    // Variables change here and nowhere else, so a whole tick sees one set of values.
    m_desc.vars->commit();
    m_desc.vars->setCheatsAllowed(m_desc.vars->getBool("sv_cheats"));
    if (const std::vector<uint8_t> changed = m_desc.vars->serializeReplicated(true); !changed.empty()) {
        for (const ClientId_t id : clients()) {
            sendReliable(id, ESessionMessage::kVars, changed);  // suspended clients get it when they are back
        }
    }

    m_desc.network->pump();
    while (const std::optional<NetEvent_t> event = m_desc.network->nextEvent()) {
        switch (event->type) {
            case ENetEvent::kConnected: m_links[event->peer] = {.client = 0, .since = m_tick}; break;
            case ENetEvent::kDisconnected: onConnectionClosed(event->peer); break;
            case ENetEvent::kPacket: onPacket(event->peer, event->data); break;
        }
    }
    checkTimeouts();

    // Once a second: "still here", with what we have of the client's reliable messages.
    if (m_tick % std::max(static_cast<uint32_t>(1.0f / m_desc.tickSeconds), 1u) == 0) {
        for (const auto& [id, client] : m_clients) {
            for (const PeerId_t peer : {client.peer, client.resumePeer}) {  // joining ones too: they wait for the game
                if (peer != 0) {
                    std::vector<uint8_t> packet = begin(ESessionMessage::kKeepAlive);
                    wire::put<uint32_t>(packet, client.reliable.received());
                    std::ignore = m_desc.network->send(peer, packet, EDeliver::kReliable);
                }
            }
        }
    }
}

void CEngineServer::endTick() {
    if (!m_running || m_tick % static_cast<uint32_t>(std::max(m_desc.vars->getInt("sv_snapshot_interval"), 1)) != 0) {
        return;
    }
    for (const auto& [id, client] : m_clients) {
        if (client.link != EClientLink::kConnected) {
            continue;
        }
        std::vector<uint8_t> packet = begin(ESessionMessage::kSnapshot);
        wire::put<uint32_t>(packet, client.ackedInput);
        wire::put<uint32_t>(packet, client.reliable.received());
        wire::putBytes(packet, m_desc.replication->buildPacket(id, m_tick));
        // A lost snapshot is simply replaced by the next one; only one that cannot fit a datagram goes over TCP.
        const EDeliver deliver = packet.size() <= kMaxUnreliableSize ? EDeliver::kUnreliable : EDeliver::kReliable;
        std::ignore = m_desc.network->send(client.peer, packet, deliver);
    }
}

std::optional<ServerEvent_t> CEngineServer::nextEvent() {
    if (m_events.empty()) {
        return std::nullopt;
    }
    ServerEvent_t event = std::move(m_events.front());
    m_events.pop_front();
    return event;
}

void CEngineServer::checkTimeouts() {
    const uint32_t joinLimit = ticksOf("sv_connect_timeout");
    const uint32_t silenceLimit = ticksOf("sv_timeout");
    const uint32_t graceLimit = ticksOf("sv_reconnect_grace");

    // Decide first, act after: acting changes the containers.
    std::vector<ClientId_t> slowJoiners;
    std::vector<ClientId_t> silent;
    std::vector<ClientId_t> expired;
    for (const auto& [id, client] : m_clients) {
        if (client.link == EClientLink::kJoining && m_tick - client.stateSince > joinLimit) {
            slowJoiners.push_back(id);
        } else if (client.link == EClientLink::kConnected && m_tick - client.lastHeard > silenceLimit) {
            silent.push_back(id);
        } else if (client.link == EClientLink::kSuspended && m_tick - client.stateSince > graceLimit) {
            expired.push_back(id);
        }
    }
    std::vector<PeerId_t> strangers;  // connected, never said who they are
    for (const auto& [peer, link] : m_links) {
        if (link.client == 0 && m_tick - link.since > joinLimit) {
            strangers.push_back(peer);
        }
    }

    for (const ClientId_t id : slowJoiners) {
        finish(id, EDisconnectReason::kTimedOut, "nobody answered the join");
    }
    for (const ClientId_t id : silent) {
        // The connection is dead even if the transport has not noticed. The session is not: it may be resumed.
        const PeerId_t peer = m_clients.at(id).peer;
        m_links.erase(peer);
        m_desc.network->disconnect(peer);
        suspend(id);
    }
    for (const ClientId_t id : expired) {
        finish(id, EDisconnectReason::kTimedOut, "did not come back");
    }
    for (const PeerId_t peer : strangers) {
        closeLink(peer, EDisconnectReason::kTimedOut, "no handshake");
    }
}

// --- packets from clients ---

void CEngineServer::onPacket(PeerId_t peer, std::span<const uint8_t> packet) {
    const auto link = m_links.find(peer);
    if (link == m_links.end() || packet.empty()) {
        return;
    }
    const auto type = static_cast<ESessionMessage>(packet[0]);
    wire::CReader reader{packet.subspan(1)};
    if (type == ESessionMessage::kClientInfo) {
        onClientInfo(peer, packet.subspan(1));
        return;
    }
    const ClientId_t id = link->second.client;
    const auto found = m_clients.find(id);
    if (found == m_clients.end()) {
        return;  // it has not introduced itself
    }
    Client_t& client = found->second;

    const bool joining = client.link == EClientLink::kJoining || client.resumePeer == peer;
    if (type == ESessionMessage::kAuth) {
        if (joining) {
            const std::span<const uint8_t> data = reader.rest();
            m_events.push_back({.type = EServerEvent::kAuth, .client = id, .data = {data.begin(), data.end()}});
        }
        return;
    }
    if (client.peer != peer) {
        return;  // a connection still waiting for the game's accept(): only kAuth is heard from it
    }
    client.lastHeard = m_tick;
    if (type == ESessionMessage::kLeave) {
        finish(id, EDisconnectReason::kLeft, "left");
        return;
    }
    if (client.link != EClientLink::kConnected) {
        return;  // nothing else is heard from a client that was not accepted
    }
    switch (type) {
        case ESessionMessage::kKeepAlive:
            client.reliable.acknowledge(reader.take<uint32_t>());
            break;
        case ESessionMessage::kAck: {
            const auto received = reader.take<uint32_t>();
            if (reader.ok()) {
                client.reliable.acknowledge(received);
                m_desc.replication->receive(id, reader.rest());
            }
            break;
        }
        case ESessionMessage::kInput: {
            const auto sequence = reader.take<uint32_t>();
            const std::span<const uint8_t> data = reader.rest();
            if (reader.ok()) {
                m_events.push_back({.type = EServerEvent::kInput, .client = id, .sequence = sequence, .data = {data.begin(), data.end()}});
            }
            break;
        }
        case ESessionMessage::kDatagram: {
            const auto channel = reader.take<uint16_t>();
            const std::span<const uint8_t> data = reader.rest();
            if (reader.ok()) {
                m_events.push_back({.type = EServerEvent::kMessage, .client = id, .channel = channel, .data = {data.begin(), data.end()}});
            }
            break;
        }
        case ESessionMessage::kReliable:
            onReliable(id, client, packet.subspan(1));
            break;
        default:
            break;  // a client has no business sending the rest
    }
}

void CEngineServer::onReliable(ClientId_t id, Client_t& client, std::span<const uint8_t> body) {
    wire::CReader reader{body};
    const auto sequence = reader.take<uint32_t>();
    const auto inner = static_cast<ESessionMessage>(reader.take<uint8_t>());
    if (!reader.ok() || !client.reliable.receive(sequence)) {
        return;
    }
    if (inner == ESessionMessage::kMessage) {
        const auto channel = reader.take<uint16_t>();
        const std::span<const uint8_t> data = reader.rest();
        if (reader.ok()) {
            m_events.push_back({.type = EServerEvent::kMessage, .client = id, .channel = channel, .data = {data.begin(), data.end()}});
        }
    } else if (inner == ESessionMessage::kCommand) {
        std::string line = reader.takeText();
        if (reader.ok()) {
            m_events.push_back({.type = EServerEvent::kCommand, .client = id, .text = std::move(line)});
        }
    }
}

void CEngineServer::onClientInfo(PeerId_t peer, std::span<const uint8_t> body) {
    Link_t& link = m_links.at(peer);
    if (link.client != 0) {
        return;  // it already said who it is
    }
    wire::CReader reader{body};
    const auto protocol = reader.take<uint32_t>();
    const bool wantsResume = reader.take<uint8_t>() != 0;
    const auto token = reader.take<uint64_t>();
    const auto received = reader.take<uint32_t>();
    const std::span<const uint8_t> connectData = reader.rest();
    if (!reader.ok()) {
        closeLink(peer, EDisconnectReason::kBadHandshake, "bad handshake");
        return;
    }
    if (protocol != m_desc.protocol) {
        closeLink(peer, EDisconnectReason::kWrongVersion, std::format("server {}, client {}", m_desc.protocol, protocol));
        return;
    }

    if (wantsResume) {
        // The token is the proof. The session may be suspended, or still look connected (the client noticed the
        // break before we did).
        const auto session = std::ranges::find_if(m_clients, [token](const auto& item) {
            return item.second.token == token && token != 0 && item.second.link != EClientLink::kJoining;
        });
        if (session == m_clients.end()) {
            closeLink(peer, EDisconnectReason::kSessionExpired, "session expired");
            return;
        }
        const ClientId_t id = session->first;
        Client_t& client = session->second;
        link.client = id;
        if (!m_desc.vars->getBool("sv_resume_auth")) {
            resume(id, peer, received);
            return;
        }
        // The game wants to look at returning clients too: same question as for a new one.
        if (client.resumePeer != 0) {
            closeLink(client.resumePeer, EDisconnectReason::kConnectionLost, "replaced by a newer connection");
        }
        client.resumePeer = peer;
        client.resumeReceived = received;
        m_events.push_back({.type = EServerEvent::kClientConnecting, .client = id, .resuming = true,
                            .data = {connectData.begin(), connectData.end()}});
        return;
    }

    if (clientCount() >= static_cast<std::size_t>(m_desc.vars->getInt("sv_maxclients"))) {
        closeLink(peer, EDisconnectReason::kServerFull, "server full");
        return;
    }
    // The engine's checks are done. Whether this client may play is for the game to say: accept() / reject().
    const ClientId_t id = m_nextClient++;
    m_clients[id] = {.link = EClientLink::kJoining, .peer = peer, .stateSince = m_tick, .lastHeard = m_tick};
    link.client = id;
    m_events.push_back({.type = EServerEvent::kClientConnecting, .client = id, .data = {connectData.begin(), connectData.end()}});
}

void CEngineServer::onConnectionClosed(PeerId_t peer) {
    const auto link = m_links.find(peer);
    if (link == m_links.end()) {
        return;  // we closed it ourselves
    }
    const ClientId_t id = link->second.client;
    m_links.erase(link);
    const auto found = m_clients.find(id);
    if (found == m_clients.end()) {
        return;
    }
    Client_t& client = found->second;
    if (client.resumePeer == peer) {
        client.resumePeer = 0;  // it gave up waiting; the session stays suspended
    } else if (client.peer == peer) {
        client.peer = 0;
        if (client.link == EClientLink::kJoining) {
            finish(id, EDisconnectReason::kConnectionLost, "connection lost while joining");
        } else {
            suspend(id);  // no kLeave came first: this is a broken connection, not a goodbye
        }
    }
}

// --- sessions ---

void CEngineServer::suspend(ClientId_t id) {
    if (m_desc.vars->getFloat("sv_reconnect_grace") <= 0.0f) {
        m_clients.at(id).peer = 0;
        finish(id, EDisconnectReason::kConnectionLost, "connection lost");
        return;
    }
    Client_t& client = m_clients.at(id);
    client.peer = 0;
    client.link = EClientLink::kSuspended;
    client.stateSince = m_tick;
    m_events.push_back({.type = EServerEvent::kClientSuspended, .client = id});
    ZIGZAG_LOG_INFO("session", "client {} suspended: connection lost", id);
}

void CEngineServer::resume(ClientId_t id, PeerId_t peer, uint32_t received) {
    Client_t& client = m_clients.at(id);
    if (client.link == EClientLink::kConnected) {
        // We had not noticed the break. Drop the dead connection and tell the game the whole story.
        m_links.erase(client.peer);
        m_desc.network->disconnect(client.peer);
        m_events.push_back({.type = EServerEvent::kClientSuspended, .client = id});
    }
    client.peer = peer;
    client.resumePeer = 0;
    client.link = EClientLink::kConnected;
    client.stateSince = m_tick;
    client.lastHeard = m_tick;
    ++client.resumes;

    m_desc.replication->resetPeer(id);  // whatever it had acknowledged is not to be trusted: start with a full snapshot
    sendHello(client, id, true);
    // Everything reliable it has not seen, in order: what was in flight when the connection broke and what was
    // sent while it was away.
    client.reliable.acknowledge(received);
    for (const CReliableChannel::Packet_t& packet : client.reliable.waiting()) {
        std::ignore = m_desc.network->send(peer, packet.bytes, EDeliver::kReliable);
    }
    m_events.push_back({.type = EServerEvent::kClientResumed, .client = id});
    ZIGZAG_LOG_INFO("session", "client {} resumed", id);
}

void CEngineServer::sendHello(const Client_t& client, ClientId_t id, bool resumed) {
    std::vector<uint8_t> hello = begin(ESessionMessage::kHello);
    wire::put<uint32_t>(hello, id);
    wire::put<uint64_t>(hello, client.token);
    wire::put<uint32_t>(hello, m_tick);
    wire::put<uint8_t>(hello, resumed ? 1 : 0);
    wire::put<uint32_t>(hello, client.reliable.received());
    std::ignore = m_desc.network->send(client.peer, hello, EDeliver::kReliable);
}

void CEngineServer::closeLink(PeerId_t peer, EDisconnectReason reason, const std::string& text) {
    std::vector<uint8_t> packet = begin(ESessionMessage::kRefuse);
    wire::put<uint8_t>(packet, static_cast<uint8_t>(reason));
    wire::putText(packet, text);
    std::ignore = m_desc.network->send(peer, packet, EDeliver::kReliable);
    m_links.erase(peer);
    m_desc.network->disconnect(peer);
}

void CEngineServer::finish(ClientId_t id, EDisconnectReason reason, const std::string& text) {
    const auto found = m_clients.find(id);
    if (found == m_clients.end()) {
        return;
    }
    const Client_t client = std::move(found->second);
    m_clients.erase(found);
    for (const PeerId_t peer : {client.peer, client.resumePeer}) {
        if (peer != 0) {
            closeLink(peer, reason, text);
        }
    }
    if (client.link != EClientLink::kJoining) {
        m_desc.replication->removePeer(id);
    }
    m_events.push_back({.type = EServerEvent::kClientDisconnected, .client = id, .reason = reason, .text = text});
    ZIGZAG_LOG_INFO("session", "client {} gone: {}", id, text);
}

// --- joining ---

bool CEngineServer::accept(ClientId_t id) {
    const auto found = m_clients.find(id);
    if (!m_running || found == m_clients.end()) {
        return false;
    }
    Client_t& client = found->second;
    if (client.link != EClientLink::kJoining) {
        if (client.resumePeer == 0) {
            return false;
        }
        resume(id, client.resumePeer, client.resumeReceived);
        return true;
    }
    if (clientCount() >= static_cast<std::size_t>(m_desc.vars->getInt("sv_maxclients"))) {
        finish(id, EDisconnectReason::kServerFull, "server full");  // someone took the last place meanwhile
        return false;
    }
    client.link = EClientLink::kConnected;
    client.token = makeToken();
    client.connectedTick = m_tick;
    client.stateSince = m_tick;
    client.lastHeard = m_tick;
    m_desc.replication->addPeer(id);
    sendHello(client, id, false);
    m_events.push_back({.type = EServerEvent::kClientConnected, .client = id});
    ZIGZAG_LOG_INFO("session", "client {} joined", id);
    if (const std::vector<uint8_t> vars = m_desc.vars->serializeReplicated(false); !vars.empty()) {
        sendReliable(id, ESessionMessage::kVars, vars);
    }
    return true;
}

void CEngineServer::reject(ClientId_t id, const std::string& reason) {
    const auto found = m_clients.find(id);
    if (m_running && found != m_clients.end() && (found->second.link == EClientLink::kJoining || found->second.resumePeer != 0)) {
        finish(id, EDisconnectReason::kRejected, reason);
    }
}

bool CEngineServer::sendAuth(ClientId_t id, std::span<const uint8_t> data) {
    const auto found = m_clients.find(id);
    if (!m_running || found == m_clients.end()) {
        return false;
    }
    const PeerId_t peer = found->second.link == EClientLink::kJoining ? found->second.peer : found->second.resumePeer;
    if (peer == 0) {
        return false;
    }
    std::vector<uint8_t> packet = begin(ESessionMessage::kAuth);
    wire::putBytes(packet, data);
    return m_desc.network->send(peer, packet, EDeliver::kReliable);
}

std::vector<ClientId_t> CEngineServer::joiningClients() const {
    std::vector<ClientId_t> result;
    for (const auto& [id, client] : m_clients) {
        if (client.link == EClientLink::kJoining || client.resumePeer != 0) {
            result.push_back(id);
        }
    }
    return result;
}

// --- clients ---

CEngineServer::Client_t* CEngineServer::accepted(ClientId_t id) {
    const auto found = m_clients.find(id);
    return found != m_clients.end() && found->second.link != EClientLink::kJoining ? &found->second : nullptr;
}

const CEngineServer::Client_t* CEngineServer::accepted(ClientId_t id) const {
    const auto found = m_clients.find(id);
    return found != m_clients.end() && found->second.link != EClientLink::kJoining ? &found->second : nullptr;
}

std::vector<ClientId_t> CEngineServer::clients() const {
    std::vector<ClientId_t> result;
    for (const auto& [id, client] : m_clients) {
        if (client.link != EClientLink::kJoining) {
            result.push_back(id);
        }
    }
    return result;
}

std::size_t CEngineServer::clientCount() const {
    return static_cast<std::size_t>(
        std::ranges::count_if(m_clients, [](const auto& item) { return item.second.link != EClientLink::kJoining; }));
}

std::optional<ClientInfo_t> CEngineServer::clientInfo(ClientId_t id) const {
    const auto found = m_clients.find(id);
    if (found == m_clients.end()) {
        return std::nullopt;
    }
    const Client_t& client = found->second;
    return ClientInfo_t{.id = id,
                        .link = client.link,
                        .name = client.name,
                        .connectedTick = client.connectedTick,
                        .resumes = client.resumes,
                        .ackedInput = client.ackedInput,
                        .pendingReliable = static_cast<uint32_t>(client.reliable.waiting().size()),
                        .snapshot = m_desc.replication->stats(id)};
}

void CEngineServer::setClientName(ClientId_t id, const std::string& name) {
    if (const auto found = m_clients.find(id); found != m_clients.end()) {
        found->second.name = name;
    }
}

void CEngineServer::kick(ClientId_t id, const std::string& reason) {
    if (m_running && accepted(id) != nullptr) {
        finish(id, EDisconnectReason::kKicked, reason);
    }
}

std::string CEngineServer::status() const {
    std::string text = std::format("tick {}, {} client(s)", m_tick, clientCount());
    for (const auto& [id, client] : m_clients) {
        const ReplicationStats_t stats = m_desc.replication->stats(id);
        text += std::format("\n{}  {}  {}  snapshot {} bytes, {} reliable waiting", id, client.name,
                            kLinkNames[static_cast<std::size_t>(client.link)], stats.bytes, client.reliable.waiting().size());
    }
    return text;
}

// --- traffic to clients ---

bool CEngineServer::sendReliable(ClientId_t id, ESessionMessage inner, std::span<const uint8_t> payload) {
    Client_t* client = accepted(id);
    if (client == nullptr) {
        return false;
    }
    const std::vector<uint8_t>& packet = client->reliable.push(inner, payload);
    if (client->link == EClientLink::kConnected) {
        std::ignore = m_desc.network->send(client->peer, packet, EDeliver::kReliable);
    }
    if (client->reliable.waiting().size() > static_cast<std::size_t>(m_desc.vars->getInt("net_reliable_buffer"))) {
        // It confirms nothing (or has been away too long). Its picture can no longer be made whole.
        finish(id, EDisconnectReason::kOverflow, "too many unconfirmed reliable messages");
        return false;
    }
    return true;
}

bool CEngineServer::sendMessage(ClientId_t id, uint16_t channel, std::span<const uint8_t> data, EDeliver deliver) {
    if (deliver == EDeliver::kReliable) {
        return sendReliable(id, ESessionMessage::kMessage, channelPayload(channel, data));
    }
    const Client_t* client = accepted(id);
    if (client == nullptr || client->link != EClientLink::kConnected) {
        return false;
    }
    std::vector<uint8_t> packet = begin(ESessionMessage::kDatagram);
    wire::putBytes(packet, channelPayload(channel, data));
    return m_desc.network->send(client->peer, packet, EDeliver::kUnreliable);
}

void CEngineServer::broadcastMessage(uint16_t channel, std::span<const uint8_t> data, EDeliver deliver) {
    for (const ClientId_t id : clients()) {
        sendMessage(id, channel, data, deliver);
    }
}

void CEngineServer::print(ClientId_t id, const std::string& text) {
    sendReliable(id, ESessionMessage::kPrint, textPayload(text));
}

void CEngineServer::broadcastPrint(const std::string& text) {
    for (const ClientId_t id : clients()) {
        print(id, text);
    }
}

void CEngineServer::ackInput(ClientId_t id, uint32_t sequence) {
    if (const auto found = m_clients.find(id); found != m_clients.end()) {
        found->second.ackedInput = std::max(found->second.ackedInput, sequence);
    }
}

// --- replicated state ---

bool CEngineServer::defineComponent(const ComponentDesc_t& desc) {
    return m_desc.replication != nullptr && m_desc.replication->defineComponent(desc);
}

bool CEngineServer::setState(NetEntity_t entity, ComponentId_t component, std::span<const uint8_t> data) {
    return m_desc.replication != nullptr && m_desc.replication->set(entity, component, data);
}

void CEngineServer::removeState(NetEntity_t entity, ComponentId_t component) {
    if (m_desc.replication != nullptr) m_desc.replication->remove(entity, component);
}

void CEngineServer::removeEntity(NetEntity_t entity) {
    if (m_desc.replication != nullptr) m_desc.replication->removeEntity(entity);
}

void CEngineServer::setEntityVisible(ClientId_t client, NetEntity_t entity, bool visible) {
    if (m_desc.replication != nullptr) m_desc.replication->setEntityVisible(client, entity, visible);
}

// --- console ---

std::string CEngineServer::execute(const std::string& line) {
    return m_desc.vars != nullptr ? m_desc.vars->execute(line) : std::string{};
}

}  // namespace zigzag
