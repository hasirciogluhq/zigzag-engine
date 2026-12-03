#include "engine/interface/i_animation.hpp"
#include "engine/interface/i_assets.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

namespace {

using namespace zigzag;

// assets.dll loading the engine's test model: assets/models/robot.glb (11 joints, clips "idle" 2.0 s and "wave" 1.6 s).
// animation.dll poses it.
class Assets : public testing::Test {
protected:
    void SetUp() override {
        assets = e2e::interfaceOf<IAssets>("assets", kAssetsInterface);
        ASSERT_NE(assets, nullptr);
        animation = e2e::interfaceOf<IAnimation>("animation", kAnimationInterface);
        ASSERT_NE(animation, nullptr);
    }

    [[nodiscard]] std::shared_ptr<const anim::SkinnedModel_t> robot() const {
        auto loaded = assets->loadSkinned("models/robot.glb");
        EXPECT_TRUE(loaded.has_value()) << (loaded ? "" : loaded.error());
        return loaded ? *loaded : nullptr;
    }

    IAssets* assets = nullptr;
    IAnimation* animation = nullptr;
};

// Transforms a vertex with the skin matrices (the same sum the shader does).
glm::vec3 skinned(const anim::SkinnedVertex_t& vertex, const std::vector<glm::mat4>& skin) {
    glm::mat4 matrix{0.0f};
    for (std::size_t i = 0; i < 4; ++i) {
        matrix += skin[vertex.joints[i]] * vertex.weights[static_cast<int>(i)];
    }
    return glm::vec3{matrix * glm::vec4{vertex.position, 1.0f}};
}

// Highest point of the right hand (picked by its place in the bind pose) after skinning.
float rightHandHeight(const anim::SkinnedModel_t& model, const std::vector<glm::mat4>& skin) {
    float height = -1.0f;
    for (const auto& vertex : model.vertices) {
        if (vertex.position.x > 0.2f && vertex.position.y < 1.0f && vertex.position.y > 0.75f) {
            height = std::max(height, skinned(vertex, skin).y);
        }
    }
    return height;
}

TEST_F(Assets, MissingFileIsAnError) {
    EXPECT_FALSE(assets->loadMesh("models/no_such_model.glb").has_value());
    EXPECT_FALSE(assets->loadSkinned("models/no_such_model.glb").has_value());
}

TEST_F(Assets, StaticMeshLoadsWithValidIndices) {
    const auto mesh = assets->loadMesh("models/robot.glb");
    ASSERT_TRUE(mesh.has_value()) << mesh.error();
    EXPECT_FALSE((*mesh)->vertices.empty());
    EXPECT_EQ((*mesh)->indices.size() % 3, 0u);
    EXPECT_TRUE(std::ranges::all_of((*mesh)->indices, [&](uint32_t index) { return index < (*mesh)->vertices.size(); }));
}

TEST_F(Assets, SamePathIsLoadedOnce) {
    const auto first = assets->loadSkinned("models/robot.glb");
    const auto second = assets->loadSkinned("models/robot.glb");
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(first->get(), second->get());
}

TEST_F(Assets, SkinnedModelHasSkeletonAndClips) {
    const auto model = robot();
    ASSERT_NE(model, nullptr);
    EXPECT_EQ(model->joints.size(), 11u);
    EXPECT_FALSE(model->vertices.empty());

    const int idle = animation->findClip(*model, "idle");
    const int wave = animation->findClip(*model, "wave");
    ASSERT_GE(idle, 0);
    ASSERT_GE(wave, 0);
    EXPECT_NEAR(model->clips[static_cast<std::size_t>(wave)].duration, 1.6f, 1e-3f);
}

TEST_F(Assets, SkinWeightsSumToOneAndJointsAreInRange) {
    const auto model = robot();
    ASSERT_NE(model, nullptr);
    for (const anim::SkinnedVertex_t& vertex : model->vertices) {
        ASSERT_NEAR(vertex.weights.x + vertex.weights.y + vertex.weights.z + vertex.weights.w, 1.0f, 1e-4f);
        ASSERT_TRUE(std::ranges::all_of(vertex.joints, [&](uint8_t joint) { return joint < model->joints.size(); }));
    }
}

// Nodes are stored parent-first (IAnimation resolves the hierarchy in one pass).
TEST_F(Assets, NodesAreOrderedParentFirst) {
    const auto model = robot();
    ASSERT_NE(model, nullptr);
    for (std::size_t i = 0; i < model->nodes.size(); ++i) {
        EXPECT_LT(model->nodes[i].parent, static_cast<int>(i));
    }
}

// The loaded data and the pose math together: the bind pose leaves the mesh as is, the wave clip lifts the right hand.
TEST_F(Assets, LoadedClipsPoseTheModel) {
    const auto model = robot();
    ASSERT_NE(model, nullptr);
    const int idle = animation->findClip(*model, "idle");
    const int wave = animation->findClip(*model, "wave");

    std::vector<glm::mat4> skin;
    animation->evaluate(*model, {}, {}, 1.0f, skin);
    ASSERT_EQ(skin.size(), model->joints.size());
    const float restHand = rightHandHeight(*model, skin);
    EXPECT_LT(restHand, 1.0f);

    animation->evaluate(*model, {}, {.clip = wave, .seconds = 0.4f}, 1.0f, skin);
    const float waveHand = rightHandHeight(*model, skin);
    EXPECT_GT(waveHand, 1.4f);  // above the shoulder

    animation->evaluate(*model, {.clip = idle, .seconds = 0.4f}, {.clip = wave, .seconds = 0.4f}, 0.5f, skin);
    const float halfHand = rightHandHeight(*model, skin);
    EXPECT_GT(halfHand, restHand + 0.05f);
    EXPECT_LT(halfHand, waveHand);

    animation->evaluate(*model, {}, {.clip = wave, .seconds = 0.4f + 1.6f}, 1.0f, skin);
    EXPECT_NEAR(rightHandHeight(*model, skin), waveHand, 1e-3f);  // one full loop later
}

}  // namespace
