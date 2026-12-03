#include "engine/interface/i_vars.hpp"
#include "engine/interface/network_task.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <string_view>
#include <thread>

namespace {

using namespace zigzag;

constexpr uint16_t kTestPort = 47777;

std::span<const uint8_t> bytesOf(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

std::string textOf(const NetEvent_t& event) {
    return {event.data.begin(), event.data.end()};
}

// What the server-side coroutine saw.
struct ServerLog_t {
    int connects = 0;
    int disconnects = 0;
    int reliable = 0;
    int unreliable = 0;
    std::string lastReliable;
    std::string lastUnreliable;
};

net::Task serve(INetwork& network, ServerLog_t& log) {
    while (true) {
        const NetEvent_t event = co_await net::nextEvent(network);
        if (event.type == ENetEvent::kConnected) {
            ++log.connects;
        } else if (event.type == ENetEvent::kDisconnected) {
            ++log.disconnects;
        } else if (event.deliver == EDeliver::kReliable) {
            ++log.reliable;
            log.lastReliable = textOf(event);
        } else {
            ++log.unreliable;
            log.lastUnreliable = textOf(event);
        }
    }
}

// One server and one client from network.dll in this process, connected over 127.0.0.1 (TCP + UDP on one port).
// The pair is set up once: the factory keeps its instances until the process ends, and the tests run in order.
class Network : public testing::Test {
protected:
    static void SetUpTestSuite() {
        auto* factory = e2e::interfaceOf<INetworkFactory>("network", kNetworkFactoryInterface);
        ASSERT_NE(factory, nullptr);
        s_server = factory->createNetwork();
        s_client = factory->createNetwork();
        ASSERT_NE(s_server, nullptr);
        ASSERT_NE(s_client, nullptr);
        ASSERT_NE(s_server, s_client) << "the factory must give each user its own instance";

        ASSERT_TRUE(s_server->listen(kTestPort));
        serve(*s_server, s_log);  // starts and waits for the first event
        ASSERT_TRUE(s_client->connect("127.0.0.1", kTestPort));
        ASSERT_TRUE(waitUntil([] { return s_log.connects == 1 && s_client->localPeer() != 0; })) << "handshake did not finish";
    }

    void SetUp() override { ASSERT_NE(s_client, nullptr); }

    // Pumps both ends until done() or 3 seconds pass.
    template <typename Done>
    static bool waitUntil(Done done) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            s_server->pump();
            s_client->pump();
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    static inline INetwork* s_server = nullptr;
    static inline INetwork* s_client = nullptr;
    static inline ServerLog_t s_log;
};

TEST_F(Network, HandshakeGivesTheClientAPeerId) {
    EXPECT_TRUE(s_client->connected());
    EXPECT_FALSE(s_server->connected());  // the server reports clients through events only
    EXPECT_NE(s_client->localPeer(), 0u);
    EXPECT_NE(s_client->localPeer(), kServerPeer);
}

TEST_F(Network, ReliableReachesTheServerCoroutine) {
    const int before = s_log.reliable;
    ASSERT_TRUE(s_client->send(kServerPeer, bytesOf("hello"), EDeliver::kReliable));
    ASSERT_TRUE(waitUntil([&] { return s_log.reliable == before + 1; }));
    EXPECT_EQ(s_log.lastReliable, "hello");
}

TEST_F(Network, UnreliableWorksOnceTheUdpPathIsBound) {
    // send() returns false until the server has acknowledged the client's UDP token.
    ASSERT_TRUE(waitUntil([] { return s_client->send(kServerPeer, bytesOf("udp-1"), EDeliver::kUnreliable); }));
    ASSERT_TRUE(waitUntil([] { return s_log.unreliable >= 1; }));
    EXPECT_EQ(s_log.lastUnreliable, "udp-1");
}

TEST_F(Network, ServerSendsBothWaysToTheClient) {
    const PeerId_t peer = s_client->localPeer();
    ASSERT_TRUE(waitUntil([&] { return s_server->send(peer, bytesOf("snap"), EDeliver::kUnreliable); }));
    ASSERT_TRUE(s_server->send(peer, bytesOf("welcome"), EDeliver::kReliable));

    bool gotUdp = false;
    bool gotTcp = false;
    EXPECT_TRUE(waitUntil([&] {
        while (auto event = s_client->nextEvent()) {
            if (event->type == ENetEvent::kPacket) {
                EXPECT_EQ(event->peer, kServerPeer);
                gotUdp = gotUdp || (event->deliver == EDeliver::kUnreliable && textOf(*event) == "snap");
                gotTcp = gotTcp || (event->deliver == EDeliver::kReliable && textOf(*event) == "welcome");
            }
        }
        return gotUdp && gotTcp;
    }));
}

TEST_F(Network, BroadcastReachesTheClient) {
    s_server->broadcast(bytesOf("to-all"), EDeliver::kReliable);
    bool got = false;
    EXPECT_TRUE(waitUntil([&] {
        while (auto event = s_client->nextEvent()) {
            got = got || (event->type == ENetEvent::kPacket && textOf(*event) == "to-all");
        }
        return got;
    }));
}

TEST_F(Network, BigPacketIsRejectedOverUdpAndCarriedOverTcp) {
    const std::string big(kMaxUnreliableSize + 1, 'x');
    EXPECT_FALSE(s_client->send(kServerPeer, bytesOf(big), EDeliver::kUnreliable));

    const int before = s_log.reliable;
    ASSERT_TRUE(s_client->send(kServerPeer, bytesOf(big), EDeliver::kReliable));
    ASSERT_TRUE(waitUntil([&] { return s_log.reliable == before + 1; }));
    EXPECT_EQ(s_log.lastReliable.size(), big.size());
}

TEST_F(Network, SendToAnUnknownPeerFails) {
    EXPECT_FALSE(s_server->send(123456, bytesOf("nobody"), EDeliver::kReliable));
}

// Last test of the suite: it closes the client.
// NetConditions_t: a worse connection on purpose.
TEST_F(Network, LagHoldsPacketsBack) {
    s_client->setConditions({.lagMs = 150.0f});
    const auto sent = std::chrono::steady_clock::now();
    ASSERT_TRUE(s_client->send(kServerPeer, bytesOf("late"), EDeliver::kReliable));

    s_client->pump();
    s_server->pump();
    EXPECT_NE(s_log.lastReliable, "late") << "it must not be on the wire yet";

    ASSERT_TRUE(waitUntil([] { return s_log.lastReliable == "late"; }));
    EXPECT_GE(std::chrono::steady_clock::now() - sent, std::chrono::milliseconds(140));
    s_client->setConditions({});
}

TEST_F(Network, FullLossDropsUnreliableButNeverReliable) {
    s_client->setConditions({.loss = 1.0f});
    EXPECT_TRUE(s_client->send(kServerPeer, bytesOf("gone"), EDeliver::kUnreliable)) << "a lost packet still counts as sent";
    ASSERT_TRUE(s_client->send(kServerPeer, bytesOf("kept"), EDeliver::kReliable));
    ASSERT_TRUE(waitUntil([] { return s_log.lastReliable == "kept"; }));
    EXPECT_NE(s_log.lastUnreliable, "gone");
    s_client->setConditions({});
}

TEST_F(Network, VariablesDriveTheConditions) {
    auto* factory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
    ASSERT_NE(factory, nullptr);
    IVars* vars = factory->createVars();
    s_client->bindVars(vars);
    for (const char* name : {"net_fake_lag_ms", "net_fake_jitter_ms", "net_fake_loss"}) {
        EXPECT_TRUE(vars->defined(name)) << name;
    }

    EXPECT_EQ(vars->execute("net_fake_loss 1"), "");
    vars->commit();
    s_client->pump();  // reads the variables
    EXPECT_TRUE(s_client->send(kServerPeer, bytesOf("dropped by a variable"), EDeliver::kUnreliable));
    ASSERT_TRUE(s_client->send(kServerPeer, bytesOf("marker"), EDeliver::kReliable));
    ASSERT_TRUE(waitUntil([] { return s_log.lastReliable == "marker"; }));
    EXPECT_NE(s_log.lastUnreliable, "dropped by a variable");

    s_client->bindVars(nullptr);
    s_client->setConditions({});
}

// --- loopback: the same INetwork inside one process, without sockets ---

class Loopback : public testing::Test {
protected:
    void SetUp() override {
        factory = e2e::interfaceOf<INetworkFactory>("network", kNetworkFactoryInterface);
        ASSERT_NE(factory, nullptr);
        server = factory->createLoopback();
        client = factory->createLoopback();
        ASSERT_TRUE(server->listen(kPort));
        ASSERT_TRUE(client->connect("", kPort));
        pump();
        ASSERT_EQ(take(*server).size(), 1u);
        ASSERT_EQ(take(*client).size(), 1u);
    }

    void TearDown() override {
        client->shutdown();
        server->shutdown();
    }

    void pump() {
        server->pump();
        client->pump();
    }

    static std::vector<NetEvent_t> take(INetwork& network) {
        std::vector<NetEvent_t> events;
        while (auto event = network.nextEvent()) {
            events.push_back(std::move(*event));
        }
        return events;
    }

    static constexpr uint16_t kPort = 7;
    INetworkFactory* factory = nullptr;
    INetwork* server = nullptr;
    INetwork* client = nullptr;
};

TEST_F(Loopback, ConnectsWithoutASocket) {
    EXPECT_TRUE(client->connected());
    EXPECT_NE(client->localPeer(), 0u);
    // The number is not a port of the operating system: sockets may use the same one at the same time.
    INetwork* sockets = factory->createNetwork();
    EXPECT_TRUE(sockets->listen(kTestPort + 1));
    INetwork* other = factory->createLoopback();
    EXPECT_FALSE(other->listen(kPort)) << "taken by this test's server";
    EXPECT_TRUE(other->listen(kTestPort + 1));
    other->shutdown();
    sockets->shutdown();
}

TEST_F(Loopback, BothKindsOfDeliveryArriveInOrderAtTheNextPump) {
    const PeerId_t peer = client->localPeer();
    ASSERT_TRUE(client->send(kServerPeer, bytesOf("one"), EDeliver::kReliable));
    ASSERT_TRUE(client->send(kServerPeer, bytesOf("two"), EDeliver::kUnreliable));
    ASSERT_TRUE(server->send(peer, bytesOf("back"), EDeliver::kReliable));
    server->broadcast(bytesOf("all"), EDeliver::kUnreliable);
    EXPECT_FALSE(server->hasEvent()) << "nothing is seen before pump()";
    pump();

    const auto atServer = take(*server);
    ASSERT_EQ(atServer.size(), 2u);
    EXPECT_EQ(atServer[0].peer, peer);
    EXPECT_EQ(textOf(atServer[0]), "one");
    EXPECT_EQ(atServer[0].deliver, EDeliver::kReliable);
    EXPECT_EQ(textOf(atServer[1]), "two");
    EXPECT_EQ(atServer[1].deliver, EDeliver::kUnreliable);
    const auto atClient = take(*client);
    ASSERT_EQ(atClient.size(), 2u);
    EXPECT_EQ(atClient[0].peer, kServerPeer);
    EXPECT_EQ(textOf(atClient[0]), "back");
    EXPECT_EQ(textOf(atClient[1]), "all");
}

TEST_F(Loopback, GivesTheSameAnswersAsSockets) {
    const std::vector<uint8_t> big(kMaxUnreliableSize + 1, 7);
    EXPECT_FALSE(client->send(kServerPeer, big, EDeliver::kUnreliable));
    EXPECT_TRUE(client->send(kServerPeer, big, EDeliver::kReliable));
    EXPECT_FALSE(server->send(4242, bytesOf("nobody"), EDeliver::kReliable));
    EXPECT_FALSE(server->connected());

    INetwork* lonely = factory->createLoopback();
    ASSERT_TRUE(lonely->connect("", 9999)) << "nobody listening is an event, not a refusal to start";
    lonely->pump();
    const auto events = take(*lonely);
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].type, ENetEvent::kDisconnected);
    EXPECT_FALSE(lonely->connected());
}

TEST_F(Loopback, BothEndsHearADisconnect) {
    const PeerId_t peer = client->localPeer();
    server->disconnect(peer);
    pump();
    const auto atServer = take(*server);
    ASSERT_EQ(atServer.size(), 1u);
    EXPECT_EQ(atServer[0].type, ENetEvent::kDisconnected);
    EXPECT_EQ(atServer[0].peer, peer);
    const auto atClient = take(*client);
    ASSERT_EQ(atClient.size(), 1u);
    EXPECT_EQ(atClient[0].type, ENetEvent::kDisconnected);
    EXPECT_FALSE(client->connected());
    EXPECT_FALSE(client->send(kServerPeer, bytesOf("too late"), EDeliver::kReliable));

    // The client may come back, and a client that goes away is heard by the server.
    ASSERT_TRUE(client->connect("", kPort));
    pump();
    EXPECT_TRUE(client->connected());
    std::ignore = take(*server);
    client->shutdown();
    server->pump();
    const auto left = take(*server);
    ASSERT_EQ(left.size(), 1u);
    EXPECT_EQ(left[0].type, ENetEvent::kDisconnected);
}

// Fake lag, jitter and loss are not a socket feature: netcode is tested the same way without sockets.
TEST_F(Loopback, LagHoldsPacketsBack) {
    client->setConditions({.lagMs = 150.0f});
    const auto sent = std::chrono::steady_clock::now();
    ASSERT_TRUE(client->send(kServerPeer, bytesOf("late"), EDeliver::kReliable));
    pump();
    EXPECT_FALSE(server->hasEvent()) << "it must not have arrived yet";
    while (!server->hasEvent() && std::chrono::steady_clock::now() - sent < std::chrono::seconds(3)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        pump();
    }
    ASSERT_TRUE(server->hasEvent());
    EXPECT_GE(std::chrono::steady_clock::now() - sent, std::chrono::milliseconds(140));
    EXPECT_EQ(textOf(*server->nextEvent()), "late");
}

TEST_F(Loopback, FullLossDropsUnreliableButNeverReliable) {
    client->setConditions({.loss = 1.0f});
    EXPECT_TRUE(client->send(kServerPeer, bytesOf("gone"), EDeliver::kUnreliable)) << "a lost packet still counts as sent";
    ASSERT_TRUE(client->send(kServerPeer, bytesOf("kept"), EDeliver::kReliable));
    pump();  // the client lets it go (conditions hold everything until its pump)
    pump();
    const auto events = take(*server);
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(textOf(events[0]), "kept");
}

TEST_F(Loopback, VariablesDriveTheConditions) {
    auto* varSets = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
    ASSERT_NE(varSets, nullptr);
    IVars* vars = varSets->createVars();
    client->bindVars(vars);
    for (const char* name : {"net_fake_lag_ms", "net_fake_jitter_ms", "net_fake_loss"}) {
        EXPECT_TRUE(vars->defined(name)) << name;
    }
    EXPECT_EQ(vars->execute("net_fake_loss 1"), "");
    vars->commit();
    pump();  // reads the variables
    EXPECT_TRUE(client->send(kServerPeer, bytesOf("dropped by a variable"), EDeliver::kUnreliable));
    pump();
    EXPECT_FALSE(server->hasEvent());
    client->bindVars(nullptr);
}

TEST_F(Loopback, LastWordsLeaveBeforeADisconnectEvenUnderLag) {
    server->setConditions({.lagMs = 500.0f});
    ASSERT_TRUE(server->send(client->localPeer(), bytesOf("bye"), EDeliver::kReliable));
    server->disconnect(client->localPeer());
    pump();
    const auto events = take(*client);
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(textOf(events[0]), "bye");
    EXPECT_EQ(events[1].type, ENetEvent::kDisconnected);
}

// A listen server: one INetwork over a loopback (the host's own client) and sockets (everybody else).
TEST_F(Loopback, ACombinedNetworkServesLocalAndRemotePeers) {
    constexpr uint16_t kListenPort = kTestPort + 2;
    INetwork* combined = factory->createCombined(factory->createLoopback(), factory->createNetwork());
    ASSERT_NE(combined, nullptr);
    EXPECT_EQ(factory->createCombined(nullptr, server), nullptr);
    ASSERT_TRUE(combined->listen(kListenPort));
    EXPECT_FALSE(combined->connect("127.0.0.1", kListenPort));

    INetwork* host = factory->createLoopback();
    INetwork* guest = factory->createNetwork();
    ASSERT_TRUE(host->connect("", kListenPort));
    ASSERT_TRUE(guest->connect("127.0.0.1", kListenPort));

    PeerId_t hostPeer = 0;
    PeerId_t guestPeer = 0;
    std::vector<std::string> heard;
    const auto run = [&](auto done) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline && !done()) {
            combined->pump();
            host->pump();
            guest->pump();
            for (const NetEvent_t& event : take(*combined)) {
                if (event.type == ENetEvent::kConnected) {
                    ((event.peer & kLocalPeerBit) != 0 ? hostPeer : guestPeer) = event.peer;
                } else if (event.type == ENetEvent::kPacket) {
                    heard.push_back(textOf(event));
                    EXPECT_TRUE(combined->send(event.peer, bytesOf("echo " + heard.back()), EDeliver::kReliable));
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return done();
    };
    ASSERT_TRUE(run([&] { return hostPeer != 0 && guestPeer != 0 && host->connected() && guest->connected(); }));
    EXPECT_NE(hostPeer, guestPeer);
    std::ignore = take(*host);
    std::ignore = take(*guest);

    ASSERT_TRUE(host->send(kServerPeer, bytesOf("host"), EDeliver::kReliable));
    ASSERT_TRUE(guest->send(kServerPeer, bytesOf("guest"), EDeliver::kReliable));
    ASSERT_TRUE(run([&] { return host->hasEvent() && guest->hasEvent(); }));
    EXPECT_EQ(textOf(*host->nextEvent()), "echo host");
    EXPECT_EQ(textOf(*guest->nextEvent()), "echo guest");

    combined->broadcast(bytesOf("all"), EDeliver::kReliable);
    ASSERT_TRUE(run([&] { return host->hasEvent() && guest->hasEvent(); }));
    EXPECT_EQ(textOf(*host->nextEvent()), "all");
    EXPECT_EQ(textOf(*guest->nextEvent()), "all");

    combined->disconnect(hostPeer);
    host->pump();
    EXPECT_FALSE(host->connected());
    EXPECT_TRUE(guest->connected());
    guest->shutdown();
    combined->shutdown();
}

TEST_F(Network, ServerSeesTheClientLeave) {
    s_client->shutdown();
    EXPECT_TRUE(waitUntil([] { return s_log.disconnects == 1; }));
    EXPECT_FALSE(s_client->connected());
    s_server->shutdown();
}

}  // namespace
