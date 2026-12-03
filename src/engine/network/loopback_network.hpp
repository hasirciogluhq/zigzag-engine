#pragma once

#include "engine/interface/i_network.hpp"

#include <chrono>
#include <coroutine>
#include <deque>
#include <random>
#include <unordered_map>

namespace zigzag {

// INetwork inside one process: no socket, no port in the operating system, nothing leaves the process.
// For a game that is its own server (single player, the host of a listen server): the local client talks to the
// built-in server through this, while remote players use a CNetworkSystem next to it.
//
// The two ends find each other by the number given to listen() / connect(); the host name is ignored. A packet is
// handed to the other end's inbox as it is and becomes an event at that end's next pump(), so user code sees
// the same events in the same order as over sockets. kReliable and kUnreliable both arrive, in order, unless
// NetConditions_t says otherwise. Encryption is not applied: the bytes never leave the process's memory.
// Main thread only, like every INetwork.
class CLoopbackNetwork final : public INetwork {
public:
    CLoopbackNetwork() = default;
    CLoopbackNetwork(const CLoopbackNetwork&) = delete;
    CLoopbackNetwork& operator=(const CLoopbackNetwork&) = delete;
    ~CLoopbackNetwork() override;

    void setEncryption(const NetEncryption_t&) override {}
    [[nodiscard]] std::optional<CryptoKey_t> serverIdentity() const override { return std::nullopt; }

    void setConditions(const NetConditions_t& conditions) override { m_conditions = conditions; }
    void bindVars(IVars* vars) override;

    [[nodiscard]] bool listen(uint16_t port) override;
    [[nodiscard]] bool connect(const std::string& host, uint16_t port) override;
    void shutdown() override;
    void disconnect(PeerId_t peer) override;
    [[nodiscard]] bool connected() const override { return m_connected; }

    [[nodiscard]] bool send(PeerId_t peer, std::span<const uint8_t> data, EDeliver deliver) override;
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

    // The other end of `peer` and the id this end has there (0: no such peer).
    [[nodiscard]] CLoopbackNetwork* remoteOf(PeerId_t peer) const;
    [[nodiscard]] PeerId_t idAt(const CLoopbackNetwork* remote, PeerId_t peer) const;
    void deliver(PeerId_t peer, std::span<const uint8_t> data, EDeliver deliver);
    void releaseDelayed(bool all, PeerId_t onlyPeer);
    // Forgets the link without telling the other end (it called us, or it is gone).
    void forget(PeerId_t peer);

    // Server
    uint16_t m_port = 0;  // 0: not listening
    std::unordered_map<PeerId_t, CLoopbackNetwork*> m_clients;
    PeerId_t m_nextPeer = 1;
    // Client
    CLoopbackNetwork* m_server = nullptr;
    PeerId_t m_localPeer = 0;
    bool m_connected = false;  // the user has heard kConnected
    // Common
    std::deque<NetEvent_t> m_inbox;   // put here by the other end; become events at the next pump()
    std::deque<NetEvent_t> m_events;
    std::coroutine_handle<> m_waiter;
    NetConditions_t m_conditions;
    IVars* m_vars = nullptr;
    std::deque<Delayed_t> m_delayed;
    std::minstd_rand m_random{12345};
};

// Two server-side networks behind one INetwork: `local` (the loopback the host's own client uses) and `remote`
// (sockets, for everybody else). The user sees one stream of events and one set of peer ids; ids of local peers
// carry kLocalPeerBit so the two never collide. Server side only: connect() is refused.
class CCombinedNetwork final : public INetwork {
public:
    CCombinedNetwork(INetwork* local, INetwork* remote) : m_local(local), m_remote(remote) {}

    void setEncryption(const NetEncryption_t& encryption) override { m_remote->setEncryption(encryption); }
    [[nodiscard]] std::optional<CryptoKey_t> serverIdentity() const override { return std::nullopt; }
    void setConditions(const NetConditions_t& conditions) override;
    void bindVars(IVars* vars) override;

    [[nodiscard]] bool listen(uint16_t port) override;
    [[nodiscard]] bool connect(const std::string& host, uint16_t port) override;
    void shutdown() override;
    void disconnect(PeerId_t peer) override;
    [[nodiscard]] bool connected() const override { return false; }

    [[nodiscard]] bool send(PeerId_t peer, std::span<const uint8_t> data, EDeliver deliver) override;
    void broadcast(std::span<const uint8_t> data, EDeliver deliver) override;

    void pump() override;
    [[nodiscard]] bool hasEvent() const override { return !m_events.empty(); }
    [[nodiscard]] std::optional<NetEvent_t> nextEvent() override;
    [[nodiscard]] PeerId_t localPeer() const override { return 0; }

    void setWaiter(std::coroutine_handle<> waiter) override { m_waiter = waiter; }

private:
    INetwork* m_local;
    INetwork* m_remote;
    std::deque<NetEvent_t> m_events;
    std::coroutine_handle<> m_waiter;
};

}  // namespace zigzag
