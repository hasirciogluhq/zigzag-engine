#pragma once

#include "engine/interface/i_crypto.hpp"

#include <coroutine>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace zigzag {

// network.dll interface. Carries only bytes (what they mean and whether they are compressed is the game's business). TCP and UDP use the SAME port:
//  kReliable   -> TCP (guaranteed, ordered)
//  kUnreliable -> UDP (not guaranteed, unordered; may be lost)
enum class EDeliver : uint8_t { kReliable, kUnreliable };

enum class ENetEvent : uint8_t {
    kConnected,     // peer connected (on the client: handshake with the server finished)
    kDisconnected,  // peer left
    kPacket,        // data arrived
};

using PeerId_t = uint32_t;  // 0 is invalid
// On the client, the only remote end is the server; it is addressed with this id and it appears in events.
inline constexpr PeerId_t kServerPeer = 0xFFFFFFFFu;
// Packets larger than this can only be sent with kReliable (UDP is not fragmented here, so stay under the MTU).
inline constexpr std::size_t kMaxUnreliableSize = 1200;

struct NetEvent_t {
    ENetEvent type = ENetEvent::kPacket;
    PeerId_t peer = 0;
    EDeliver deliver = EDeliver::kReliable;
    std::vector<uint8_t> data;  // only for kPacket
};

class IVars;

// A worse connection on purpose, for testing netcode on one machine. Applied to what THIS end sends.
struct NetConditions_t {
    float lagMs = 0.0f;     // every packet leaves this much later
    float jitterMs = 0.0f;  // kUnreliable: plus a random 0..jitter (so packets can overtake each other)
    float loss = 0.0f;      // kUnreliable: chance 0..1 that a packet is never sent
};

// Encryption of a connection. With `crypto` set, each connection starts with a key exchange and from then on every
// reliable packet and every datagram is encrypted and protected against change, replay and forgery; both ends
// must turn it on (an encrypted end refuses a plain one and the other way round).
// Encryption alone hides the traffic but does not tell the client WHO it is talking to. For that the server
// shows an identity: it signs the key exchange with `identity`, and the client either pins the public half
// (`expectedServer`) or reads it with INetwork::serverIdentity() and decides itself (trust on first use, a list
// from a master server, ...). How the public key reaches the client is the game's business.
struct NetEncryption_t {
    ICrypto* crypto = nullptr;                  // from Crypto001; nullptr = plain
    std::optional<CryptoKey_t> identity;        // server: its long-term secret signing key (ICrypto::signKeys)
    std::optional<CryptoKey_t> expectedServer;  // client: connect only to the server with this public key
};

class INetwork {
public:
    virtual ~INetwork() = default;

    // Before listen() / connect(); stays through shutdown().
    virtual void setEncryption(const NetEncryption_t& encryption) = 0;
    // Client, once connected: the public key the server proved to own (nullopt: plain, or it showed none).
    [[nodiscard]] virtual std::optional<CryptoKey_t> serverIdentity() const = 0;

    virtual void setConditions(const NetConditions_t& conditions) = 0;
    // Defines net_fake_lag_ms, net_fake_jitter_ms and net_fake_loss on `vars` and follows them from then on
    // (they replace setConditions). nullptr stops following.
    virtual void bindVars(IVars* vars) = 0;

    // Server: listens on TCP on the given port + binds UDP to the same port.
    [[nodiscard]] virtual bool listen(uint16_t port) = 0;
    // Client: starts connecting to the server (TCP, and UDP on the same port). Never blocks: a host name is looked
    // up on a worker thread (threads.dll) and the connection is followed up in pump().
    // false: could not even start. true: the outcome arrives as an event, kConnected or kDisconnected (no such
    // host, nobody listening, handshake refused).
    [[nodiscard]] virtual bool connect(const std::string& host, uint16_t port) = 0;
    virtual void shutdown() = 0;
    virtual void disconnect(PeerId_t peer) = 0;
    // Client: whether the server connection is up (handshake done). Always false on the server (clients are
    // reported through events).
    [[nodiscard]] virtual bool connected() const = 0;

    // false: could not send (no peer, UDP not bound yet, packet too large for kUnreliable).
    [[nodiscard]] virtual bool send(PeerId_t peer, std::span<const uint8_t> data, EDeliver deliver) = 0;
    virtual void broadcast(std::span<const uint8_t> data, EDeliver deliver) = 0;

    // Reads/writes the sockets and queues events. Called once per tick; does not block.
    virtual void pump() = 0;
    [[nodiscard]] virtual bool hasEvent() const = 0;
    [[nodiscard]] virtual std::optional<NetEvent_t> nextEvent() = 0;
    // Client: own peer id after connect() (the server also uses it as the player id).
    [[nodiscard]] virtual PeerId_t localPeer() const = 0;

    // Coroutine support (see engine/interface/network_task.hpp): when an event arrives, pump() resumes this coroutine.
    // Only one waiter at a time.
    virtual void setWaiter(std::coroutine_handle<> waiter) = 0;
};

// A combined network (INetworkFactory::createCombined) marks the ids of its loopback peers with this bit.
inline constexpr PeerId_t kLocalPeerBit = 0x80000000u;

// Network instances are created per user: a server and a client in one process each get their own.
// The factory owns them until the module exits (no ownership transfer).
//
// A game that is its own server (single player, the host of a listen server):
//   INetwork* hostLink = factory->createLoopback();                                   // the host's own client
//   INetwork* serverNet = factory->createCombined(factory->createLoopback(), factory->createNetwork());
//   server: listen(port) on serverNet;  local client: connect("", port) on hostLink;  others: sockets as usual.
// Single player needs no sockets at all: give the server a createLoopback() instead of the combined one.
class INetworkFactory {
public:
    virtual ~INetworkFactory() = default;
    // Sockets: TCP + UDP on one port.
    [[nodiscard]] virtual INetwork* createNetwork() = 0;
    // Inside this process only: no socket, no port of the operating system, nothing leaves the process. The number
    // given to listen() / connect() only pairs the two ends (its own number space; the host name is ignored).
    // Same events and the same answers as sockets; both kinds of delivery arrive and stay in order, unless
    // NetConditions_t says otherwise. Encryption is not applied (the bytes never leave the process's memory).
    [[nodiscard]] virtual INetwork* createLoopback() = 0;
    // One server-side INetwork over two: `local` for the host's own client, `remote` for everybody else.
    // listen() opens both on the same number, events come as one stream, ids of local peers carry kLocalPeerBit.
    // Encryption applies to `remote`. It cannot connect().
    [[nodiscard]] virtual INetwork* createCombined(INetwork* local, INetwork* remote) = 0;
};

inline constexpr char kNetworkFactoryInterface[] = "NetworkFactory001";

}  // namespace zigzag
