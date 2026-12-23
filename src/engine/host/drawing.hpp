#pragma once

#include "engine/host/host.hpp"
#include "engine/interface/i_platform.hpp"
#include "engine/interface/i_text.hpp"

#include <expected>
#include <string>

namespace zigzag {

class IDebugUI;
class IDraw2D;
class IGraphics;
class IGui;
class ILighting;
class IMaterials;
class IPostFx;
class IRenderer;
class IRenderer2D;
class IShaders;
class IVars;
class IVisibilityFactory;
class IVisibilityWorld;

// Which drawing modules to start. What is off is not loaded.
struct DrawingDesc_t {
    WindowDesc_t window;
    bool offscreen = false;  // no window, no platform.dll: tools, tests, servers that render. Excludes debugui.
    bool vsync = true;
    IVars* vars = nullptr;   // every module's settings; nullptr: their defaults
    std::string font = "fonts/DejaVuSans.ttf";  // the default family of gui and world text
    bool render3d = true;    // materials, lighting, visibility, render
    bool render2d = false;
    bool gui = true;
    bool debugui = false;
};

// The started modules; nullptr: not asked for. The pointers are the modules' own, valid until stopDrawing().
struct Drawing_t {
    IPlatform* platform = nullptr;
    IGraphics* graphics = nullptr;
    IShaders* shaders = nullptr;
    ILighting* lighting = nullptr;
    IMaterials* materials = nullptr;
    IPostFx* postfx = nullptr;
    IVisibilityFactory* visibilityFactory = nullptr;
    IVisibilityWorld* visibility = nullptr;  // the world the 3D renderer culls with
    IText* text = nullptr;
    IDraw2D* draw2d = nullptr;
    IRenderer* renderer = nullptr;
    IRenderer2D* renderer2d = nullptr;
    IGui* gui = nullptr;
    IDebugUI* debugui = nullptr;
    FamilyId_t font = kNoFamily;
};

// Loads, initializes and wires the modules in dependency order. On failure what was started is stopped again and the
// error says which module refused and why.
[[nodiscard]] std::expected<Drawing_t, std::string> startDrawing(CHost& host, const DrawingDesc_t& desc);

// Once per frame after CHost::pump(): finished shaders, then the materials and effects made from them.
void pumpDrawing(const Drawing_t& drawing);

// The reverse order of startDrawing; `drawing` is empty afterwards. Stop the game's own use of the modules first.
void stopDrawing(Drawing_t& drawing);

}  // namespace zigzag
