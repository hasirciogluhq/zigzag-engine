#include "engine/host/drawing.hpp"

#include "engine/interface/gpu_shader.hpp"
#include "engine/interface/i_debug_ui.hpp"
#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_gui.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_renderer.hpp"
#include "engine/interface/i_renderer2d.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_visibility.hpp"

#include <array>

namespace zigzag {
namespace {

using Result_t = std::expected<void, std::string>;

// Loads a module and initializes it. `slot` is set only on success, so stopDrawing() stops exactly what runs.
template <typename Interface, typename Desc>
[[nodiscard]] Result_t startModule(CHost& host, const char* name, const char* interfaceName, const Desc& desc, Interface*& slot) {
    auto* found = host.get<Interface>(name, interfaceName);
    if (found == nullptr) {
        return std::unexpected(std::string{name} + ": the module is missing");
    }
    if (!found->initialize(desc)) {
        return std::unexpected(std::string{name} + ": " + std::string{found->lastError()});
    }
    slot = found;
    return {};
}

[[nodiscard]] Result_t startDevice(CHost& host, const DrawingDesc_t& desc, Drawing_t& d) {
    if (!desc.offscreen) {
        auto* platform = host.get<IPlatform>("platform", kPlatformInterface);
        if (platform == nullptr || !platform->createWindow(desc.window)) {
            return std::unexpected("platform: no window (no display?)");
        }
        d.platform = platform;
    }
    const GraphicsDesc_t graphics{.window = d.platform != nullptr ? d.platform->nativeWindow() : nullptr, .vsync = desc.vsync,
                                  .vars = desc.vars};
    if (const Result_t started = startModule(host, "graphics", kGraphicsInterface, graphics, d.graphics); !started) {
        return started;
    }
    auto* shaders = host.get<IShaders>("shaders", kShadersInterface);
    if (shaders == nullptr) {
        return std::unexpected("shaders: the module is missing");
    }
    // Without the compiler a shipped game runs from its shader cache.
    shaders->initialize({.compiler = host.module("shadercompiler").getInterface<IShaderCompiler>(kShaderCompilerInterface),
                         .vars = desc.vars,
                         .targets = {shaderTargetOf(d.graphics->capabilities().shaderFormat)}});
    d.shaders = shaders;
    return {};
}

[[nodiscard]] Result_t startText(CHost& host, const DrawingDesc_t& desc, Drawing_t& d) {
    auto* text = host.get<IText>("text", kTextInterface);
    if (text == nullptr) {
        return std::unexpected("text: the module is missing");
    }
    text->bindVars(desc.vars);
    const std::array fonts{text->loadFontFile(desc.font)};
    d.font = text->createFamily(fonts);
    if (d.font == kNoFamily) {
        return std::unexpected("text: " + desc.font + ": " + text->lastError());
    }
    d.text = text;
    return {};
}

// What the 3D and the 2D renderer share: post effects, visibility.
[[nodiscard]] Result_t startShared(CHost& host, const DrawingDesc_t& desc, Drawing_t& d) {
    if (!desc.render3d && !desc.render2d) {
        return {};
    }
    d.visibilityFactory = host.get<IVisibilityFactory>("visibility", kVisibilityFactoryInterface);
    if (d.visibilityFactory == nullptr) {
        return std::unexpected("visibility: the module is missing");
    }
    return startModule(host, "postfx", kPostFxInterface,
                       PostFxDesc_t{.graphics = d.graphics, .shaders = d.shaders, .vars = desc.vars}, d.postfx);
}

[[nodiscard]] Result_t start3d(CHost& host, const DrawingDesc_t& desc, Drawing_t& d) {
    if (!desc.render3d) {
        return {};
    }
    const LightingDesc_t lighting{.graphics = d.graphics, .shaders = d.shaders, .vars = desc.vars};
    if (const Result_t started = startModule(host, "lighting", kLightingInterface, lighting, d.lighting); !started) {
        return started;
    }
    const MaterialsDesc_t materials{.graphics = d.graphics, .shaders = d.shaders, .vars = desc.vars,
                                    .defines = d.lighting->shaderDefines()};
    if (const Result_t started = startModule(host, "materials", kMaterialsInterface, materials, d.materials); !started) {
        return started;
    }
    d.visibility = d.visibilityFactory->createWorld();
    return startModule(host, "render", kRendererInterface,
                       RendererDesc_t{.graphics = d.graphics, .shaders = d.shaders, .materials = d.materials, .lighting = d.lighting,
                                      .visibility = d.visibility, .postfx = d.postfx, .text = d.text, .vars = desc.vars},
                       d.renderer);
}

[[nodiscard]] Result_t start2d(CHost& host, const DrawingDesc_t& desc, Drawing_t& d) {
    if (!desc.render2d && !desc.gui && !desc.debugui) {
        return {};
    }
    const Draw2DDesc_t draw2d{.graphics = d.graphics, .shaders = d.shaders};
    if (const Result_t started = startModule(host, "draw2d", kDraw2DInterface, draw2d, d.draw2d); !started) {
        return started;
    }
    if (!desc.render2d) {
        return {};
    }
    return startModule(host, "render2d", kRenderer2DInterface,
                       Renderer2DDesc_t{.graphics = d.graphics, .draw2d = d.draw2d, .text = d.text,
                                        .visibility = d.visibilityFactory, .postFx = d.postfx, .vars = desc.vars},
                       d.renderer2d);
}

[[nodiscard]] Result_t startUi(CHost& host, const DrawingDesc_t& desc, Drawing_t& d) {
    if (desc.gui) {
        const GuiDesc_t gui{.draw2d = d.draw2d, .text = d.text, .vars = desc.vars, .platform = d.platform, .defaultFamily = d.font};
        if (const Result_t started = startModule(host, "gui", kGuiInterface, gui, d.gui); !started) {
            return started;
        }
    }
    if (!desc.debugui) {
        return {};
    }
    const DebugUIDesc_t debugui{.platform = d.platform, .draw2d = d.draw2d, .vars = desc.vars, .log = host.log(),
                                .threads = host.threads()};
    if (const Result_t started = startModule(host, "debugui", kDebugUIInterface, debugui, d.debugui); !started) {
        return started;
    }
    if (host.profiler() != nullptr && !host.profiler()->attachDebugUI(d.debugui)) {
        ZIGZAG_LOG_WARN("host", "the profiler panel could not be registered");
    }
    return {};
}

template <typename Interface>
void stopModule(Interface*& module) {
    if (module != nullptr) {
        module->shutdown();
        module = nullptr;
    }
}

}  // namespace

std::expected<Drawing_t, std::string> startDrawing(CHost& host, const DrawingDesc_t& desc) {
    if (desc.offscreen && desc.debugui) {
        return std::unexpected("debugui needs a window: it cannot run off-screen");
    }
    Drawing_t drawing;
    // Dependency order: each step uses what the steps before it started.
    for (const auto step : {&startDevice, &startText, &startShared, &start3d, &start2d, &startUi}) {
        if (const Result_t started = step(host, desc, drawing); !started) {
            stopDrawing(drawing);
            return std::unexpected(started.error());
        }
    }
    return drawing;
}

void pumpDrawing(const Drawing_t& drawing) {
    if (drawing.shaders != nullptr) {
        drawing.shaders->pump();
    }
    if (drawing.materials != nullptr) {
        drawing.materials->pump();
    }
    if (drawing.postfx != nullptr) {
        drawing.postfx->pump();
    }
}

void stopDrawing(Drawing_t& drawing) {
    stopModule(drawing.debugui);
    stopModule(drawing.gui);
    stopModule(drawing.renderer2d);
    stopModule(drawing.draw2d);
    stopModule(drawing.renderer);
    if (drawing.visibility != nullptr) {
        drawing.visibilityFactory->destroyWorld(drawing.visibility);
    }
    stopModule(drawing.materials);
    stopModule(drawing.lighting);
    stopModule(drawing.postfx);
    stopModule(drawing.graphics);
    stopModule(drawing.platform);
    drawing = {};  // shaders and text have no shutdown: they hold no GPU objects
}

}  // namespace zigzag
