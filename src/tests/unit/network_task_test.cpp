#include "engine/interface/network_task.hpp"

#include <gtest/gtest.h>

#include <deque>

namespace {

using namespace zigzag;

// INetwork with no sockets: the test queues events by hand; pump() resumes the waiting coroutine like the real one.
class CFakeNetwork final : public INetwork {
public:
    void push(ENetEvent type, PeerId_t peer) { m_events.push_back(NetEvent_t{.type = type, .peer = peer}); }

    void setConditions(const NetConditions_t&) override {}
    void bindVars(IVars*) override {}
    void setEncryption(const NetEncryption_t&) override {}
    [[nodiscard]] std::optional<CryptoKey_t> serverIdentity() const override { return std::nullopt; }
    [[nodiscard]] bool listen(uint16_t) override { return true; }
    [[nodiscard]] bool connect(const std::string&, uint16_t) override { return true; }
    void shutdown() override {}
    void disconnect(PeerId_t) override {}
    [[nodiscard]] bool connected() const override { return false; }
    [[nodiscard]] bool send(PeerId_t, std::span<const uint8_t>, EDeliver) override { return true; }
    void broadcast(std::span<const uint8_t>, EDeliver) override {}

    void pump() override {
        while (!m_events.empty() && m_waiter) {
            std::exchange(m_waiter, nullptr).resume();
        }
    }
    [[nodiscard]] bool hasEvent() const override { return !m_events.empty(); }
    [[nodiscard]] std::optional<NetEvent_t> nextEvent() override {
        if (m_events.empty()) {
            return std::nullopt;
        }
        NetEvent_t event = std::move(m_events.front());
        m_events.pop_front();
        return event;
    }
    [[nodiscard]] PeerId_t localPeer() const override { return 0; }
    void setWaiter(std::coroutine_handle<> waiter) override { m_waiter = waiter; }

    [[nodiscard]] bool hasWaiter() const { return m_waiter != nullptr; }

private:
    std::deque<NetEvent_t> m_events;
    std::coroutine_handle<> m_waiter;
};

net::Task collect(INetwork& network, std::vector<PeerId_t>& seen) {
    while (true) {
        const NetEvent_t event = co_await net::nextEvent(network);
        seen.push_back(event.peer);
    }
}

TEST(NetworkTask, StartsImmediatelyAndWaitsForTheFirstEvent) {
    CFakeNetwork network;
    std::vector<PeerId_t> seen;
    collect(network, seen);
    EXPECT_TRUE(network.hasWaiter());
    EXPECT_TRUE(seen.empty());
}

TEST(NetworkTask, PumpResumesItOncePerEventInOrder) {
    CFakeNetwork network;
    std::vector<PeerId_t> seen;
    collect(network, seen);

    network.push(ENetEvent::kConnected, 1);
    network.push(ENetEvent::kPacket, 2);
    network.push(ENetEvent::kDisconnected, 3);
    network.pump();

    EXPECT_EQ(seen, (std::vector<PeerId_t>{1, 2, 3}));
    EXPECT_TRUE(network.hasWaiter());  // waiting for the next one again
    EXPECT_FALSE(network.hasEvent());
}

TEST(NetworkTask, AlreadyQueuedEventsAreTakenWithoutWaiting) {
    CFakeNetwork network;
    network.push(ENetEvent::kConnected, 7);
    std::vector<PeerId_t> seen;
    collect(network, seen);  // no pump needed: await_ready is true
    EXPECT_EQ(seen, (std::vector<PeerId_t>{7}));
}

}  // namespace
