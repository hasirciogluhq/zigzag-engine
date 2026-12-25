#include "engine/interface/i_crypto.hpp"
#include "engine/interface/i_engine.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <format>
#include <functional>
#include <thread>

namespace {

using namespace zigzag;

constexpr float kTick = 1.0f / 64.0f;
constexpr ComponentId_t kPosition = 1;

std::span<const uint8_t> bytesOf(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

std::string textOf(const std::vector<uint8_t>& data) {
    return {data.begin(), data.end()};
}

// A whole session in one process, wired the way a host wires it: a server end and a client end from engine.dll,
// each with its own network, variables and replication, talking over 127.0.0.1.
class Session : public testing::Test {
protected:
    void SetUp() override {
        networks = e2e::interfaceOf<INetworkFactory>("network", kNetworkFactoryInterface);
        varSets = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        replication = e2e::interfaceOf<IReplicationFactory>("replication", kReplicationFactoryInterface);
        engine = e2e::interfaceOf<IEngineFactory>("engine", kEngineFactoryInterface);
        ASSERT_NE(networks, nullptr);
        ASSERT_NE(varSets, nullptr);
        ASSERT_NE(replication, nullptr);
        ASSERT_NE(engine, nullptr);
        server = engine->createServer();
        client = engine->createClient();

        serverVars = varSets->createVars();
        clientVars = varSets->createVars();
        serverDesc = {.network = serverNetwork(),
                      .vars = serverVars,
                      .replication = replication->createServer({.tickSeconds = kTick, .vars = serverVars}),
                      .tickSeconds = kTick};
        clientDesc = {.network = clientNetwork(),
                      .vars = clientVars,
                      .replication = replication->createClient({.tickSeconds = kTick, .vars = clientVars})};
        port = s_nextPort++;
        configure();
        ASSERT_TRUE(server->start(serverDesc, port));
        ASSERT_TRUE(client->initialize(clientDesc));
    }

    void TearDown() override {
        client->disconnect();
        server->stop();
    }

    // What a host sets up on the pieces before it hands them over.
    virtual void configure() {}
    // The transports of the two ends: sockets unless a fixture says otherwise.
    virtual INetwork* serverNetwork() { return networks->createNetwork(); }
    virtual INetwork* clientNetwork() { return networks->createNetwork(); }

    void serverTick() {
        server->beginTick();
        while (auto event = server->nextEvent()) {
            if (event->type == EServerEvent::kInput) {
                server->ackInput(event->client, event->sequence);  // what a game does after applying the input
            } else if (event->type == EServerEvent::kClientConnecting || event->type == EServerEvent::kAuth) {
                gameServerAuth(*event);  // who may join is the game's decision
            }
            serverEvents.push_back(std::move(*event));
        }
        server->endTick();
    }

    // One server tick and one client frame.
    void frame() {
        serverTick();
        now += kTick;
        client->update(now);
        while (auto event = client->nextEvent()) {
            if (event->type == EClientEvent::kAuth) {
                gameClientAuth(*event);
            }
            clientEvents.push_back(std::move(*event));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    template <typename Done>
    bool runUntil(Done done, std::chrono::seconds limit = std::chrono::seconds(3)) {
        const auto deadline = std::chrono::steady_clock::now() + limit;
        while (std::chrono::steady_clock::now() < deadline) {
            frame();
            if (done()) {
                return true;
            }
        }
        return false;
    }

    // Connects and waits for the server's answer. true: accepted.
    bool join(std::string_view connectData = {}) {
        if (!client->connect("127.0.0.1", port, bytesOf(connectData))) {
            return false;
        }
        runUntil([&] { return client->state() != EClientState::kConnecting; });
        return client->state() == EClientState::kConnected;
    }

    // Breaks the connection without a goodbye, the way a cable or a router does: the server's transport drops
    // every connection it has.
    void cutConnection() {
        for (PeerId_t peer = 1; peer <= 32; ++peer) {
            serverDesc.network->disconnect(peer);
        }
    }

    // Cuts, with the client told not to reconnect by itself, and waits until both ends have noticed.
    bool cutAndStayAway() {
        client->execute("cl_reconnect 0");
        frame();
        cutConnection();
        return runUntil([&] { return client->state() == EClientState::kReconnecting && count(EServerEvent::kClientSuspended) == 1; });
    }

    const ServerEvent_t* serverEvent(EServerEvent type) const {
        const auto found = std::ranges::find(serverEvents, type, &ServerEvent_t::type);
        return found != serverEvents.end() ? &*found : nullptr;
    }
    const ClientEvent_t* clientEvent(EClientEvent type) const {
        const auto found = std::ranges::find(clientEvents, type, &ClientEvent_t::type);
        return found != clientEvents.end() ? &*found : nullptr;
    }
    std::ptrdiff_t count(EServerEvent type) const { return std::ranges::count(serverEvents, type, &ServerEvent_t::type); }
    std::ptrdiff_t count(EClientEvent type) const { return std::ranges::count(clientEvents, type, &ClientEvent_t::type); }

    // What arrived, in order: game messages and console lines.
    std::vector<std::string> heardByServer() const {
        std::vector<std::string> texts;
        for (const ServerEvent_t& event : serverEvents) {
            if (event.type == EServerEvent::kMessage) texts.push_back(textOf(event.data));
            if (event.type == EServerEvent::kCommand) texts.push_back(event.text);
        }
        return texts;
    }
    std::vector<std::string> heardByClient() const {
        std::vector<std::string> texts;
        for (const ClientEvent_t& event : clientEvents) {
            if (event.type == EClientEvent::kMessage) texts.push_back(textOf(event.data));
            if (event.type == EClientEvent::kPrint) texts.push_back(event.text);
        }
        return texts;
    }

    static inline uint16_t s_nextPort = 47800;  // a fresh port per test

    INetworkFactory* networks = nullptr;
    IVarsFactory* varSets = nullptr;
    IReplicationFactory* replication = nullptr;
    IEngineFactory* engine = nullptr;
    IEngineToServer* server = nullptr;
    IEngineToClient* client = nullptr;
    IVars* serverVars = nullptr;
    IVars* clientVars = nullptr;
    EngineServerDesc_t serverDesc;
    EngineClientDesc_t clientDesc;
    uint16_t port = 0;
    double now = 100.0;
    // The game's side of joining. Default: an open server that lets everyone in.
    std::function<void(const ServerEvent_t&)> gameServerAuth = [this](const ServerEvent_t& event) {
        if (event.type == EServerEvent::kClientConnecting) {
            server->accept(event.client);
        }
    };
    std::function<void(const ClientEvent_t&)> gameClientAuth = [](const ClientEvent_t&) {};
    std::vector<ServerEvent_t> serverEvents;
    std::vector<ClientEvent_t> clientEvents;
};

// --- joining ---

// The engine carries the client's bytes to the game and waits for its verdict. What the bytes are (here a made-up
// ticket) is between the game's client and the game's server.
TEST_F(Session, AClientJoinsOnceTheGameAcceptsIt) {
    EXPECT_TRUE(server->running());
    EXPECT_EQ(client->state(), EClientState::kDisconnected);
    gameServerAuth = [this](const ServerEvent_t& event) {
        if (textOf(event.data) == "ticket:ada") {
            EXPECT_FALSE(event.resuming);
            EXPECT_EQ(server->joiningClients(), (std::vector<ClientId_t>{event.client}));
            EXPECT_TRUE(server->clients().empty()) << "not a player before the game says so";
            server->setClientName(event.client, "Ada");
            EXPECT_TRUE(server->accept(event.client));
        }
    };
    ASSERT_TRUE(join("ticket:ada"));

    ASSERT_NE(serverEvent(EServerEvent::kClientConnecting), nullptr);
    ASSERT_NE(serverEvent(EServerEvent::kClientConnected), nullptr);
    EXPECT_NE(clientEvent(EClientEvent::kConnected), nullptr);
    ASSERT_EQ(server->clients().size(), 1u);
    EXPECT_EQ(server->clientCount(), 1u);
    EXPECT_TRUE(server->joiningClients().empty());
    EXPECT_NE(client->clientId(), 0u);
    EXPECT_EQ(client->clientId(), server->clients().front());
    EXPECT_EQ(server->clientInfo(client->clientId())->name, "Ada");
    EXPECT_EQ(server->clientInfo(client->clientId())->link, EClientLink::kConnected);
    EXPECT_GT(server->tick(), 0u);
    EXPECT_NEAR(server->time(), server->tick() * static_cast<double>(kTick), 1e-9);
    EXPECT_NE(server->execute("status").find("Ada"), std::string::npos);
    EXPECT_FALSE(server->accept(client->clientId())) << "already in";
}

TEST_F(Session, TheGameMayRejectWithAReason) {
    gameServerAuth = [this](const ServerEvent_t& event) { server->reject(event.client, "banned until friday"); };
    EXPECT_FALSE(join("ticket:mallory"));
    ASSERT_NE(clientEvent(EClientEvent::kDisconnected), nullptr);
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->text, "banned until friday");
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->reason, EDisconnectReason::kRejected);
    ASSERT_NE(serverEvent(EServerEvent::kClientDisconnected), nullptr);
    EXPECT_EQ(serverEvent(EServerEvent::kClientDisconnected)->text, "banned until friday");
    EXPECT_EQ(serverEvent(EServerEvent::kClientDisconnected)->reason, EDisconnectReason::kRejected);
    EXPECT_EQ(serverEvent(EServerEvent::kClientConnected), nullptr);
    EXPECT_EQ(server->clientCount(), 0u);
}

// More than one step: the server asks, the client answers, then the server decides.
TEST_F(Session, JoiningCanBeAConversation) {
    gameServerAuth = [this](const ServerEvent_t& event) {
        if (event.type == EServerEvent::kClientConnecting) {
            EXPECT_TRUE(server->sendAuth(event.client, bytesOf("what is 6 x 7?")));
        } else if (textOf(event.data) == "42") {
            server->accept(event.client);
        } else {
            server->reject(event.client, "wrong answer");
        }
    };
    gameClientAuth = [this](const ClientEvent_t& event) {
        EXPECT_EQ(textOf(event.data), "what is 6 x 7?");
        EXPECT_TRUE(client->sendAuth(bytesOf("42")));
    };
    EXPECT_FALSE(client->sendAuth(bytesOf("too early"))) << "not connecting yet";
    ASSERT_TRUE(join());
    EXPECT_NE(serverEvent(EServerEvent::kAuth), nullptr);
    EXPECT_NE(clientEvent(EClientEvent::kAuth), nullptr);
    EXPECT_FALSE(client->sendAuth(bytesOf("too late"))) << "joined: auth traffic is over";
    EXPECT_FALSE(server->sendAuth(client->clientId(), bytesOf("too late")));
}

TEST_F(Session, AJoinNobodyAnswersTimesOut) {
    server->execute("sv_connect_timeout 0.1");
    gameServerAuth = [](const ServerEvent_t&) {};  // a game that forgets to answer
    EXPECT_FALSE(join());
    ASSERT_NE(clientEvent(EClientEvent::kDisconnected), nullptr);
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->reason, EDisconnectReason::kTimedOut);
    EXPECT_NE(serverEvent(EServerEvent::kClientConnecting), nullptr);
    EXPECT_TRUE(server->joiningClients().empty());
}

TEST_F(Session, UnacceptedClientsAreNotHeard) {
    gameServerAuth = [](const ServerEvent_t&) {};
    ASSERT_TRUE(client->connect("127.0.0.1", port));
    ASSERT_TRUE(runUntil([&] { return serverEvent(EServerEvent::kClientConnecting) != nullptr; }));
    EXPECT_FALSE(client->sendMessage(1, bytesOf("let me in"), EDeliver::kReliable));
    EXPECT_FALSE(client->sendInput(1, bytesOf("x")));
    EXPECT_EQ(client->state(), EClientState::kConnecting);
    EXPECT_EQ(server->clientCount(), 0u);
    EXPECT_FALSE(server->sendMessage(server->joiningClients().front(), 1, bytesOf("hi"), EDeliver::kReliable));
}

TEST_F(Session, StartNeedsEverythingAndOnlyRunsOnce) {
    EXPECT_FALSE(server->start(serverDesc, port)) << "already running";
    server->stop();
    EXPECT_FALSE(server->running());
    EXPECT_FALSE(server->start({}, port)) << "no network, variables or replication";
    EXPECT_FALSE(client->initialize({}));
}

TEST_F(Session, AnotherProtocolVersionIsRefused) {
    clientDesc.protocol = 2;
    ASSERT_TRUE(client->initialize(clientDesc));
    EXPECT_FALSE(join());
    ASSERT_NE(clientEvent(EClientEvent::kDisconnected), nullptr);
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->reason, EDisconnectReason::kWrongVersion);
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->text, "server 1, client 2");
}

// --- traffic ---

TEST_F(Session, GameMessagesTravelBothWays) {
    ASSERT_TRUE(join());
    EXPECT_TRUE(client->sendMessage(7, bytesOf("to server"), EDeliver::kReliable));
    EXPECT_TRUE(server->sendMessage(client->clientId(), 9, bytesOf("to client"), EDeliver::kReliable));
    server->broadcastMessage(10, bytesOf("to everyone"), EDeliver::kReliable);
    EXPECT_FALSE(server->sendMessage(4242, 9, bytesOf("nobody"), EDeliver::kReliable));

    ASSERT_TRUE(runUntil([&] { return serverEvent(EServerEvent::kMessage) != nullptr && clientEvents.size() >= 3; }));
    EXPECT_EQ(serverEvent(EServerEvent::kMessage)->channel, 7);
    EXPECT_EQ(textOf(serverEvent(EServerEvent::kMessage)->data), "to server");
    EXPECT_EQ(serverEvent(EServerEvent::kMessage)->client, client->clientId());
    EXPECT_EQ(clientEvents[1].channel, 9);
    EXPECT_EQ(textOf(clientEvents[1].data), "to client");
    EXPECT_EQ(clientEvents[2].channel, 10);

    // Unreliable ones take the datagram path.
    ASSERT_TRUE(runUntil([&] {
        client->sendMessage(11, bytesOf("fast"), EDeliver::kUnreliable);
        server->sendMessage(client->clientId(), 12, bytesOf("quick"), EDeliver::kUnreliable);
        return std::ranges::contains(heardByServer(), "fast") && std::ranges::contains(heardByClient(), "quick");
    }));

    // And every reliable one gets confirmed.
    ASSERT_TRUE(runUntil([&] { return client->pendingReliable() == 0 && server->clientInfo(client->clientId())->pendingReliable == 0; }));
}

TEST_F(Session, ConsoleLinesTravelBothWays) {
    ASSERT_TRUE(join());
    EXPECT_TRUE(client->serverCommand("vote map_two"));
    server->print(client->clientId(), "welcome");
    server->execute("say hello all");

    ASSERT_TRUE(runUntil([&] { return serverEvent(EServerEvent::kCommand) != nullptr && clientEvents.size() >= 3; }));
    EXPECT_EQ(serverEvent(EServerEvent::kCommand)->text, "vote map_two");
    EXPECT_EQ(clientEvents[1].type, EClientEvent::kPrint);
    EXPECT_EQ(clientEvents[1].text, "welcome");
    EXPECT_EQ(clientEvents[2].text, "hello all");
}

TEST_F(Session, NothingIsSentBeforeTheSessionIsUp) {
    EXPECT_FALSE(client->sendMessage(1, bytesOf("x"), EDeliver::kReliable));
    EXPECT_FALSE(client->sendInput(1, bytesOf("x")));
    EXPECT_FALSE(client->serverCommand("x"));
    EXPECT_FALSE(client->reconnect());
    EXPECT_EQ(client->clientId(), 0u);
    EXPECT_FALSE(client->hasSnapshot());
}

TEST_F(Session, ReplicatedStateReachesTheClient) {
    const ComponentDesc_t position{.id = kPosition, .name = "position", .size = sizeof(float) * 3,
                                   .fields = {{.offset = 0, .type = EFieldType::kVec3}}};
    ASSERT_TRUE(server->defineComponent(position));
    ASSERT_TRUE(client->defineComponent(position));
    ASSERT_TRUE(join());

    const std::array<float, 3> place{1.0f, 2.0f, 3.0f};
    ASSERT_TRUE(server->setState(42, kPosition, {reinterpret_cast<const uint8_t*>(place.data()), sizeof(place)}));
    std::vector<ReplicatedRecord_t> records;
    ASSERT_TRUE(runUntil([&] {
        client->sample(now, records);
        return !records.empty();
    }));
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].entity, 42u);
    std::array<float, 3> seen{};
    std::memcpy(seen.data(), records[0].data.data(), sizeof(seen));
    EXPECT_EQ(seen, place);
    EXPECT_TRUE(client->hasSnapshot());
    EXPECT_GT(client->latestTick(), 0u);

    // Once the client's acknowledgements arrive the server stops repeating what did not change.
    ASSERT_TRUE(runUntil([&] {
        const ReplicationStats_t stats = server->clientInfo(client->clientId())->snapshot;
        return !stats.full && stats.records == 0;
    }));
    EXPECT_GE(client->rttSeconds(), 0.0f);
    EXPECT_LT(client->rttSeconds(), 0.5f);

    server->removeEntity(42);
    ASSERT_TRUE(runUntil([&] {
        clientVars->set("net_interpolate", false);  // look at the newest snapshot, not 100 ms back
        client->sample(now, records);
        return records.empty();
    }));
}

TEST_F(Session, InputsReachTheServerAndAreAcknowledged) {
    ASSERT_TRUE(join());
    uint32_t sequence = 0;
    ASSERT_TRUE(runUntil([&] {
        client->sendInput(++sequence, bytesOf("jump"));  // the first few may fail: the unreliable path opens a moment later
        return client->ackedInput() > 0;
    }));
    ASSERT_NE(serverEvent(EServerEvent::kInput), nullptr);
    EXPECT_EQ(textOf(serverEvent(EServerEvent::kInput)->data), "jump");
    EXPECT_LE(client->ackedInput(), sequence);
    EXPECT_EQ(server->clientInfo(client->clientId())->ackedInput >= client->ackedInput(), true);
}

TEST_F(Session, ReplicatedVariablesFollowTheServer) {
    // A game's own variable, defined on both ends.
    for (IVars* vars : {serverVars, clientVars}) {
        ASSERT_TRUE(vars->define({.name = "game_gravity", .defaultValue = 9.8f, .flags = EVarFlags::kReplicated}));
        ASSERT_TRUE(vars->define({.name = "game_noclip", .defaultValue = false, .flags = EVarFlags::kCheat}));
    }
    serverVars->set("game_gravity", 3.0f);
    ASSERT_TRUE(join());
    ASSERT_TRUE(runUntil([&] { return clientVars->getFloat("game_gravity") == 3.0f; })) << "sent on joining";
    EXPECT_EQ(clientVars->info("game_gravity")->source, EVarSource::kServer);

    server->execute("game_gravity 1.5");
    ASSERT_TRUE(runUntil([&] { return clientVars->getFloat("game_gravity") == 1.5f; })) << "and whenever it changes";

    // sv_cheats is the server's to decide, and reaches the client the same way.
    EXPECT_FALSE(clientVars->set("game_noclip", true));
    server->execute("sv_cheats 1");
    ASSERT_TRUE(runUntil([&] { return clientVars->cheatsAllowed(); }));
    EXPECT_TRUE(clientVars->set("game_noclip", true));

    // When the client leaves, the server's values leave with it.
    client->disconnect();
    client->update(now);
    EXPECT_FLOAT_EQ(clientVars->getFloat("game_gravity"), 9.8f);
}

// --- leaving ---

TEST_F(Session, AKickTellsBothSidesWhy) {
    ASSERT_TRUE(join());
    const ClientId_t id = client->clientId();
    EXPECT_EQ(server->execute("kick 4242"), "no client 4242");
    EXPECT_EQ(server->execute(std::format("kick {} \"too loud\"", id)), "");

    ASSERT_TRUE(runUntil([&] { return client->state() == EClientState::kDisconnected; }));
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->text, "too loud");
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->reason, EDisconnectReason::kKicked);
    ASSERT_NE(serverEvent(EServerEvent::kClientDisconnected), nullptr);
    EXPECT_EQ(serverEvent(EServerEvent::kClientDisconnected)->reason, EDisconnectReason::kKicked);
    EXPECT_EQ(server->clientCount(), 0u);
    EXPECT_FALSE(server->clientInfo(id).has_value());
    EXPECT_EQ(count(EClientEvent::kConnectionLost), 0) << "a kick is final: no resume is tried";
}

// Last words are not held back by fake lag: the reason still arrives before the connection closes.
TEST_F(Session, AKickUnderLagStillSaysWhy) {
    ASSERT_TRUE(join());
    server->execute("net_fake_lag_ms 200");
    frame();
    frame();
    server->kick(client->clientId(), "too slow");
    ASSERT_TRUE(runUntil([&] { return client->state() == EClientState::kDisconnected; }));
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->text, "too slow");
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->reason, EDisconnectReason::kKicked);
}

// A goodbye is not a broken connection: the server does not keep the place.
TEST_F(Session, TheServerSeesAClientLeave) {
    ASSERT_TRUE(join());
    client->disconnect();
    EXPECT_EQ(client->state(), EClientState::kDisconnected);
    ASSERT_TRUE(runUntil([&] { return serverEvent(EServerEvent::kClientDisconnected) != nullptr; }));
    EXPECT_EQ(serverEvent(EServerEvent::kClientDisconnected)->reason, EDisconnectReason::kLeft);
    EXPECT_EQ(count(EServerEvent::kClientSuspended), 0);
    EXPECT_EQ(server->clientCount(), 0u);
}

TEST_F(Session, AStoppedServerEndsTheSession) {
    ASSERT_TRUE(join());
    server->stop();
    ASSERT_TRUE(runUntil([&] { return client->state() == EClientState::kDisconnected; }));
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->reason, EDisconnectReason::kServerClosed);
    EXPECT_EQ(count(EClientEvent::kConnectionLost), 0);
}

TEST_F(Session, AFullServerRefuses) {
    server->execute("sv_maxclients 1");
    ASSERT_TRUE(join());

    // A second player: a bare network.dll connection that says the first line of the handshake by hand.
    INetwork* second = networks->createNetwork();
    ASSERT_TRUE(second->connect("127.0.0.1", port));
    std::string refusal;
    uint8_t reason = 0xFF;
    bool introduced = false;
    ASSERT_TRUE(runUntil([&] {
        second->pump();
        while (const auto event = second->nextEvent()) {
            if (event->type == ENetEvent::kConnected && !introduced) {
                // kClientInfo: [1][u32 protocol 1][u8 resume 0][u64 token 0][u32 received 0][connect data]
                const std::vector<uint8_t> info{1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 'L', 'a', 't', 'e'};
                introduced = second->send(kServerPeer, info, EDeliver::kReliable);
            } else if (event->type == ENetEvent::kPacket && event->data.size() > 4 && event->data[0] == 4) {
                reason = event->data[1];  // kRefuse: [4][u8 reason][u16 length][text]
                refusal.assign(event->data.begin() + 4, event->data.end());
            }
        }
        return !refusal.empty();
    }));
    EXPECT_EQ(refusal, "server full");
    EXPECT_EQ(reason, static_cast<uint8_t>(EDisconnectReason::kServerFull));
    EXPECT_EQ(server->clientCount(), 1u);
    second->shutdown();
}

// --- a broken connection ---

TEST_F(Session, ABrokenConnectionIsResumed) {
    ASSERT_TRUE(join());
    const ClientId_t id = client->clientId();
    server->setClientName(id, "Ada");
    cutConnection();

    ASSERT_TRUE(runUntil([&] { return count(EServerEvent::kClientResumed) == 1 && count(EClientEvent::kReconnected) == 1; }));
    EXPECT_EQ(client->state(), EClientState::kConnected);
    EXPECT_EQ(client->clientId(), id) << "the same client, on a new connection";
    EXPECT_EQ(server->clients(), (std::vector<ClientId_t>{id}));
    EXPECT_EQ(server->clientInfo(id)->name, "Ada");
    EXPECT_EQ(server->clientInfo(id)->resumes, 1u);
    EXPECT_EQ(server->clientInfo(id)->link, EClientLink::kConnected);

    // The game heard: suspended, then resumed. Never "disconnected", never a second "connected".
    EXPECT_EQ(count(EServerEvent::kClientSuspended), 1);
    EXPECT_EQ(count(EServerEvent::kClientDisconnected), 0);
    EXPECT_EQ(count(EServerEvent::kClientConnected), 1);
    EXPECT_EQ(count(EServerEvent::kClientConnecting), 1) << "the token was enough";
    EXPECT_EQ(count(EClientEvent::kConnectionLost), 1);
    EXPECT_EQ(count(EClientEvent::kDisconnected), 0);

    // And it can happen again.
    cutConnection();
    ASSERT_TRUE(runUntil([&] { return count(EServerEvent::kClientResumed) == 2 && client->state() == EClientState::kConnected; }));
    EXPECT_EQ(server->clientInfo(id)->resumes, 2u);
}

// Reliable traffic is neither lost nor doubled: what was on the wire when the connection broke and what was sent
// while it was down both arrive, once, in order.
TEST_F(Session, ReliableTrafficSurvivesABrokenConnection) {
    ASSERT_TRUE(join());
    const ClientId_t id = client->clientId();
    client->execute("cl_reconnect 0");
    frame();

    EXPECT_TRUE(server->sendMessage(id, 1, bytesOf("s1"), EDeliver::kReliable));  // on the wire at the moment of the cut
    EXPECT_TRUE(client->sendMessage(1, bytesOf("c1"), EDeliver::kReliable));
    cutConnection();
    ASSERT_TRUE(runUntil([&] { return client->state() == EClientState::kReconnecting && count(EServerEvent::kClientSuspended) == 1; }));
    EXPECT_EQ(server->clientInfo(id)->link, EClientLink::kSuspended);

    EXPECT_TRUE(server->sendMessage(id, 1, bytesOf("s2"), EDeliver::kReliable)) << "it waits for the client";
    server->print(id, "s3");
    EXPECT_FALSE(server->sendMessage(id, 1, bytesOf("gone"), EDeliver::kUnreliable)) << "now or never";
    EXPECT_TRUE(client->sendMessage(1, bytesOf("c2"), EDeliver::kReliable));
    EXPECT_TRUE(client->serverCommand("c3"));
    EXPECT_FALSE(client->sendMessage(1, bytesOf("gone"), EDeliver::kUnreliable));
    EXPECT_FALSE(client->sendInput(1, bytesOf("gone")));
    EXPECT_EQ(client->pendingReliable(), 3u);
    EXPECT_GE(server->clientInfo(id)->pendingReliable, 2u);

    ASSERT_TRUE(client->reconnect());
    ASSERT_TRUE(runUntil([&] { return client->pendingReliable() == 0 && server->clientInfo(id)->pendingReliable == 0; }));
    for (int i = 0; i < 20; ++i) {
        frame();  // anything doubled would show up now
    }
    EXPECT_EQ(heardByServer(), (std::vector<std::string>{"c1", "c2", "c3"}));
    EXPECT_EQ(heardByClient(), (std::vector<std::string>{"s1", "s2", "s3"}));
}

TEST_F(Session, TheWorldIsWholeAgainAfterAResume) {
    const ComponentDesc_t position{.id = kPosition, .name = "position", .size = sizeof(float), .interpolation = EInterpolation::kSnap};
    ASSERT_TRUE(server->defineComponent(position));
    ASSERT_TRUE(client->defineComponent(position));
    for (IVars* vars : {serverVars, clientVars}) {
        ASSERT_TRUE(vars->define({.name = "game_gravity", .defaultValue = 9.8f, .flags = EVarFlags::kReplicated}));
    }
    const auto place = [&](NetEntity_t entity, float value) {
        ASSERT_TRUE(server->setState(entity, kPosition, {reinterpret_cast<const uint8_t*>(&value), sizeof(value)}));
    };
    const auto seen = [&] {
        std::vector<ReplicatedRecord_t> records;
        client->sample(now, records);
        std::vector<std::pair<NetEntity_t, float>> result;
        for (const ReplicatedRecord_t& record : records) {
            float value = 0.0f;
            std::memcpy(&value, record.data.data(), sizeof(value));
            result.emplace_back(record.entity, value);
        }
        return result;
    };
    ASSERT_TRUE(join());
    clientVars->set("net_interpolate", false);
    place(1, 10.0f);
    place(2, 20.0f);
    ASSERT_TRUE(runUntil([&] { return seen().size() == 2; }));

    ASSERT_TRUE(cutAndStayAway());
    EXPECT_EQ(seen().size(), 2u) << "the last known world stays on screen";

    // The world moves on while the client is away.
    place(1, 11.0f);
    server->removeEntity(2);
    place(3, 30.0f);
    server->execute("game_gravity 2.5");
    for (int i = 0; i < 10; ++i) {
        frame();
    }

    ASSERT_TRUE(client->reconnect());
    const std::vector<std::pair<NetEntity_t, float>> expected{{1, 11.0f}, {3, 30.0f}};
    ASSERT_TRUE(runUntil([&] { return seen() == expected; }));
    ASSERT_TRUE(runUntil([&] { return clientVars->getFloat("game_gravity") == 2.5f; })) << "variable changes were kept for it";
}

TEST_F(Session, InputNumberingContinuesAcrossAResume) {
    ASSERT_TRUE(join());
    uint32_t sequence = 0;
    ASSERT_TRUE(runUntil([&] {
        client->sendInput(++sequence, bytesOf("a"));
        return client->ackedInput() > 0;
    }));
    const uint32_t before = client->ackedInput();
    cutConnection();
    ASSERT_TRUE(runUntil([&] {
        client->sendInput(++sequence, bytesOf("b"));
        return client->ackedInput() > before && count(EClientEvent::kReconnected) == 1;
    }));
    EXPECT_GE(server->clientInfo(client->clientId())->ackedInput, before);
}

// The client's side is dead but nobody closed anything: only silence tells.
TEST_F(Session, SilenceCountsAsABrokenConnection) {
    ASSERT_TRUE(join());
    client->execute("cl_timeout 0.3");
    frame();
    clientDesc.network->shutdown();  // the client's transport dies without telling the engine

    ASSERT_TRUE(runUntil([&] { return count(EClientEvent::kReconnected) == 1 && count(EServerEvent::kClientResumed) == 1; }));
    EXPECT_EQ(count(EClientEvent::kConnectionLost), 1);
    EXPECT_EQ(client->state(), EClientState::kConnected);
}

TEST_F(Session, ASilentClientIsSuspendedByTheServer) {
    ASSERT_TRUE(join());
    ASSERT_TRUE(runUntil([&] { return client->hasSnapshot(); }));
    server->execute("sv_timeout 0.2");
    frame();
    for (int i = 0; i < 40 && count(EServerEvent::kClientSuspended) == 0; ++i) {
        serverTick();  // the client is frozen: it sends nothing
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(count(EServerEvent::kClientSuspended), 1);
    EXPECT_EQ(server->clientCount(), 1u) << "its place is kept";

    ASSERT_TRUE(runUntil([&] { return count(EServerEvent::kClientResumed) == 1 && client->state() == EClientState::kConnected; }));
}

TEST_F(Session, AClientThatStaysAwayIsDropped) {
    ASSERT_TRUE(join());
    const ClientId_t id = client->clientId();
    server->execute("sv_reconnect_grace 0.2");
    ASSERT_TRUE(cutAndStayAway());

    ASSERT_TRUE(runUntil([&] { return serverEvent(EServerEvent::kClientDisconnected) != nullptr; }));
    EXPECT_EQ(serverEvent(EServerEvent::kClientDisconnected)->reason, EDisconnectReason::kTimedOut);
    EXPECT_EQ(serverEvent(EServerEvent::kClientDisconnected)->client, id);
    EXPECT_EQ(server->clientCount(), 0u);

    // Coming back too late: the session is gone, and the client is told so.
    ASSERT_TRUE(client->reconnect());
    ASSERT_TRUE(runUntil([&] { return client->state() == EClientState::kDisconnected; }));
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->reason, EDisconnectReason::kSessionExpired);
    EXPECT_EQ(count(EServerEvent::kClientResumed), 0);
}

TEST_F(Session, WithoutGraceABrokenConnectionEndsTheSession) {
    ASSERT_TRUE(join());
    server->execute("sv_reconnect_grace 0");
    frame();
    cutConnection();
    ASSERT_TRUE(runUntil([&] { return client->state() == EClientState::kDisconnected; }));
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->reason, EDisconnectReason::kSessionExpired);
    ASSERT_NE(serverEvent(EServerEvent::kClientDisconnected), nullptr);
    EXPECT_EQ(serverEvent(EServerEvent::kClientDisconnected)->reason, EDisconnectReason::kConnectionLost);
    EXPECT_EQ(count(EServerEvent::kClientSuspended), 0);
}

TEST_F(Session, TheClientGivesUpAfterItsAttempts) {
    ASSERT_TRUE(join());
    client->execute("cl_reconnect_attempts 3; cl_reconnect_delay 0.05");
    frame();
    serverDesc.network->shutdown();  // the server machine is gone: nobody listens any more

    // Windows takes two seconds to report a port nobody listens on, and there are three tries.
    ASSERT_TRUE(runUntil([&] { return client->state() == EClientState::kDisconnected; }, std::chrono::seconds(15)));
    EXPECT_EQ(count(EClientEvent::kConnectionLost), 1);
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->reason, EDisconnectReason::kConnectionLost);
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->text, "could not reconnect");
    EXPECT_EQ(client->clientId(), 0u);
}

// sv_resume_auth: the token is not enough, the game looks at a returning client again (a ticket that expires).
TEST_F(Session, TheGameMayCheckAReturningClient) {
    server->execute("sv_resume_auth 1");
    std::vector<std::string> shown;
    gameServerAuth = [&](const ServerEvent_t& event) {
        if (event.type == EServerEvent::kClientConnecting) {
            shown.push_back((event.resuming ? "resume:" : "join:") + textOf(event.data));
            EXPECT_EQ(server->joiningClients(), (std::vector<ClientId_t>{event.client}));
            EXPECT_TRUE(server->accept(event.client));
        }
    };
    ASSERT_TRUE(join("ticket-1"));
    const ClientId_t id = client->clientId();
    client->setConnectData(bytesOf("ticket-2"));
    cutConnection();

    ASSERT_TRUE(runUntil([&] { return count(EServerEvent::kClientResumed) == 1 && client->state() == EClientState::kConnected; }));
    EXPECT_EQ(shown, (std::vector<std::string>{"join:ticket-1", "resume:ticket-2"}));
    EXPECT_EQ(client->clientId(), id);
    EXPECT_EQ(count(EServerEvent::kClientConnected), 1);
}

TEST_F(Session, TheGameMayTurnAReturningClientAway) {
    server->execute("sv_resume_auth 1");
    gameServerAuth = [&](const ServerEvent_t& event) {
        if (event.type != EServerEvent::kClientConnecting) {
            return;
        }
        if (event.resuming) {
            server->reject(event.client, "ticket expired");
        } else {
            server->accept(event.client);
        }
    };
    ASSERT_TRUE(join());
    cutConnection();

    ASSERT_TRUE(runUntil([&] { return client->state() == EClientState::kDisconnected; }));
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->text, "ticket expired");
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->reason, EDisconnectReason::kRejected);
    ASSERT_NE(serverEvent(EServerEvent::kClientDisconnected), nullptr);
    EXPECT_EQ(serverEvent(EServerEvent::kClientDisconnected)->reason, EDisconnectReason::kRejected);
    EXPECT_EQ(server->clientCount(), 0u);
}

// A suspended client cannot be owed messages without end.
TEST_F(Session, TooManyWaitingReliableMessagesEndTheSession) {
    ASSERT_TRUE(join());
    const ClientId_t id = client->clientId();
    server->execute("net_reliable_buffer 8");
    ASSERT_TRUE(cutAndStayAway());

    bool sent = true;
    for (int i = 0; i < 32 && sent; ++i) {
        sent = server->sendMessage(id, 1, bytesOf("x"), EDeliver::kReliable);
    }
    EXPECT_FALSE(sent);
    frame();
    ASSERT_NE(serverEvent(EServerEvent::kClientDisconnected), nullptr);
    EXPECT_EQ(serverEvent(EServerEvent::kClientDisconnected)->reason, EDisconnectReason::kOverflow);
    EXPECT_FALSE(server->clientInfo(id).has_value());
}

// --- the same session over an encrypted connection ---

// --- a game that is its own server ---

// Both ends in one process on loopback networks: no socket is opened.
class LocalSession : public Session {
protected:
    INetwork* serverNetwork() override { return networks->createLoopback(); }
    INetwork* clientNetwork() override { return networks->createLoopback(); }
};

TEST_F(LocalSession, ABuiltInServerRunsAWholeSessionWithoutSockets) {
    const ComponentDesc_t position{.id = kPosition, .name = "position", .size = sizeof(float), .interpolation = EInterpolation::kSnap};
    ASSERT_TRUE(server->defineComponent(position));
    ASSERT_TRUE(client->defineComponent(position));
    ASSERT_TRUE(join("ticket"));
    EXPECT_EQ(textOf(serverEvent(EServerEvent::kClientConnecting)->data), "ticket");
    // The number is not a port of the operating system.
    INetwork* sockets = networks->createNetwork();
    EXPECT_TRUE(sockets->listen(port));
    sockets->shutdown();

    const float value = 5.0f;
    ASSERT_TRUE(server->setState(1, kPosition, {reinterpret_cast<const uint8_t*>(&value), sizeof(value)}));
    EXPECT_TRUE(client->sendMessage(1, bytesOf("c1"), EDeliver::kReliable));
    EXPECT_TRUE(client->sendMessage(1, bytesOf("c2"), EDeliver::kUnreliable));
    EXPECT_TRUE(server->sendMessage(client->clientId(), 1, bytesOf("s1"), EDeliver::kReliable));
    EXPECT_TRUE(client->sendInput(1, bytesOf("forward")));
    ASSERT_TRUE(runUntil([&] {
        return client->hasSnapshot() && heardByServer().size() == 2 && heardByClient().size() == 1 && client->ackedInput() == 1;
    }));
    EXPECT_EQ(heardByServer(), (std::vector<std::string>{"c1", "c2"}));

    server->kick(client->clientId(), "bye");
    ASSERT_TRUE(runUntil([&] { return client->state() == EClientState::kDisconnected; }));
    EXPECT_EQ(clientEvent(EClientEvent::kDisconnected)->text, "bye");
}

// net_fake_* work on a built-in server too: netcode is tested the same way with and without sockets.
TEST_F(LocalSession, FakeLagAppliesWithoutSockets) {
    ASSERT_TRUE(join());
    client->execute("net_fake_lag_ms 150");
    frame();
    frame();
    const auto sent = std::chrono::steady_clock::now();
    ASSERT_TRUE(client->sendMessage(1, bytesOf("late"), EDeliver::kReliable));
    ASSERT_TRUE(runUntil([&] { return heardByServer().size() == 1; }));
    EXPECT_GE(std::chrono::steady_clock::now() - sent, std::chrono::milliseconds(140));
}

TEST_F(LocalSession, ABrokenLinkIsResumed) {
    ASSERT_TRUE(join());
    const ClientId_t id = client->clientId();
    cutConnection();
    ASSERT_TRUE(runUntil([&] { return count(EServerEvent::kClientResumed) == 1 && client->state() == EClientState::kConnected; }));
    EXPECT_EQ(client->clientId(), id);
}

// A listen server: the host's own client on loopback, a second player over sockets, both in this process
// (engine.dll gives as many ends as asked for).
class ListenSession : public Session {
protected:
    INetwork* serverNetwork() override { return networks->createCombined(networks->createLoopback(), networks->createNetwork()); }
    INetwork* clientNetwork() override { return networks->createLoopback(); }
};

TEST_F(ListenSession, TheHostAndARemotePlayerShareOneServer) {
    IVars* guestVars = varSets->createVars();
    IEngineToClient* guest = engine->createClient();
    ASSERT_NE(guest, client);
    ASSERT_TRUE(guest->initialize({.network = networks->createNetwork(),
                                   .vars = guestVars,
                                   .replication = replication->createClient({.tickSeconds = kTick, .vars = guestVars})}));
    ASSERT_TRUE(join());
    ASSERT_TRUE(guest->connect("127.0.0.1", port));
    std::vector<std::string> heardByGuest;
    const auto guestFrame = [&] {
        guest->update(now);
        while (auto event = guest->nextEvent()) {
            if (event->type == EClientEvent::kMessage) heardByGuest.push_back(textOf(event->data));
        }
    };
    ASSERT_TRUE(runUntil([&] {
        guestFrame();
        return guest->state() == EClientState::kConnected;
    }));
    EXPECT_EQ(server->clientCount(), 2u);
    EXPECT_NE(guest->clientId(), client->clientId());

    server->broadcastMessage(3, bytesOf("welcome"), EDeliver::kReliable);
    EXPECT_TRUE(guest->sendMessage(4, bytesOf("from guest"), EDeliver::kReliable));
    EXPECT_TRUE(client->sendMessage(4, bytesOf("from host"), EDeliver::kReliable));
    ASSERT_TRUE(runUntil([&] {
        guestFrame();
        return heardByGuest.size() == 1 && heardByClient().size() == 1 && heardByServer().size() == 2;
    }));
    EXPECT_EQ(heardByGuest.front(), "welcome");
    guest->disconnect();
}

// The session does not know about encryption: the host turns it on on the two transports, and everything
// (handshake, the resume token, snapshots, messages) travels sealed.
class SecureSession : public Session {
protected:
    void configure() override {
        auto* crypto = e2e::interfaceOf<ICrypto>("crypto", kCryptoInterface);
        ASSERT_NE(crypto, nullptr);
        const SignKeys_t identity = crypto->signKeys();
        serverDesc.network->setEncryption({.crypto = crypto, .identity = identity.secretKey});
        clientDesc.network->setEncryption({.crypto = crypto, .expectedServer = identity.publicKey});
    }
};

TEST_F(SecureSession, JoinsTalksAndResumes) {
    const ComponentDesc_t position{.id = kPosition, .name = "position", .size = sizeof(float), .interpolation = EInterpolation::kSnap};
    ASSERT_TRUE(server->defineComponent(position));
    ASSERT_TRUE(client->defineComponent(position));
    ASSERT_TRUE(join("ticket"));
    ASSERT_TRUE(clientDesc.network->serverIdentity().has_value());
    const ClientId_t id = client->clientId();

    const float value = 5.0f;
    ASSERT_TRUE(server->setState(1, kPosition, {reinterpret_cast<const uint8_t*>(&value), sizeof(value)}));
    EXPECT_TRUE(client->sendMessage(1, bytesOf("c1"), EDeliver::kReliable));
    EXPECT_TRUE(server->sendMessage(id, 1, bytesOf("s1"), EDeliver::kReliable));
    ASSERT_TRUE(runUntil([&] { return client->hasSnapshot() && heardByServer().size() == 1 && heardByClient().size() == 1; }));

    cutConnection();
    ASSERT_TRUE(runUntil([&] { return count(EServerEvent::kClientResumed) == 1 && client->state() == EClientState::kConnected; }));
    EXPECT_EQ(client->clientId(), id);
    EXPECT_TRUE(client->sendMessage(1, bytesOf("c2"), EDeliver::kReliable));
    ASSERT_TRUE(runUntil([&] { return heardByServer() == std::vector<std::string>{"c1", "c2"}; }));
}

}  // namespace
