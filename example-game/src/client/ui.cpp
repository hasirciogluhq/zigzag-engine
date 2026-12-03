#include "client/game_client.hpp"

#include <algorithm>
#include <format>

// What the player sees on top of the world, built once with gui.dll (retained: widgets are changed, not rebuilt):
// the HUD, the scoreboard and the pause menu. The developer UI (console, variables) is debugui.dll's.
namespace game {
namespace {

namespace gui = zigzag::gui;
using zigzag::EWidget;
using zigzag::GuiEdges_t;

constexpr glm::vec2 kDesignSize{1280.0f, 720.0f};
constexpr std::size_t kScoreRows = 16;

}  // namespace

void CGameClient::buildUi() {
    zigzag::IGui& ui = *m_desc.gui;
    const glm::vec2 size{m_desc.platform->drawableSize()};

    ui.defineClass("fill", {.position = zigzag::EGuiPosition::kAbsolute, .inset = gui::edges(gui::dp(0.0f))});
    ui.defineClass("hud-text", {.fontSize = gui::dp(20.0f), .textColor = gui::rgba(255, 255, 255, 235)});
    ui.defineClass("panel", {.padding = gui::edges(gui::dp(20.0f)), .gap = gui::dp(8.0f), .background = gui::rgba(18, 20, 26, 225),
                             .cornerRadius = gui::dp(8.0f)});
    ui.defineClass("button", {.width = gui::dp(240.0f), .padding = gui::edges(gui::dp(10.0f)), .background = gui::rgba(50, 56, 70),
                              .cornerRadius = gui::dp(6.0f), .fontSize = gui::dp(20.0f), .textColor = gui::rgba(255, 255, 255),
                              .textAlign = zigzag::EGuiTextAlign::kCenter});
    ui.defineClass("button", {.background = gui::rgba(70, 120, 210)}, zigzag::EGuiState::kHover);

    // --- HUD: crosshair, health, a status line, what the server printed ---
    m_hudRoot = ui.createRoot({.name = "hud", .size = size, .designSize = kDesignSize, .priority = 0});
    const zigzag::WidgetId_t center = ui.create(EWidget::kPanel, m_hudRoot);
    ui.addClass(center, "fill");
    ui.setStyle(center, {.justify = zigzag::EGuiJustify::kCenter, .alignItems = zigzag::EGuiAlign::kCenter});
    m_crosshair = ui.create(EWidget::kPanel, center);
    ui.setStyle(m_crosshair, {.width = gui::dp(6.0f), .height = gui::dp(6.0f), .background = gui::rgba(255, 255, 255, 220),
                              .cornerRadius = gui::dp(3.0f)});

    const zigzag::WidgetId_t health = ui.create(EWidget::kPanel, m_hudRoot);
    ui.setStyle(health, {.width = gui::dp(220.0f), .gap = gui::dp(6.0f), .position = zigzag::EGuiPosition::kAbsolute,
                         .inset = GuiEdges_t{gui::dp(24.0f), {}, {}, gui::dp(24.0f)}});
    m_healthLabel = ui.create(EWidget::kLabel, health);
    ui.addClass(m_healthLabel, "hud-text");
    m_healthBar = ui.create(EWidget::kProgressBar, health);
    ui.setStyle(m_healthBar, {.height = gui::dp(10.0f), .background = gui::rgba(0, 0, 0, 140), .cornerRadius = gui::dp(5.0f),
                              .textColor = gui::rgba(90, 210, 110)});
    ui.setRange(m_healthBar, 0.0f, static_cast<float>(kMaxHealth));

    m_statusLabel = ui.create(EWidget::kLabel, m_hudRoot);
    ui.addClass(m_statusLabel, "hud-text");
    ui.setStyle(m_statusLabel, {.position = zigzag::EGuiPosition::kAbsolute,
                                .inset = GuiEdges_t{gui::dp(0.0f), gui::dp(90.0f), gui::dp(0.0f), {}},
                                .textAlign = zigzag::EGuiTextAlign::kCenter});
    m_feedLabel = ui.create(EWidget::kLabel, m_hudRoot);
    ui.setStyle(m_feedLabel, {.position = zigzag::EGuiPosition::kAbsolute, .inset = GuiEdges_t{gui::dp(24.0f), gui::dp(24.0f), {}, {}},
                              .fontSize = gui::dp(16.0f), .textColor = gui::rgba(255, 255, 255, 200)});
    for (const zigzag::WidgetId_t widget : {center, m_crosshair, health, m_healthLabel, m_healthBar, m_statusLabel, m_feedLabel}) {
        ui.setHitTestable(widget, false);  // the HUD never takes the pointer
    }

    // --- scoreboard: shown while its key is held ---
    m_scoreRoot = ui.createRoot({.name = "scoreboard", .size = size, .designSize = kDesignSize, .priority = 1, .visible = false});
    const zigzag::WidgetId_t scoreFill = ui.create(EWidget::kPanel, m_scoreRoot);
    ui.addClass(scoreFill, "fill");
    ui.setStyle(scoreFill, {.justify = zigzag::EGuiJustify::kCenter, .alignItems = zigzag::EGuiAlign::kCenter});
    const zigzag::WidgetId_t board = ui.create(EWidget::kPanel, scoreFill);
    ui.addClass(board, "panel");
    ui.setStyle(board, {.width = gui::dp(520.0f)});
    const zigzag::WidgetId_t title = ui.create(EWidget::kLabel, board);
    ui.addClass(title, "hud-text");
    ui.setText(title, "Player                       Kills   Deaths");
    for (std::size_t i = 0; i < kScoreRows; ++i) {
        const zigzag::WidgetId_t row = ui.create(EWidget::kPanel, board);
        ui.setStyle(row, {.flexDirection = zigzag::EGuiFlexDirection::kRow});
        const zigzag::WidgetId_t name = ui.create(EWidget::kLabel, row);
        ui.setStyle(name, {.width = gui::dp(320.0f), .fontSize = gui::dp(18.0f)});
        const zigzag::WidgetId_t kills = ui.create(EWidget::kLabel, row);
        ui.setStyle(kills, {.width = gui::dp(80.0f), .fontSize = gui::dp(18.0f)});
        const zigzag::WidgetId_t deaths = ui.create(EWidget::kLabel, row);
        ui.setStyle(deaths, {.width = gui::dp(80.0f), .fontSize = gui::dp(18.0f)});
        m_scoreRows.push_back(row);
    }

    // --- pause menu: the only screen that takes the pointer ---
    m_pauseRoot = ui.createRoot({.name = "pause", .size = size, .designSize = kDesignSize, .priority = 10, .visible = false});
    const zigzag::WidgetId_t dim = ui.create(EWidget::kPanel, m_pauseRoot);
    ui.addClass(dim, "fill");
    ui.setStyle(dim, {.justify = zigzag::EGuiJustify::kCenter, .alignItems = zigzag::EGuiAlign::kCenter, .background = gui::rgba(0, 0, 0, 150)});
    const zigzag::WidgetId_t menu = ui.create(EWidget::kPanel, dim);
    ui.addClass(menu, "panel");
    const zigzag::WidgetId_t heading = ui.create(EWidget::kLabel, menu);
    ui.addClass(heading, "hud-text");
    ui.setText(heading, "Paused");
    for (const auto& [name, text] : {std::pair{"resume", "Resume"}, std::pair{"spectate", "Spectate"}, std::pair{"release", "Back to my character"},
                                     std::pair{"quit", "Quit"}}) {
        const zigzag::WidgetId_t button = ui.create(EWidget::kButton, menu);
        ui.addClass(button, "button");
        ui.setName(button, name);
        ui.setText(button, text);
    }
}

void CGameClient::setPaused(bool paused) {
    m_paused = paused;
    m_desc.gui->setRootVisible(m_pauseRoot, paused);
}

void CGameClient::updateUi(float dt, const zigzag::PlatformEvents_t& events) {
    zigzag::IGui& ui = *m_desc.gui;
    zigzag::IPlatform& platform = *m_desc.platform;
    zigzag::IDebugUI& debugui = *m_desc.debugui;

    if (events.resized) {
        const glm::vec2 size{platform.drawableSize()};
        for (const zigzag::WidgetId_t root : {m_hudRoot, m_scoreRoot, m_pauseRoot}) {
            ui.setRootSize(root, size);
        }
    }
    if (keyPressed("bind_console")) {
        debugui.setVisible(!debugui.visible());
    }
    if (platform.keyPressedByName("Escape")) {
        if (debugui.visible()) {
            debugui.setVisible(false);
        } else {
            setPaused(!m_paused);
        }
    }
    // The game has the mouse (locked, relative) unless a menu or the developer UI is open.
    const bool inputEnabled = !m_paused && !debugui.visible();
    if (inputEnabled != m_inputEnabled) {
        m_inputEnabled = inputEnabled;
        platform.setRelativeMouse(inputEnabled);
    }
    if (m_paused && !debugui.wantsMouse()) {
        gui::feedInput(ui, platform, events, m_guiInput);
    }

    // HUD
    const auto pawn = m_pawns.find(m_me.pawn);
    const int health = pawn != m_pawns.end() ? pawn->second.health : 0;
    ui.setVisible(m_crosshair, m_me.pawn != 0 && !m_freeCam);
    ui.setText(m_healthLabel, pawn != m_pawns.end() ? std::format("HP {}", health) : std::string{});
    ui.setVisible(m_healthBar, pawn != m_pawns.end());
    ui.setValue(m_healthBar, static_cast<float>(health));
    ui.setText(m_statusLabel, status());
    std::string feed;
    for (const std::string& line : m_feed) {
        feed += line + '\n';
    }
    ui.setText(m_feedLabel, feed);

    // Scoreboard: the replicated player records, best first.
    const bool showScores = m_inputEnabled && keyDown("bind_scoreboard");
    ui.setRootVisible(m_scoreRoot, showScores);
    if (showScores) {
        std::vector<PlayerRecord_t> players;
        for (const auto& [entity, player] : m_players) {
            players.push_back(player);
        }
        std::ranges::sort(players, [](const PlayerRecord_t& a, const PlayerRecord_t& b) { return a.kills > b.kills; });
        for (std::size_t i = 0; i < m_scoreRows.size(); ++i) {
            const bool used = i < players.size();
            ui.setVisible(m_scoreRows[i], used);
            if (used) {
                const bool me = players[i].client != 0 && players[i].client == m_me.client;
                ui.setText(ui.child(m_scoreRows[i], 0), std::format("{}{}", players[i].name, me ? "  (you)" : ""));
                ui.setText(ui.child(m_scoreRows[i], 1), std::to_string(players[i].kills));
                ui.setText(ui.child(m_scoreRows[i], 2), std::to_string(players[i].deaths));
            }
        }
    }

    ui.update(dt);
    while (const auto event = ui.nextEvent()) {
        if (event->type != zigzag::EGuiEvent::kClick) {
            continue;
        }
        if (event->name == "quit") {
            m_quit = true;
        } else if (event->name == "spectate" || event->name == "release") {
            m_session->serverCommand(event->name);
        }
        setPaused(false);
    }
}

}  // namespace game
