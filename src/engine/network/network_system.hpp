#pragma once

#include "engine/interface/i_network.hpp"
#include "engine/network/api.hpp"

#include <atomic>
#include <chrono>
#include <coroutine>
#include <memory>
#include <cstdint>
#include <deque>
#include <optional>
#include <random>
#include <unordered_map>
#include <vector>

namespace zigzag {

// The net_fake_* variables every kind of network follows (INetwork::bindVars).
void defineConditionVars(IVars &vars);
[[nodiscard]] NetConditions_t readConditions(const IVars &vars);

// Socket handle (RAII). Platform differences are in network_system.cpp.
class CSocketFd {
public:
  CSocketFd() = default;
  explicit CSocketFd(int fd) : m_fd(fd) {}
  CSocketFd(const CSocketFd &) = delete;
  CSocketFd &operator=(const CSocketFd &) = delete;
  CSocketFd(CSocketFd &&other) noexcept : m_fd(other.release()) {}
  CSocketFd &operator=(CSocketFd &&other) noexcept;
  ~CSocketFd();

  [[nodiscard]] int get() const { return m_fd; }
  [[nodiscard]] bool valid() const { return m_fd >= 0; }
  int release();
  void reset();

private:
  int m_fd = -1;
};

// A connection to one end: TCP (kReliable) + the UDP path to that end (kUnreliable).
// Wire format: TCP = [u32 length][data]; UDP = [u32 token][data] (when data is empty it is a
// bind request/acknowledgement).
struct Connection_t {
  CSocketFd tcp;
  std::vector<uint8_t> in;  // incoming TCP bytes not yet split into frames
  std::vector<uint8_t> out; // outgoing TCP bytes not yet written
  uint32_t token =
      0; // identity of UDP packets; the server gives it during the TCP handshake
  uint32_t udpAddress = 0; // server side: the peer's UDP address (network byte order)
  uint16_t udpPort = 0;
  bool udpBound = false; // UDP path established (bind request acknowledged)
  bool broken = false; // write error or outgoing buffer full: pump() removes it
  bool connecting = false; // client: the TCP connection is still being opened
  // The handshake is done: user data may flow. Until then only handshake frames travel.
  bool ready = false;
  std::chrono::steady_clock::time_point opened{};
  // Encryption (NetEncryption_t). `secure`: the keys are set, every frame and datagram is sealed.
  bool secure = false;
  ExchangeKeys_t exchange; // our half of the key exchange, until the keys are derived
  SessionKeys_t keys;
  // Message counters, used as nonces: never repeated for one key. TCP keeps its order, so both ends count
  // alike; a datagram carries its counter, and the receiver refuses one it has seen (replay).
  uint64_t tcpOut = 0;
  uint64_t tcpIn = 0;
  uint64_t udpOut = 0;
  uint64_t udpNewest = 0; // highest datagram counter accepted
  uint64_t udpSeen = 0;   // bit i: counter (udpNewest - i) was accepted
};

// A client on the server.
struct Client_t {
  PeerId_t id = 0;
  Connection_t connection;
};

// TCP + UDP, one port. Interface: INetwork (Network001).
//
// Client: if `m_connection` is set, it is connected to the server.
// Server: `m_clients` holds every client and its connection. It listens on TCP and binds UDP
// on the same port. Handshake: the server sends [peer id, token] in the first TCP frame of an
// accepted connection. The client sends the token over UDP (bind request); the server maps the
// UDP address and acknowledges it. After that, kUnreliable packets travel over UDP.
class NETWORK_API CNetworkSystem final : public INetwork {
public:
  CNetworkSystem() = default;
  ~CNetworkSystem() override;

  [[nodiscard]] bool listen(uint16_t port) override;
  [[nodiscard]] bool connect(const std::string &host, uint16_t port) override;
  void shutdown() override;
  void disconnect(PeerId_t peer) override;
  [[nodiscard]] bool connected() const override {
    return m_connection.has_value() && m_connection->ready;
  }

  void setConditions(const NetConditions_t &conditions) override {
    m_conditions = conditions;
  }
  void bindVars(IVars *vars) override;
  void setEncryption(const NetEncryption_t &encryption) override {
    m_encryption = encryption;
  }
  [[nodiscard]] std::optional<CryptoKey_t> serverIdentity() const override {
    return m_serverIdentity;
  }

  [[nodiscard]] bool send(PeerId_t peer, std::span<const uint8_t> data,
                          EDeliver deliver) override;
  void broadcast(std::span<const uint8_t> data, EDeliver deliver) override;

  void pump() override;
  [[nodiscard]] bool hasEvent() const override { return !m_events.empty(); }
  [[nodiscard]] std::optional<NetEvent_t> nextEvent() override;
  [[nodiscard]] PeerId_t localPeer() const override { return m_localPeer; }

  void setWaiter(std::coroutine_handle<> waiter) override { m_waiter = waiter; }

private:
  // A packet held back by NetConditions_t.
  struct Delayed_t {
    std::chrono::steady_clock::time_point release;
    PeerId_t peer = 0;
    EDeliver deliver = EDeliver::kReliable;
    std::vector<uint8_t> data;
  };

  [[nodiscard]] bool sendNow(PeerId_t peer, std::span<const uint8_t> data,
                             EDeliver deliver);
  void releaseDelayed();
  [[nodiscard]] Connection_t *findConnection(PeerId_t peer);
  void acceptClients();
  // Reads and writes one connection. false: the connection dropped or broke.
  [[nodiscard]] bool service(PeerId_t peer, Connection_t &connection);
  [[nodiscard]] bool readTcp(PeerId_t peer, Connection_t &connection);
  [[nodiscard]] bool extractFrames(PeerId_t peer, Connection_t &connection);
  void onFrame(PeerId_t peer, Connection_t &connection,
               std::span<const uint8_t> frame);
  void readUdp();
  void onDatagram(uint32_t token, std::span<const uint8_t> payload,
                  uint32_t fromAddress, uint16_t fromPort);
  void sendBindRequest();
  [[nodiscard]] bool sendReliable(Connection_t &connection,
                                  std::span<const uint8_t> data);
  [[nodiscard]] bool sendUnreliable(Connection_t &connection,
                                    std::span<const uint8_t> data);
  // Sends a [token][data] datagram (server: to the connection's UDP address, client: to the server).
  [[nodiscard]] bool writeDatagram(Connection_t &connection,
                                   std::span<const uint8_t> payload);
  // Puts one [u32 length][bytes] frame on the TCP stream as it is.
  [[nodiscard]] bool writeFrame(Connection_t &connection,
                                std::span<const uint8_t> bytes);
  // Handshake. Plain: the server's first frame is [0][peer id][token]. Encrypted: the server sends
  // [1][its exchange key][u8 has identity][identity public key][signature of the exchange key], the
  // client answers [its exchange key], and the server's [peer id][token] follows encrypted.
  void sendServerHello(PeerId_t id, Connection_t &connection);
  void onServerHello(Connection_t &connection, std::span<const uint8_t> frame);
  void onClientKey(PeerId_t peer, Connection_t &connection,
                   std::span<const uint8_t> frame);
  [[nodiscard]] bool handshakeExpired(const Connection_t &connection) const;
  // connect() in steps, none of which waits: name lookup (a job), TCP connect (polled), handshake.
  void followLookup();
  [[nodiscard]] bool beginConnect(uint32_t address, uint16_t port);
  [[nodiscard]] bool followConnect(Connection_t &connection);
  [[nodiscard]] bool flush(Connection_t &connection);
  void dropClient(PeerId_t id);
  void dropConnection();
  void pushEvent(NetEvent_t event);
  void wakeWaiter();
  [[nodiscard]] uint32_t makeToken() const;

  // Server
  CSocketFd m_listener;
  std::unordered_map<PeerId_t, Client_t> m_clients;
  std::unordered_map<uint32_t, PeerId_t> m_tokens; // UDP token -> client
  PeerId_t m_nextPeer = 1;
  // Client
  // A host name being looked up on a worker. Shared with that job: it may finish after this network is gone.
  struct Lookup_t {
    std::atomic<bool> done{false};
    bool found = false;
    uint32_t address = 0; // network byte order
    uint16_t port = 0;
  };
  std::shared_ptr<Lookup_t> m_lookup;
  std::optional<Connection_t> m_connection;
  PeerId_t m_localPeer = 0; // 0 until the handshake completes
  std::chrono::steady_clock::time_point m_lastBindRequest{};
  // Common
  CSocketFd m_udp;
  std::deque<NetEvent_t> m_events;
  std::coroutine_handle<> m_waiter;
  NetEncryption_t m_encryption;
  std::optional<CryptoKey_t> m_serverIdentity; // client: proven by the server
  // Test conditions
  NetConditions_t m_conditions;
  IVars *m_vars = nullptr;
  std::deque<Delayed_t> m_delayed;
  std::minstd_rand m_random{12345};
};

} // namespace zigzag
