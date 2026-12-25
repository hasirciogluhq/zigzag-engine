// A game that knows the engine only from an unpacked SDK: built by CMake, xmake and plain compiler calls in CI.
// Exit code 0: the services start, a module loads, and engine.pack next to the program is mounted and readable.
#include "engine/host/game_files.hpp"
#include "engine/host/host.hpp"
#include "engine/interface/i_vars.hpp"

#include <cstdio>
#include <print>

#ifdef HAS_WEATHER
    #include "weather.hpp"
#endif

int main() {
    zigzag::CHost host;
    if (!host.start({.engineDir = zigzag::executableDir() / "engine"})) {
        std::println(stderr, "the engine does not start");
        host.exit(1);
    }
    const auto game = zigzag::mountGameFiles(host);
    if (game.mounted.empty() || !game.refused.empty() || !host.files()->readText("shaders/draw2d.hlsl")) {
        std::println(stderr, "the engine's files are not there");
        host.exit(2);
    }
    if (host.get<zigzag::IVarsFactory>("vars", zigzag::kVarsFactoryInterface) == nullptr) {
        host.exit(3);
    }
#ifdef HAS_WEATHER
    const auto* weather = host.get<IWeather>("weather", kWeatherInterface);
    if (weather == nullptr || weather->temperature() != 21) {
        host.exit(4);
    }
#endif
    std::println("sdk ok");
    host.exit(0);
}
