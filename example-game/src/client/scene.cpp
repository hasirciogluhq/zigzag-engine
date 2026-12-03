#include "client/game_client.hpp"

#include "engine/core/primitives.hpp"
#include "engine/interface/i_log.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <glm/gtc/matrix_transform.hpp>

// Resources and the 3D frame. Every draw is a DrawItem_t handed to render.dll; the look comes from materials.dll,
// the light from lighting.dll, the finished image from postfx.dll.
namespace game {
namespace {

constexpr float kCharacterHeight = 1.8f;

struct Extent_t {
    glm::vec3 low{std::numeric_limits<float>::max()};
    glm::vec3 high{std::numeric_limits<float>::lowest()};
    void add(const glm::vec3& point) {
        low = glm::min(low, point);
        high = glm::max(high, point);
    }
    // Scales to the given height and puts the middle of the base on the origin.
    [[nodiscard]] glm::mat4 fitToHeight(float height) const {
        const float scale = height / std::max(high.y - low.y, 0.001f);
        const glm::vec3 base{(low.x + high.x) * 0.5f, low.y, (low.z + high.z) * 0.5f};
        return glm::scale(glm::mat4{1.0f}, glm::vec3{scale}) * glm::translate(glm::mat4{1.0f}, -base);
    }
};

// Feet position + yaw (0 looks toward -Z) -> model matrix.
glm::mat4 placed(const glm::vec3& position, float yaw, const glm::mat4& local) {
    return glm::rotate(glm::translate(glm::mat4{1.0f}, position), -yaw, glm::vec3{0.0f, 1.0f, 0.0f}) * local;
}

}  // namespace

void CGameClient::loadScene() {
    zigzag::IRenderer& renderer = *m_desc.renderer;
    zigzag::IMaterials& materials = *m_desc.materials;

    const zigzag::MeshData_t box = zigzag::makeBoxMesh("box");
    m_boxMesh = renderer.createMesh(zigzag::makeMeshDesc<zigzag::Vertex_t, uint32_t>("box", box.vertices, box.indices));
    const zigzag::MeshData_t plane = zigzag::makePlaneMesh("ground", level::kGroundHalfExtent);
    m_planeMesh = renderer.createMesh(zigzag::makeMeshDesc<zigzag::Vertex_t, uint32_t>("ground", plane.vertices, plane.indices));

    // Characters: a model file fitted to character height; a stretched box when it cannot be read.
    m_pawnMesh = m_boxMesh;
    m_pawnLocal = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, kCharacterHeight * 0.5f, 0.0f}) *
                  glm::scale(glm::mat4{1.0f}, glm::vec3{0.6f, kCharacterHeight, 0.6f});
    if (const auto mesh = m_desc.assets->loadMesh("models/spot.glb")) {
        Extent_t extent;
        for (const zigzag::Vertex_t& vertex : (*mesh)->vertices) {
            extent.add(vertex.position);
        }
        m_pawnMesh = renderer.createMesh(zigzag::makeMeshDesc<zigzag::Vertex_t, uint32_t>("pawn", (*mesh)->vertices, (*mesh)->indices));
        m_pawnLocal = extent.fitToHeight(kCharacterHeight);
    } else {
        ZIGZAG_LOG_WARN("client", "character model: {}", mesh.error());
    }

    const zigzag::MaterialTemplateId_t lit = materials.findTemplate("lit");
    const zigzag::MaterialTemplateId_t rim = materials.findTemplate("rim");
    const zigzag::MaterialTemplateId_t unlit = materials.findTemplate("unlit");
    m_groundMaterial = materials.create(lit);
    materials.setColor(m_groundMaterial, "base_color", {0.42f, 0.45f, 0.42f, 1.0f});
    materials.setFloat(m_groundMaterial, "grid_strength", 1.0f);
    m_skyMaterial = materials.create(materials.findTemplate("sky"));
    m_playerMaterial = materials.create(rim);
    materials.setColor(m_playerMaterial, "base_color", {0.2f, 0.55f, 0.95f, 1.0f});
    m_botMaterial = materials.create(rim);
    materials.setColor(m_botMaterial, "base_color", {0.85f, 0.45f, 0.2f, 1.0f});
    m_projectileMaterial = materials.create(unlit);
    materials.setColor(m_projectileMaterial, "base_color", {1.0f, 0.85f, 0.3f, 1.0f});
    materials.setVec(m_projectileMaterial, "emissive", {6.0f, 4.0f, 1.0f, 0.0f});  // bright enough for bloom
    m_particleMaterial = materials.create(unlit);
    materials.setColor(m_particleMaterial, "base_color", {1.0f, 0.6f, 0.2f, 1.0f});
    materials.setVec(m_particleMaterial, "emissive", {3.0f, 1.5f, 0.4f, 0.0f});

    loadSkinned(EModel::kRobot, "models/robot.glb", "wave");
    loadSkinned(EModel::kDancer, "models/dancer", "");

    m_sun = m_desc.lighting->create({.kind = zigzag::ELightKind::kDirectional,
                                     .direction = {-0.5f, -0.7f, -0.35f},
                                     .color = {1.0f, 0.93f, 0.8f},
                                     .intensity = 3.2f,
                                     .castsShadows = true});
    m_postStack = m_desc.postfx->createStack();
    for (const char* effect : {zigzag::kPostBloom, zigzag::kPostExposure, zigzag::kPostTonemap, zigzag::kPostFxaa, zigzag::kPostVignette}) {
        m_desc.postfx->setEnabled(m_postStack, effect, true);
    }
}

// A skinned model: mesh + skeleton + clips from assets.dll, its texture into a material, and which clip is which state.
void CGameClient::loadSkinned(EModel model, const char* path, const char* greetClip) {
    SkinnedAsset_t& asset = m_skinned[static_cast<std::size_t>(model)];
    const auto loaded = m_desc.assets->loadSkinned(path);
    if (!loaded) {
        ZIGZAG_LOG_WARN("client", "skinned model {}: {}", path, loaded.error());
        return;
    }
    asset.model = *loaded;
    const zigzag::anim::SkinnedModel_t& data = *asset.model;
    if (data.joints.size() > zigzag::kMaxBones || data.clips.empty()) {
        ZIGZAG_LOG_WARN("client", "skinned model {}: {} joints, {} clips: not usable", path, data.joints.size(), data.clips.size());
        asset.model.reset();
        return;
    }
    asset.mesh = m_desc.renderer->createMesh(zigzag::makeMeshDesc<zigzag::anim::SkinnedVertex_t, uint32_t>(
        path, data.vertices, data.indices, zigzag::EVertexLayout::kPosNormalUvSkin));

    // Fit the bind pose to character height.
    std::vector<glm::mat4> skin;
    m_desc.animation->evaluate(data, {}, {}, 0.0f, skin);
    Extent_t extent;
    for (const zigzag::anim::SkinnedVertex_t& vertex : data.vertices) {
        glm::mat4 blended{0.0f};
        for (std::size_t i = 0; i < 4; ++i) {
            blended += skin[vertex.joints[i]] * vertex.weights[static_cast<int>(i)];
        }
        extent.add(glm::vec3{blended * glm::vec4{vertex.position, 1.0f}});
    }
    asset.local = extent.fitToHeight(kCharacterHeight);

    const int idle = m_desc.animation->findClip(data, "idle");
    const int greet = m_desc.animation->findClip(data, greetClip);
    asset.idleClip = std::max(idle, 0);
    asset.greetClip = greet >= 0 ? greet : (idle >= 0 && data.clips.size() > 1 ? (idle == 0 ? 1 : 0) : asset.idleClip);

    asset.material = m_desc.materials->create(m_desc.materials->findTemplate("rim"));
    const zigzag::anim::TextureData_t& image = data.baseColor;
    if (image.width > 0 && image.pixels.size() == static_cast<std::size_t>(image.width) * image.height * 4) {
        asset.texture = m_desc.graphics->createTexture({.width = image.width,
                                                        .height = image.height,
                                                        .mipLevels = 0,
                                                        .format = zigzag::EGpuFormat::kRgba8UnormSrgb,
                                                        .generateMips = true,
                                                        .debugName = path},
                                                       std::as_bytes(std::span{image.pixels}));
        m_desc.materials->setTexture(asset.material, "base_color_map", asset.texture);
    } else {
        m_desc.materials->setColor(asset.material, "base_color", {0.75f, 0.78f, 0.85f, 1.0f});
    }
    ZIGZAG_LOG_INFO("client", "skinned model {}: {} joints, {} clips", path, data.joints.size(), data.clips.size());
}

// The map's boxes: one material per box colour, one handle in the visibility world so render.dll can cull them.
void CGameClient::buildLevel() {
    for (const LevelBox_t& box : m_level) {
        m_desc.materials->destroy(box.material);
        m_desc.visibility->remove(box.visibility);
    }
    m_level.clear();
    const zigzag::MaterialTemplateId_t lit = m_desc.materials->findTemplate("lit");
    for (const Box_t& box : level::boxes(mapFromName(m_mapName))) {
        LevelBox_t entry;
        entry.transform = glm::scale(glm::translate(glm::mat4{1.0f}, box.center), box.halfExtents * 2.0f);
        entry.material = m_desc.materials->create(lit);
        m_desc.materials->setColor(entry.material, "base_color", box.color);
        entry.visibility = m_desc.visibility->add({.min = box.center - box.halfExtents, .max = box.center + box.halfExtents},
                                                  {.flags = zigzag::kVisibilityStatic | zigzag::kVisibilityOccluder});
        m_level.push_back(entry);
    }
}

// Things the client runs by itself: particles, and the animated props (the server only says which state they are in).
void CGameClient::updateEffects(float dt) {
    m_desc.particles->update(dt);

    for (auto it = m_propVisuals.begin(); it != m_propVisuals.end();) {
        if (m_props.contains(it->first)) {
            ++it;
        } else {
            m_desc.animation->destroyAnimator(it->second.animator);
            it = m_propVisuals.erase(it);
        }
    }
    for (const auto& [entity, prop] : m_props) {
        if (prop.model >= m_skinned.size() || m_skinned[prop.model].model == nullptr) {
            continue;
        }
        const SkinnedAsset_t& asset = m_skinned[prop.model];
        PropVisual_t& visual = m_propVisuals[entity];
        if (visual.animator == nullptr) {
            visual.animator = m_desc.animation->createAnimator(asset.model.get());
            visual.model = prop.model;
        }
        if (visual.state != prop.state) {
            const bool first = visual.state == ~0u;
            visual.state = prop.state;
            const int clip = prop.state == static_cast<uint32_t>(EAnimState::kGreet) ? asset.greetClip : asset.idleClip;
            visual.animator->play(0, clip, {.fadeSeconds = first ? 0.0f : 0.25f});
        }
        visual.animator->update(dt);
        visual.animator->skin(visual.bones);
    }
}

void CGameClient::drawScene(float dt) {
    zigzag::IRenderer& renderer = *m_desc.renderer;
    m_items.clear();
    m_lights.clear();

    m_items.push_back({.material = m_skyMaterial, .castShadow = false, .fullscreen = true});
    m_items.push_back({.mesh = m_planeMesh, .material = m_groundMaterial, .castShadow = false});
    for (const LevelBox_t& box : m_level) {
        m_items.push_back({.mesh = m_boxMesh, .material = box.material, .transform = box.transform, .visibility = box.visibility});
    }
    for (const auto& [entity, pawn] : m_pawns) {
        if (entity == m_hiddenPawn) {
            continue;  // the camera is inside it
        }
        const auto driver = m_players.find(pawn.controller);
        const bool player = driver != m_players.end() && driver->second.client != 0;
        m_items.push_back({.mesh = m_pawnMesh, .material = player ? m_playerMaterial : m_botMaterial,
                           .transform = placed(pawn.position, pawn.yaw, m_pawnLocal)});
    }
    for (const auto& [entity, prop] : m_props) {
        const auto visual = m_propVisuals.find(entity);
        if (visual == m_propVisuals.end()) {
            continue;
        }
        const SkinnedAsset_t& asset = m_skinned[prop.model];
        m_items.push_back({.mesh = asset.mesh, .material = asset.material, .transform = placed(prop.position, prop.yaw, asset.local),
                           .bones = visual->second.bones});
    }
    for (const auto& [entity, projectile] : m_projectiles) {
        m_items.push_back({.mesh = m_boxMesh, .material = m_projectileMaterial,
                           .transform = glm::scale(glm::translate(glm::mat4{1.0f}, projectile.position), glm::vec3{0.12f}),
                           .castShadow = false});
        // A projectile lights what it flies past: a short-lived light, submitted again every frame.
        m_lights.push_back({.kind = zigzag::ELightKind::kPoint, .position = projectile.position, .color = {1.0f, 0.75f, 0.3f},
                            .intensity = 4.0f, .range = 6.0f});
    }
    for (const glm::vec3& position : m_desc.particles->livePositions()) {
        m_items.push_back({.mesh = m_boxMesh, .material = m_particleMaterial,
                           .transform = glm::scale(glm::translate(glm::mat4{1.0f}, position), glm::vec3{0.05f}), .castShadow = false});
    }

    m_desc.lighting->beginFrame();  // drops last frame's short-lived lights
    m_desc.lighting->submit(m_lights);
    renderer.beginFrame({.timeSeconds = static_cast<float>(m_time), .deltaSeconds = dt});
    renderer.setView({.view = m_camera.view(), .projection = m_camera.projection(), .postStack = m_postStack});
    renderer.submit(m_items);
    if (m_vars->getBool("cl_nametags")) {
        for (const auto& [entity, pawn] : m_pawns) {
            const auto driver = m_players.find(pawn.controller);
            if (entity == m_hiddenPawn || driver == m_players.end()) {
                continue;
            }
            renderer.submitText({.family = m_desc.font,
                                 .utf8 = driver->second.name,
                                 .transform = glm::translate(glm::mat4{1.0f}, pawn.position + glm::vec3{0.0f, kCharacterHeight + 0.35f, 0.0f}),
                                 .height = 0.22f,
                                 .color = {1.0f, 1.0f, 1.0f, 0.9f},
                                 .billboard = true});
        }
    }

    // The host owns nothing of the frame: the client opens it, so the 3D image, the GUI and the developer UI land
    // in one swapchain image in that order.
    m_desc.debugui->beginFrame(dt);
    const auto frame = m_desc.graphics->beginFrame();
    if (frame) {
        renderer.endFrame();
    }
    const glm::ivec2 size = m_desc.platform->drawableSize();
    const auto width = static_cast<uint32_t>(size.x);
    const auto height = static_cast<uint32_t>(size.y);
    m_desc.gui->draw();
    m_desc.draw2d->flush(0, width, height);
    m_desc.debugui->endFrame();
    m_desc.draw2d->flush(0, width, height);
    if (frame) {
        m_desc.graphics->endFrame();
    }
}

}  // namespace game
