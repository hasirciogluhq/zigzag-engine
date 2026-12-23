#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_gui.hpp"
#include "engine/interface/i_text.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

// gui.dll with the real text.dll and a recording IDraw2D: no display is needed. Layout and events are pure data.
namespace {

using namespace zigzag;

constexpr auto dp = zigzag::gui::dp;
constexpr auto percent = zigzag::gui::percent;

// Remembers what the GUI hands to draw2d.
class CRecordingDraw2D final : public IDraw2D {
public:
    struct List_t {
        std::vector<Draw2DVertex_t> vertices;
        std::vector<uint32_t> indices;
        std::vector<Draw2DCommand_t> commands;
    };

    bool initialize(const Draw2DDesc_t& /*desc*/) override { return true; }
    void shutdown() override {}
    const std::string& lastError() const override { return m_error; }
    Draw2DTexture_t createTexture(const Draw2DTextureDesc_t& desc, std::span<const std::byte> /*pixels*/) override {
        ++created;
        lastFormat = desc.format;
        return ++m_next;
    }
    bool updateTexture(Draw2DTexture_t /*texture*/, uint32_t /*x*/, uint32_t /*y*/, uint32_t /*w*/, uint32_t /*h*/,
                       std::span<const std::byte> /*pixels*/) override {
        ++updated;
        return true;
    }
    void destroyTexture(Draw2DTexture_t /*texture*/) override { ++destroyed; }
    Draw2DTexture_t wrapTexture(uint64_t /*graphicsTexture*/, uint32_t /*w*/, uint32_t /*h*/) override { return ++m_next; }
    void submit(const Draw2DList_t& list) override {
        lists.push_back(List_t{{list.vertices.begin(), list.vertices.end()},
                               {list.indices.begin(), list.indices.end()},
                               {list.commands.begin(), list.commands.end()}});
    }
    void flush(uint64_t /*graphicsTexture*/, uint32_t /*w*/, uint32_t /*h*/) override { lists.clear(); }
    Draw2DStats_t stats() const override { return {}; }

    std::vector<List_t> lists;
    int created = 0;
    int updated = 0;
    int destroyed = 0;
    EDraw2DFormat lastFormat = EDraw2DFormat::kRgba8;

private:
    std::string m_error;
    Draw2DTexture_t m_next = 0;
};

struct Binds_t {
    std::vector<int64_t> indices;
    int created = 0;
};

void recordBind(WidgetId_t /*list*/, WidgetId_t /*row*/, int64_t index, bool created, void* user) {
    auto* binds = static_cast<Binds_t*>(user);
    binds->indices.push_back(index);
    binds->created += created ? 1 : 0;
}

class Gui : public testing::Test {
protected:
    void SetUp() override {
        text = e2e::interfaceOf<IText>("text", kTextInterface);
        ASSERT_NE(text, nullptr);
        ui = e2e::interfaceOf<IGui>("gui", kGuiInterface);
        ASSERT_NE(ui, nullptr);
        const FontId_t font = text->loadFontFile("fonts/DejaVuSans.ttf");
        ASSERT_NE(font, kNoFont) << text->lastError();
        const std::array<FontId_t, 1> fonts{font};
        family = text->createFamily(fonts);
        ASSERT_NE(family, kNoFamily);
        ASSERT_TRUE(ui->initialize(GuiDesc_t{.draw2d = &draw2d, .text = text, .defaultFamily = family})) << ui->lastError();
        root = ui->createRoot(GuiRootDesc_t{.name = "screen", .size = {800.0f, 600.0f}});
        ASSERT_TRUE(root.valid());
    }

    void TearDown() override {
        if (ui != nullptr) {
            ui->shutdown();
        }
    }

    void frame(float dt = 0.016f) {
        ui->update(dt);
        draw2d.lists.clear();
        ui->draw();
    }

    WidgetId_t make(EWidget type, WidgetId_t parent, const GuiStyle_t& style = {}) {
        const WidgetId_t w = ui->create(type, parent);
        ui->setStyle(w, style);
        return w;
    }

    [[nodiscard]] glm::vec2 center(WidgetId_t w) const {
        const Draw2DRect_t r = ui->layoutOf(w);
        return {r.x + r.width * 0.5f, r.y + r.height * 0.5f};
    }

    void click(glm::vec2 p) {
        ui->pointerMove(p);
        ui->pointerButton(EGuiPointerButton::kLeft, true);
        ui->pointerButton(EGuiPointerButton::kLeft, false);
    }

    std::vector<GuiEvent_t> events() {
        std::vector<GuiEvent_t> out;
        while (std::optional<GuiEvent_t> e = ui->nextEvent()) {
            out.push_back(std::move(*e));
        }
        return out;
    }

    std::vector<GuiEvent_t> eventsOf(EGuiEvent type) {
        std::vector<GuiEvent_t> out;
        for (GuiEvent_t& e : events()) {
            if (e.type == type) {
                out.push_back(std::move(e));
            }
        }
        return out;
    }

    void expectRect(WidgetId_t w, float x, float y, float width, float height) const {
        const Draw2DRect_t r = ui->layoutOf(w);
        EXPECT_FLOAT_EQ(r.x, x);
        EXPECT_FLOAT_EQ(r.y, y);
        EXPECT_FLOAT_EQ(r.width, width);
        EXPECT_FLOAT_EQ(r.height, height);
    }

    void key(EGuiKey k, GuiModifiers_t modifiers = 0) {
        ui->key(k, true, modifiers);
        ui->key(k, false, modifiers);
    }

    CRecordingDraw2D draw2d;
    IText* text = nullptr;
    IGui* ui = nullptr;
    FamilyId_t family = kNoFamily;
    WidgetId_t root;
};

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------
TEST_F(Gui, RowGrowSharesFreeSpaceAndStretchesCrossAxis) {
    const WidgetId_t row = make(EWidget::kPanel, root, {.width = dp(400), .height = dp(100), .flexDirection = EGuiFlexDirection::kRow});
    const WidgetId_t a = make(EWidget::kPanel, row, {.width = dp(100)});
    const WidgetId_t b = make(EWidget::kPanel, row, {.flexGrow = 1.0f});
    const WidgetId_t c = make(EWidget::kPanel, row, {.flexGrow = 1.0f});
    frame();
    expectRect(a, 0, 0, 100, 100);
    expectRect(b, 100, 0, 150, 100);
    expectRect(c, 250, 0, 150, 100);
}

TEST_F(Gui, JustifyAndAlign) {
    const WidgetId_t box = make(EWidget::kPanel, root,
                                {.width = dp(400), .height = dp(100), .flexDirection = EGuiFlexDirection::kRow,
                                 .justify = EGuiJustify::kCenter, .alignItems = EGuiAlign::kCenter});
    const WidgetId_t child = make(EWidget::kPanel, box, {.width = dp(100), .height = dp(50)});
    frame();
    expectRect(child, 150, 25, 100, 50);

    ui->setStyle(box, {.justify = EGuiJustify::kSpaceBetween, .alignItems = EGuiAlign::kEnd});
    const WidgetId_t second = make(EWidget::kPanel, box, {.width = dp(100), .height = dp(50)});
    frame();
    expectRect(child, 0, 50, 100, 50);
    expectRect(second, 300, 50, 100, 50);
}

TEST_F(Gui, WrapAndGap) {
    const WidgetId_t box = make(EWidget::kPanel, root,
                                {.width = dp(250), .flexDirection = EGuiFlexDirection::kRow, .flexWrap = EGuiWrap::kWrap,
                                 .gap = dp(10), .alignItems = EGuiAlign::kStart});
    std::vector<WidgetId_t> items;
    for (int i = 0; i < 3; ++i) {
        items.push_back(make(EWidget::kPanel, box, {.width = dp(100), .height = dp(20)}));
    }
    frame();
    expectRect(items[0], 0, 0, 100, 20);
    expectRect(items[1], 110, 0, 100, 20);
    expectRect(items[2], 0, 30, 100, 20);
    expectRect(box, 0, 0, 250, 50);
}

TEST_F(Gui, PaddingMarginShrinkAndBasis) {
    const WidgetId_t box = make(EWidget::kPanel, root, {.width = dp(200), .height = dp(200), .padding = zigzag::gui::edges(dp(10))});
    const WidgetId_t child = make(EWidget::kPanel, box, {.height = dp(20), .margin = zigzag::gui::edges(dp(5))});
    const WidgetId_t shrinkRow = make(EWidget::kPanel, root, {.width = dp(300), .height = dp(10), .flexDirection = EGuiFlexDirection::kRow});
    const WidgetId_t s1 = make(EWidget::kPanel, shrinkRow, {.width = dp(200), .flexShrink = 1.0f});
    const WidgetId_t s2 = make(EWidget::kPanel, shrinkRow, {.width = dp(200), .flexShrink = 1.0f});
    const WidgetId_t basisRow = make(EWidget::kPanel, root, {.width = dp(300), .height = dp(10), .flexDirection = EGuiFlexDirection::kRow});
    const WidgetId_t b1 = make(EWidget::kPanel, basisRow, {.flexGrow = 1.0f, .flexBasis = dp(100)});
    const WidgetId_t b2 = make(EWidget::kPanel, basisRow, {.flexGrow = 1.0f, .flexBasis = dp(50)});
    frame();
    expectRect(child, 15, 15, 170, 20);
    expectRect(s1, 0, 200, 150, 10);
    expectRect(s2, 150, 200, 150, 10);
    expectRect(b1, 0, 210, 175, 10);
    expectRect(b2, 175, 210, 125, 10);
}

TEST_F(Gui, PercentMinMaxAndAbsolute) {
    const WidgetId_t box = make(EWidget::kPanel, root, {.width = dp(400), .height = dp(200), .flexDirection = EGuiFlexDirection::kRow});
    const WidgetId_t half = make(EWidget::kPanel, box, {.width = percent(50)});
    const WidgetId_t small = make(EWidget::kPanel, box, {.width = percent(10), .minWidth = dp(100)});
    const WidgetId_t capped = make(EWidget::kPanel, box, {.maxWidth = dp(50), .flexGrow = 1.0f});
    const WidgetId_t floating = make(EWidget::kPanel, box,
                                     {.height = dp(50), .position = EGuiPosition::kAbsolute,
                                      .inset = zigzag::gui::edges(dp(10), dp(20), dp(30), GuiLength_t{})});
    frame();
    expectRect(half, 0, 0, 200, 200);
    expectRect(small, 200, 0, 100, 200);
    expectRect(capped, 300, 0, 50, 200);
    expectRect(floating, 10, 20, 360, 50);
}

TEST_F(Gui, GridColumnsAndScale) {
    const WidgetId_t grid = make(EWidget::kGrid, root, {.width = dp(300)});
    ui->setGridColumns(grid, 3);
    std::vector<WidgetId_t> cells;
    for (int i = 0; i < 4; ++i) {
        cells.push_back(make(EWidget::kPanel, grid, {.height = dp(40)}));
    }
    frame();
    expectRect(cells[0], 0, 0, 100, 40);
    expectRect(cells[2], 200, 0, 100, 40);
    expectRect(cells[3], 0, 40, 100, 40);

    ui->setRootScale(root, 2.0f);
    frame();
    EXPECT_FLOAT_EQ(ui->rootScale(root), 2.0f);
    expectRect(cells[3], 0, 80, 200, 80);

    ui->setRootScale(root, 1.0f, glm::vec2{400.0f, 300.0f});  // 800x600 target: twice the design size
    frame();
    EXPECT_FLOAT_EQ(ui->rootScale(root), 2.0f);
}

// ---------------------------------------------------------------------------
// Styles
// ---------------------------------------------------------------------------
TEST_F(Gui, ClassStateResolutionAndInheritance) {
    const uint32_t red = packColor(255, 0, 0);
    const uint32_t green = packColor(0, 255, 0);
    const uint32_t blue = packColor(0, 0, 255);
    ui->defineClass("card", {.background = GuiColor_t{.rgba = red}, .fontSize = dp(24), .textColor = GuiColor_t{.rgba = blue}});
    ui->defineClass("card", {.background = GuiColor_t{.rgba = green}}, EGuiState::kHover);
    EXPECT_FALSE(ui->addClass(root, "missing"));

    const WidgetId_t card = make(EWidget::kPanel, root, {.width = dp(200), .height = dp(100)});
    ASSERT_TRUE(ui->addClass(card, "card"));
    EXPECT_TRUE(ui->hasClass(card, "card"));
    const WidgetId_t inherits = make(EWidget::kLabel, card);
    const WidgetId_t own = make(EWidget::kLabel, card, {.fontSize = dp(12)});
    frame();
    EXPECT_EQ(ui->resolvedStyle(card).background->rgba, red);
    EXPECT_FLOAT_EQ(ui->resolvedStyle(inherits).fontSize->value, 24.0f);
    EXPECT_EQ(ui->resolvedStyle(inherits).textColor->rgba, blue);
    EXPECT_FLOAT_EQ(ui->resolvedStyle(own).fontSize->value, 12.0f);
    EXPECT_FALSE(ui->resolvedStyle(inherits).background.has_value());  // look properties do not inherit

    // Hover: the class's hover state wins over its normal state, and over the widget's own normal style.
    ui->setStyle(card, {.background = GuiColor_t{.rgba = blue}});
    frame();
    EXPECT_EQ(ui->resolvedStyle(card).background->rgba, blue);
    ui->pointerMove({10.0f, 10.0f});
    frame();
    EXPECT_TRUE(ui->inState(card, EGuiState::kHover));
    EXPECT_EQ(ui->resolvedStyle(card).background->rgba, green);
    ui->pointerMove({700.0f, 500.0f});
    frame();
    EXPECT_EQ(ui->resolvedStyle(card).background->rgba, blue);

    ui->removeClass(card, "card");
    frame();
    EXPECT_FLOAT_EQ(ui->resolvedStyle(inherits).fontSize->value, 16.0f);
}

TEST_F(Gui, ThemeVariables) {
    ui->defineClass("accent", {.width = zigzag::gui::sizeVar("panel"), .height = dp(10), .background = zigzag::gui::colorVar("accent")});
    ui->setThemeColor("accent", packColor(10, 20, 30));
    ui->setThemeSize("panel", 120.0f);
    const WidgetId_t w = ui->create(EWidget::kPanel, root);
    ASSERT_TRUE(ui->addClass(w, "accent"));
    frame();
    EXPECT_EQ(ui->resolvedStyle(w).background->rgba, packColor(10, 20, 30));
    EXPECT_FLOAT_EQ(ui->layoutOf(w).width, 120.0f);

    ui->setThemeColor("accent", packColor(40, 50, 60));
    ui->setThemeSize("panel", 80.0f);
    frame();
    EXPECT_EQ(ui->resolvedStyle(w).background->rgba, packColor(40, 50, 60));
    EXPECT_FLOAT_EQ(ui->layoutOf(w).width, 80.0f);
}

// ---------------------------------------------------------------------------
// Dirty tracking and drawing
// ---------------------------------------------------------------------------
TEST_F(Gui, UnchangedFrameDoesNoLayoutAndEmitsTheSameList) {
    const WidgetId_t panel = make(EWidget::kPanel, root, {.width = dp(300), .height = dp(200), .background = zigzag::gui::rgba(30, 30, 30)});
    const WidgetId_t label = make(EWidget::kLabel, panel);
    ui->setText(label, "Merhaba dünya");
    frame();
    EXPECT_GE(ui->stats().dirtyLayouts, 1u);
    EXPECT_EQ(ui->stats().listsBuilt, 1u);
    ASSERT_EQ(draw2d.lists.size(), 1u);
    const CRecordingDraw2D::List_t first = draw2d.lists[0];
    EXPECT_GT(ui->stats().glyphs, 0u);

    frame();
    const GuiStats_t stats = ui->stats();
    EXPECT_EQ(stats.dirtyLayouts, 0u);
    EXPECT_EQ(stats.stylesResolved, 0u);
    EXPECT_EQ(stats.listsBuilt, 0u);
    EXPECT_EQ(stats.listsSubmitted, 1u);
    EXPECT_EQ(stats.atlasUploads, 0u);
    ASSERT_EQ(draw2d.lists.size(), 1u);
    const CRecordingDraw2D::List_t& second = draw2d.lists[0];
    ASSERT_EQ(second.vertices.size(), first.vertices.size());
    EXPECT_EQ(std::memcmp(second.vertices.data(), first.vertices.data(), first.vertices.size() * sizeof(Draw2DVertex_t)), 0);
    EXPECT_EQ(second.indices, first.indices);
    EXPECT_EQ(second.commands.size(), first.commands.size());

    ui->setStyle(panel, {.background = zigzag::gui::rgba(60, 60, 60)});
    frame();
    EXPECT_EQ(ui->stats().listsBuilt, 1u);
    EXPECT_EQ(ui->stats().dirtyLayouts, 0u);  // a colour does not move anything
}

TEST_F(Gui, DrawListBatchesByTextureAndClipsWithScissor) {
    const WidgetId_t panel = make(EWidget::kPanel, root, {.width = dp(300), .height = dp(300), .background = zigzag::gui::rgba(30, 30, 30)});
    for (int i = 0; i < 3; ++i) {
        make(EWidget::kPanel, panel, {.height = dp(20), .background = zigzag::gui::rgba(90, 90, 90)});
    }
    frame();
    ASSERT_EQ(draw2d.lists.size(), 1u);
    EXPECT_EQ(draw2d.lists[0].commands.size(), 1u);  // four untextured quads, one command
    EXPECT_EQ(draw2d.lists[0].commands[0].indexCount, 24u);

    const WidgetId_t a = ui->create(EWidget::kLabel, panel);
    const WidgetId_t b = ui->create(EWidget::kLabel, panel);
    ui->setText(a, "first");
    ui->setText(b, "second");
    frame();
    ASSERT_EQ(draw2d.lists.size(), 1u);
    const auto& commands = draw2d.lists[0].commands;
    ASSERT_EQ(commands.size(), 2u);  // backgrounds, then the glyphs of both labels in one command
    EXPECT_NE(commands[1].texture, kNoDraw2DTexture);
    EXPECT_EQ(commands[1].mode, EDraw2DMode::kAlpha);
    EXPECT_EQ(draw2d.lastFormat, EDraw2DFormat::kR8);
    EXPECT_GE(draw2d.created, 1);

    // A clipping parent gives its children a scissor.
    const WidgetId_t clipper = make(EWidget::kPanel, root, {.width = dp(50), .height = dp(50), .clip = true});
    make(EWidget::kPanel, clipper, {.width = dp(100), .height = dp(100), .background = zigzag::gui::rgba(200, 0, 0)});
    frame();
    const Draw2DRect_t clipRect = ui->layoutOf(clipper);
    const auto& last = draw2d.lists[0].commands.back();
    EXPECT_FLOAT_EQ(last.scissor.x, clipRect.x);
    EXPECT_FLOAT_EQ(last.scissor.y, clipRect.y);
    EXPECT_FLOAT_EQ(last.scissor.width, 50.0f);
    EXPECT_FLOAT_EQ(last.scissor.height, 50.0f);
}

Draw2DList_t customQuad(WidgetId_t /*widget*/, const Draw2DRect_t& rect, float /*opacity*/, void* user) {
    auto* storage = static_cast<CRecordingDraw2D::List_t*>(user);
    storage->vertices = {{{rect.x, rect.y}}, {{rect.x + rect.width, rect.y}}, {{rect.x, rect.y + rect.height}}};
    storage->indices = {0, 1, 2};
    storage->commands = {Draw2DCommand_t{.texture = 77, .indexCount = 3}};
    return Draw2DList_t{storage->vertices, storage->indices, storage->commands};
}

TEST_F(Gui, CustomWidgetDrawsTheGamesList) {
    CRecordingDraw2D::List_t storage;
    const WidgetId_t custom = make(EWidget::kCustom, root, {.width = dp(40), .height = dp(40)});
    ui->setCustomDraw(custom, &customQuad, &storage);
    frame();
    ASSERT_EQ(draw2d.lists.size(), 1u);
    const auto& commands = draw2d.lists[0].commands;
    ASSERT_FALSE(commands.empty());
    EXPECT_EQ(commands.back().texture, 77u);
    EXPECT_EQ(commands.back().indexCount, 3u);
}

// ---------------------------------------------------------------------------
// Tree and handles
// ---------------------------------------------------------------------------
TEST_F(Gui, StaleHandlesAreRefusedAndDestroyTakesChildren) {
    const WidgetId_t parent = ui->create(EWidget::kPanel, root);
    const WidgetId_t child = ui->create(EWidget::kLabel, parent);
    const WidgetId_t grandchild = ui->create(EWidget::kPanel, child);
    ui->setName(child, "child");
    ui->setUserData(child, 42);
    EXPECT_EQ(ui->find("child"), child);
    EXPECT_EQ(ui->userData(child), 42u);
    EXPECT_EQ(ui->childCount(parent), 1u);

    ui->destroy(parent);
    EXPECT_FALSE(ui->alive(parent));
    EXPECT_FALSE(ui->alive(child));
    EXPECT_FALSE(ui->alive(grandchild));
    EXPECT_FALSE(ui->find("child").valid());
    ui->setText(child, "ignored");
    EXPECT_TRUE(ui->text(child).empty());
    EXPECT_FALSE(ui->create(EWidget::kPanel, child).valid());
    EXPECT_FALSE(ui->create(EWidget::kRoot, root).valid());

    // The slot is reused with a new generation: the old handle still does not resolve.
    const WidgetId_t reused = ui->create(EWidget::kPanel, root);
    EXPECT_TRUE(ui->alive(reused));
    EXPECT_FALSE(ui->alive(grandchild));
    EXPECT_FALSE(ui->alive(WidgetId_t{}));
    frame();
}

TEST_F(Gui, ReparentAndOrder) {
    const WidgetId_t a = make(EWidget::kPanel, root, {.height = dp(10)});
    const WidgetId_t b = make(EWidget::kPanel, root, {.height = dp(20)});
    const WidgetId_t holder = make(EWidget::kPanel, root, {.height = dp(30)});
    ui->setOrder(b, 0);
    frame();
    EXPECT_EQ(ui->child(root, 0), b);
    expectRect(a, 0, 20, 800, 10);
    EXPECT_FALSE(ui->reparent(holder, holder));
    ASSERT_TRUE(ui->reparent(a, holder));
    EXPECT_EQ(ui->parentOf(a), holder);
    EXPECT_FALSE(ui->reparent(holder, a));  // would make a cycle
    frame();
    expectRect(a, 0, 20, 800, 10);
    EXPECT_EQ(ui->childCount(root), 2u);
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------
TEST_F(Gui, HitTestingWithOverlapClippingAndPassThrough) {
    const WidgetId_t under = make(EWidget::kPanel, root, {.width = dp(100), .height = dp(100), .position = EGuiPosition::kAbsolute});
    const WidgetId_t over = make(EWidget::kPanel, root,
                                 {.width = dp(100), .height = dp(100), .position = EGuiPosition::kAbsolute,
                                  .inset = zigzag::gui::edges(dp(50), dp(50), GuiLength_t{}, GuiLength_t{})});
    const WidgetId_t clipper = make(EWidget::kPanel, root,
                                    {.width = dp(100), .height = dp(100), .position = EGuiPosition::kAbsolute,
                                     .inset = zigzag::gui::edges(dp(400), dp(0), GuiLength_t{}, GuiLength_t{}), .clip = true});
    const WidgetId_t outside = make(EWidget::kPanel, clipper,
                                    {.width = dp(50), .height = dp(50), .position = EGuiPosition::kAbsolute,
                                     .inset = zigzag::gui::edges(dp(0), dp(150), GuiLength_t{}, GuiLength_t{})});
    frame();
    EXPECT_EQ(ui->hitTest({25.0f, 25.0f}), under);
    EXPECT_EQ(ui->hitTest({75.0f, 75.0f}), over);  // the later sibling is on top
    EXPECT_EQ(ui->hitTest({420.0f, 160.0f}), WidgetId_t{});  // the child is cut away by its clipping parent
    EXPECT_EQ(ui->hitTest({420.0f, 20.0f}), clipper);
    EXPECT_FALSE(ui->alive(ui->hitTest({700.0f, 500.0f})));  // a root is not under the pointer
    ui->setHitTestable(over, false);
    EXPECT_EQ(ui->hitTest({75.0f, 75.0f}), under);
    static_cast<void>(outside);

    ui->pointerMove({25.0f, 25.0f});
    EXPECT_TRUE(ui->wantsMouse());
    ui->pointerMove({700.0f, 500.0f});
    EXPECT_FALSE(ui->wantsMouse());
}

TEST_F(Gui, PointerEventsCaptureThenTargetThenBubble) {
    const WidgetId_t parent = make(EWidget::kPanel, root, {.width = dp(200), .height = dp(200)});
    const WidgetId_t child = make(EWidget::kPanel, parent, {.width = dp(50), .height = dp(50)});
    ui->setNotify(parent, true);
    ui->setNotify(child, true);
    frame();
    events();
    click(center(child));
    std::vector<GuiEvent_t> got;
    for (GuiEvent_t& e : events()) {
        if (e.type != EGuiEvent::kPointerEnter && e.type != EGuiEvent::kPointerLeave) {
            got.push_back(std::move(e));
        }
    }
    ASSERT_EQ(got.size(), 7u);
    auto expect = [&](std::size_t i, EGuiEvent type, WidgetId_t widget, EGuiPhase phase) {
        EXPECT_EQ(got[i].type, type) << i;
        EXPECT_EQ(got[i].widget, widget) << i;
        EXPECT_EQ(got[i].phase, phase) << i;
        EXPECT_EQ(got[i].target, child) << i;
    };
    expect(0, EGuiEvent::kPointerDown, parent, EGuiPhase::kCapture);
    expect(1, EGuiEvent::kPointerDown, child, EGuiPhase::kTarget);
    expect(2, EGuiEvent::kPointerDown, parent, EGuiPhase::kBubble);
    expect(3, EGuiEvent::kPointerUp, parent, EGuiPhase::kCapture);
    expect(4, EGuiEvent::kPointerUp, child, EGuiPhase::kTarget);
    expect(5, EGuiEvent::kPointerUp, parent, EGuiPhase::kBubble);
    expect(6, EGuiEvent::kClick, child, EGuiPhase::kTarget);
}

TEST_F(Gui, ButtonClickCarriesNameAndUserData) {
    const WidgetId_t button = ui->create(EWidget::kButton, root);
    const WidgetId_t label = ui->create(EWidget::kLabel, button);
    ui->setText(label, "Play");
    ui->setName(button, "play");
    ui->setUserData(button, 7);
    frame();
    click(center(label));  // a press on the label inside goes to the button
    std::vector<GuiEvent_t> clicks = eventsOf(EGuiEvent::kClick);
    ASSERT_EQ(clicks.size(), 1u);
    EXPECT_EQ(clicks[0].widget, button);
    EXPECT_EQ(clicks[0].name, "play");
    EXPECT_EQ(clicks[0].userData, 7u);
    EXPECT_EQ(ui->focused(), button);

    // Released somewhere else: no click.
    ui->pointerMove(center(button));
    ui->pointerButton(EGuiPointerButton::kLeft, true);
    EXPECT_TRUE(ui->inState(button, EGuiState::kPressed));
    ui->pointerMove({700.0f, 500.0f});
    ui->pointerButton(EGuiPointerButton::kLeft, false);
    EXPECT_TRUE(eventsOf(EGuiEvent::kClick).empty());

    // Disabled: no click.
    ui->setEnabled(button, false);
    frame();
    click(center(button));
    EXPECT_TRUE(eventsOf(EGuiEvent::kClick).empty());
    EXPECT_TRUE(ui->inState(button, EGuiState::kDisabled));
}

TEST_F(Gui, FocusAndTabOrder) {
    const WidgetId_t a = ui->create(EWidget::kButton, root);
    const WidgetId_t disabled = ui->create(EWidget::kButton, root);
    const WidgetId_t panel = ui->create(EWidget::kPanel, root);
    const WidgetId_t b = ui->create(EWidget::kCheckbox, panel);
    const WidgetId_t c = ui->create(EWidget::kTextInput, root);
    ui->setEnabled(disabled, false);
    frame();
    EXPECT_FALSE(ui->wantsKeyboard());
    key(EGuiKey::kTab);
    EXPECT_EQ(ui->focused(), a);
    key(EGuiKey::kTab);
    EXPECT_EQ(ui->focused(), b);
    key(EGuiKey::kTab);
    EXPECT_EQ(ui->focused(), c);
    key(EGuiKey::kTab);
    EXPECT_EQ(ui->focused(), a);  // wraps
    key(EGuiKey::kTab, kGuiModShift);
    EXPECT_EQ(ui->focused(), c);
    EXPECT_TRUE(ui->wantsKeyboard());

    events();
    ui->setFocus(b);
    std::vector<GuiEvent_t> got = events();
    ASSERT_EQ(got.size(), 2u);
    EXPECT_EQ(got[0].type, EGuiEvent::kFocusLost);
    EXPECT_EQ(got[0].widget, c);
    EXPECT_EQ(got[1].type, EGuiEvent::kFocusGained);
    EXPECT_EQ(got[1].widget, b);
    ui->setFocus(WidgetId_t{});
    EXPECT_FALSE(ui->wantsKeyboard());
}

// ---------------------------------------------------------------------------
// Widgets
// ---------------------------------------------------------------------------
TEST_F(Gui, ToggleAndCheckbox) {
    const WidgetId_t toggle = ui->create(EWidget::kToggle, root);
    const WidgetId_t box = ui->create(EWidget::kCheckbox, root);
    ui->setText(box, "Sound");
    frame();
    click(center(toggle));
    EXPECT_TRUE(ui->checked(toggle));
    std::vector<GuiEvent_t> changes = eventsOf(EGuiEvent::kValueChanged);
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_TRUE(changes[0].checked);
    click(center(toggle));
    EXPECT_FALSE(ui->checked(toggle));

    click(center(box));
    EXPECT_TRUE(ui->checked(box));
    frame();
    EXPECT_TRUE(ui->inState(box, EGuiState::kChecked));
    key(EGuiKey::kSpace);  // the checkbox has focus after the click
    EXPECT_FALSE(ui->checked(box));
}

TEST_F(Gui, RadioGroupExcludes) {
    std::vector<WidgetId_t> radios;
    for (int i = 0; i < 3; ++i) {
        radios.push_back(ui->create(EWidget::kRadio, root));
        ui->setText(radios.back(), "option");
        ui->setGroup(radios.back(), 1);
    }
    const WidgetId_t other = ui->create(EWidget::kRadio, root);
    ui->setGroup(other, 2);
    ui->setChecked(radios[0], true);
    ui->setChecked(other, true);
    frame();
    click(center(radios[1]));
    EXPECT_FALSE(ui->checked(radios[0]));
    EXPECT_TRUE(ui->checked(radios[1]));
    EXPECT_TRUE(ui->checked(other));  // another group
    ui->setFocus(radios[2]);
    key(EGuiKey::kEnter);
    EXPECT_TRUE(ui->checked(radios[2]));
    EXPECT_FALSE(ui->checked(radios[1]));
}

TEST_F(Gui, SliderDragAndKeysAndProgress) {
    const WidgetId_t slider = make(EWidget::kSlider, root, {.width = dp(200), .height = dp(20)});
    ui->setRange(slider, 0.0f, 1.0f, 0.1f);
    const WidgetId_t progress = ui->create(EWidget::kProgressBar, root);
    frame();
    const Draw2DRect_t r = ui->layoutOf(slider);
    // The track runs from x + h/2 to x + w - h/2 (180 px long).
    ui->pointerMove({r.x + 10.0f, r.y + 10.0f});
    ui->pointerButton(EGuiPointerButton::kLeft, true);
    EXPECT_FLOAT_EQ(ui->value(slider), 0.0f);
    ui->pointerMove({r.x + 100.0f, r.y + 10.0f});
    EXPECT_NEAR(ui->value(slider), 0.5f, 1e-5f);
    ui->pointerMove({r.x + 500.0f, r.y + 300.0f});  // captured: keeps following outside the widget
    EXPECT_FLOAT_EQ(ui->value(slider), 1.0f);
    ui->pointerButton(EGuiPointerButton::kLeft, false);
    std::vector<GuiEvent_t> changes = eventsOf(EGuiEvent::kValueChanged);
    ASSERT_EQ(changes.size(), 2u);
    EXPECT_FLOAT_EQ(changes.back().value, 1.0f);

    key(EGuiKey::kLeft);
    EXPECT_NEAR(ui->value(slider), 0.9f, 1e-5f);
    key(EGuiKey::kHome);
    EXPECT_FLOAT_EQ(ui->value(slider), 0.0f);

    ui->setRange(progress, 0.0f, 100.0f);
    ui->setValue(progress, 150.0f);
    EXPECT_FLOAT_EQ(ui->value(progress), 100.0f);
    EXPECT_TRUE(eventsOf(EGuiEvent::kValueChanged).size() == 2u);  // from the keys only, not from setValue
}

TEST_F(Gui, ScrollViewByWheelAndDrag) {
    const WidgetId_t view = make(EWidget::kScrollView, root, {.width = dp(200), .height = dp(100)});
    const WidgetId_t content = make(EWidget::kPanel, view, {.height = dp(300)});
    frame();
    ui->pointerMove(center(view));
    ui->wheel({0.0f, -1.0f});
    EXPECT_FLOAT_EQ(ui->scroll(view).y, 40.0f);
    frame();
    EXPECT_FLOAT_EQ(ui->layoutOf(content).y, -40.0f);
    EXPECT_EQ(eventsOf(EGuiEvent::kValueChanged).size(), 1u);

    // Drag the content up by 50 px.
    const glm::vec2 start{50.0f, 50.0f};
    ui->pointerMove(start);
    ui->pointerButton(EGuiPointerButton::kLeft, true);
    ui->pointerMove(start - glm::vec2{0.0f, 50.0f});
    ui->pointerButton(EGuiPointerButton::kLeft, false);
    EXPECT_FLOAT_EQ(ui->scroll(view).y, 90.0f);

    ui->setScroll(view, {0.0f, 1000.0f});
    EXPECT_FLOAT_EQ(ui->scroll(view).y, 200.0f);  // clamped to content - view
    frame();
    // Clipped: the content's commands carry the view's scissor.
    ui->setStyle(content, {.background = zigzag::gui::rgba(1, 2, 3)});
    frame();
    ASSERT_EQ(draw2d.lists.size(), 1u);
    const auto& commands = draw2d.lists[0].commands;
    EXPECT_TRUE(std::ranges::any_of(commands, [](const Draw2DCommand_t& c) { return c.scissor.height == 100.0f; }));
}

TEST_F(Gui, ListCreatesOnlyVisibleRowsAndRebindsOnScroll) {
    const WidgetId_t list = make(EWidget::kList, root, {.width = dp(200), .height = dp(100)});
    Binds_t binds;
    ui->setRowBinder(list, &recordBind, &binds);
    ui->setListRows(list, 10000, 20.0f);
    frame();
    EXPECT_EQ(ui->childCount(list), 5u);
    EXPECT_EQ(binds.indices, (std::vector<int64_t>{0, 1, 2, 3, 4}));
    EXPECT_EQ(binds.created, 5);
    EXPECT_EQ(ui->rowIndexOf(ui->child(list, 0)), 0);

    binds = {};
    ui->pointerMove(center(list));
    ui->wheel({0.0f, -1.0f});  // 40 px: rows 2..6 are visible
    frame();
    EXPECT_EQ(ui->childCount(list), 5u);  // the rows that left are reused
    std::ranges::sort(binds.indices);
    EXPECT_EQ(binds.indices, (std::vector<int64_t>{5, 6}));
    EXPECT_EQ(binds.created, 0);

    frame();
    EXPECT_TRUE(binds.indices.size() == 2u);  // nothing moved: nothing bound

    // Without a binder: kRowBind events.
    ui->setRowBinder(list, nullptr, nullptr);
    ui->refreshList(list);
    frame();
    const std::vector<GuiEvent_t> rowBinds = eventsOf(EGuiEvent::kRowBind);
    ASSERT_EQ(rowBinds.size(), 5u);
    EXPECT_EQ(rowBinds[0].widget, list);
    EXPECT_GE(ui->rowIndexOf(rowBinds[0].target), 2);
}

TEST_F(Gui, TabsSwitchPages) {
    const WidgetId_t tabs = make(EWidget::kTabs, root, {.width = dp(300), .height = dp(200)});
    const WidgetId_t p0 = ui->addTab(tabs, "Video");
    const WidgetId_t p1 = ui->addTab(tabs, "Audio");
    const WidgetId_t p2 = ui->addTab(tabs, "Ses");
    frame();
    EXPECT_EQ(ui->selected(tabs), 0);
    EXPECT_TRUE(ui->visible(p0));
    EXPECT_FALSE(ui->visible(p2));
    const Draw2DRect_t r = ui->layoutOf(tabs);
    EXPECT_GT(ui->layoutOf(p0).y, r.y);  // the page sits below the header strip
    click({r.x + 250.0f, r.y + 10.0f});
    EXPECT_EQ(ui->selected(tabs), 2);
    EXPECT_TRUE(ui->visible(p2));
    EXPECT_FALSE(ui->visible(p0));
    std::vector<GuiEvent_t> changes = eventsOf(EGuiEvent::kValueChanged);
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_EQ(changes[0].index, 2);
    key(EGuiKey::kLeft);
    EXPECT_EQ(ui->selected(tabs), 1);
    static_cast<void>(p1);
}

TEST_F(Gui, DropdownOpensAndSelects) {
    const WidgetId_t dropdown = ui->create(EWidget::kDropdown, root);
    const std::array<std::string_view, 3> items{"Low", "Medium", "High"};
    ui->setItems(dropdown, items);
    frame();
    EXPECT_EQ(ui->selected(dropdown), 0);
    click(center(dropdown));
    EXPECT_TRUE(ui->dropdownOpen(dropdown));
    EXPECT_TRUE(ui->wantsMouse());
    const Draw2DRect_t r = ui->layoutOf(dropdown);
    const float line = std::round(16.0f * 1.2f);
    click({r.x + 10.0f, r.y + r.height + 6.0f + 2.0f * line + line * 0.5f});  // the third item of the popup
    EXPECT_FALSE(ui->dropdownOpen(dropdown));
    EXPECT_EQ(ui->selected(dropdown), 2);
    std::vector<GuiEvent_t> changes = eventsOf(EGuiEvent::kValueChanged);
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_EQ(changes[0].index, 2);

    // Keys: open, move up, choose.
    key(EGuiKey::kEnter);
    EXPECT_TRUE(ui->dropdownOpen(dropdown));
    key(EGuiKey::kUp);
    key(EGuiKey::kEnter);
    EXPECT_EQ(ui->selected(dropdown), 1);
    EXPECT_FALSE(ui->dropdownOpen(dropdown));
}

TEST_F(Gui, ModalBlocksWhatIsUnderIt) {
    const WidgetId_t under = ui->create(EWidget::kButton, root);
    ui->setText(under, "Under");
    const WidgetId_t modal = ui->create(EWidget::kModal, root);
    const WidgetId_t inside = ui->create(EWidget::kButton, modal);
    ui->setText(inside, "OK");
    frame();
    click(center(under));
    EXPECT_TRUE(eventsOf(EGuiEvent::kClick).empty());
    EXPECT_EQ(ui->hitTest(center(under)), modal);
    click(center(inside));
    std::vector<GuiEvent_t> clicks = eventsOf(EGuiEvent::kClick);
    ASSERT_EQ(clicks.size(), 1u);
    EXPECT_EQ(clicks[0].widget, inside);
    ui->setFocus(WidgetId_t{});
    key(EGuiKey::kTab);
    EXPECT_EQ(ui->focused(), inside);
    key(EGuiKey::kTab);
    EXPECT_EQ(ui->focused(), inside);  // focus stays inside the modal

    ui->setVisible(modal, false);
    frame();
    click(center(under));
    EXPECT_EQ(eventsOf(EGuiEvent::kClick).size(), 1u);
}

TEST_F(Gui, TooltipAppearsAfterItsDelay) {
    const WidgetId_t button = make(EWidget::kButton, root, {.width = dp(100), .height = dp(30)});
    const WidgetId_t tip = ui->create(EWidget::kTooltip, button);
    ui->setText(tip, "İpucu");
    frame();
    EXPECT_FALSE(ui->visible(tip));
    ui->pointerMove(center(button));
    frame(0.3f);
    EXPECT_FALSE(ui->visible(tip));
    frame(0.3f);
    EXPECT_TRUE(ui->visible(tip));
    EXPECT_GT(ui->layoutOf(tip).width, 0.0f);
    EXPECT_EQ(ui->hitTest(center(button)), button);  // a tooltip never takes the pointer
    ui->pointerMove({700.0f, 500.0f});
    frame(0.016f);
    EXPECT_FALSE(ui->visible(tip));
}

TEST_F(Gui, TextInputTypingSelectionDeletionAndPaste) {
    const WidgetId_t input = ui->create(EWidget::kTextInput, root);
    frame();
    click(center(input));
    EXPECT_EQ(ui->focused(), input);
    events();

    ui->textInput("abc");
    EXPECT_EQ(ui->text(input), "abc");
    std::vector<GuiEvent_t> changes = eventsOf(EGuiEvent::kTextChanged);
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_EQ(changes[0].text, "abc");

    // Selection with shift + arrows, then deletion.
    key(EGuiKey::kHome);
    key(EGuiKey::kRight, kGuiModShift);
    key(EGuiKey::kRight, kGuiModShift);
    EXPECT_EQ(ui->selection(input), glm::uvec2(0, 2));
    key(EGuiKey::kDelete);
    EXPECT_EQ(ui->text(input), "c");

    // Clipboard without a platform: copy, then paste.
    key(EGuiKey::kA, kGuiModShortcut);
    key(EGuiKey::kC, kGuiModShortcut);
    key(EGuiKey::kEnd);
    key(EGuiKey::kV, kGuiModShortcut);
    EXPECT_EQ(ui->text(input), "cc");

    // Turkish letters are two bytes each; backspace removes whole letters.
    ui->setText(input, "");
    ui->textInput("ığüşöç İ");
    EXPECT_EQ(ui->text(input), "ığüşöç İ");
    key(EGuiKey::kBackspace);
    key(EGuiKey::kBackspace);
    EXPECT_EQ(ui->text(input), "ığüşöç");
    key(EGuiKey::kLeft);
    key(EGuiKey::kBackspace);
    EXPECT_EQ(ui->text(input), "ığüşç");

    // Mouse selection: press at the start, drag to the end.
    frame();
    const Draw2DRect_t r = ui->layoutOf(input);
    ui->pointerMove({r.x + 9.0f, r.y + r.height * 0.5f});
    ui->pointerButton(EGuiPointerButton::kLeft, true);
    ui->pointerMove({r.x + r.width - 2.0f, r.y + r.height * 0.5f});
    ui->pointerButton(EGuiPointerButton::kLeft, false);
    const glm::uvec2 selection = ui->selection(input);
    EXPECT_EQ(selection.x, 0u);
    EXPECT_EQ(selection.y, static_cast<uint32_t>(std::string_view{"ığüşç"}.size()));

    // IME composition is shown but not committed.
    ui->setText(input, "x");
    ui->textComposition("ş", 2);
    EXPECT_EQ(ui->text(input), "x");
    ui->textInput("ş");
    EXPECT_EQ(ui->text(input), "xş");

    // Max length (code points) and submit.
    ui->setText(input, "");
    ui->setMaxLength(input, 5);
    ui->textInput("abcdefgh");
    EXPECT_EQ(ui->text(input), "abcde");
    events();
    key(EGuiKey::kEnter);
    std::vector<GuiEvent_t> submits = eventsOf(EGuiEvent::kSubmit);
    ASSERT_EQ(submits.size(), 1u);
    EXPECT_EQ(submits[0].text, "abcde");

    // Password: shown as bullets, never copied.
    ui->setPassword(input, true);
    key(EGuiKey::kA, kGuiModShortcut);
    key(EGuiKey::kC, kGuiModShortcut);
    ui->setMaxLength(input, 0);
    key(EGuiKey::kEnd);
    key(EGuiKey::kV, kGuiModShortcut);
    EXPECT_EQ(ui->text(input), "abcdec");  // the clipboard still holds "c" from before
    frame();
    EXPECT_GT(ui->stats().glyphs, 0u);
}

TEST_F(Gui, RootsByPriority) {
    const WidgetId_t hud = root;
    const WidgetId_t menu = ui->createRoot(GuiRootDesc_t{.name = "menu", .size = {800.0f, 600.0f}, .priority = 10});
    const WidgetId_t low = make(EWidget::kPanel, hud, {.height = dp(100), .background = zigzag::gui::rgba(1, 1, 1)});
    const WidgetId_t high = make(EWidget::kPanel, menu, {.height = dp(100), .background = zigzag::gui::rgba(2, 2, 2)});
    frame();
    EXPECT_EQ(ui->hitTest({10.0f, 10.0f}), high);
    ASSERT_EQ(draw2d.lists.size(), 2u);  // lowest priority first
    EXPECT_EQ(draw2d.lists[1].vertices[0].color, packColor(2, 2, 2));
    ui->setRootVisible(menu, false);
    frame();
    EXPECT_EQ(ui->hitTest({10.0f, 10.0f}), low);
    EXPECT_EQ(draw2d.lists.size(), 1u);
    ui->destroy(menu);
    EXPECT_FALSE(ui->alive(high));
}

// ---------------------------------------------------------------------------
// Transitions and keyframe animations
// ---------------------------------------------------------------------------
[[nodiscard]] uint32_t red(uint32_t rgba) { return rgba & 0xFFu; }

TEST(GuiEase, ExactEndsAndPresetShapes) {
    using zigzag::gui::ease;
    for (EGuiEase e : {EGuiEase::kLinear, EGuiEase::kEaseIn, EGuiEase::kEaseOut, EGuiEase::kEaseInOut}) {
        EXPECT_EQ(ease({.ease = e}, 0.0f), 0.0f);
        EXPECT_EQ(ease({.ease = e}, 1.0f), 1.0f);
        EXPECT_EQ(ease({.ease = e}, -1.0f), 0.0f);
        EXPECT_EQ(ease({.ease = e}, 2.0f), 1.0f);
    }
    EXPECT_FLOAT_EQ(ease({}, 0.25f), 0.25f);
    EXPECT_LT(ease({.ease = EGuiEase::kEaseIn}, 0.5f), 0.5f);
    EXPECT_GT(ease({.ease = EGuiEase::kEaseOut}, 0.5f), 0.5f);
    EXPECT_NEAR(ease({.ease = EGuiEase::kEaseInOut}, 0.5f), 0.5f, 1e-3f);
    EXPECT_NEAR(ease({.ease = EGuiEase::kCubicBezier, .bezier = {0.25f, 0.25f, 0.75f, 0.75f}}, 0.3f), 0.3f, 1e-3f);
}

TEST_F(Gui, TransitionMovesAColourOverTimeAndStops) {
    const std::array transitions{GuiTransition_t{.property = EGuiProperty::kBackground, .duration = 1.0f}};
    const WidgetId_t panel = make(EWidget::kPanel, root,
                                  {.width = dp(100), .height = dp(100), .background = zigzag::gui::rgba(0, 0, 0),
                                   .transitions = transitions});
    frame();
    EXPECT_FALSE(ui->animating(panel));  // the first look never transitions

    ui->setStyle(panel, {.background = zigzag::gui::rgba(200, 0, 0)});
    frame(0.0f);
    EXPECT_EQ(red(ui->resolvedStyle(panel).background->rgba), 0u);  // starts at what was shown
    EXPECT_TRUE(ui->animating(panel));
    EXPECT_EQ(ui->stats().animations, 1u);
    frame(0.5f);
    EXPECT_EQ(red(ui->resolvedStyle(panel).background->rgba), 100u);
    frame(0.5f);
    EXPECT_EQ(red(ui->resolvedStyle(panel).background->rgba), 200u);  // exactly the target at the end
    EXPECT_FALSE(ui->animating(panel));
    EXPECT_EQ(ui->stats().animations, 0u);

    frame();  // nothing moves: nothing is resolved or redrawn
    EXPECT_EQ(ui->stats().stylesResolved, 0u);
    EXPECT_EQ(ui->stats().listsBuilt, 0u);
}

TEST_F(Gui, KeyframeAnimationPlaysLoopsAndEndsOnce) {
    const std::array keys{GuiKeyframe_t{.time = 0.0f, .style = {.opacity = 1.0f}},
                          GuiKeyframe_t{.time = 1.0f, .style = {.opacity = 0.0f}}};
    ui->defineAnimation("fade", keys);
    const WidgetId_t w = make(EWidget::kPanel, root, {.width = dp(50), .height = dp(50)});
    frame();
    EXPECT_FALSE(ui->playAnimation(w, "missing"));
    ASSERT_TRUE(ui->playAnimation(w, "fade", {.duration = 1.0f}));
    frame(0.25f);
    ASSERT_TRUE(ui->resolvedStyle(w).opacity.has_value());
    EXPECT_NEAR(*ui->resolvedStyle(w).opacity, 0.75f, 1e-4f);
    events();
    frame(0.75f);
    const std::vector<GuiEvent_t> ended = eventsOf(EGuiEvent::kAnimationEnd);
    ASSERT_EQ(ended.size(), 1u);
    EXPECT_EQ(ended[0].text, "fade");
    EXPECT_EQ(ended[0].widget, w);
    EXPECT_FALSE(ui->animating(w));
    EXPECT_FALSE(ui->resolvedStyle(w).opacity.has_value());  // back to its own style
    frame();
    frame();
    EXPECT_TRUE(eventsOf(EGuiEvent::kAnimationEnd).empty());
    EXPECT_EQ(ui->stats().listsBuilt, 0u);

    ASSERT_TRUE(ui->playAnimation(w, "fade", {.duration = 1.0f, .loop = true, .pingPong = true}));
    frame(0.25f);
    EXPECT_NEAR(*ui->resolvedStyle(w).opacity, 0.75f, 1e-4f);
    frame(1.0f);  // 1.25 s: on the way back
    EXPECT_NEAR(*ui->resolvedStyle(w).opacity, 0.25f, 1e-4f);
    frame(10.0f);
    EXPECT_TRUE(ui->animating(w));
    ui->stopAnimation(w);
    frame();
    EXPECT_FALSE(ui->animating(w));
    EXPECT_FALSE(ui->resolvedStyle(w).opacity.has_value());
    EXPECT_TRUE(eventsOf(EGuiEvent::kAnimationEnd).empty());  // a stopped animation does not "end"
}

TEST_F(Gui, WidgetTransformIsVisualAndHitTested) {
    const WidgetId_t panel = make(EWidget::kPanel, root,
                                  {.width = dp(50), .height = dp(50), .background = zigzag::gui::rgba(9, 9, 9),
                                   .transform = GuiTransform_t{.scale = {2.0f, 2.0f}, .origin = {0.0f, 0.0f}}});
    ui->setHitTestable(panel, true);
    frame();
    expectRect(panel, 0, 0, 50, 50);  // layout does not see the transform
    EXPECT_EQ(ui->hitTest({75.0f, 75.0f}), panel);
    EXPECT_NE(ui->hitTest({120.0f, 120.0f}), panel);
    ASSERT_EQ(draw2d.lists.size(), 1u);
    float right = 0.0f;
    for (const Draw2DVertex_t& v : draw2d.lists[0].vertices) {
        right = std::max(right, v.position.x);
    }
    EXPECT_NEAR(right, 100.0f, 0.01f);
}

// ---------------------------------------------------------------------------
// Data binding and localization
// ---------------------------------------------------------------------------
TEST_F(Gui, BindingsTouchOnlyWhatChangedAndWriteBack) {
    const WidgetId_t name = make(EWidget::kLabel, root);
    const WidgetId_t score = make(EWidget::kLabel, root);
    const WidgetId_t slider = make(EWidget::kSlider, root, {.width = dp(200), .height = dp(20)});
    ASSERT_TRUE(ui->bind(name, EGuiBind::kText, "player", "name", "Player: {}"));
    ASSERT_TRUE(ui->bind(score, EGuiBind::kText, "player", "score"));
    ASSERT_TRUE(ui->bind(slider, EGuiBind::kValue, "settings", "volume"));
    ui->setValue("player", "name", GuiValue_t{std::string{"Ada"}});
    ui->setValue("player", "score", GuiValue_t{int64_t{42}});
    ui->setValue("settings", "volume", GuiValue_t{0.25f});
    frame();
    EXPECT_EQ(ui->text(name), "Player: Ada");
    EXPECT_EQ(ui->text(score), "42");
    EXPECT_FLOAT_EQ(ui->value(slider), 0.25f);
    EXPECT_EQ(ui->stats().bindingsApplied, 3u);

    ui->setValue("player", "score", GuiValue_t{int64_t{43}});
    frame();
    EXPECT_EQ(ui->stats().bindingsApplied, 1u);  // only the widget bound to the changed value
    EXPECT_EQ(ui->text(score), "43");
    ui->setValue("player", "score", GuiValue_t{int64_t{43}});  // the same value: nothing to do
    frame();
    EXPECT_EQ(ui->stats().bindingsApplied, 0u);

    // Two-way: the player moves the slider, the model follows (and is not written back to the slider).
    ui->setFocus(slider);
    key(EGuiKey::kEnd);
    frame();
    const std::optional<GuiValue_t> volume = ui->modelValue("settings", "volume");
    ASSERT_TRUE(volume.has_value());
    ASSERT_TRUE(std::holds_alternative<float>(*volume));
    EXPECT_FLOAT_EQ(std::get<float>(*volume), 1.0f);
    EXPECT_EQ(ui->stats().bindingsApplied, 0u);

    ui->unbind(score, EGuiBind::kText);
    ui->setValue("player", "score", GuiValue_t{int64_t{44}});
    frame();
    EXPECT_EQ(ui->text(score), "43");
}

TEST_F(Gui, AReusedSlotInheritsNoAnimationsOrBindings) {
    const std::array keys{GuiKeyframe_t{.time = 0.0f, .style = {.opacity = 1.0f}},
                          GuiKeyframe_t{.time = 1.0f, .style = {.opacity = 0.0f}}};
    ui->defineAnimation("fade", keys);
    const std::array transitions{GuiTransition_t{.property = EGuiProperty::kBackground, .duration = 1.0f}};
    const WidgetId_t old = make(EWidget::kLabel, root, {.background = zigzag::gui::rgba(0, 0, 0), .transitions = transitions});
    ASSERT_TRUE(ui->bind(old, EGuiBind::kText, "player", "name"));
    ui->setValue("player", "name", GuiValue_t{std::string{"Ada"}});
    frame();
    ASSERT_TRUE(ui->playAnimation(old, "fade", {.duration = 1.0f}));
    ui->setStyle(old, {.background = zigzag::gui::rgba(200, 0, 0)});
    frame(0.1f);
    ASSERT_EQ(ui->stats().animations, 2u);  // the transition and the keyframes

    ui->destroy(old);
    const WidgetId_t fresh = ui->create(EWidget::kLabel, root);
    ASSERT_EQ(fresh.index, old.index);  // the same slot
    ui->setValue("player", "name", GuiValue_t{std::string{"Bob"}});
    events();
    frame(2.0f);
    EXPECT_EQ(ui->stats().animations, 0u);
    EXPECT_EQ(ui->stats().bindingsApplied, 0u);
    EXPECT_FALSE(ui->animating(fresh));
    EXPECT_TRUE(ui->text(fresh).empty());
    EXPECT_FALSE(ui->resolvedStyle(fresh).opacity.has_value());
    EXPECT_TRUE(eventsOf(EGuiEvent::kAnimationEnd).empty());
}

TEST_F(Gui, ListRowsFollowAnArrayModel) {
    const WidgetId_t list = make(EWidget::kList, root, {.width = dp(200), .height = dp(100)});
    ui->setListRows(list, 0, 20.0f);
    ASSERT_TRUE(ui->bind(list, EGuiBind::kRows, "scores", ""));
    const std::array<std::string, 3> names{"ann", "bob", "cem"};
    ui->setRowCount("scores", 3);
    for (int64_t i = 0; i < 3; ++i) {
        ui->setRowValue("scores", i, "name", GuiValue_t{names[static_cast<std::size_t>(i)]});
    }
    frame();
    std::map<int64_t, WidgetId_t> rows;
    for (const GuiEvent_t& e : eventsOf(EGuiEvent::kRowBind)) {
        if (e.created) {
            const WidgetId_t cell = ui->create(EWidget::kLabel, e.target);
            ui->setName(cell, "cell");
            ASSERT_TRUE(ui->bind(cell, EGuiBind::kText, "scores", "name"));
        }
        rows[e.index] = e.target;
    }
    ASSERT_EQ(rows.size(), 3u);
    frame();
    EXPECT_EQ(ui->stats().bindingsApplied, 3u);
    for (const auto& [index, row] : rows) {
        EXPECT_EQ(ui->text(ui->find("cell", row)), names[static_cast<std::size_t>(index)]);
    }
    ui->setRowValue("scores", 1, "name", GuiValue_t{std::string{"zed"}});
    frame();
    EXPECT_EQ(ui->stats().bindingsApplied, 1u);
    EXPECT_EQ(ui->text(ui->find("cell", rows[1])), "zed");
    EXPECT_EQ(std::get<std::string>(*ui->rowValue("scores", 1, "name")), "zed");
}

TEST_F(Gui, ThemesSwitchAtRunTime) {
    ui->defineThemeColor("dark", "panel", packColor(10, 10, 10));
    ui->defineThemeColor("light", "panel", packColor(240, 240, 240));
    ui->defineThemeSize("light", "edge", 30.0f);
    ui->defineThemeSize("dark", "edge", 20.0f);
    const WidgetId_t w = make(EWidget::kPanel, root,
                              {.width = zigzag::gui::sizeVar("edge"), .height = dp(10), .background = zigzag::gui::colorVar("panel")});
    ASSERT_TRUE(ui->setTheme("dark"));
    frame();
    EXPECT_EQ(ui->resolvedStyle(w).background->rgba, packColor(10, 10, 10));
    EXPECT_FLOAT_EQ(ui->layoutOf(w).width, 20.0f);
    ASSERT_TRUE(ui->setTheme("light"));
    frame();
    EXPECT_EQ(ui->resolvedStyle(w).background->rgba, packColor(240, 240, 240));
    EXPECT_FLOAT_EQ(ui->layoutOf(w).width, 30.0f);
    EXPECT_EQ(ui->theme(), "light");
    EXPECT_FALSE(ui->setTheme("missing"));
    EXPECT_EQ(ui->theme(), "light");
}

std::string translateKey(std::string_view key, void* user) {
    return *static_cast<const std::string*>(user) + ":" + std::string{key};
}

TEST_F(Gui, TextKeysGoThroughTheTranslateCallback) {
    std::string language = "en";
    ui->setTranslate(&translateKey, &language);
    const WidgetId_t label = make(EWidget::kLabel, root);
    const WidgetId_t literal = make(EWidget::kLabel, root);
    const WidgetId_t input = make(EWidget::kTextInput, root, {.width = dp(100)});
    ui->setText(label, "#menu.play");
    ui->setText(literal, "##1 in the world");
    ui->setText(input, "#typed");
    EXPECT_EQ(ui->text(label), "en:menu.play");
    EXPECT_EQ(ui->text(literal), "#1 in the world");
    EXPECT_EQ(ui->text(input), "#typed");  // what the player types is never a key

    language = "tr";
    ui->retranslate();
    EXPECT_EQ(ui->text(label), "tr:menu.play");
    EXPECT_EQ(ui->text(literal), "#1 in the world");
    ui->setText(label, "plain");
    ui->retranslate();
    EXPECT_EQ(ui->text(label), "plain");
}

// ---------------------------------------------------------------------------
// Navigation
// ---------------------------------------------------------------------------
TEST_F(Gui, DirectionalNavigationInAGrid) {
    const WidgetId_t grid = make(EWidget::kPanel, root,
                                 {.width = dp(300), .flexDirection = EGuiFlexDirection::kRow, .flexWrap = EGuiWrap::kWrap});
    std::vector<WidgetId_t> b;
    for (int i = 0; i < 9; ++i) {
        b.push_back(make(EWidget::kButton, grid, {.width = dp(100), .height = dp(40)}));
    }
    frame();
    ui->setFocus(b[0]);
    ui->navigate(EGuiNav::kRight);
    EXPECT_EQ(ui->focused(), b[1]);
    ui->navigate(EGuiNav::kDown);
    EXPECT_EQ(ui->focused(), b[4]);
    ui->navigate(EGuiNav::kLeft);
    EXPECT_EQ(ui->focused(), b[3]);
    ui->navigate(EGuiNav::kLeft);
    EXPECT_EQ(ui->focused(), b[3]);  // nothing there, no wrap
    ui->setNavWrap(grid, true);
    ui->navigate(EGuiNav::kLeft);
    EXPECT_EQ(ui->focused(), b[5]);
    ui->navigate(EGuiNav::kUp);
    EXPECT_EQ(ui->focused(), b[2]);

    ui->setNeighbor(b[0], EGuiNav::kDown, b[8]);
    ui->setFocus(b[0]);
    ui->navigate(EGuiNav::kDown);
    EXPECT_EQ(ui->focused(), b[8]);

    events();
    ui->navigate(EGuiNav::kActivate);
    const std::vector<GuiEvent_t> clicks = eventsOf(EGuiEvent::kClick);
    ASSERT_EQ(clicks.size(), 1u);
    EXPECT_EQ(clicks[0].widget, b[8]);
    ui->navigate(EGuiNav::kCancel);
    const std::vector<GuiEvent_t> cancels = eventsOf(EGuiEvent::kCancel);
    ASSERT_EQ(cancels.size(), 1u);
    EXPECT_EQ(cancels[0].widget, b[8]);

    // Arrow keys the focused widget does not use navigate too.
    key(EGuiKey::kLeft);
    EXPECT_EQ(ui->focused(), b[7]);
}

TEST_F(Gui, NavigationStaysInsideAnOpenModal) {
    const WidgetId_t outside = make(EWidget::kButton, root, {.width = dp(100), .height = dp(40)});
    const WidgetId_t modal = ui->create(EWidget::kModal, root);
    const WidgetId_t a = make(EWidget::kButton, modal, {.width = dp(100), .height = dp(40)});
    const WidgetId_t c = make(EWidget::kButton, modal, {.width = dp(100), .height = dp(40)});
    frame();
    ui->setFocus(a);
    ui->navigate(EGuiNav::kDown);
    EXPECT_EQ(ui->focused(), c);
    ui->navigate(EGuiNav::kDown);
    EXPECT_EQ(ui->focused(), c);
    ui->navigate(EGuiNav::kUp);
    ui->navigate(EGuiNav::kUp);
    EXPECT_EQ(ui->focused(), a);
    EXPECT_NE(ui->focused(), outside);
}

TEST_F(Gui, ScrollViewFollowsTheFocus) {
    const WidgetId_t view = make(EWidget::kScrollView, root, {.width = dp(200), .height = dp(100)});
    std::vector<WidgetId_t> b;
    for (int i = 0; i < 5; ++i) {
        b.push_back(make(EWidget::kButton, view, {.height = dp(40), .flexShrink = 0.0f}));
    }
    frame();
    ui->setFocus(b[0]);
    ui->navigate(EGuiNav::kDown);
    ui->navigate(EGuiNav::kDown);
    frame();
    ui->navigate(EGuiNav::kDown);
    EXPECT_EQ(ui->focused(), b[3]);
    EXPECT_FLOAT_EQ(ui->scroll(view).y, 60.0f);  // its bottom (160) at the view's bottom (100)
}

// ---------------------------------------------------------------------------
// Drag and drop
// ---------------------------------------------------------------------------
TEST_F(Gui, DragAndDropCarriesTypeAndPayload) {
    const WidgetId_t source = make(EWidget::kPanel, root, {.height = dp(50)});
    make(EWidget::kPanel, root, {.height = dp(50)});
    const WidgetId_t target = make(EWidget::kPanel, root, {.height = dp(50)});
    const WidgetId_t visual = make(EWidget::kPanel, root, {.width = dp(10), .height = dp(10), .position = EGuiPosition::kAbsolute});
    ui->setDragSource(source, "item", 7);
    const std::array<std::string_view, 1> types{"item"};
    ui->setDropTypes(target, types);
    ui->setDragVisual(visual);
    ui->setHitTestable(source, true);
    ui->setHitTestable(target, true);
    frame();
    events();

    ui->pointerMove({50.0f, 25.0f});
    ui->pointerButton(EGuiPointerButton::kLeft, true);
    ui->pointerMove({52.0f, 27.0f});
    EXPECT_FALSE(ui->dragging());  // not far enough yet
    ui->pointerMove({50.0f, 125.0f});
    EXPECT_TRUE(ui->dragging());
    frame();
    EXPECT_TRUE(ui->visible(visual));
    ui->pointerButton(EGuiPointerButton::kLeft, false);
    EXPECT_FALSE(ui->dragging());

    const std::vector<GuiEvent_t> all = events();
    auto only = [&all](EGuiEvent type) {
        std::vector<GuiEvent_t> out;
        std::ranges::copy_if(all, std::back_inserter(out), [type](const GuiEvent_t& e) { return e.type == type; });
        return out;
    };
    ASSERT_EQ(only(EGuiEvent::kDragStart).size(), 1u);
    EXPECT_EQ(only(EGuiEvent::kDragStart)[0].widget, source);
    EXPECT_EQ(only(EGuiEvent::kDragStart)[0].payload, 7u);
    ASSERT_EQ(only(EGuiEvent::kDragEnter).size(), 1u);
    EXPECT_EQ(only(EGuiEvent::kDragEnter)[0].widget, target);
    const std::vector<GuiEvent_t> drops = only(EGuiEvent::kDrop);
    ASSERT_EQ(drops.size(), 1u);
    EXPECT_EQ(drops[0].widget, target);
    EXPECT_EQ(drops[0].target, source);
    EXPECT_EQ(drops[0].text, "item");
    EXPECT_EQ(drops[0].payload, 7u);
    EXPECT_TRUE(only(EGuiEvent::kDragCancel).empty());
    frame();
    EXPECT_FALSE(ui->visible(visual));

    // Escape cancels: the target is left, the source hears the cancel, nothing is dropped.
    ui->pointerMove({50.0f, 25.0f});
    ui->pointerButton(EGuiPointerButton::kLeft, true);
    ui->pointerMove({50.0f, 125.0f});
    ASSERT_TRUE(ui->dragging());
    events();
    key(EGuiKey::kEscape);
    EXPECT_FALSE(ui->dragging());
    ui->pointerButton(EGuiPointerButton::kLeft, false);
    const std::vector<GuiEvent_t> after = events();
    EXPECT_EQ(std::ranges::count_if(after, [](const GuiEvent_t& e) { return e.type == EGuiEvent::kDragLeave; }), 1);
    EXPECT_EQ(std::ranges::count_if(after, [](const GuiEvent_t& e) { return e.type == EGuiEvent::kDragCancel; }), 1);
    EXPECT_EQ(std::ranges::count_if(after, [](const GuiEvent_t& e) { return e.type == EGuiEvent::kDrop; }), 0);
}

// ---------------------------------------------------------------------------
// World-space roots and the inspector
// ---------------------------------------------------------------------------
TEST_F(Gui, TransformedAndHostDrawnRoots) {
    const WidgetId_t tilted = ui->createRoot(GuiRootDesc_t{.name = "tilted", .size = {200.0f, 100.0f}, .priority = 5});
    const WidgetId_t button = make(EWidget::kButton, tilted, {.width = dp(100), .height = dp(50)});
    glm::mat3x2 m(1.0f);
    m[0] = {2.0f, 0.0f};
    m[1] = {0.0f, 2.0f};
    m[2] = {300.0f, 300.0f};
    ui->setRootTransform(tilted, m);
    frame();
    EXPECT_EQ(ui->hitTest({310.0f, 310.0f}), button);
    EXPECT_EQ(ui->hitTest({490.0f, 390.0f}), button);
    EXPECT_NE(ui->hitTest({510.0f, 310.0f}), button);
    EXPECT_NE(ui->hitTest({50.0f, 50.0f}), button);

    const WidgetId_t panel3d = ui->createRoot(GuiRootDesc_t{.name = "panel3d", .size = {200.0f, 100.0f}, .drawnByHost = true});
    const WidgetId_t inWorld = make(EWidget::kButton, panel3d, {.width = dp(100), .height = dp(50)});
    frame();
    const std::size_t drawn = draw2d.lists.size();
    EXPECT_NE(ui->hitTest({10.0f, 10.0f}), inWorld);  // screen points never reach a host-drawn root
    ui->pointerMoveInRoot(panel3d, {10.0f, 10.0f});
    EXPECT_EQ(ui->hovered(), inWorld);
    events();
    ui->pointerButton(EGuiPointerButton::kLeft, true);
    ui->pointerButton(EGuiPointerButton::kLeft, false);
    EXPECT_EQ(eventsOf(EGuiEvent::kClick).size(), 1u);
    ui->drawRoot(panel3d);
    EXPECT_EQ(draw2d.lists.size(), drawn + 1);
}

TEST_F(Gui, InspectorDescribesAndFindsAnyWidget) {
    const WidgetId_t panel = make(EWidget::kPanel, root, {.width = dp(50), .height = dp(40), .background = zigzag::gui::rgba(255, 0, 0)});
    ui->setName(panel, "box");
    ui->setHitTestable(panel, false);
    frame();
    EXPECT_FALSE(ui->hitTest({10.0f, 10.0f}).valid());  // passes the pointer through
    EXPECT_EQ(ui->widgetAt({10.0f, 10.0f}), panel);
    const std::string text = ui->describe(panel);
    EXPECT_NE(text.find("type: panel"), std::string::npos) << text;
    EXPECT_NE(text.find("name: box"), std::string::npos) << text;
    EXPECT_NE(text.find("width: 50"), std::string::npos) << text;
    EXPECT_NE(text.find("background: #ff0000ff"), std::string::npos) << text;
    EXPECT_TRUE(ui->describe(WidgetId_t{}).empty());
}

// ---------------------------------------------------------------------------
// Screen files, style sheets, hot reload
// ---------------------------------------------------------------------------
// Runs jobs, file watches and update() until the load of `request` is done (loaded or failed).
std::optional<GuiEvent_t> waitForScreen(IGui* ui, uint32_t request, std::chrono::milliseconds timeout = std::chrono::seconds(10)) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        e2e::files()->pump();
        e2e::threads()->pumpMain();
        ui->update(0.016f);
        while (std::optional<GuiEvent_t> e = ui->nextEvent()) {
            if ((e->type == EGuiEvent::kScreenLoaded || e->type == EGuiEvent::kScreenFailed) && e->index == request) {
                return e;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return std::nullopt;
}

TEST_F(Gui, ScreenFileBuildsATreeWithItsStyleSheet) {
    std::string language = "en";
    ui->setTranslate(&translateKey, &language);
    const uint32_t request = ui->loadScreen("gui/test_screen.json", root);
    ASSERT_NE(request, 0u);
    const std::optional<GuiEvent_t> done = waitForScreen(ui, request);
    ASSERT_TRUE(done.has_value());
    ASSERT_EQ(done->type, EGuiEvent::kScreenLoaded) << done->text;
    EXPECT_TRUE(done->created);
    const WidgetId_t menu = ui->find("menu");
    ASSERT_TRUE(menu.valid());
    EXPECT_EQ(done->widget, menu);
    EXPECT_EQ(ui->screenWidget(request), menu);
    frame();
    EXPECT_FLOAT_EQ(ui->layoutOf(menu).width, 300.0f);
    EXPECT_EQ(ui->resolvedStyle(menu).background->rgba, packColor(20, 20, 30));
    EXPECT_EQ(ui->text(ui->find("title")), "en:menu.title");
    EXPECT_FLOAT_EQ(ui->layoutOf(ui->find("play")).height, 40.0f);
    EXPECT_EQ(ui->selected(ui->find("quality")), 1);

    ui->setValue("player", "name", GuiValue_t{std::string{"Ada"}});
    ui->setValue("settings", "volume", GuiValue_t{0.5f});
    ui->setRowCount("scores", 2);
    ui->setRowValue("scores", 0, "name", GuiValue_t{std::string{"ann"}});
    ui->setRowValue("scores", 1, "name", GuiValue_t{std::string{"bob"}});
    frame();
    frame();
    EXPECT_EQ(ui->text(ui->find("player")), "Player: Ada");
    EXPECT_FLOAT_EQ(ui->value(ui->find("volume")), 0.5f);
    EXPECT_EQ(ui->text(ui->find("scoreName", ui->find("scores"))), "ann");

    ASSERT_TRUE(ui->setTheme("light"));
    frame();
    EXPECT_EQ(ui->resolvedStyle(menu).background->rgba, packColor(240, 240, 240));

    ui->setFocus(ui->find("play"));
    ui->navigate(EGuiNav::kDown);
    EXPECT_EQ(ui->focused(), ui->find("volume"));  // the explicit neighbour from the file

    ui->unloadScreen(request);
    EXPECT_FALSE(ui->alive(menu));
    EXPECT_FALSE(ui->screenWidget(request).valid());
}

TEST_F(Gui, ShutdownDropsALoadThatIsStillPending) {
    const uint32_t dropped = ui->loadScreen("gui/test_screen.json", root);
    ASSERT_NE(dropped, 0u);
    ui->shutdown();  // the job runs on; its result arrives after the next initialize
    ASSERT_TRUE(ui->initialize(GuiDesc_t{.draw2d = &draw2d, .text = text, .defaultFamily = family})) << ui->lastError();
    root = ui->createRoot(GuiRootDesc_t{.name = "screen", .size = {800.0f, 600.0f}});
    EXPECT_FALSE(waitForScreen(ui, dropped, std::chrono::milliseconds(300)).has_value());
    EXPECT_EQ(ui->childCount(root), 0u);

    const uint32_t request = ui->loadScreen("gui/test_screen.json", root);
    ASSERT_NE(request, 0u);
    const std::optional<GuiEvent_t> done = waitForScreen(ui, request);
    ASSERT_TRUE(done.has_value());
    EXPECT_EQ(done->type, EGuiEvent::kScreenLoaded) << done->text;
    EXPECT_EQ(ui->childCount(root), 1u);
}

TEST_F(Gui, BrokenScreenFilesReportWhereAndBuildNothing) {
    const uint32_t broken = ui->loadScreen("gui/test_broken.json", root);
    std::optional<GuiEvent_t> done = waitForScreen(ui, broken);
    ASSERT_TRUE(done.has_value());
    EXPECT_EQ(done->type, EGuiEvent::kScreenFailed);
    EXPECT_NE(done->text.find("gui/test_broken.json"), std::string::npos) << done->text;
    EXPECT_NE(done->text.find("/root/children/0/colour"), std::string::npos) << done->text;
    EXPECT_NE(done->text.find("unknown key"), std::string::npos) << done->text;
    EXPECT_FALSE(ui->find("broken").valid());
    EXPECT_EQ(ui->childCount(root), 0u);

    const uint32_t syntax = ui->loadScreen("gui/test_syntax.json", root);
    done = waitForScreen(ui, syntax);
    ASSERT_TRUE(done.has_value());
    EXPECT_EQ(done->type, EGuiEvent::kScreenFailed);
    EXPECT_NE(done->text.find("line"), std::string::npos) << done->text;

    const uint32_t missing = ui->loadScreen("gui/no_such_screen.json", root);
    done = waitForScreen(ui, missing);
    ASSERT_TRUE(done.has_value());
    EXPECT_EQ(done->type, EGuiEvent::kScreenFailed);

    EXPECT_EQ(ui->loadScreen("../outside.json", root), 0u);
    EXPECT_EQ(ui->childCount(root), 0u);
}

void writeText(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

TEST_F(Gui, HotReloadRebuildsAScreenUnderTheSameNames) {
    auto* factory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
    ASSERT_NE(factory, nullptr);
    IVars* vars = factory->createVars();
    ui->shutdown();
    ASSERT_TRUE(ui->initialize(GuiDesc_t{.draw2d = &draw2d, .text = text, .vars = vars, .defaultFamily = family})) << ui->lastError();
    root = ui->createRoot(GuiRootDesc_t{.name = "screen", .size = {800.0f, 600.0f}});
    ASSERT_TRUE(vars->set("gui_hot_reload", true).has_value());
    vars->commit();

    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "zigzag_gui_test";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder / "gui");
    ASSERT_TRUE(e2e::files()->mount(folder, {.priority = 100}));
    struct Unmount_t {
        std::filesystem::path folder;
        ~Unmount_t() {
            std::ignore = e2e::files()->unmount(folder);
            std::filesystem::remove_all(folder);
        }
    } unmount{folder};

    const std::filesystem::path file = folder / "gui" / "test_hot.json";
    writeText(file, R"({"root": {"type": "panel", "name": "hot", "style": {"width": 100, "height": 10}}})");
    const uint32_t request = ui->loadScreen("gui/test_hot.json", root);
    std::optional<GuiEvent_t> done = waitForScreen(ui, request);
    ASSERT_TRUE(done.has_value());
    ASSERT_EQ(done->type, EGuiEvent::kScreenLoaded) << done->text;
    const WidgetId_t first = ui->find("hot");
    ASSERT_TRUE(first.valid());

    // Let the watch take its starting state, then change the file.
    EXPECT_FALSE(waitForScreen(ui, request, std::chrono::milliseconds(1500)).has_value());
    writeText(file, R"({"root": {"type": "panel", "name": "hot", "style": {"width": 200, "height": 10}}})");
    done = waitForScreen(ui, request);
    ASSERT_TRUE(done.has_value());
    ASSERT_EQ(done->type, EGuiEvent::kScreenLoaded) << done->text;
    EXPECT_FALSE(done->created);
    const WidgetId_t second = ui->find("hot");
    ASSERT_TRUE(second.valid());
    EXPECT_NE(second, first);  // rebuilt widgets get new ids; names stay
    EXPECT_FALSE(ui->alive(first));
    EXPECT_EQ(ui->screenWidget(request), second);
    frame();
    EXPECT_FLOAT_EQ(ui->layoutOf(second).width, 200.0f);

    // A broken edit keeps what is on screen.
    writeText(file, R"({"root": {"type": "panel", "name": "hot", "style": {"width": "wide"}}})");
    done = waitForScreen(ui, request);
    ASSERT_TRUE(done.has_value());
    EXPECT_EQ(done->type, EGuiEvent::kScreenFailed);
    EXPECT_TRUE(ui->alive(second));
}

}  // namespace
