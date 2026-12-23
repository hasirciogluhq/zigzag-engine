// game: the player's executable. Three ways to run it, all the same game code:
//   game                      single player: the server runs in this process, the two talk over loopback (no socket)
//   game --listen             the same, and other players may join over the network (listen server)
//   game --host=<address>     join a server somewhere else
#include "client/game_client.hpp"
#include "engine/host/drawing.hpp"
#include "host/launch.hpp"
#include "server/game_server.hpp"

#include <algorithm>
#include <chrono>
#include <optional>

namespace {

constexpr char kClientConfig[] = "assets/config/client.cfg";

}  // namespace

int main(int argc, char** argv) {
    using namespace zigzag;
    const auto args = game::parseArgs(argc, argv);
    if (!args) {
        return 1;
    }
    CHost host;
    if (!host.start(game::hostDesc(argv[0], "game", args->options.log))) {
        host.exit(1);
    }

    auto* engine = host.get<IEngineFactory>("engine", kEngineFactoryInterface);
    auto* networks = host.get<INetworkFactory>("network", kNetworkFactoryInterface);
    auto* varsFactory = host.get<IVarsFactory>("vars", kVarsFactoryInterface);
    auto* replication = host.get<IReplicationFactory>("replication", kReplicationFactoryInterface);
    auto* physics = host.get<IPhysicsFactory>("physics", kPhysicsFactoryInterface);
    auto* assets = host.get<IAssets>("assets", kAssetsInterface);
    auto* animation = host.get<IAnimation>("animation", kAnimationInterface);
    auto* particles = host.get<IParticles>("particles", kParticlesInterface);
    auto* audio = host.get<IAudio>("audio", kAudioInterface);
    if (engine == nullptr || networks == nullptr || varsFactory == nullptr || replication == nullptr || physics == nullptr ||
        assets == nullptr || animation == nullptr || particles == nullptr) {
        host.exit(1);
    }

    // The client's settings: its config file (written back on exit), then "+name value" from the command line.
    IVars* clientVars = varsFactory->createVars();
    clientVars->loadFile(kClientConfig);
    clientVars->applyLaunchArgs(args->vars);

    auto drawing = startDrawing(host, {.window = {.title = "zigzag example game", .width = 1280, .height = 720, .resizable = true},
                                       .vars = clientVars,
                                       .debugui = true});
    if (!drawing) {
        ZIGZAG_LOG_ERROR("host", "{}", drawing.error());
        host.exit(1);
    }
    if (audio != nullptr && !audio->initialize()) {
        audio = nullptr;  // no sound device: the game is silent
    }

    const float tick = tickDeltaFor(args->options.tickRate);
    const uint16_t port = args->options.port;
    const SessionNetworks_t ends = createSessionNetworks(*networks, args->mode);

    // Without --host the server runs here. Its own player joins like everybody else, only over loopback.
    std::optional<game::CGameServer> server;
    if (hasServer(args->mode)) {
        auto* worlds = host.get<IWorldFactory>("world", kWorldFactoryInterface);
        IVars* serverVars = varsFactory->createVars();
        serverVars->loadFile("assets/config/server.cfg");
        serverVars->setString("sv_test_scene", "1", EVarSource::kLaunch);  // playing alone: show the animated props
        serverVars->applyLaunchArgs(args->vars);
        server.emplace();
        if (worlds == nullptr || !server->start({.engine = engine, .network = ends.server, .vars = serverVars, .replication = replication,
                                                 .physics = physics, .worlds = worlds, .tickSeconds = tick, .port = port})) {
            host.exit(1);
        }
    }

    game::CGameClient client;
    if (!client.start({.platform = drawing->platform, .graphics = drawing->graphics, .materials = drawing->materials,
                       .lighting = drawing->lighting, .postfx = drawing->postfx, .visibility = drawing->visibility,
                       .renderer = drawing->renderer, .draw2d = drawing->draw2d, .gui = drawing->gui, .debugui = drawing->debugui,
                       .assets = assets, .animation = animation, .audio = audio, .particles = particles, .font = drawing->font,
                       .engine = engine, .network = ends.client, .vars = clientVars, .replication = replication, .physics = physics,
                       .tickSeconds = tick}) ||
        !client.connect(hasServer(args->mode) ? std::string{} : args->options.host, port)) {
        host.exit(1);
    }

    auto last = std::chrono::steady_clock::now();
    float serverTime = 0.0f;
    while (true) {
        const auto now = std::chrono::steady_clock::now();
        const float dt = std::min(std::chrono::duration<float>(now - last).count(), 0.1f);
        last = now;

        const PlatformEvents_t events = drawing->platform->pollEvents();
        if (events.quit) {
            break;
        }
        host.pump();
        pumpDrawing(*drawing);

        if (server) {
            // The built-in server keeps its own fixed tick inside the frame loop (no thread of its own).
            for (serverTime += dt; serverTime >= tick; serverTime -= tick) {
                server->tick();
            }
        }
        if (!client.frame(dt, events)) {
            break;
        }
    }

    client.stop();
    if (server) {
        server->stop();
    }
    clientVars->saveArchive(kClientConfig);  // kArchive variables: binds, name, sensitivity
    stopDrawing(*drawing);
    host.exit(0);
}
