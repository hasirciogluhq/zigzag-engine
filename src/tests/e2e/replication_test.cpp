#include "engine/interface/i_replication.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <tuple>

namespace {

using namespace zigzag;

constexpr float kTick = 0.1f;  // long ticks keep the time arithmetic readable
constexpr uint32_t kPeer = 1;

// What a game would replicate. The engine only sees the bytes and the field list.
struct Mover_t {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float yaw = 0.0f;
    uint32_t health = 100;
};
constexpr ComponentId_t kMover = 1;    // blended
constexpr ComponentId_t kRocket = 2;   // blended and extrapolated
constexpr ComponentId_t kScore = 3;    // slow and unimportant
constexpr ComponentId_t kUrgent = 4;   // goes first when the packet is full

template <typename T>
std::span<const uint8_t> bytesOf(const T& value) {
    return {reinterpret_cast<const uint8_t*>(&value), sizeof(T)};
}

template <typename T>
T as(std::span<const uint8_t> bytes) {
    T value{};
    EXPECT_EQ(bytes.size(), sizeof(T));
    std::memcpy(&value, bytes.data(), std::min(bytes.size(), sizeof(T)));
    return value;
}

// One server and one client from replication.dll, wired by hand: the test is the network.
class Replication : public testing::Test {
protected:
    void SetUp() override {
        auto* varsFactory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        factory = e2e::interfaceOf<IReplicationFactory>("replication", kReplicationFactoryInterface);
        ASSERT_NE(varsFactory, nullptr);
        ASSERT_NE(factory, nullptr);
        vars = varsFactory->createVars();
        server = factory->createServer({.tickSeconds = kTick, .vars = vars});
        client = factory->createClient({.tickSeconds = kTick, .vars = vars});

        const std::vector<FieldDesc_t> fields{{.offset = 0, .type = EFieldType::kVec3}, {.offset = 12, .type = EFieldType::kAngle}};
        // Both ends must know the same components.
        const std::vector<ComponentDesc_t> components{
            {.id = kMover, .name = "mover", .size = sizeof(Mover_t), .fields = fields},
            {.id = kRocket, .name = "rocket", .size = sizeof(Mover_t), .fields = fields, .interpolation = EInterpolation::kExtrapolate},
            {.id = kScore, .name = "score", .size = sizeof(uint32_t), .sendInterval = 4, .interpolation = EInterpolation::kSnap},
            {.id = kUrgent, .name = "urgent", .size = 64, .priority = 10, .interpolation = EInterpolation::kSnap},
        };
        for (const ComponentDesc_t& desc : components) {
            ASSERT_TRUE(server->defineComponent(desc));
            ASSERT_TRUE(client->defineComponent(desc));
        }
        server->addPeer(kPeer);
    }

    // A tick whose packet arrives at once and is acknowledged at once. The client's clock equals the server's.
    bool deliver(uint32_t tick) {
        const bool used = client->receive(server->buildPacket(kPeer, tick), tick * static_cast<double>(kTick));
        EXPECT_TRUE(server->receive(kPeer, client->buildAck(tick * static_cast<double>(kTick))));
        return used;
    }

    // The client's picture with interpolation out of the way: exactly the newest snapshot.
    std::vector<ReplicatedRecord_t> newest() {
        vars->set("net_interpolate", false);
        vars->commit();
        std::vector<ReplicatedRecord_t> records;
        client->sample(0.0, records);
        vars->set("net_interpolate", true);
        vars->commit();
        return records;
    }

    static const ReplicatedRecord_t* find(const std::vector<ReplicatedRecord_t>& records, NetEntity_t entity, ComponentId_t component) {
        const auto found = std::ranges::find_if(records, [&](const ReplicatedRecord_t& r) { return r.entity == entity && r.component == component; });
        return found != records.end() ? &*found : nullptr;
    }

    IReplicationFactory* factory = nullptr;
    IVars* vars = nullptr;
    IReplicationServer* server = nullptr;
    IReplicationClient* client = nullptr;
};

TEST_F(Replication, DefinesItsVariablesAndProfiles) {
    for (const char* name : {"net_delta", "net_max_packet_bytes", "net_snapshot_history", "net_interpolate", "net_interp_delay",
                             "net_extrapolate_max", "net_predict", "net_predict_max_inputs"}) {
        EXPECT_TRUE(vars->defined(name)) << name;
    }
    EXPECT_EQ(vars->profiles(), (std::vector<std::string>{"bad", "lan", "wan"}));
    EXPECT_TRUE(vars->applyProfile("lan"));
    vars->commit();
    EXPECT_FLOAT_EQ(vars->getFloat("net_interp_delay"), 0.05f);
}

TEST_F(Replication, RefusesBadComponentsAndBadData) {
    EXPECT_FALSE(server->defineComponent({.id = 9, .size = 0}));
    EXPECT_FALSE(server->defineComponent({.id = 9, .size = 8, .fields = {{.offset = 4, .type = EFieldType::kVec3}}})) << "field past the end";
    EXPECT_FALSE(server->defineComponent({.id = kMover, .size = 4})) << "id taken";
    EXPECT_FALSE(server->set(1, 77, bytesOf(Mover_t{}))) << "unknown component";
    EXPECT_FALSE(server->set(1, kMover, bytesOf(uint32_t{1}))) << "wrong size";
    EXPECT_TRUE(server->buildPacket(999, 1).empty()) << "unknown peer";
}

TEST_F(Replication, TheFirstPacketIsFullThenOnlyChangesTravel) {
    ASSERT_TRUE(server->set(1, kMover, bytesOf(Mover_t{.x = 1.0f})));
    ASSERT_TRUE(server->set(2, kMover, bytesOf(Mover_t{.x = 2.0f})));
    EXPECT_FALSE(client->hasSnapshot());

    ASSERT_TRUE(deliver(1));
    EXPECT_TRUE(server->stats(kPeer).full);
    EXPECT_EQ(server->stats(kPeer).records, 2u);
    EXPECT_TRUE(client->hasSnapshot());
    EXPECT_EQ(client->latestTick(), 1u);

    ASSERT_TRUE(deliver(2));
    EXPECT_FALSE(server->stats(kPeer).full);
    EXPECT_EQ(server->stats(kPeer).records, 0u) << "nothing changed";
    const uint32_t idleBytes = server->stats(kPeer).bytes;

    ASSERT_TRUE(server->set(2, kMover, bytesOf(Mover_t{.x = 2.5f})));
    ASSERT_TRUE(deliver(3));
    EXPECT_EQ(server->stats(kPeer).records, 1u);
    EXPECT_GT(server->stats(kPeer).bytes, idleBytes);

    const auto records = newest();
    ASSERT_EQ(records.size(), 2u);
    EXPECT_FLOAT_EQ(as<Mover_t>(find(records, 1, kMover)->data).x, 1.0f) << "kept from the baseline";
    EXPECT_FLOAT_EQ(as<Mover_t>(find(records, 2, kMover)->data).x, 2.5f);
}

TEST_F(Replication, LostPacketsAreMadeUpForByTheNextOne) {
    server->set(1, kMover, bytesOf(Mover_t{.x = 1.0f}));
    ASSERT_TRUE(deliver(1));

    // Ticks 2..5 are lost on the way. The server keeps building on tick 1, the last one the client confirmed.
    for (uint32_t tick = 2; tick <= 5; ++tick) {
        server->set(1, kMover, bytesOf(Mover_t{.x = static_cast<float>(tick)}));
        server->set(tick, kMover, bytesOf(Mover_t{}));  // new entities appear meanwhile
        std::ignore = server->buildPacket(kPeer, tick);
    }
    server->removeEntity(3);
    ASSERT_TRUE(deliver(6));

    const auto records = newest();
    EXPECT_EQ(records.size(), 4u);  // entities 1, 2, 4, 5
    EXPECT_FLOAT_EQ(as<Mover_t>(find(records, 1, kMover)->data).x, 5.0f);
    EXPECT_EQ(find(records, 3, kMover), nullptr);
    EXPECT_NE(find(records, 5, kMover), nullptr);
}

TEST_F(Replication, OldAndBrokenPacketsAreNotUsed) {
    server->set(1, kMover, bytesOf(Mover_t{}));
    const std::vector<uint8_t> first = server->buildPacket(kPeer, 1);
    const std::vector<uint8_t> second = server->buildPacket(kPeer, 2);
    ASSERT_TRUE(client->receive(second, 0.2));
    EXPECT_FALSE(client->receive(first, 0.3)) << "arrived after a newer one";
    EXPECT_FALSE(client->receive(second, 0.3)) << "duplicate";
    EXPECT_FALSE(client->receive(std::span{second}.first(second.size() - 3), 0.4)) << "cut short";
    EXPECT_FALSE(client->receive({}, 0.4));
    EXPECT_FALSE(server->receive(kPeer, second)) << "not an acknowledgement";
    EXPECT_EQ(client->latestTick(), 2u);
}

TEST_F(Replication, AClientThatStartsOverGetsAFullPacketAgain) {
    server->set(1, kMover, bytesOf(Mover_t{.x = 4.0f}));
    ASSERT_TRUE(deliver(1));
    ASSERT_TRUE(deliver(2));

    client->reset();
    EXPECT_FALSE(client->receive(server->buildPacket(kPeer, 3), 0.3)) << "built on a snapshot the client no longer has";
    ASSERT_TRUE(server->receive(kPeer, client->buildAck(0.3)));  // "I have nothing"
    ASSERT_TRUE(deliver(4));
    EXPECT_TRUE(server->stats(kPeer).full);
    EXPECT_EQ(newest().size(), 1u);
}

// The server's side of a reconnect: it is told the peer has nothing left, without waiting for an acknowledgement.
TEST_F(Replication, AResetPeerGetsAFullPacketAndKeepsItsVisibility) {
    server->set(1, kMover, bytesOf(Mover_t{.x = 4.0f}));
    server->set(2, kMover, bytesOf(Mover_t{.x = 5.0f}));
    server->setEntityVisible(kPeer, 2, false);
    ASSERT_TRUE(deliver(1));
    ASSERT_TRUE(deliver(2));
    EXPECT_FALSE(server->stats(kPeer).full);

    server->resetPeer(kPeer);
    ASSERT_TRUE(server->receive(kPeer, client->buildAck(0.25))) << "a late acknowledgement of the old connection";
    ASSERT_TRUE(deliver(3));
    EXPECT_TRUE(server->stats(kPeer).full) << "the old acknowledgement must not bring the old baseline back";
    EXPECT_EQ(server->stats(kPeer).records, 1u) << "entity 2 is still hidden";
    EXPECT_EQ(newest().size(), 1u);
}

TEST_F(Replication, RemovedAndHiddenEntitiesDisappear) {
    server->set(1, kMover, bytesOf(Mover_t{}));
    server->set(1, kScore, bytesOf(uint32_t{5}));
    server->set(2, kMover, bytesOf(Mover_t{}));
    ASSERT_TRUE(deliver(1));
    EXPECT_EQ(newest().size(), 3u);

    server->remove(1, kScore);
    server->setEntityVisible(kPeer, 2, false);
    ASSERT_TRUE(deliver(2));
    EXPECT_EQ(server->stats(kPeer).removed, 2u);
    auto records = newest();
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].entity, 1u);
    EXPECT_EQ(records[0].component, kMover);

    server->setEntityVisible(kPeer, 2, true);
    ASSERT_TRUE(deliver(3));
    EXPECT_NE(find(newest(), 2, kMover), nullptr) << "visible again: it comes back";
}

TEST_F(Replication, ASlowComponentWaitsForItsTurn) {
    server->set(1, kScore, bytesOf(uint32_t{1}));
    ASSERT_TRUE(deliver(1));
    EXPECT_EQ(as<uint32_t>(find(newest(), 1, kScore)->data), 1u) << "a new record never waits";

    server->set(1, kScore, bytesOf(uint32_t{2}));
    for (uint32_t tick = 2; tick <= 3; ++tick) {
        ASSERT_TRUE(deliver(tick));
        EXPECT_EQ(as<uint32_t>(find(newest(), 1, kScore)->data), 1u) << "tick " << tick << ": sendInterval is 4";
    }
    ASSERT_TRUE(deliver(4));
    EXPECT_EQ(as<uint32_t>(find(newest(), 1, kScore)->data), 2u);
}

TEST_F(Replication, WhenThePacketIsFullImportantThingsGoFirst) {
    vars->set("net_max_packet_bytes", 170);  // room for the header and two 64-byte records, nothing more
    vars->commit();
    const std::array<uint8_t, 64> payload{7};
    for (NetEntity_t entity = 1; entity <= 4; ++entity) {
        server->set(entity, kMover, bytesOf(Mover_t{}));
    }
    server->set(50, kUrgent, payload);
    server->set(51, kUrgent, payload);

    ASSERT_TRUE(deliver(1));
    EXPECT_LE(server->stats(kPeer).bytes, 170u);
    EXPECT_EQ(server->stats(kPeer).records, 2u);
    EXPECT_EQ(server->stats(kPeer).deferred, 4u);
    auto records = newest();
    EXPECT_NE(find(records, 50, kUrgent), nullptr);
    EXPECT_NE(find(records, 51, kUrgent), nullptr);

    // What did not fit follows in the next packets.
    ASSERT_TRUE(deliver(2));
    EXPECT_EQ(newest().size(), 6u);
    EXPECT_EQ(server->stats(kPeer).deferred, 0u);
}

TEST_F(Replication, WithDeltaOffEverythingIsSentEveryTime) {
    vars->set("net_delta", false);
    vars->commit();
    server->set(1, kMover, bytesOf(Mover_t{}));
    server->set(2, kMover, bytesOf(Mover_t{}));
    ASSERT_TRUE(deliver(1));
    ASSERT_TRUE(deliver(2));
    EXPECT_TRUE(server->stats(kPeer).full);
    EXPECT_EQ(server->stats(kPeer).records, 2u);
}

TEST_F(Replication, ThePictureIsBlendedBetweenTwoSnapshots) {
    const float nearPi = std::numbers::pi_v<float> - 0.1f;
    server->set(1, kMover, bytesOf(Mover_t{.x = 0.0f, .yaw = nearPi, .health = 100}));
    server->set(1, kScore, bytesOf(uint32_t{1}));
    ASSERT_TRUE(deliver(10));  // server time 1.0
    server->set(1, kMover, bytesOf(Mover_t{.x = 10.0f, .yaw = -nearPi, .health = 40}));
    server->set(2, kMover, bytesOf(Mover_t{}));  // appears in the second snapshot
    ASSERT_TRUE(deliver(11));  // server time 1.1

    // net_interp_delay is 0.1: at local time 1.15 the picture is server time 1.05, half way.
    std::vector<ReplicatedRecord_t> records;
    client->sample(1.15, records);
    const auto mover = as<Mover_t>(find(records, 1, kMover)->data);
    EXPECT_NEAR(mover.x, 5.0f, 1e-3f);
    EXPECT_NEAR(std::abs(mover.yaw), std::numbers::pi_v<float>, 1e-3f) << "an angle turns the short way, through pi";
    EXPECT_EQ(mover.health, 100u) << "bytes outside the fields are not blended";
    EXPECT_EQ(find(records, 2, kMover), nullptr) << "it does not exist yet at that moment";

    client->sample(1.1 + 0.025, records);
    EXPECT_NEAR(as<Mover_t>(find(records, 1, kMover)->data).x, 2.5f, 1e-3f);

    client->sample(0.5, records);
    EXPECT_FLOAT_EQ(as<Mover_t>(find(records, 1, kMover)->data).x, 0.0f) << "before the oldest snapshot: the oldest";
}

TEST_F(Replication, InterpolationCanBeTurnedOffAndTheDelayChanged) {
    server->set(1, kMover, bytesOf(Mover_t{.x = 0.0f}));
    ASSERT_TRUE(deliver(10));
    server->set(1, kMover, bytesOf(Mover_t{.x = 10.0f}));
    ASSERT_TRUE(deliver(11));
    std::vector<ReplicatedRecord_t> records;

    vars->execute("net_interp_delay 0.05");
    vars->commit();
    client->sample(1.1, records);  // server time 1.05
    EXPECT_NEAR(as<Mover_t>(records[0].data).x, 5.0f, 1e-3f);

    vars->execute("net_interpolate 0");
    vars->commit();
    client->sample(1.1, records);
    EXPECT_FLOAT_EQ(as<Mover_t>(records[0].data).x, 10.0f);
}

TEST_F(Replication, WhenNewsStopsExtrapolatingComponentsContinueForAWhile) {
    server->set(1, kRocket, bytesOf(Mover_t{.x = 0.0f}));
    server->set(2, kMover, bytesOf(Mover_t{.x = 0.0f}));
    ASSERT_TRUE(deliver(10));
    server->set(1, kRocket, bytesOf(Mover_t{.x = 10.0f}));
    server->set(2, kMover, bytesOf(Mover_t{.x = 10.0f}));
    ASSERT_TRUE(deliver(11));

    std::vector<ReplicatedRecord_t> records;
    client->sample(1.3, records);  // server time 1.2: one tick past the newest snapshot
    EXPECT_NEAR(as<Mover_t>(find(records, 1, kRocket)->data).x, 20.0f, 1e-3f);
    EXPECT_FLOAT_EQ(as<Mover_t>(find(records, 2, kMover)->data).x, 10.0f) << "kLinear holds the last value";

    client->sample(60.0, records);  // long silence: net_extrapolate_max (0.25 s) is the limit
    EXPECT_NEAR(as<Mover_t>(find(records, 1, kRocket)->data).x, 35.0f, 1e-2f);
}

// The client's clock runs 1000 s ahead of the server's and every packet takes 50 ms each way.
TEST_F(Replication, ClockAndRoundTripAreMeasured) {
    constexpr double kAhead = 1000.0;
    constexpr double kTrip = 0.05;
    EXPECT_FLOAT_EQ(client->rttSeconds(), 0.0f);
    server->set(1, kMover, bytesOf(Mover_t{}));
    for (uint32_t tick = 1; tick <= 20; ++tick) {
        const double sentAt = tick * static_cast<double>(kTick);  // server clock
        const double arrivesAt = sentAt + kTrip + kAhead;         // client clock
        ASSERT_TRUE(client->receive(server->buildPacket(kPeer, tick), arrivesAt));
        ASSERT_TRUE(server->receive(kPeer, client->buildAck(arrivesAt)));  // read by the server during the next tick
    }
    EXPECT_NEAR(client->rttSeconds(), 2.0 * kTrip, 0.005);
    const double local = 2.0 + kTrip + kAhead;  // the moment tick 20 arrived
    EXPECT_NEAR(client->serverTime(local), 2.0 + kTrip, 0.005) << "the server's clock moved on while the packet travelled";
}

TEST_F(Replication, HistoryIsLimited) {
    vars->set("net_snapshot_history", 4);
    vars->commit();
    server->set(1, kMover, bytesOf(Mover_t{}));
    // No acknowledgements at all: the server's oldest snapshots fall out, the client keeps the last four.
    for (uint32_t tick = 1; tick <= 20; ++tick) {
        server->set(1, kMover, bytesOf(Mover_t{.x = static_cast<float>(tick)}));
        ASSERT_TRUE(client->receive(server->buildPacket(kPeer, tick), tick * static_cast<double>(kTick)));
    }
    std::vector<ReplicatedRecord_t> records;
    client->sample(0.0, records);  // far in the past: the oldest snapshot still kept
    EXPECT_FLOAT_EQ(as<Mover_t>(records[0].data).x, 17.0f);
}

// --- prediction ---

struct Walk_t {
    int32_t position = 0;
};
struct Push_t {
    int32_t amount = 0;
};

class Prediction : public testing::Test {
protected:
    void SetUp() override {
        auto* varsFactory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        auto* factory = e2e::interfaceOf<IReplicationFactory>("replication", kReplicationFactoryInterface);
        ASSERT_NE(varsFactory, nullptr);
        ASSERT_NE(factory, nullptr);
        vars = varsFactory->createVars();
        prediction = factory->createPrediction(vars);
        prediction->reset(bytesOf(Walk_t{}));
        // The game's own simulation step, the same one its server runs.
        prediction->setStep([](std::span<uint8_t> state, std::span<const uint8_t> input, void* user) {
            Walk_t walk;
            Push_t push;
            std::memcpy(&walk, state.data(), sizeof(walk));
            std::memcpy(&push, input.data(), sizeof(push));
            walk.position += push.amount;
            std::memcpy(state.data(), &walk, sizeof(walk));
            ++*static_cast<int*>(user);
        }, &steps);
    }

    int position() const { return as<Walk_t>(prediction->state()).position; }

    IVars* vars = nullptr;
    IPrediction* prediction = nullptr;
    int steps = 0;
};

TEST_F(Prediction, InputsApplyAtOnceAndAreNumbered) {
    EXPECT_EQ(prediction->predict(bytesOf(Push_t{1})), 1u);
    EXPECT_EQ(prediction->predict(bytesOf(Push_t{2})), 2u);
    EXPECT_EQ(prediction->predict(bytesOf(Push_t{3})), 3u);
    EXPECT_EQ(position(), 6);
    EXPECT_EQ(prediction->pendingInputs(), 3u);
}

TEST_F(Prediction, AgreementWithTheServerChangesNothing) {
    prediction->predict(bytesOf(Push_t{1}));
    prediction->predict(bytesOf(Push_t{2}));
    steps = 0;
    const PredictionResult_t result = prediction->reconcile(1, bytesOf(Walk_t{1}));
    EXPECT_FALSE(result.corrected);
    EXPECT_EQ(steps, 0) << "nothing is replayed";
    EXPECT_EQ(position(), 3);
    EXPECT_EQ(prediction->pendingInputs(), 1u);
}

TEST_F(Prediction, DisagreementResetsToTheServerAndReplaysTheRest) {
    prediction->predict(bytesOf(Push_t{1}));
    prediction->predict(bytesOf(Push_t{2}));
    prediction->predict(bytesOf(Push_t{3}));
    // The server says: after your second input you are at 10 (something pushed you), not at 3.
    const PredictionResult_t result = prediction->reconcile(2, bytesOf(Walk_t{10}));
    EXPECT_TRUE(result.corrected);
    EXPECT_EQ(result.replayed, 1u);
    EXPECT_EQ(position(), 13);

    // The replayed prediction is the new expectation: the server confirming it is not a second correction.
    EXPECT_FALSE(prediction->reconcile(3, bytesOf(Walk_t{13})).corrected);
    EXPECT_EQ(prediction->pendingInputs(), 0u);
}

TEST_F(Prediction, OldAnswersAreIgnored) {
    prediction->predict(bytesOf(Push_t{1}));
    prediction->predict(bytesOf(Push_t{1}));
    EXPECT_FALSE(prediction->reconcile(2, bytesOf(Walk_t{2})).corrected);
    EXPECT_FALSE(prediction->reconcile(1, bytesOf(Walk_t{99})).corrected) << "arrived late: newer news was already applied";
    EXPECT_FALSE(prediction->reconcile(50, bytesOf(Walk_t{99})).corrected) << "an input we never sent";
    EXPECT_EQ(position(), 2);
}

TEST_F(Prediction, ACustomComparisonAllowsSmallDifferences) {
    prediction->setEqual([](std::span<const uint8_t> predicted, std::span<const uint8_t> server, void*) {
        return std::abs(as<Walk_t>(predicted).position - as<Walk_t>(server).position) <= 1;
    }, nullptr);
    prediction->predict(bytesOf(Push_t{5}));
    EXPECT_FALSE(prediction->reconcile(1, bytesOf(Walk_t{6})).corrected) << "close enough";
    prediction->predict(bytesOf(Push_t{5}));
    EXPECT_TRUE(prediction->reconcile(2, bytesOf(Walk_t{20})).corrected);
    EXPECT_EQ(position(), 20);
}

TEST_F(Prediction, TurnedOffTheStateOnlyFollowsTheServer) {
    vars->execute("net_predict 0");
    vars->commit();
    EXPECT_EQ(prediction->predict(bytesOf(Push_t{4})), 1u) << "inputs are still numbered and sent";
    EXPECT_EQ(position(), 0);
    EXPECT_EQ(steps, 0);
    EXPECT_FALSE(prediction->reconcile(1, bytesOf(Walk_t{4})).corrected);
    EXPECT_EQ(position(), 4);
}

TEST_F(Prediction, OnlySoManyUnconfirmedInputsAreKept) {
    vars->set("net_predict_max_inputs", 3);
    vars->commit();
    for (int i = 0; i < 10; ++i) {
        prediction->predict(bytesOf(Push_t{1}));
    }
    EXPECT_EQ(prediction->pendingInputs(), 3u);
    // The server answers for an input that already fell out: its state is taken and what is left is replayed.
    const PredictionResult_t result = prediction->reconcile(5, bytesOf(Walk_t{5}));
    EXPECT_TRUE(result.corrected);
    EXPECT_EQ(result.replayed, 3u);
    EXPECT_EQ(position(), 8);
}

}  // namespace
