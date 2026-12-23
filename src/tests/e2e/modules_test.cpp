#include "engine/interface/i_animation.hpp"
#include "engine/interface/i_assets.hpp"
#include "engine/interface/i_compression.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_visibility.hpp"
#include "engine/interface/i_world.hpp"
#include "engine/interface/i_audio.hpp"
#include "engine/interface/i_crypto.hpp"
#include "engine/interface/i_secrets.hpp"
#include "engine/interface/i_engine.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/i_network.hpp"
#include "engine/interface/i_particles.hpp"
#include "engine/interface/i_physics.hpp"
#include "engine/interface/i_platform.hpp"
#include "engine/interface/i_renderer.hpp"
#include "engine/interface/i_debug_ui.hpp"
#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_gui.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_map.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_physics2d.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_profiler.hpp"
#include "engine/interface/i_renderer2d.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_text.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

namespace {

using namespace zigzag;

// Every engine module and the interface it must expose.
struct ModuleCase_t {
    const char* module;
    const char* interfaceName;
};

void PrintTo(const ModuleCase_t& item, std::ostream* out) {
    *out << item.module;
}

class Modules : public testing::TestWithParam<ModuleCase_t> {};

TEST_P(Modules, LoadsAndExposesItsInterface) {
    CModule& module = e2e::module(GetParam().module);
    ASSERT_NE(module.factory(), nullptr) << "could not load " << moduleFileName(GetParam().module);

    int code = kInterfaceNotFound;
    EXPECT_NE(module.factory()(GetParam().interfaceName, &code), nullptr);
    EXPECT_EQ(code, kInterfaceOk);
}

TEST_P(Modules, DoesNotAnswerForOtherNames) {
    CModule& module = e2e::module(GetParam().module);
    ASSERT_NE(module.factory(), nullptr);

    int code = kInterfaceOk;
    EXPECT_EQ(module.factory()("NoSuchInterface001", &code), nullptr);
    EXPECT_EQ(code, kInterfaceNotFound);
}

// The host-side lookup finds a module's interface once the module is loaded.
TEST_P(Modules, IsFoundThroughResolveInterface) {
    ASSERT_NE(e2e::module(GetParam().module).factory(), nullptr);
    int code = kInterfaceNotFound;
    EXPECT_NE(resolveInterface(GetParam().interfaceName, &code), nullptr);
}

INSTANTIATE_TEST_SUITE_P(Engine, Modules,
                         testing::Values(ModuleCase_t{"log", kLogInterface}, ModuleCase_t{"platform", kPlatformInterface},
                                         ModuleCase_t{"render", kRendererInterface}, ModuleCase_t{"particles", kParticlesInterface},
                                         ModuleCase_t{"assets", kAssetsInterface}, ModuleCase_t{"audio", kAudioInterface},
                                         ModuleCase_t{"graphics", kGraphicsInterface}, ModuleCase_t{"shaders", kShadersInterface},
                                         ModuleCase_t{"shadercompiler", kShaderCompilerInterface},
                                         ModuleCase_t{"text", kTextInterface}, ModuleCase_t{"draw2d", kDraw2DInterface},
                                         ModuleCase_t{"materials", kMaterialsInterface},
                                         ModuleCase_t{"lighting", kLightingInterface}, ModuleCase_t{"postfx", kPostFxInterface},
                                         ModuleCase_t{"gui", kGuiInterface}, ModuleCase_t{"debugui", kDebugUIInterface},
                                         ModuleCase_t{"physics2d", kPhysics2DFactoryInterface},
                                         ModuleCase_t{"render2d", kRenderer2DInterface},
                                         ModuleCase_t{"particles", kParticles2DInterface},
                                         ModuleCase_t{"physics", kPhysicsFactoryInterface},
                                         ModuleCase_t{"network", kNetworkFactoryInterface}, ModuleCase_t{"vars", kVarsFactoryInterface},
                                         ModuleCase_t{"replication", kReplicationFactoryInterface},
                                         ModuleCase_t{"threads", kThreadsInterface},
                                         ModuleCase_t{"crypto", kCryptoInterface},
                                         ModuleCase_t{"secrets", kSecretsFactoryInterface},
                                         ModuleCase_t{"files", kFilesInterface},
                                         ModuleCase_t{"compression", kCompressionInterface},
                                         ModuleCase_t{"animation", kAnimationInterface},
                                         ModuleCase_t{"world", kWorldFactoryInterface},
                                         ModuleCase_t{"visibility", kVisibilityFactoryInterface},
                                         ModuleCase_t{"map", kMapInterface},
                                         ModuleCase_t{"profiler", kProfilerInterface},
                                         ModuleCase_t{"engine", kEngineFactoryInterface}));

}  // namespace
