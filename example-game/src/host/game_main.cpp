// game: the player's executable. Three ways to run it, all the same game code:
//   game                      single player: the server runs in this process, the two talk over loopback (no socket)
//   game --listen             the same, and other players may join over the network (listen server)
//   game --host=<address>     join a server somewhere else
#include "client/game_client.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "host/engine_host.hpp"
#include "server/game_server.hpp"

#include <array>
#include <chrono>
#include <optional>

namespace {

using namespace zigzag;

constexpr char kClientConfig[] = "assets/config/client.cfg";

EShaderTarget shaderTarget(EGpuShaderFormat format) {
    switch (format) {
        case EGpuShaderFormat::kSpirv: return EShaderTarget::kSpirv;
        case EGpuShaderFormat::kMsl: return EShaderTarget::kMsl;
        case EGpuShaderFormat::kDxil: return EShaderTarget::kDxil;
    }
    return EShaderTarget::kSpirv;
}

// Everything that draws, in the order it is wired (docs/architecture.md, "Who draws what").
struct Drawing_t {
    IPlatform* platform = nullptr;
    IGraphics* graphics = nullptr;
    IShaders* shaders = nullptr;
    IMaterials* materials = nullptr;
    ILighting* lighting = nullptr;
    IPostFx* postfx = nullptr;
    IVisibilityFactory* visibilityFactory = nullptr;
    IVisibilityWorld* visibility = nullptr;
    IText* text = nullptr;
    IRenderer* renderer = nullptr;
    IDraw2D* draw2d = nullptr;
    IGui* gui = nullptr;
    IDebugUI* debugui = nullptr;
    FamilyId_t font = kNoFamily;
};

// Window -> graphics -> shaders -> lighting -> materials, postfx, text, draw2d -> renderer -> gui, debugui.
// A module cannot look another one up, so each is handed what it needs here.
bool startDrawing(game::CEngineHost& host, IVars* vars, Drawing_t& d) {
    d.platform = host.get<IPlatform>("platform", kPlatformInterface);
    d.graphics = host.get<IGraphics>("graphics", kGraphicsInterface);
    auto* compiler = host.get<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
    d.shaders = host.get<IShaders>("shaders", kShadersInterface);
    d.materials = host.get<IMaterials>("materials", kMaterialsInterface);
    d.lighting = host.get<ILighting>("lighting", kLightingInterface);
    d.postfx = host.get<IPostFx>("postfx", kPostFxInterface);
    d.visibilityFactory = host.get<IVisibilityFactory>("visibility", kVisibilityFactoryInterface);
    d.text = host.get<IText>("text", kTextInterface);
    d.renderer = host.get<IRenderer>("render", kRendererInterface);
    d.draw2d = host.get<IDraw2D>("draw2d", kDraw2DInterface);
    d.gui = host.get<IGui>("gui", kGuiInterface);
    d.debugui = host.get<IDebugUI>("debugui", kDebugUIInterface);
    if (d.platform == nullptr || d.graphics == nullptr || d.shaders == nullptr || d.materials == nullptr || d.lighting == nullptr ||
        d.postfx == nullptr || d.visibilityFactory == nullptr || d.text == nullptr || d.renderer == nullptr || d.draw2d == nullptr ||
        d.gui == nullptr || d.debugui == nullptr) {
        return false;
    }
    if (!d.platform->createWindow({.title = "zigzag example game", .width = 1280, .height = 720, .resizable = true})) {
        ZIGZAG_LOG_ERROR("host", "no window (no display?)");
        return false;
    }
    if (!d.graphics->initialize({.window = d.platform->nativeWindow()})) {
        ZIGZAG_LOG_ERROR("host", "graphics: {}", d.graphics->lastError());
        return false;
    }
    d.shaders->initialize({.compiler = compiler, .vars = vars, .targets = {shaderTarget(d.graphics->capabilities().shaderFormat)}});
    if (!d.lighting->initialize({.graphics = d.graphics, .shaders = d.shaders, .vars = vars})) {
        ZIGZAG_LOG_ERROR("host", "lighting: {}", d.lighting->lastError());
        return false;
    }
    if (!d.materials->initialize({.graphics = d.graphics, .shaders = d.shaders, .vars = vars, .defines = d.lighting->shaderDefines()})) {
        ZIGZAG_LOG_ERROR("host", "materials: {}", d.materials->lastError());
        return false;
    }
    if (!d.postfx->initialize({.graphics = d.graphics, .shaders = d.shaders, .vars = vars})) {
        ZIGZAG_LOG_ERROR("host", "postfx: {}", d.postfx->lastError());
        return false;
    }
    d.visibility = d.visibilityFactory->createWorld();
    d.text->bindVars(vars);
    d.font = d.text->createFamily(std::array{d.text->loadFontFile("fonts/DejaVuSans.ttf")});
    if (!d.renderer->initialize({.graphics = d.graphics, .shaders = d.shaders, .materials = d.materials, .lighting = d.lighting,
                                 .visibility = d.visibility, .postfx = d.postfx, .text = d.text, .vars = vars})) {
        ZIGZAG_LOG_ERROR("host", "render: {}", d.renderer->lastError());
        return false;
    }
    if (!d.draw2d->initialize({.graphics = d.graphics, .shaders = d.shaders})) {
        ZIGZAG_LOG_ERROR("host", "draw2d could not start");
        return false;
    }
    if (!d.gui->initialize({.draw2d = d.draw2d, .text = d.text, .vars = vars, .platform = d.platform, .defaultFamily = d.font})) {
        ZIGZAG_LOG_ERROR("host", "gui: {}", d.gui->lastError());
        return false;
    }
    if (!d.debugui->initialize({.platform = d.platform, .draw2d = d.draw2d, .vars = vars, .log = host.log(), .threads = host.threads()})) {
        ZIGZAG_LOG_ERROR("host", "debugui: {}", d.debugui->lastError());
        return false;
    }
    return true;
}

// The reverse of startDrawing.
void stopDrawing(Drawing_t& d) {
    d.debugui->shutdown();
    d.gui->shutdown();
    d.renderer->shutdown();
    d.draw2d->shutdown();
    d.visibilityFactory->destroyWorld(d.visibility);
    d.postfx->shutdown();
    d.materials->shutdown();
    d.lighting->shutdown();
    d.graphics->shutdown();
    d.platform->shutdown();
}

}  // namespace

int main(int argc, char** argv) {
    const auto args = game::parseArgs(argc, argv);
    if (!args) {
        return 1;
    }
    game::CEngineHost host;
    host.start(argv[0], "game", args->options.log);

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

    Drawing_t drawing;
    if (!startDrawing(host, clientVars, drawing)) {
        host.exit(1);
    }
    if (audio != nullptr && !audio->initialize()) {
        audio = nullptr;  // no sound device: the game is silent
    }

    const float tick = tickDeltaFor(args->options.tickRate);
    const uint16_t port = args->options.port;

    // Without --host the server runs here. Its own player joins like everybody else, only over loopback.
    std::optional<game::CGameServer> server;
    INetwork* clientNetwork = networks->createNetwork();
    if (!args->hostGiven) {
        auto* worlds = host.get<IWorldFactory>("world", kWorldFactoryInterface);
        IVars* serverVars = varsFactory->createVars();
        serverVars->loadFile("assets/config/server.cfg");
        serverVars->setString("sv_test_scene", "1", EVarSource::kLaunch);  // playing alone: show the animated props
        serverVars->applyLaunchArgs(args->vars);
        INetwork* serverNetwork = args->listen ? networks->createCombined(networks->createLoopback(), networks->createNetwork())
                                               : networks->createLoopback();
        clientNetwork = networks->createLoopback();
        server.emplace();
        if (worlds == nullptr || !server->start({.engine = engine, .network = serverNetwork, .vars = serverVars, .replication = replication,
                                                 .physics = physics, .worlds = worlds, .tickSeconds = tick, .port = port})) {
            host.exit(1);
        }
    }

    game::CGameClient client;
    if (!client.start({.platform = drawing.platform, .graphics = drawing.graphics, .materials = drawing.materials,
                       .lighting = drawing.lighting, .postfx = drawing.postfx, .visibility = drawing.visibility,
                       .renderer = drawing.renderer, .draw2d = drawing.draw2d, .gui = drawing.gui, .debugui = drawing.debugui,
                       .assets = assets, .animation = animation, .audio = audio, .particles = particles, .font = drawing.font,
                       .engine = engine, .network = clientNetwork, .vars = clientVars, .replication = replication, .physics = physics,
                       .tickSeconds = tick}) ||
        !client.connect(args->hostGiven ? args->options.host : std::string{}, port)) {
        host.exit(1);
    }

    auto last = std::chrono::steady_clock::now();
    float serverTime = 0.0f;
    while (true) {
        const auto now = std::chrono::steady_clock::now();
        const float dt = std::min(std::chrono::duration<float>(now - last).count(), 0.1f);
        last = now;

        const PlatformEvents_t events = drawing.platform->pollEvents();
        if (events.quit) {
            break;
        }
        host.pump();
        drawing.shaders->pump();
        drawing.materials->pump();
        drawing.postfx->pump();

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
    stopDrawing(drawing);
    host.exit(0);
}
