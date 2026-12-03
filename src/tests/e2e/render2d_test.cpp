#include "engine/interface/i_assets.hpp"
#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_renderer2d.hpp"
#include "engine/interface/i_shader_compiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_text.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/i_visibility.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <numbers>
#include <ostream>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <glm/vec4.hpp>

namespace {

using namespace zigzag;

constexpr uint32_t kSize = 64;  // every output is kSize x kSize RGBA8

struct Rgba_t {
    int r = 0;
    int g = 0;
    int b = 0;
    int a = 0;
};

std::ostream& operator<<(std::ostream& out, const Rgba_t& c) {
    return out << "(" << c.r << ", " << c.g << ", " << c.b << ", " << c.a << ")";
}

testing::AssertionResult closeTo(const Rgba_t& actual, const Rgba_t& expected, int tolerance = 4) {
    if (std::abs(actual.r - expected.r) <= tolerance && std::abs(actual.g - expected.g) <= tolerance &&
        std::abs(actual.b - expected.b) <= tolerance) {
        return testing::AssertionSuccess();
    }
    return testing::AssertionFailure() << "pixel " << actual << ", expected " << expected;
}

const Rgba_t kBlackPixel{0, 0, 0};
const Rgba_t kRedPixel{255, 0, 0};
const Rgba_t kGreenPixel{0, 255, 0};
const Rgba_t kBluePixel{0, 0, 255};
const Rgba_t kWhitePixel{255, 255, 255};
const glm::vec4 kRed{1.0f, 0.0f, 0.0f, 1.0f};
const glm::vec4 kGreen{0.0f, 1.0f, 0.0f, 1.0f};
const glm::vec4 kWhite{1.0f};

// The colour of tile i in assets/2d/atlas.png (and tiles.tsj).
Rgba_t tileColor(int i) {
    return {10 + 30 * i, 200 - 20 * i, 50};
}

// An RGBA8 image from 0xRRGGBB colours, rows top to bottom.
Image_t makeImage(uint32_t width, uint32_t height, const std::vector<uint32_t>& colors) {
    Image_t image{.path = "render2d test", .width = width, .height = height};
    for (const uint32_t c : colors) {
        image.pixels.insert(image.pixels.end(), {static_cast<uint8_t>(c >> 16), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c), 255});
    }
    return image;
}

// A square camera over the kSize x kSize output: one world unit = one pixel at zoom 1.
CCamera2D cameraAt(glm::vec2 position, float zoom = 1.0f, bool yDown = false) {
    CCamera2D camera;
    camera.setViewport({static_cast<float>(kSize), static_cast<float>(kSize)});
    camera.setPixelsPerUnit(1.0f);
    camera.setYDown(yDown);
    camera.setZoom(zoom);
    camera.setPosition(position);
    return camera;
}

// A plain coloured square (no texture) of size x size world units.
Sprite2D_t square(glm::vec2 position, float size, glm::vec4 color, int32_t layer = 0, int32_t order = 0) {
    return {.position = position, .scale = glm::vec2{size}, .color = color, .layer = layer, .order = order};
}

// graphics (off-screen device), shaders + shadercompiler, draw2d, text, visibility, vars and render2d, as a host
// wires them. Each test draws a frame into a kSize x kSize target and reads it back. Skipped without a GPU.
class Render2D : public testing::Test {
protected:
    static void SetUpTestSuite() {
        graphics = e2e::interfaceOf<IGraphics>("graphics", kGraphicsInterface);
        compiler = e2e::interfaceOf<IShaderCompiler>("shadercompiler", kShaderCompilerInterface);
        shaders = e2e::interfaceOf<IShaders>("shaders", kShadersInterface);
        draw2d = e2e::interfaceOf<IDraw2D>("draw2d", kDraw2DInterface);
        text = e2e::interfaceOf<IText>("text", kTextInterface);
        visibility = e2e::interfaceOf<IVisibilityFactory>("visibility", kVisibilityFactoryInterface);
        renderer = e2e::interfaceOf<IRenderer2D>("render2d", kRenderer2DInterface);
        auto* varsFactory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        if (graphics == nullptr || compiler == nullptr || shaders == nullptr || draw2d == nullptr || text == nullptr ||
            visibility == nullptr || renderer == nullptr || varsFactory == nullptr) {
            skipReason = "a module is missing";
            return;
        }
        vars = varsFactory->createVars();
        if (!graphics->initialize({.window = nullptr})) {
            skipReason = std::string("no GPU device: ") + graphics->lastError();
            return;
        }
        deviceUp = true;
        shaders->initialize({.compiler = compiler, .targets = {shaderTarget(graphics->capabilities().shaderFormat)}});
        if (!draw2d->initialize({.graphics = graphics, .shaders = shaders})) {
            skipReason = "draw2d initialize failed: " + draw2d->lastError();
            return;
        }
        if (!initializeRenderer(nullptr)) {
            skipReason = "render2d initialize failed: " + renderer->lastError();
            return;
        }
        const FontId_t font = text->loadFontFile("fonts/DejaVuSans.ttf");
        const std::vector<FontId_t> fonts{font};
        family = font != kNoFont ? text->createFamily(fonts) : kNoFamily;
        shadersReady = waitFor([] { return draw2dReady(); });
    }

    static void TearDownTestSuite() {
        if (deviceUp) {
            renderer->shutdown();
            if (postFx != nullptr) {
                postFx->shutdown();
            }
            draw2d->shutdown();
            graphics->shutdown();
            deviceUp = false;
        }
    }

    static bool initializeRenderer(IPostFx* post) {
        return renderer->initialize(
            {.graphics = graphics, .draw2d = draw2d, .text = text, .visibility = visibility, .postFx = post, .vars = vars});
    }

    void SetUp() override {
        if (!skipReason.empty()) {
            GTEST_SKIP() << skipReason;
        }
        ASSERT_TRUE(shadersReady) << "draw2d shaders not ready";
        target = graphics->createTexture({.width = kSize,
                                          .height = kSize,
                                          .format = EGpuFormat::kRgba8Unorm,
                                          .usage = EGpuTextureUsage::kSampled | EGpuTextureUsage::kColorTarget,
                                          .debugName = "render2d test target"},
                                         {});
        ASSERT_TRUE(target.valid()) << graphics->lastError();
    }

    void TearDown() override {
        if (target.valid()) {
            graphics->destroy(target);
        }
    }

    static EShaderTarget shaderTarget(EGpuShaderFormat format) {
        switch (format) {
            case EGpuShaderFormat::kSpirv: return EShaderTarget::kSpirv;
            case EGpuShaderFormat::kMsl: return EShaderTarget::kMsl;
            case EGpuShaderFormat::kDxil: return EShaderTarget::kDxil;
        }
        return EShaderTarget::kSpirv;
    }

    static bool draw2dReady() {
        const ShaderId_t vertex = shaders->load("draw2d", {.kind = EShaderKind::kVertex, .entry = "vertexMain"});
        const ShaderId_t fragment = shaders->load("draw2d", {.kind = EShaderKind::kFragment, .entry = "fragmentMain"});
        return shaders->state(vertex).state == EShaderState::kReady && shaders->state(fragment).state == EShaderState::kReady;
    }

    // Pumps like a host's frame loop until done() or a timeout (a cold compile takes a few seconds).
    static bool waitFor(const std::function<bool()>& done) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
        while (std::chrono::steady_clock::now() < deadline) {
            if (IThreads* threads = e2e::threads()) {
                threads->pumpMain();
            }
            if (IFiles* files = e2e::files()) {
                files->pump();
            }
            shaders->pump();
            if (postFx != nullptr) {
                postFx->pump();
            }
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    // One frame with one camera; submit() adds the scene.
    void frame(const CCamera2D& camera, const std::function<void()>& submit, const CameraView2D_t& view = {}, double time = -1.0) {
        renderer->beginFrame({.output = packGraphicsTexture(target), .width = kSize, .height = kSize, .time = time});
        renderer->setCamera(camera, view);
        submit();
        renderer->endFrame();
        readBack();
    }

    void readBack() {
        pixels = graphics->readTexture(target);
        ASSERT_EQ(pixels.size(), static_cast<size_t>(kSize) * kSize * 4) << graphics->lastError();
    }

    [[nodiscard]] Rgba_t at(uint32_t x, uint32_t y) const {
        const size_t offset = (static_cast<size_t>(y) * kSize + x) * 4;
        if (offset + 3 >= pixels.size()) {
            return {-1, -1, -1, -1};
        }
        return {std::to_integer<int>(pixels[offset]), std::to_integer<int>(pixels[offset + 1]),
                std::to_integer<int>(pixels[offset + 2]), std::to_integer<int>(pixels[offset + 3])};
    }

    static std::shared_ptr<const Tilemap_t> level() {
        auto* assets = e2e::interfaceOf<IAssets>("assets", kAssetsInterface);
        if (assets == nullptr) {
            return nullptr;
        }
        auto loaded = assets->loadTilemap("2d/level.tmj");
        return loaded.has_value() ? *loaded : nullptr;
    }

    static inline IGraphics* graphics = nullptr;
    static inline IShaderCompiler* compiler = nullptr;
    static inline IShaders* shaders = nullptr;
    static inline IDraw2D* draw2d = nullptr;
    static inline IText* text = nullptr;
    static inline IVisibilityFactory* visibility = nullptr;
    static inline IRenderer2D* renderer = nullptr;
    static inline IPostFx* postFx = nullptr;
    static inline IVars* vars = nullptr;
    static inline FamilyId_t family = kNoFamily;
    static inline std::string skipReason;
    static inline bool deviceUp = false;
    static inline bool shadersReady = false;

    GpuTextureHandle_t target;
    std::vector<std::byte> pixels;
};

// --- sprites and the camera ---

TEST_F(Render2D, SpriteLandsWhereTheCameraSays) {
    // +y up, camera at the origin: world (x, y) is pixel (32 + x, 32 - y). The square covers world [6, 14]^2.
    const Sprite2D_t sprite = square({10.0f, 10.0f}, 8.0f, kRed);
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite(sprite); });
    EXPECT_TRUE(closeTo(at(42, 22), kRedPixel));
    EXPECT_TRUE(closeTo(at(36, 22), kBlackPixel));
    EXPECT_TRUE(closeTo(at(42, 28), kBlackPixel));

    // Zoom 2: x [44, 60), y [4, 20).
    frame(cameraAt({0.0f, 0.0f}, 2.0f), [&] { renderer->submitSprite(sprite); });
    EXPECT_TRUE(closeTo(at(52, 12), kRedPixel));
    EXPECT_TRUE(closeTo(at(40, 12), kBlackPixel));

    // Camera turned a quarter counter-clockwise: the world turns clockwise, (10, 10) shows at (42, 42).
    CCamera2D turned = cameraAt({0.0f, 0.0f});
    turned.setRotation(std::numbers::pi_v<float> * 0.5f);
    frame(turned, [&] { renderer->submitSprite(sprite); });
    EXPECT_TRUE(closeTo(at(42, 42), kRedPixel));
    EXPECT_TRUE(closeTo(at(42, 22), kBlackPixel));

    // y down: (10, 10) is below the centre.
    frame(cameraAt({0.0f, 0.0f}, 1.0f, true), [&] { renderer->submitSprite(sprite); });
    EXPECT_TRUE(closeTo(at(42, 42), kRedPixel));
    EXPECT_TRUE(closeTo(at(42, 22), kBlackPixel));
}

TEST_F(Render2D, FlipMirrorsAroundThePivot) {
    const Texture2DId_t texture = renderer->createTexture(makeImage(2, 1, {0xFF0000, 0x00FF00}));
    ASSERT_TRUE(texture.valid()) << renderer->lastError();
    // Pivot at the top-left corner, on the origin: the picture covers x [32, 48), y [32, 40).
    Sprite2D_t sprite{.texture = texture, .scale = {8.0f, 8.0f}, .pivot = {0.0f, 0.0f}};
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite(sprite); });
    EXPECT_TRUE(closeTo(at(36, 36), kRedPixel));
    EXPECT_TRUE(closeTo(at(44, 36), kGreenPixel));
    EXPECT_TRUE(closeTo(at(28, 36), kBlackPixel));

    sprite.flipX = true;  // x [16, 32), green on the far left
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite(sprite); });
    EXPECT_TRUE(closeTo(at(28, 36), kRedPixel));
    EXPECT_TRUE(closeTo(at(20, 36), kGreenPixel));
    EXPECT_TRUE(closeTo(at(36, 36), kBlackPixel));

    sprite.flipX = false;
    sprite.flipY = true;  // y [24, 32)
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite(sprite); });
    EXPECT_TRUE(closeTo(at(36, 28), kRedPixel));
    EXPECT_TRUE(closeTo(at(36, 36), kBlackPixel));

    sprite.flipY = false;
    sprite.pivot = {1.0f, 1.0f};  // bottom-right corner on the origin: x [16, 32), y [24, 32)
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite(sprite); });
    EXPECT_TRUE(closeTo(at(20, 28), kRedPixel));
    EXPECT_TRUE(closeTo(at(28, 28), kGreenPixel));
    EXPECT_TRUE(closeTo(at(36, 36), kBlackPixel));
    renderer->destroyTexture(texture);
}

TEST_F(Render2D, LayerThenOrderDecideWhatIsOnTop) {
    frame(cameraAt({0.0f, 0.0f}), [&] {
        renderer->submitSprite(square({0.0f, 0.0f}, 8.0f, kRed, 1));
        renderer->submitSprite(square({0.0f, 0.0f}, 8.0f, kGreen, 0));  // later, but a lower layer
    });
    EXPECT_TRUE(closeTo(at(32, 32), kRedPixel));

    frame(cameraAt({0.0f, 0.0f}), [&] {
        renderer->submitSprite(square({0.0f, 0.0f}, 8.0f, kGreen, 0, 1));
        renderer->submitSprite(square({0.0f, 0.0f}, 8.0f, kRed, 0, 0));  // later, but a lower order
    });
    EXPECT_TRUE(closeTo(at(32, 32), kGreenPixel));
}

TEST_F(Render2D, YSortDrawsWhatIsLowerOnScreenLater) {
    renderer->setLayer(5, {.ySort = true});
    // The red square is lower (y 0) than the green one (y 4); they overlap on world y [0, 4] = pixels [28, 32).
    frame(cameraAt({0.0f, 0.0f}), [&] {
        renderer->submitSprite(square({0.0f, 0.0f}, 8.0f, kRed, 5));
        renderer->submitSprite(square({0.0f, 4.0f}, 8.0f, kGreen, 5));
    });
    EXPECT_TRUE(closeTo(at(32, 30), kRedPixel));

    frame(cameraAt({0.0f, 0.0f}), [&] {  // layer 6 has no y-sort: submission order
        renderer->submitSprite(square({0.0f, 0.0f}, 8.0f, kRed, 6));
        renderer->submitSprite(square({0.0f, 4.0f}, 8.0f, kGreen, 6));
    });
    EXPECT_TRUE(closeTo(at(32, 30), kGreenPixel));
    renderer->setLayer(5, {});
}

TEST_F(Render2D, TintAlphaAndAdditive) {
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite(square({0.0f, 0.0f}, 16.0f, {1.0f, 0.0f, 0.0f, 0.5f})); });
    EXPECT_TRUE(closeTo(at(32, 32), {128, 0, 0}));

    Sprite2D_t glow = square({0.0f, 0.0f}, 16.0f, {0.4f, 0.0f, 0.0f, 1.0f});
    glow.blend = EDraw2DBlend::kAdditive;
    const CameraView2D_t grey{.clearColor = {0.2f, 0.2f, 0.2f, 1.0f}};
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite(glow); }, grey);
    EXPECT_TRUE(closeTo(at(32, 32), {153, 51, 51}));
    EXPECT_TRUE(closeTo(at(4, 4), {51, 51, 51}));
}

TEST_F(Render2D, AtlasFrameShowsOnlyItsRectangle) {
    // 4 x 4: red top-left, blue top-right, green bottom-left, white bottom-right quadrants.
    const Texture2DId_t texture = renderer->createTexture(makeImage(4, 4, {0xFF0000, 0xFF0000, 0x0000FF, 0x0000FF,  //
                                                                           0xFF0000, 0xFF0000, 0x0000FF, 0x0000FF,  //
                                                                           0x00FF00, 0x00FF00, 0xFFFFFF, 0xFFFFFF,  //
                                                                           0x00FF00, 0x00FF00, 0xFFFFFF, 0xFFFFFF}));
    const std::vector<AtlasFrame_t> frames{{.name = "blue", .rect = {2, 0, 2, 2}, .sourceSize = {2, 2}},
                                           {.name = "white", .rect = {2, 2, 2, 2}, .sourceSize = {2, 2}}};
    const Atlas2DId_t atlas = renderer->createAtlasFromTexture(texture, frames);
    ASSERT_TRUE(atlas.valid()) << renderer->lastError();
    // Frame 0, 2 x 2 pixels scaled 8: x [24, 40), y [24, 40), all blue to the edges.
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite({.atlas = atlas, .frame = 0, .scale = {8.0f, 8.0f}}); });
    for (const auto& [x, y] : {std::pair{24u, 24u}, std::pair{39u, 24u}, std::pair{24u, 39u}, std::pair{39u, 39u}, std::pair{32u, 32u}}) {
        EXPECT_TRUE(closeTo(at(x, y), kBluePixel)) << x << ", " << y;
    }
    EXPECT_TRUE(closeTo(at(23, 32), kBlackPixel));
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite({.atlas = atlas, .frame = 1, .scale = {8.0f, 8.0f}}); });
    EXPECT_TRUE(closeTo(at(24, 24), kWhitePixel));
    EXPECT_TRUE(closeTo(at(39, 39), kWhitePixel));

    renderer->destroyAtlas(atlas);
    renderer->destroyTexture(texture);
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite({.atlas = atlas, .scale = {8.0f, 8.0f}}); });  // stale: ignored
    EXPECT_TRUE(closeTo(at(32, 32), kBlackPixel));
    EXPECT_EQ(renderer->stats().spritesDrawn, 0u);
}

TEST_F(Render2D, NineSliceKeepsItsCorners) {
    // 3 x 3: a red one-pixel border around a green centre.
    const Texture2DId_t texture = renderer->createTexture(makeImage(3, 3, {0xFF0000, 0xFF0000, 0xFF0000,  //
                                                                           0xFF0000, 0x00FF00, 0xFF0000,  //
                                                                           0xFF0000, 0xFF0000, 0xFF0000}));
    // 12 x 12 world units at zoom 4 = 48 pixels, [8, 56); borders stay 1 unit = 4 pixels.
    const NineSlice2D_t panel{.sprite = {.texture = texture}, .size = {12.0f, 12.0f}, .borders = {1, 1, 1, 1}};
    frame(cameraAt({0.0f, 0.0f}, 4.0f), [&] { renderer->submitNineSlice(panel); });
    EXPECT_TRUE(closeTo(at(9, 9), kRedPixel));
    EXPECT_TRUE(closeTo(at(11, 11), kRedPixel));
    EXPECT_TRUE(closeTo(at(12, 12), kGreenPixel));
    EXPECT_TRUE(closeTo(at(51, 51), kGreenPixel));
    EXPECT_TRUE(closeTo(at(52, 52), kRedPixel));
    EXPECT_TRUE(closeTo(at(30, 9), kRedPixel));
    EXPECT_TRUE(closeTo(at(10, 30), kRedPixel));
    EXPECT_TRUE(closeTo(at(30, 30), kGreenPixel));
    EXPECT_TRUE(closeTo(at(6, 6), kBlackPixel));
    renderer->destroyTexture(texture);
}

TEST_F(Render2D, ThousandSpritesOfOneAtlasAreOneBatch) {
    Atlas_t source{.image = std::make_shared<Image_t>(makeImage(2, 1, {0xFF0000, 0x00FF00}))};
    source.frames = {{.rect = {0, 0, 1, 1}, .sourceSize = {1, 1}}, {.rect = {1, 0, 1, 1}, .sourceSize = {1, 1}}};
    const Atlas2DId_t atlas = renderer->createAtlas(source);
    ASSERT_TRUE(atlas.valid()) << renderer->lastError();
    std::vector<Sprite2D_t> sprites;
    for (uint32_t i = 0; i < 1000; ++i) {
        sprites.push_back({.atlas = atlas,
                           .frame = i % 2,
                           .position = {static_cast<float>(i % 40) - 20.0f, static_cast<float>(i / 40) - 12.0f},
                           .scale = {2.0f, 2.0f}});
    }
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprites(sprites); });
    EXPECT_EQ(renderer->stats().spritesSubmitted, 1000u);
    EXPECT_EQ(renderer->stats().spritesDrawn, 1000u);
    EXPECT_EQ(renderer->stats().batches, 1u);
    renderer->destroyAtlas(atlas);
}

TEST_F(Render2D, SpritesOutsideTheCameraAreCulled) {
    frame(cameraAt({0.0f, 0.0f}), [&] {
        for (int i = 0; i < 10; ++i) {
            renderer->submitSprite(square({static_cast<float>(i * 2 - 10), 0.0f}, 1.0f, kRed));
            renderer->submitSprite(square({1000.0f + static_cast<float>(i * 2), 0.0f}, 1.0f, kGreen));
        }
    });
    EXPECT_EQ(renderer->stats().spritesSubmitted, 20u);
    EXPECT_EQ(renderer->stats().spritesDrawn, 10u);

    ASSERT_TRUE(vars->set("r2d_cull", false).has_value());
    vars->commit();
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite(square({1000.0f, 0.0f}, 1.0f, kGreen)); });
    EXPECT_EQ(renderer->stats().spritesDrawn, 1u);
    vars->clear("r2d_cull", EVarSource::kUser);
    vars->commit();
}

// --- tilemaps ---

// level.tmj, ground layer, y down with world = pixels: tile (x, y) covers [16x, 16x + 16) x [16y + 2, 16y + 18)
// (the tileset's tile offset moves every tile 2 pixels down).
TEST_F(Render2D, TilemapDrawsItsTilesWhereTheMapSays) {
    const std::shared_ptr<const Tilemap_t> map = level();
    ASSERT_NE(map, nullptr);
    const Tilemap2DId_t id = renderer->createTilemap(*map);
    ASSERT_TRUE(id.valid()) << renderer->lastError();
    const CCamera2D camera = cameraAt({32.0f, 32.0f}, 1.0f, true);
    frame(camera, [&] { renderer->submitTilemap(id, {.firstLayer = 0, .lastLayer = 0}); }, {}, 0.0);
    EXPECT_TRUE(closeTo(at(8, 10), tileColor(0)));
    EXPECT_TRUE(closeTo(at(40, 10), tileColor(2)));
    EXPECT_TRUE(closeTo(at(56, 10), tileColor(3)));
    EXPECT_TRUE(closeTo(at(8, 26), tileColor(4)));
    EXPECT_TRUE(closeTo(at(56, 26), tileColor(7)));
    EXPECT_TRUE(closeTo(at(8, 0), kBlackPixel));   // above the offset tiles
    EXPECT_TRUE(closeTo(at(8, 42), kBlackPixel));  // the empty cell (0, 2)
    EXPECT_TRUE(closeTo(at(24, 42), tileColor(0)));  // flipped tile 0
    EXPECT_EQ(renderer->stats().visibleChunks, 1u);

    // setTile: cell (2, 0) becomes tile 0.
    ASSERT_TRUE(renderer->setTile(id, 0, 2, 0, 1));
    frame(camera, [&] { renderer->submitTilemap(id, {.firstLayer = 0, .lastLayer = 0}); }, {}, 0.0);
    EXPECT_TRUE(closeTo(at(40, 10), tileColor(0)));
    EXPECT_TRUE(closeTo(at(56, 10), tileColor(3)));  // its neighbour is unchanged
    EXPECT_FALSE(renderer->setTile(id, 0, 9, 0, 1));
    renderer->destroyTilemap(id);
}

TEST_F(Render2D, AnimatedTileChangesWithTime) {
    const std::shared_ptr<const Tilemap_t> map = level();
    ASSERT_NE(map, nullptr);
    const Tilemap2DId_t id = renderer->createTilemap(*map);
    const CCamera2D camera = cameraAt({32.0f, 32.0f}, 1.0f, true);
    // Cell (1, 0) is tile 1: tile 1 for 0.2 s, then tile 2 for 0.3 s.
    frame(camera, [&] { renderer->submitTilemap(id, {.lastLayer = 0}); }, {}, 0.1);
    EXPECT_TRUE(closeTo(at(24, 10), tileColor(1)));
    frame(camera, [&] { renderer->submitTilemap(id, {.lastLayer = 0}); }, {}, 0.3);
    EXPECT_TRUE(closeTo(at(24, 10), tileColor(2)));
    frame(camera, [&] { renderer->submitTilemap(id, {.lastLayer = 0}); }, {}, 0.55);  // looped
    EXPECT_TRUE(closeTo(at(24, 10), tileColor(1)));
    renderer->destroyTilemap(id);
}

TEST_F(Render2D, OnlyVisibleChunksAreDrawn) {
    // 64 x 64 tiles of 16 pixels in chunks of 16 x 16 tiles: 16 chunks; a 64-pixel view sees one.
    Tilemap_t map{.size = {64, 64}};
    map.grid.tileSize = {16.0f, 16.0f};
    map.tilesets.push_back({.name = "white",
                            .image = std::make_shared<Image_t>(makeImage(16, 16, std::vector<uint32_t>(256, 0xFFFFFF))),
                            .tileSize = {16, 16},
                            .tileCount = 1,
                            .columns = 1});
    MapLayer_t layer{.size = {64, 64}};
    layer.cells.assign(64 * 64, TileCell_t{.gid = 1, .tileset = 0, .tile = 0});
    map.layers.push_back(layer);
    const Tilemap2DId_t id = renderer->createTilemap(map);
    ASSERT_TRUE(id.valid()) << renderer->lastError();
    const CCamera2D camera = cameraAt({32.0f, 32.0f}, 1.0f, true);
    frame(camera, [&] { renderer->submitTilemap(id, {}); });
    EXPECT_EQ(renderer->stats().visibleChunks, 1u);
    EXPECT_TRUE(closeTo(at(32, 32), kWhitePixel));

    frame(cameraAt({256.0f, 256.0f}, 1.0f, true), [&] { renderer->submitTilemap(id, {}); });  // on a chunk corner
    EXPECT_EQ(renderer->stats().visibleChunks, 4u);

    ASSERT_TRUE(vars->set("r2d_cull", false).has_value());
    vars->commit();
    frame(camera, [&] { renderer->submitTilemap(id, {}); });
    EXPECT_EQ(renderer->stats().visibleChunks, 16u);
    vars->clear("r2d_cull", EVarSource::kUser);
    vars->commit();
    renderer->destroyTilemap(id);
}

TEST_F(Render2D, ParallaxShiftsALayer) {
    renderer->setLayer(7, {.parallax = {0.0f, 0.0f}});  // fixed on screen
    const CCamera2D camera = cameraAt({16.0f, 0.0f});
    frame(camera, [&] {
        renderer->submitSprite(square({0.0f, 0.0f}, 4.0f, kRed, 7));
        renderer->submitSprite(square({0.0f, 10.0f}, 4.0f, kGreen, 0));  // moves with the camera: x 16
    });
    EXPECT_TRUE(closeTo(at(32, 32), kRedPixel));
    EXPECT_TRUE(closeTo(at(16, 32), kBlackPixel));
    EXPECT_TRUE(closeTo(at(16, 22), kGreenPixel));
    renderer->setLayer(7, {});
}

TEST_F(Render2D, TwoCamerasDrawIntoTheirOwnViewports) {
    renderer->beginFrame({.output = packGraphicsTexture(target), .width = kSize, .height = kSize});
    CCamera2D left = cameraAt({0.0f, 0.0f});
    CCamera2D right = cameraAt({0.0f, 0.0f});
    renderer->setCamera(left, {.viewport = {0.0f, 0.0f, 32.0f, 64.0f}, .clearColor = kRed});
    renderer->setCamera(right, {.viewport = {32.0f, 0.0f, 32.0f, 64.0f}, .clearColor = kGreen});
    renderer->submitSprite(square({0.0f, 0.0f}, 4.0f, kWhite));
    renderer->endFrame();
    readBack();
    EXPECT_TRUE(closeTo(at(4, 4), kRedPixel));
    EXPECT_TRUE(closeTo(at(60, 4), kGreenPixel));
    EXPECT_TRUE(closeTo(at(16, 32), kWhitePixel));  // the centre of each viewport
    EXPECT_TRUE(closeTo(at(48, 32), kWhitePixel));
    EXPECT_TRUE(closeTo(at(32, 32), kGreenPixel));
    EXPECT_EQ(renderer->stats().cameras, 2u);
    EXPECT_EQ(renderer->stats().spritesDrawn, 2u);
}

TEST_F(Render2D, PixelPerfectSnapsToWholePixels) {
    const Texture2DId_t texture = renderer->createTexture(makeImage(2, 1, {0xFF0000, 0x00FF00}));
    // 2 x 1 units at zoom 4 = 8 x 4 pixels; the pivot at x 0.3 units = 1.2 pixels snaps to 1: x [29, 37).
    const Sprite2D_t sprite{.texture = texture, .position = {0.3f, 0.1f}};
    frame(cameraAt({0.0f, 0.0f}, 4.0f), [&] { renderer->submitSprite(sprite); }, {.pixelPerfect = true});
    EXPECT_TRUE(closeTo(at(28, 31), kBlackPixel));
    EXPECT_TRUE(closeTo(at(29, 31), kRedPixel));
    EXPECT_TRUE(closeTo(at(32, 31), kRedPixel));
    EXPECT_TRUE(closeTo(at(33, 31), kGreenPixel));
    EXPECT_TRUE(closeTo(at(36, 31), kGreenPixel));
    EXPECT_TRUE(closeTo(at(37, 31), kBlackPixel));
    renderer->destroyTexture(texture);
}

// --- text, debug shapes ---

TEST_F(Render2D, TextDrawsWhereTheLayoutSays) {
    ASSERT_NE(family, kNoFamily) << text->lastError();
    const Font2DId_t font = renderer->createFont(family, 16.0f);
    ASSERT_TRUE(font.valid());
    frame(cameraAt({32.0f, 32.0f}, 1.0f, true), [&] { renderer->submitText(font, "H", {.position = {8.0f, 8.0f}}); });
    LayoutOptions_t options;
    options.shape.size = 16.0f;
    const TextLayout_t layout = text->layout(family, "H", options);
    ASSERT_FALSE(layout.quads.empty());
    const TextRect_t& glyph = layout.quads.front().rect;
    int lit = 0;
    for (uint32_t y = 0; y < kSize; ++y) {
        for (uint32_t x = 0; x < kSize; ++x) {
            if (at(x, y).r > 128) {
                const bool inside = x + 1 >= 8 + glyph.x && x <= 8 + glyph.x + glyph.width && y + 1 >= 8 + glyph.y &&
                                    y <= 8 + glyph.y + glyph.height;
                EXPECT_TRUE(inside) << "lit pixel outside the glyph at " << x << ", " << y;
                ++lit;
            }
        }
    }
    EXPECT_GT(lit, 10);
    renderer->destroyFont(font);
}

TEST_F(Render2D, DebugShapesDraw) {
    frame(cameraAt({32.0f, 32.0f}, 1.0f, true), [&] {
        renderer->submitRect({.min = {10.0f, 10.0f}, .max = {20.0f, 20.0f}}, kGreen, true);
        renderer->submitLine({0.5f, 40.5f}, {62.5f, 40.5f}, kRed);
        renderer->submitCircle({48.0f, 16.0f}, 6.0f, kWhite, true);
    });
    EXPECT_TRUE(closeTo(at(15, 15), kGreenPixel));
    EXPECT_TRUE(closeTo(at(30, 40), kRedPixel));
    EXPECT_TRUE(closeTo(at(30, 43), kBlackPixel));
    EXPECT_TRUE(closeTo(at(48, 16), kWhitePixel));
    EXPECT_TRUE(closeTo(at(48, 26), kBlackPixel));

    ASSERT_TRUE(vars->set("r2d_debug_shapes", false).has_value());
    vars->commit();
    frame(cameraAt({32.0f, 32.0f}, 1.0f, true), [&] { renderer->submitRect({.min = {10.0f, 10.0f}, .max = {20.0f, 20.0f}}, kGreen, true); });
    EXPECT_TRUE(closeTo(at(15, 15), kBlackPixel));
    vars->clear("r2d_debug_shapes", EVarSource::kUser);
    vars->commit();
}

// --- lights and post effects ---

TEST_F(Render2D, LightBrightensInsideItsRadiusAndAmbientDarkensTheRest) {
    const CameraView2D_t view{.lighting = true, .ambient = {0.2f, 0.2f, 0.2f}};
    frame(cameraAt({0.0f, 0.0f}), [&] {
        renderer->submitSprite(square({0.0f, 0.0f}, 64.0f, kWhite));
        renderer->submitLight({.position = {0.0f, 0.0f}, .radius = 16.0f});
    }, view);
    EXPECT_GT(at(32, 32).r, 230);                      // ambient + full light
    EXPECT_TRUE(closeTo(at(2, 2), {51, 51, 51}, 5));   // ambient only
    EXPECT_GT(at(40, 32).r, at(46, 32).r);             // falls off with distance
    EXPECT_GT(at(46, 32).r, 60);
    EXPECT_EQ(renderer->stats().lights, 1u);
}

TEST_F(Render2D, PostStackRunsOnThe2DImage) {
    postFx = e2e::interfaceOf<IPostFx>("postfx", kPostFxInterface);
    ASSERT_NE(postFx, nullptr);
    ASSERT_TRUE(postFx->initialize({.graphics = graphics, .shaders = shaders, .vars = vars})) << postFx->lastError();
    ASSERT_TRUE(initializeRenderer(postFx)) << renderer->lastError();
    ASSERT_TRUE(waitFor([] { return postFx->ready(); })) << postFx->lastError();

    const PostStackId_t stack = postFx->createStack();
    ASSERT_TRUE(postFx->setEnabled(stack, kPostVignette, true));
    ASSERT_TRUE(postFx->setFloat(stack, kPostVignette, "intensity", 1.0f));
    frame(cameraAt({0.0f, 0.0f}), [&] { renderer->submitSprite(square({0.0f, 0.0f}, 64.0f, kWhite)); }, {.postStack = stack});
    EXPECT_GT(at(32, 32).r, 200);             // the centre keeps its colour
    EXPECT_LT(at(0, 0).r, at(32, 32).r - 40);  // the corners fade to black
    EXPECT_GE(postFx->stats().effects, 1u);
    postFx->destroyStack(stack);
}

}  // namespace
