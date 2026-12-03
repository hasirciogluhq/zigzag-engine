#pragma once

#include "engine/interface/i_engine_to_client.hpp"
#include "engine/interface/i_engine_to_server.hpp"

#include <deque>
#include <map>
#include <unordered_map>

namespace zigzag {

// First byte of every session packet. C = client, S = server. "TCP" / "UDP" is how it travels on network.dll.
enum class ESessionMessage : uint8_t {
    kClientInfo = 1,  // C->S TCP [u32 protocol][u8 resume][u64 token][u32 reliable received][the game's connect data]
    kHello,           // S->C TCP [u32 client id][u64 token][u32 tick][u8 resumed][u32 reliable received]
    kAuth,            // both TCP [the game's bytes]                       only while joining
    kRefuse,          // S->C TCP [u8 EDisconnectReason][text]             the session is over; the connection closes
    kLeave,           // C->S TCP                                          the client ends the session
    kKeepAlive,       // both TCP [u32 reliable received]                  "still here", and an acknowledgement
    kReliable,        // both TCP [u32 sequence][u8 inner type][payload]   numbered: see CReliableChannel
    kSnapshot,        // S->C UDP [u32 acked input][u32 reliable received][replication snapshot]
    kAck,             // C->S UDP [u32 reliable received][replication ack]
    kInput,           // C->S UDP [u32 sequence][bytes]
    kDatagram,        // both UDP [u16 channel][bytes]                     an unreliable game message
    // Inner types of kReliable:
    kMessage,         // [u16 channel][bytes]
    kCommand,         // C->S [text line]
    kPrint,           // S->C [text line]
    kVars,            // S->C [IVars::serializeReplicated bytes]
};

// Reliable messages that survive a reconnect. TCP alone does not: what was in flight when the connection broke is
// gone, and nobody knows what arrived. So each message gets a number, the receiver says which number it has seen
// last (with every snapshot / ack / keep-alive, and in the handshake of a resume), and the sender keeps a message
// until then. After a resume the sender sends again what the other end has not seen; the receiver drops repeats.
class CReliableChannel {
public:
    struct Packet_t {
        uint32_t sequence = 0;
        std::vector<uint8_t> bytes;  // the whole kReliable packet, ready to send
    };

    void reset();
    // Numbers a message and keeps it. Returns the packet to send (valid until the next call).
    const std::vector<uint8_t>& push(ESessionMessage inner, std::span<const uint8_t> payload);
    // The other end has everything up to `sequence`.
    void acknowledge(uint32_t sequence);
    // An incoming number: true = the next one, deliver it; false = seen before.
    [[nodiscard]] bool receive(uint32_t sequence);

    [[nodiscard]] uint32_t received() const { return m_received; }
    [[nodiscard]] const std::deque<Packet_t>& waiting() const { return m_waiting; }

private:
    std::deque<Packet_t> m_waiting;  // sent (or to be sent) and not acknowledged yet, oldest first
    uint32_t m_sent = 0;
    uint32_t m_received = 0;
};

// The server end (IEngineFactory::createServer).
class CEngineServer final : public IEngineToServer {
public:
    [[nodiscard]] bool start(const EngineServerDesc_t& desc, uint16_t port) override;
    void stop() override;
    [[nodiscard]] bool running() const override { return m_running; }

    void beginTick() override;
    void endTick() override;
    [[nodiscard]] uint32_t tick() const override { return m_tick; }
    [[nodiscard]] float tickSeconds() const override { return m_desc.tickSeconds; }
    [[nodiscard]] double time() const override { return m_tick * static_cast<double>(m_desc.tickSeconds); }
    [[nodiscard]] std::optional<ServerEvent_t> nextEvent() override;

    bool accept(ClientId_t client) override;
    void reject(ClientId_t client, const std::string& reason) override;
    bool sendAuth(ClientId_t client, std::span<const uint8_t> data) override;
    [[nodiscard]] std::vector<ClientId_t> joiningClients() const override;

    [[nodiscard]] std::vector<ClientId_t> clients() const override;
    [[nodiscard]] std::size_t clientCount() const override;
    [[nodiscard]] std::optional<ClientInfo_t> clientInfo(ClientId_t client) const override;
    void setClientName(ClientId_t client, const std::string& name) override;
    void kick(ClientId_t client, const std::string& reason) override;

    bool sendMessage(ClientId_t client, uint16_t channel, std::span<const uint8_t> data, EDeliver deliver) override;
    void broadcastMessage(uint16_t channel, std::span<const uint8_t> data, EDeliver deliver) override;
    void print(ClientId_t client, const std::string& text) override;
    void broadcastPrint(const std::string& text) override;
    void ackInput(ClientId_t client, uint32_t sequence) override;

    bool defineComponent(const ComponentDesc_t& desc) override;
    bool setState(NetEntity_t entity, ComponentId_t component, std::span<const uint8_t> data) override;
    void removeState(NetEntity_t entity, ComponentId_t component) override;
    void removeEntity(NetEntity_t entity) override;
    void setEntityVisible(ClientId_t client, NetEntity_t entity, bool visible) override;

    [[nodiscard]] IVars* vars() const override { return m_desc.vars; }
    std::string execute(const std::string& line) override;

private:
    // A session. It outlives its connection: `peer` changes when the client resumes and is 0 while suspended.
    struct Client_t {
        EClientLink link = EClientLink::kJoining;
        PeerId_t peer = 0;
        uint64_t token = 0;  // the secret that proves a returning connection is this client
        std::string name;
        uint32_t connectedTick = 0;
        uint32_t stateSince = 0;   // tick the current `link` state began (joining / suspended timeouts)
        uint32_t lastHeard = 0;    // tick of the last packet from it
        uint32_t resumes = 0;
        uint32_t ackedInput = 0;
        CReliableChannel reliable;
        // sv_resume_auth: a connection that showed the token and waits for the game's accept().
        PeerId_t resumePeer = 0;
        uint32_t resumeReceived = 0;  // what that connection says it has of our reliable messages
    };
    // A transport connection and the session it belongs to (0: it has not introduced itself yet).
    struct Link_t {
        ClientId_t client = 0;
        uint32_t since = 0;
    };

    void defineVarsAndCommands();
    void onPacket(PeerId_t peer, std::span<const uint8_t> packet);
    void onClientInfo(PeerId_t peer, std::span<const uint8_t> body);
    void onReliable(ClientId_t id, Client_t& client, std::span<const uint8_t> body);
    void onConnectionClosed(PeerId_t peer);
    void checkTimeouts();

    void resume(ClientId_t id, PeerId_t peer, uint32_t received);
    void suspend(ClientId_t id);
    // Tells the connection why and closes it. The session, if any, is the caller's business.
    void closeLink(PeerId_t peer, EDisconnectReason reason, const std::string& text);
    // Ends a session for good: closes its connection(s), tells the game, forgets it.
    void finish(ClientId_t id, EDisconnectReason reason, const std::string& text);

    // Numbers a reliable message for a client and sends it if the client is connected. false: the client is gone.
    bool sendReliable(ClientId_t id, ESessionMessage inner, std::span<const uint8_t> payload);
    void sendHello(const Client_t& client, ClientId_t id, bool resumed);
    [[nodiscard]] Client_t* accepted(ClientId_t id);
    [[nodiscard]] const Client_t* accepted(ClientId_t id) const;
    [[nodiscard]] uint32_t ticksOf(const char* secondsVariable) const;
    [[nodiscard]] std::string status() const;

    EngineServerDesc_t m_desc;
    bool m_running = false;
    uint32_t m_tick = 0;
    ClientId_t m_nextClient = 1;
    std::map<ClientId_t, Client_t> m_clients;
    std::unordered_map<PeerId_t, Link_t> m_links;
    std::deque<ServerEvent_t> m_events;
};

// The client end (IEngineFactory::createClient).
class CEngineClient final : public IEngineToClient {
public:
    [[nodiscard]] bool initialize(const EngineClientDesc_t& desc) override;
    [[nodiscard]] bool connect(const std::string& host, uint16_t port, std::span<const uint8_t> connectData) override;
    bool sendAuth(std::span<const uint8_t> data) override;
    bool reconnect() override;
    void setConnectData(std::span<const uint8_t> connectData) override;
    void disconnect() override;
    [[nodiscard]] EClientState state() const override { return m_state; }
    [[nodiscard]] ClientId_t clientId() const override { return m_clientId; }

    void update(double localTime) override;
    [[nodiscard]] std::optional<ClientEvent_t> nextEvent() override;

    bool sendMessage(uint16_t channel, std::span<const uint8_t> data, EDeliver deliver) override;
    bool sendInput(uint32_t sequence, std::span<const uint8_t> data) override;
    bool serverCommand(const std::string& line) override;
    [[nodiscard]] uint32_t ackedInput() const override { return m_ackedInput; }
    [[nodiscard]] uint32_t pendingReliable() const override { return static_cast<uint32_t>(m_reliable.waiting().size()); }

    bool defineComponent(const ComponentDesc_t& desc) override;
    void sample(double localTime, std::vector<ReplicatedRecord_t>& out) const override;
    [[nodiscard]] bool hasSnapshot() const override;
    [[nodiscard]] uint32_t latestTick() const override;
    [[nodiscard]] double serverTime(double localTime) const override;
    [[nodiscard]] float rttSeconds() const override;

    [[nodiscard]] IVars* vars() const override { return m_desc.vars; }
    std::string execute(const std::string& line) override;

private:
    void onPacket(std::span<const uint8_t> packet, double localTime);
    void onHello(std::span<const uint8_t> body);
    void onReliable(std::span<const uint8_t> body);
    void onTransportUp();
    void onTransportDown();
    void tryReconnect();
    void checkSilence();
    bool sendReliable(ESessionMessage inner, std::span<const uint8_t> payload);
    // The session is over: back to kDisconnected, the game is told why.
    void finish(EDisconnectReason reason, const std::string& text);

    EngineClientDesc_t m_desc;
    EClientState m_state = EClientState::kDisconnected;
    std::string m_host;
    uint16_t m_port = 0;
    std::vector<uint8_t> m_connectData;
    ClientId_t m_clientId = 0;
    uint64_t m_token = 0;       // given by the server; shown to resume
    bool m_introduced = false;  // our kClientInfo is on its way on the current connection
    bool m_transportUp = false; // a connection exists (it may still be shaking hands)

    CReliableChannel m_reliable;
    uint32_t m_ackedInput = 0;
    bool m_ackDue = false;
    double m_now = 0.0;
    double m_lastHeard = 0.0;
    bool m_heardStale = false;
    double m_lastKeepAlive = 0.0;
    int m_attempts = 0;
    double m_nextAttempt = 0.0;
    std::deque<ClientEvent_t> m_events;
};

// Variables both ends know.
void defineSharedVars(IVars* vars);

}  // namespace zigzag
