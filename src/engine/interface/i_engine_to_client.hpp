#pragma once

#include "engine/interface/i_network.hpp"
#include "engine/interface/i_replication.hpp"
#include "engine/interface/session_types.hpp"

#include <optional>
#include <string>
#include <vector>

namespace zigzag {

// IEngineToClient (from IEngineFactory::createClient, engine.dll): everything the engine does for client-side game
// code that talks to a server (the other end of IEngineToServer; read that header for how joining and resuming work).
//
// Start: client->initialize(desc); client->defineComponent(...); client->connect(host, port, connectData).
// One frame of a client:
//   client->update(now);                        // variables commit, network is read, snapshots are acknowledged
//   while (auto event = client->nextEvent())    // see EClientEvent
//       ...
//   sequence = prediction->predict(input); client->sendInput(sequence, input);
//   prediction->reconcile(client->ackedInput(), <own state from the newest snapshot>);
//   client->sample(now, records);               // everyone else, interpolated
//
// Who we are is the game's business: connect() carries whatever bytes the game's server wants to see (a platform
// ticket, a launcher token, a name), and sendAuth() / kAuth carry any further exchange before the server decides.
//
// When the connection breaks (or the server is silent for cl_timeout seconds) the session is not over:
//   kConnectionLost   state() is kReconnecting; the last known world keeps being sampled; reliable messages sent
//                     now wait; the engine reconnects by itself (cl_reconnect) or the game calls reconnect()
//   kReconnected      same clientId(); nothing reliable was lost in either direction
//   kDisconnected     only when it is really over: reason + text
//
// Variables: cl_timeout 10, cl_reconnect 1, cl_reconnect_attempts 10, cl_reconnect_delay 1.0,
//            net_reliable_buffer 1024, sv_cheats (the server's value).

struct EngineClientDesc_t {
    INetwork* network = nullptr;                // from NetworkFactory001, not yet connected
    IVars* vars = nullptr;                      // from VarsFactory001 (the client's own set)
    IReplicationClient* replication = nullptr;  // from ReplicationFactory001, same tick length as the server
    uint32_t protocol = 1;                      // must equal the server's
};

enum class EClientState : uint8_t { kDisconnected, kConnecting, kConnected, kReconnecting };

enum class EClientEvent : uint8_t {
    kAuth,            // data: bytes from the server while we are still joining (IEngineToServer::sendAuth)
    kConnected,       // the server accepted us
    kConnectionLost,  // the connection broke; a resume is being tried
    kReconnected,     // the session continues
    kDisconnected,    // the session is over: reason + text
    kMessage,         // channel + data: a game message
    kPrint,           // text: a line for the console / chat
};

struct ClientEvent_t {
    EClientEvent type = EClientEvent::kMessage;
    uint16_t channel = 0;
    EDisconnectReason reason = EDisconnectReason::kLeft;
    std::vector<uint8_t> data;
    std::string text;
};

class IEngineToClient {
public:
    virtual ~IEngineToClient() = default;

    // --- connection ---
    // Once, before anything else: takes the pieces and defines the variables. false: something is missing,
    // or a session is open.
    [[nodiscard]] virtual bool initialize(const EngineClientDesc_t& desc) = 0;
    // Starts a new session. connectData: opaque bytes for the game's server code (its kClientConnecting event).
    // Never blocks. false: could not even start. true: connecting; kConnected or kDisconnected (also when the
    // server cannot be reached) follows as an event.
    [[nodiscard]] virtual bool connect(const std::string& host, uint16_t port, std::span<const uint8_t> connectData = {}) = 0;
    // More opaque bytes while joining (the answer to a kAuth event). false: not joining.
    virtual bool sendAuth(std::span<const uint8_t> data) = 0;
    // While kReconnecting: try again now (and start over counting attempts). false: nothing to resume.
    virtual bool reconnect() = 0;
    // New bytes to show the server when resuming (a ticket that expires); default: the ones given to connect().
    virtual void setConnectData(std::span<const uint8_t> connectData) = 0;
    // Ends the session and tells the server so (it will not wait for us).
    virtual void disconnect() = 0;
    [[nodiscard]] virtual EClientState state() const = 0;
    [[nodiscard]] virtual ClientId_t clientId() const = 0;  // ours on the server; 0 without a session

    // --- every frame ---
    // localTime: the client's own clock in seconds (must only go forward).
    virtual void update(double localTime) = 0;
    [[nodiscard]] virtual std::optional<ClientEvent_t> nextEvent() = 0;

    // --- traffic to the server ---
    // kReliable: delivered once and in order, also across a reconnect (allowed while kReconnecting: it waits).
    // kUnreliable: now or never.
    virtual bool sendMessage(uint16_t channel, std::span<const uint8_t> data, EDeliver deliver) = 0;
    // One input (unreliable). The sequence comes from IPrediction::predict, or is any number that only goes up.
    virtual bool sendInput(uint32_t sequence, std::span<const uint8_t> data) = 0;
    // A console line for the server (reliable; it arrives there as a kCommand event).
    virtual bool serverCommand(const std::string& line) = 0;
    // Newest input sequence the server's state includes.
    [[nodiscard]] virtual uint32_t ackedInput() const = 0;
    // Reliable messages the server has not confirmed yet.
    [[nodiscard]] virtual uint32_t pendingReliable() const = 0;

    // --- replicated state (see IReplicationClient; these go to the one in the description) ---
    virtual bool defineComponent(const ComponentDesc_t& desc) = 0;
    virtual void sample(double localTime, std::vector<ReplicatedRecord_t>& out) const = 0;
    [[nodiscard]] virtual bool hasSnapshot() const = 0;
    [[nodiscard]] virtual uint32_t latestTick() const = 0;
    [[nodiscard]] virtual double serverTime(double localTime) const = 0;
    [[nodiscard]] virtual float rttSeconds() const = 0;

    // --- console ---
    [[nodiscard]] virtual IVars* vars() const = 0;
    virtual std::string execute(const std::string& line) = 0;
};

}  // namespace zigzag
