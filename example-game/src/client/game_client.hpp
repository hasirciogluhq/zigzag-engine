#pragma once

#include "engine/core/anim/skinned_model.hpp"
#include "engine/core/camera.hpp"
#include "engine/interface/i_animation.hpp"
#include "engine/interface/i_assets.hpp"
#include "engine/interface/i_audio.hpp"
#include "engine/interface/i_debug_ui.hpp"
#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_engine.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_gui.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_particles.hpp"
#include "engine/interface/i_physics.hpp"
#include "engine/interface/i_platform.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_renderer.hpp"
#include "engine/interface/i_text.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/i_visibility.hpp"
#include "shared/shared.hpp"

#include <array>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace game {

// What the host hands the client: engine modules, already initialized and wired (host/engine_host.cpp).
struct ClientDesc_t {
    zigzag::IPlatform* platform = nullptr;
    zigzag::IGraphics* graphics = nullptr;
    zigzag::IMaterials* materials = nullptr;
    zigzag::ILighting* lighting = nullptr;
    zigzag::IPostFx* postfx = nullptr;
    zigzag::IVisibilityWorld* visibility = nullptr;
    zigzag::IRenderer* renderer = nullptr;
    zigzag::IDraw2D* draw2d = nullptr;
    zigzag::IGui* gui = nullptr;
    zigzag::IDebugUI* debugui = nullptr;
    zigzag::IAssets* assets = nullptr;
    zigzag::IAnimation* animation = nullptr;
    zigzag::IAudio* audio = nullptr;  // nullptr: no sound device, the game is silent
    zigzag::IParticles* particles = nullptr;
    zigzag::FamilyId_t font = zigzag::kNoFamily;

    zigzag::IEngineFactory* engine = nullptr;
    zigzag::INetwork* network = nullptr;  // not connected yet: sockets, or loopback to a server in this process
    zigzag::IVars* vars = nullptr;        // the client's own set
    zigzag::IReplicationFactory* replication = nullptr;
    zigzag::IPhysicsFactory* physics = nullptr;
    float tickSeconds = 1.0f / 64.0f;
};

// The player's side: input, prediction of the own character, the interpolated world, drawing, HUD and menus.
// It holds no rules of its own except the shared movement it predicts with.
class CGameClient {
public:
    [[nodiscard]] bool start(const ClientDesc_t& desc);
    [[nodiscard]] bool connect(const std::string& host, uint16_t port);
    // One frame, after the host polled the platform and pumped the engine. false: the player wants to leave.
    [[nodiscard]] bool frame(float dt, const zigzag::PlatformEvents_t& events);
    void stop();

private:
    struct SkinnedAsset_t {
        std::shared_ptr<const zigzag::anim::SkinnedModel_t> model;
        zigzag::MeshHandle_t mesh;
        zigzag::MaterialId_t material;
        zigzag::GpuTextureHandle_t texture;
        glm::mat4 local{1.0f};  // fits the model to character height, feet on the origin
        int idleClip = 0;
        int greetClip = 0;
    };

    struct PropVisual_t {
        zigzag::IAnimator* animator = nullptr;
        uint32_t model = 0;
        uint32_t state = ~0u;
        std::vector<glm::mat4> bones;
    };

    struct LevelBox_t {
        glm::mat4 transform{1.0f};
        zigzag::MaterialId_t material;
        zigzag::VisibilityHandle_t visibility = 0;
    };

    // game_client.cpp: session, input, prediction, camera
    void defineVars();
    void handleEvents();
    void handleMove(const MoveMessage_t& message);
    void syncMap();
    void readRecords();
    void updateInput(float dt, const zigzag::PlatformEvents_t& events);
    [[nodiscard]] Input_t sampleInput() const;
    [[nodiscard]] bool keyDown(const char* bind) const;
    [[nodiscard]] bool keyPressed(const char* bind) const;
    void updateCamera(float dt);
    [[nodiscard]] bool drivesPredictedPawn() const;
    [[nodiscard]] std::string status() const;
    std::string forward(const char* command, std::span<const std::string> args);
    static void predictStep(std::span<uint8_t> state, std::span<const uint8_t> input, void* user);
    static bool predictEqual(std::span<const uint8_t> predicted, std::span<const uint8_t> server, void* user);
    static void drawDebugPanel(void* user);

    // scene.cpp: resources and the 3D frame
    void loadScene();
    void loadSkinned(EModel model, const char* path, const char* greetClip);
    void buildLevel();
    void updateEffects(float dt);
    void drawScene(float dt);

    // ui.cpp: HUD, scoreboard, pause menu (gui.dll)
    void buildUi();
    void updateUi(float dt, const zigzag::PlatformEvents_t& events);
    void setPaused(bool paused);

    ClientDesc_t m_desc;
    zigzag::IEngineToClient* m_session = nullptr;
    zigzag::IVars* m_vars = nullptr;
    zigzag::IPrediction* m_prediction = nullptr;
    zigzag::IPhysics* m_physics = nullptr;  // the client's own world: only for predicting its character
    zigzag::CharacterHandle_t m_body = 0;
    MovementSettings_t m_movement;
    std::string m_mapName;
    double m_time = 0.0;
    float m_tick = 1.0f / 64.0f;
    float m_accumulator = 0.0f;
    bool m_quit = false;

    // the world as the server last described it, interpolated by the engine
    std::vector<zigzag::ReplicatedRecord_t> m_records;
    std::map<uint32_t, PawnRecord_t> m_pawns;
    std::map<uint32_t, ProjectileRecord_t> m_projectiles;
    std::map<uint32_t, PropRecord_t> m_props;
    std::map<uint32_t, PlayerRecord_t> m_players;
    PlayerRecord_t m_me;  // our own row; client == 0 until it arrived

    // prediction of our pawn
    uint32_t m_predictedPawn = 0;
    MoveState_t m_previousMove;  // the two newest predicted states: drawn blended, so 64 ticks look smooth at any frame rate
    MoveState_t m_currentMove;
    glm::vec3 m_errorOffset{0.0f};  // what a correction moved us by; fades out instead of snapping
    uint32_t m_corrections = 0;

    // view
    zigzag::CCamera m_camera;
    float m_yaw = 0.0f;
    float m_pitch = 0.0f;
    float m_eyeHeight = kEyeHeight;
    float m_fov = 75.0f;
    uint32_t m_hiddenPawn = 0;  // the pawn the camera is inside: not drawn
    bool m_freeCam = false;
    bool m_inputEnabled = true;
    bool m_paused = false;
    std::deque<std::string> m_feed;  // lines the server printed

    // scene
    zigzag::MeshHandle_t m_boxMesh;
    zigzag::MeshHandle_t m_planeMesh;
    zigzag::MeshHandle_t m_pawnMesh;
    glm::mat4 m_pawnLocal{1.0f};
    zigzag::MaterialId_t m_groundMaterial;
    zigzag::MaterialId_t m_skyMaterial;
    zigzag::MaterialId_t m_playerMaterial;
    zigzag::MaterialId_t m_botMaterial;
    zigzag::MaterialId_t m_projectileMaterial;
    zigzag::MaterialId_t m_particleMaterial;
    std::vector<LevelBox_t> m_level;
    std::array<SkinnedAsset_t, 2> m_skinned;  // by EModel
    std::map<uint32_t, PropVisual_t> m_propVisuals;
    zigzag::LightHandle_t m_sun;
    zigzag::PostStackId_t m_postStack;
    std::vector<zigzag::DrawItem_t> m_items;
    std::vector<zigzag::LightSource_t> m_lights;

    // ui
    zigzag::gui::InputState_t m_guiInput;
    zigzag::WidgetId_t m_hudRoot;
    zigzag::WidgetId_t m_healthLabel;
    zigzag::WidgetId_t m_healthBar;
    zigzag::WidgetId_t m_statusLabel;
    zigzag::WidgetId_t m_feedLabel;
    zigzag::WidgetId_t m_crosshair;
    zigzag::WidgetId_t m_scoreRoot;
    std::vector<zigzag::WidgetId_t> m_scoreRows;
    zigzag::WidgetId_t m_pauseRoot;
};

}  // namespace game
