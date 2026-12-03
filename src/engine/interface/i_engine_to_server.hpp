#pragma once

#include "engine/interface/i_network.hpp"
#include "engine/interface/i_replication.hpp"
#include "engine/interface/session_types.hpp"

#include <optional>
#include <string>
#include <vector>

namespace zigzag {

// IEngineToServer (from IEngineFactory::createServer, engine.dll): everything the engine does for server-side game
// code, in one place.
// It owns the server end of a session: it listens, takes clients through the handshake, hands their inputs /
// messages / commands to the game as events, sends the replicated state as snapshots every tick, keeps
// kReplicated variables the same on every client, and keeps a client's session alive across a broken connection.
// The client end is IEngineToClient. Both live in engine.dll and run on network.dll, vars.dll and replication.dll.
// A process may hold both (a game that is its own server): give the two ends loopback networks
// (INetworkFactory::createLoopback) and they talk without sockets.
//
// One tick of a server:
//   server->beginTick();                       // variables commit, network is read, timeouts are checked
//   while (auto event = server->nextEvent())   // see EServerEvent
//       ...
//   simulate; server->setState(...) for what changed; server->ackInput(client, sequence)
//   server->endTick();                         // snapshots go out
//
// JOINING: who may join is the game's decision, not the engine's. The engine checks only the protocol version
// and the player limit. A joining client arrives as kClientConnecting with the bytes it sent along (a platform
// ticket, a launcher token, a name, nothing: the engine does not look). It waits until the game calls accept() or
// reject(); meanwhile both sides may exchange more opaque bytes with sendAuth(), and the game may take its time.
// Nobody answering within sv_connect_timeout seconds is a refusal.
//
// A BROKEN CONNECTION is not the end of a client. Its life:
//   kClientConnecting -> accept() -> kClientConnected
//        ... connection breaks, or nothing is heard for sv_timeout seconds ...
//   kClientSuspended          the ClientId_t, its name, visibility and input sequence are kept; the game should
//                             keep its player (freeze it, hand it to a bot, whatever its rules say)
//        ... the client comes back within sv_reconnect_grace seconds with the secret token it got on joining ...
//   kClientResumed            same ClientId_t; it gets a full snapshot, every reliable message it missed, in order,
//                             and the server gets every reliable message the client could not deliver
//        ... or it does not come back ...
//   kClientDisconnected       gone for good (also after a clean leave, a kick, a reject): the game cleans up
// With sv_resume_auth 1 a returning client is first shown to the game again (kClientConnecting with
// `resuming` set and fresh connect data) and resumes on accept(); reject() ends the session.
//
// Reliable game messages, prints and variable changes are numbered and acknowledged, so none is lost or doubled
// by a reconnect. While a client is suspended they wait (up to net_reliable_buffer of them).
//
// Variables (on the IVars in the description):
//   sv_maxclients 16         clients at once (suspended ones keep their place)
//   sv_connect_timeout 10    seconds a joining client may wait for accept() / reject()
//   sv_timeout 10            seconds of silence before a client counts as lost
//   sv_reconnect_grace 30    seconds a suspended client is kept (0 = a broken connection ends the session)
//   sv_resume_auth 0         1 = the game must accept() a returning client again
//   sv_snapshot_interval 1   a snapshot every N ticks
//   sv_cheats 0              replicated; lets kCheat variables be changed on the server and on its clients
//   net_reliable_buffer 1024 reliable messages that may wait for one client
// Console commands: status, kick <client> [reason], say <text>.

struct EngineServerDesc_t {
    INetwork* network = nullptr;                // from NetworkFactory001, not yet listening
    IVars* vars = nullptr;                      // from VarsFactory001
    IReplicationServer* replication = nullptr;  // from ReplicationFactory001, made with the same vars and tick length
    float tickSeconds = 1.0f / 64.0f;
    uint32_t protocol = 1;  // the game's own version number: clients with another one are refused
};

enum class EServerEvent : uint8_t {
    kClientConnecting,    // data = the client's connect data; answer with accept() or reject(). `resuming`: see above
    kAuth,                // data = more bytes from a client that is still joining (IEngineToClient::sendAuth)
    kClientConnected,     // accepted: from now on it gets snapshots and may send inputs / messages / commands
    kClientSuspended,     // its connection is gone; it may come back
    kClientResumed,       // it came back
    kClientDisconnected,  // gone for good: reason + text
    kInput,               // sequence + data: one input of that client (unreliable: some never arrive, some arrive late)
    kMessage,             // channel + data: a game message
    kCommand,             // text: a console line the client sent for the server to judge
};

struct ServerEvent_t {
    EServerEvent type = EServerEvent::kMessage;
    ClientId_t client = 0;
    uint32_t sequence = 0;
    uint16_t channel = 0;
    bool resuming = false;
    EDisconnectReason reason = EDisconnectReason::kLeft;
    std::vector<uint8_t> data;
    std::string text;
};

enum class EClientLink : uint8_t { kJoining, kConnected, kSuspended };

struct ClientInfo_t {
    ClientId_t id = 0;
    EClientLink link = EClientLink::kJoining;
    std::string name;             // a label the game gave with setClientName (shown by `status`); empty otherwise
    uint32_t connectedTick = 0;
    uint32_t resumes = 0;         // how often it came back
    uint32_t ackedInput = 0;      // last value given to ackInput()
    uint32_t pendingReliable = 0; // reliable messages it has not confirmed yet
    ReplicationStats_t snapshot;  // the last snapshot sent to this client
};

class IEngineToServer {
public:
    virtual ~IEngineToServer() = default;

    // --- lifecycle ---
    [[nodiscard]] virtual bool start(const EngineServerDesc_t& desc, uint16_t port) = 0;
    virtual void stop() = 0;
    [[nodiscard]] virtual bool running() const = 0;

    // --- the tick ---
    virtual void beginTick() = 0;
    virtual void endTick() = 0;
    [[nodiscard]] virtual uint32_t tick() const = 0;
    [[nodiscard]] virtual float tickSeconds() const = 0;
    [[nodiscard]] virtual double time() const = 0;  // tick * tickSeconds
    [[nodiscard]] virtual std::optional<ServerEvent_t> nextEvent() = 0;

    // --- joining (the game decides) ---
    // false: no such joining client, or the server is full (then the client is refused).
    virtual bool accept(ClientId_t client) = 0;
    virtual void reject(ClientId_t client, const std::string& reason) = 0;
    // Opaque bytes to a client that is still joining; it sees them as a kAuth event.
    virtual bool sendAuth(ClientId_t client, std::span<const uint8_t> data) = 0;
    [[nodiscard]] virtual std::vector<ClientId_t> joiningClients() const = 0;

    // --- clients ---
    [[nodiscard]] virtual std::vector<ClientId_t> clients() const = 0;  // accepted: connected and suspended
    [[nodiscard]] virtual std::size_t clientCount() const = 0;
    [[nodiscard]] virtual std::optional<ClientInfo_t> clientInfo(ClientId_t client) const = 0;
    virtual void setClientName(ClientId_t client, const std::string& name) = 0;
    // Ends the session of a connected or suspended client for good.
    virtual void kick(ClientId_t client, const std::string& reason) = 0;

    // --- traffic to clients ---
    // Game messages: the channel is the game's own message type.
    // kReliable: delivered once and in order, also across a reconnect (it waits while the client is suspended).
    // kUnreliable: now or never. false: no such client, suspended, or too large for one datagram.
    virtual bool sendMessage(ClientId_t client, uint16_t channel, std::span<const uint8_t> data, EDeliver deliver) = 0;
    virtual void broadcastMessage(uint16_t channel, std::span<const uint8_t> data, EDeliver deliver) = 0;
    // A line for the client's console / chat (reliable).
    virtual void print(ClientId_t client, const std::string& text) = 0;
    virtual void broadcastPrint(const std::string& text) = 0;
    // "The state I am sending includes this client's inputs up to `sequence`": travels with the next snapshots,
    // and is what the client's prediction reconciles against.
    virtual void ackInput(ClientId_t client, uint32_t sequence) = 0;

    // --- replicated state (see IReplicationServer; these go to the one in the description) ---
    virtual bool defineComponent(const ComponentDesc_t& desc) = 0;
    virtual bool setState(NetEntity_t entity, ComponentId_t component, std::span<const uint8_t> data) = 0;
    virtual void removeState(NetEntity_t entity, ComponentId_t component) = 0;
    virtual void removeEntity(NetEntity_t entity) = 0;
    virtual void setEntityVisible(ClientId_t client, NetEntity_t entity, bool visible) = 0;

    // --- console ---
    [[nodiscard]] virtual IVars* vars() const = 0;
    virtual std::string execute(const std::string& line) = 0;
};

}  // namespace zigzag
