// dedicated_server: the game's server alone, on sockets. No window, no GPU: none of the drawing modules is loaded.
#include "host/launch.hpp"
#include "server/game_server.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <thread>

namespace {

std::atomic<bool> g_stop{false};

void onSignal(int) {
    g_stop = true;
}

}  // namespace

int main(int argc, char** argv) {
    const auto args = game::parseArgs(argc, argv);
    if (!args) {
        return 1;
    }
    zigzag::CHost host;
    if (!host.start(game::hostDesc(argv[0], "dedicated_server", args->options.log))) {
        host.exit(1);
    }

    auto* engine = host.get<zigzag::IEngineFactory>("engine", zigzag::kEngineFactoryInterface);
    auto* networks = host.get<zigzag::INetworkFactory>("network", zigzag::kNetworkFactoryInterface);
    auto* varsFactory = host.get<zigzag::IVarsFactory>("vars", zigzag::kVarsFactoryInterface);
    auto* replication = host.get<zigzag::IReplicationFactory>("replication", zigzag::kReplicationFactoryInterface);
    auto* physics = host.get<zigzag::IPhysicsFactory>("physics", zigzag::kPhysicsFactoryInterface);
    auto* worlds = host.get<zigzag::IWorldFactory>("world", zigzag::kWorldFactoryInterface);
    if (engine == nullptr || networks == nullptr || varsFactory == nullptr || replication == nullptr || physics == nullptr || worlds == nullptr) {
        host.exit(1);
    }

    // Settings are variables: the config file first, then "+name value" from the command line on top.
    zigzag::IVars* vars = varsFactory->createVars();
    vars->loadFile("assets/config/server.cfg");
    vars->applyLaunchArgs(args->vars);

    const float tick = zigzag::tickDeltaFor(args->options.tickRate);
    game::CGameServer server;
    const zigzag::SessionNetworks_t ends = zigzag::createSessionNetworks(*networks, zigzag::ESessionMode::kDedicated);
    if (!server.start({.engine = engine, .network = ends.server, .vars = vars, .replication = replication,
                       .physics = physics, .worlds = worlds, .tickSeconds = tick, .port = args->options.port})) {
        host.exit(1);
    }

    std::signal(SIGINT, &onSignal);
    std::signal(SIGTERM, &onSignal);
    const auto step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<float>{tick});
    auto next = std::chrono::steady_clock::now();
    while (!g_stop) {
        host.pump();
        server.tick();
        next += step;
        std::this_thread::sleep_until(next);  // the process has nothing else to do between two ticks
    }
    server.stop();
    host.exit(0);
}
