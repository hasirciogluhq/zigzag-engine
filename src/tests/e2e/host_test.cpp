#include "engine/host/drawing.hpp"
#include "engine/interface/i_engine.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_renderer.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <thread>

namespace {

using namespace zigzag;

constexpr float kTick = 1.0f / 64.0f;

TEST(Host, StartsTheSharedServicesAndLoadsModulesOnce) {
    CHost& host = e2e::host();
    EXPECT_NE(host.log(), nullptr);
    EXPECT_NE(host.threads(), nullptr);
    EXPECT_NE(host.files(), nullptr);
    EXPECT_EQ(&host.module("vars"), &host.module("vars"));
    EXPECT_NE(host.get<IVarsFactory>("vars", kVarsFactoryInterface), nullptr);
}

TEST(Host, SaysWhichEndsAModeHas) {
    auto* networks = e2e::host().get<INetworkFactory>("network", kNetworkFactoryInterface);
    ASSERT_NE(networks, nullptr);
    for (const ESessionMode mode : {ESessionMode::kOffline, ESessionMode::kListen, ESessionMode::kClient, ESessionMode::kDedicated}) {
        const SessionNetworks_t ends = createSessionNetworks(*networks, mode);
        EXPECT_EQ(ends.server != nullptr, hasServer(mode));
        EXPECT_EQ(ends.client != nullptr, hasClient(mode));
    }
}

// One game loop, run in every way a player can be connected. Only the networks and the address differ.
class HostSession : public testing::TestWithParam<ESessionMode> {
protected:
    // A client end with its own variables and replication.
    static IEngineToClient* makeClient(INetwork* network) {
        CHost& host = e2e::host();
        IVars* vars = host.get<IVarsFactory>("vars", kVarsFactoryInterface)->createVars();
        auto* replication = host.get<IReplicationFactory>("replication", kReplicationFactoryInterface);
        IEngineToClient* client = host.get<IEngineFactory>("engine", kEngineFactoryInterface)->createClient();
        const bool ready = client->initialize({.network = network,
                                               .vars = vars,
                                               .replication = replication->createClient({.tickSeconds = kTick, .vars = vars})});
        return ready ? client : nullptr;
    }

    static IEngineToServer* makeServer(INetwork* network, uint16_t port) {
        CHost& host = e2e::host();
        IVars* vars = host.get<IVarsFactory>("vars", kVarsFactoryInterface)->createVars();
        auto* replication = host.get<IReplicationFactory>("replication", kReplicationFactoryInterface);
        IEngineToServer* server = host.get<IEngineFactory>("engine", kEngineFactoryInterface)->createServer();
        const bool ready = server->start({.network = network,
                                          .vars = vars,
                                          .replication = replication->createServer({.tickSeconds = kTick, .vars = vars}),
                                          .tickSeconds = kTick},
                                         port);
        return ready ? server : nullptr;
    }

    static bool joins(IEngineToServer& server, IEngineToClient& client) {
        const auto begin = std::chrono::steady_clock::now();
        double now = 0.0;
        while (client.state() != EClientState::kConnected && now < 5.0) {
            server.beginTick();
            while (const auto event = server.nextEvent()) {
                if (event->type == EServerEvent::kClientConnecting) {
                    server.accept(event->client);
                }
            }
            server.endTick();
            client.update(now);
            while (client.nextEvent()) {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            now = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        }
        return client.state() == EClientState::kConnected;
    }
};

TEST_P(HostSession, APlayerJoins) {
    auto* networks = e2e::host().get<INetworkFactory>("network", kNetworkFactoryInterface);
    ASSERT_NE(networks, nullptr);
    const ESessionMode mode = GetParam();
    const auto port = static_cast<uint16_t>(47700 + static_cast<int>(mode));
    const SessionNetworks_t ends = createSessionNetworks(*networks, mode);
    // The end a mode does not have is another process: play its part here.
    INetwork* serverNetwork = hasServer(mode) ? ends.server : createSessionNetworks(*networks, ESessionMode::kDedicated).server;
    INetwork* clientNetwork = hasClient(mode) ? ends.client : createSessionNetworks(*networks, ESessionMode::kClient).client;
    const bool local = hasServer(mode) && hasClient(mode);

    IEngineToServer* server = makeServer(serverNetwork, port);
    IEngineToClient* client = makeClient(clientNetwork);
    ASSERT_NE(server, nullptr);
    ASSERT_NE(client, nullptr);
    ASSERT_TRUE(client->connect(local ? "" : "127.0.0.1", port));
    EXPECT_TRUE(joins(*server, *client));
    EXPECT_EQ(server->clientCount(), 1u);
    client->disconnect();
    server->stop();
}

INSTANTIATE_TEST_SUITE_P(Modes, HostSession,
                         testing::Values(ESessionMode::kOffline, ESessionMode::kListen, ESessionMode::kClient, ESessionMode::kDedicated),
                         [](const testing::TestParamInfo<ESessionMode>& info) {
                             switch (info.param) {
                                 case ESessionMode::kOffline: return "Offline";
                                 case ESessionMode::kListen: return "Listen";
                                 case ESessionMode::kClient: return "Client";
                                 case ESessionMode::kDedicated: return "Dedicated";
                             }
                             return "Unknown";
                         });

// No GPU on this machine: nothing to draw with.
bool hasGpu() {
    auto* graphics = e2e::interfaceOf<IGraphics>("graphics", kGraphicsInterface);
    if (graphics == nullptr || !graphics->initialize({})) {
        return false;
    }
    graphics->shutdown();
    return true;
}

TEST(HostDrawing, StartsEverythingOffScreenDrawsAFrameAndStartsAgain) {
    if (!hasGpu()) {
        GTEST_SKIP() << "no GPU";
    }
    for (int round = 0; round < 2; ++round) {
        auto drawing = startDrawing(e2e::host(), {.offscreen = true, .render2d = true});
        ASSERT_TRUE(drawing.has_value()) << drawing.error();
        EXPECT_EQ(drawing->platform, nullptr);
        EXPECT_EQ(drawing->debugui, nullptr);
        ASSERT_NE(drawing->renderer, nullptr);
        EXPECT_NE(drawing->renderer2d, nullptr);
        EXPECT_NE(drawing->gui, nullptr);
        EXPECT_NE(drawing->font, kNoFamily);

        const GpuTextureHandle_t target = drawing->graphics->createTexture(
            {.width = 32, .height = 32, .format = EGpuFormat::kRgba8Unorm, .usage = EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled}, {});
        ASSERT_TRUE(target.valid());
        e2e::host().pump();
        pumpDrawing(*drawing);
        drawing->renderer->beginFrame({});
        drawing->renderer->setView({.target = target});
        drawing->renderer->endFrame();
        EXPECT_EQ(drawing->renderer->stats().views, 1u);

        stopDrawing(*drawing);
        EXPECT_EQ(drawing->graphics, nullptr);
        EXPECT_EQ(drawing->renderer, nullptr);
    }
}

TEST(HostDrawing, StartsOnlyWhatIsAskedFor) {
    if (!hasGpu()) {
        GTEST_SKIP() << "no GPU";
    }
    auto drawing = startDrawing(e2e::host(), {.offscreen = true, .render3d = false, .render2d = true, .gui = false});
    ASSERT_TRUE(drawing.has_value()) << drawing.error();
    EXPECT_EQ(drawing->renderer, nullptr);
    EXPECT_EQ(drawing->materials, nullptr);
    EXPECT_EQ(drawing->lighting, nullptr);
    EXPECT_EQ(drawing->gui, nullptr);
    EXPECT_NE(drawing->renderer2d, nullptr);
    stopDrawing(*drawing);
}

TEST(HostDrawing, SaysWhyItCouldNotStartAndLeavesNothingRunning) {
    if (!hasGpu()) {
        GTEST_SKIP() << "no GPU";
    }
    const auto drawing = startDrawing(e2e::host(), {.offscreen = true, .font = "fonts/no_such_font.ttf"});
    ASSERT_FALSE(drawing.has_value());
    EXPECT_NE(drawing.error().find("no_such_font"), std::string::npos) << drawing.error();
    EXPECT_TRUE(hasGpu());  // graphics was shut down: it can be started again
}

TEST(HostDrawing, DebugUiNeedsAWindow) {
    EXPECT_FALSE(startDrawing(e2e::host(), {.offscreen = true, .debugui = true}).has_value());
}

}  // namespace
