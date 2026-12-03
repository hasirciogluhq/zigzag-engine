#include "engine/interface/i_animation.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <string>
#include <vector>

namespace {

using namespace zigzag;

// Two-bone arm: root at the origin, child 1 m above it. The "lift" clip raises the child from y=1 to y=3 in one second.
anim::SkinnedModel_t makeArm() {
    anim::SkinnedModel_t model;
    model.nodes = {
        anim::Node_t{.name = "root"},
        anim::Node_t{.name = "child", .parent = 0, .translation = {0.0f, 1.0f, 0.0f}},
    };
    model.joints = {
        anim::Joint_t{.node = 0},
        anim::Joint_t{.node = 1, .inverseBind = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, -1.0f, 0.0f})},
    };
    model.clips = {anim::Clip_t{
        .name = "lift",
        .duration = 1.0f,
        .channels = {anim::Channel_t{.node = 1, .translations = {{0.0f, {0.0f, 1.0f, 0.0f}}, {1.0f, {0.0f, 3.0f, 0.0f}}}}},
    }};
    return model;
}

// A clip that holds the child at height y (index of the added clip is returned).
int addHold(anim::SkinnedModel_t& model, const std::string& name, float y) {
    model.clips.push_back(anim::Clip_t{
        .name = name,
        .duration = 1.0f,
        .channels = {anim::Channel_t{.node = 1, .translations = {{0.0f, {0.0f, y, 0.0f}}}}},
    });
    return static_cast<int>(model.clips.size()) - 1;
}

// Three nodes straight up the y axis, 1 m apart: shoulder (origin), elbow, hand.
anim::SkinnedModel_t makeLimb() {
    anim::SkinnedModel_t model;
    model.nodes = {
        anim::Node_t{.name = "shoulder"},
        anim::Node_t{.name = "elbow", .parent = 0, .translation = {0.0f, 1.0f, 0.0f}},
        anim::Node_t{.name = "hand", .parent = 1, .translation = {0.0f, 1.0f, 0.0f}},
    };
    model.joints = {
        anim::Joint_t{.node = 0},
        anim::Joint_t{.node = 1, .inverseBind = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, -1.0f, 0.0f})},
        anim::Joint_t{.node = 2, .inverseBind = glm::translate(glm::mat4{1.0f}, glm::vec3{0.0f, -2.0f, 0.0f})},
    };
    return model;
}

// How far the child joint moved a vertex bound to it (the skin matrix's translation).
float childLift(const std::vector<glm::mat4>& skin) {
    return skin[1][3].y;
}

// Where a joint is now: its skin matrix applied to its bind position.
glm::vec3 jointPosition(const std::vector<glm::mat4>& skin, std::size_t joint, const glm::vec3& bindPosition) {
    return glm::vec3{skin[joint] * glm::vec4{bindPosition, 1.0f}};
}

int countEvents(IAnimator* animator, const std::string& name) {
    int count = 0;
    anim::AnimEvent_t event;
    while (animator->nextEvent(event)) {
        count += event.name == name ? 1 : 0;
    }
    return count;
}

class Animation : public testing::Test {
protected:
    void SetUp() override { ASSERT_NE(animation, nullptr); }

    // An animator that is destroyed with the test.
    IAnimator* animatorFor(const anim::SkinnedModel_t& model) {
        IAnimator* animator = animation->createAnimator(&model);
        created.push_back(animator);
        return animator;
    }

    void TearDown() override {
        for (IAnimator* animator : created) {
            animation->destroyAnimator(animator);
        }
    }

    IAnimation* animation = e2e::interfaceOf<IAnimation>("animation", kAnimationInterface);
    std::vector<IAnimator*> created;
};

// --- pure calls (the old anim:: functions, same numbers) ---

TEST_F(Animation, FindClipByName) {
    const anim::SkinnedModel_t model = makeArm();
    EXPECT_EQ(animation->findClip(model, "lift"), 0);
    EXPECT_EQ(animation->findClip(model, "missing"), -1);
}

TEST_F(Animation, BindPoseGivesIdentitySkin) {
    const anim::SkinnedModel_t model = makeArm();
    std::vector<glm::mat4> skin;
    animation->evaluate(model, {}, {}, 1.0f, skin);
    ASSERT_EQ(skin.size(), 2u);
    EXPECT_EQ(skin[0], glm::mat4{1.0f});
    EXPECT_EQ(skin[1], glm::mat4{1.0f});
}

TEST_F(Animation, ClipIsSampledBetweenKeys) {
    const anim::SkinnedModel_t model = makeArm();
    std::vector<glm::mat4> skin;
    animation->evaluate(model, {}, {.clip = 0, .seconds = 0.5f}, 1.0f, skin);
    EXPECT_NEAR(childLift(skin), 1.0f, 1e-5f);  // y went 1 -> 2
    EXPECT_EQ(skin[0], glm::mat4{1.0f});        // the root has no channel
}

TEST_F(Animation, BlendMixesTheTwoPoses) {
    const anim::SkinnedModel_t model = makeArm();
    std::vector<glm::mat4> skin;
    animation->evaluate(model, {}, {.clip = 0, .seconds = 0.5f}, 0.5f, skin);
    EXPECT_NEAR(childLift(skin), 0.5f, 1e-5f);  // halfway between the bind pose and the clip
    animation->evaluate(model, {}, {.clip = 0, .seconds = 0.5f}, 0.0f, skin);
    EXPECT_NEAR(childLift(skin), 0.0f, 1e-5f);  // blend 0 = only `from`
}

TEST_F(Animation, ClipLoopsAfterItsDuration) {
    const anim::SkinnedModel_t model = makeArm();
    std::vector<glm::mat4> skin;
    animation->evaluate(model, {}, {.clip = 0, .seconds = 1.25f}, 1.0f, skin);
    EXPECT_NEAR(childLift(skin), 0.5f, 1e-5f);  // same as 0.25 s
}

TEST_F(Animation, ParentMotionCarriesTheChild) {
    anim::SkinnedModel_t model = makeArm();
    model.clips.push_back(anim::Clip_t{
        .name = "slide",
        .duration = 1.0f,
        .channels = {anim::Channel_t{.node = 0, .translations = {{0.0f, {2.0f, 0.0f, 0.0f}}}}},
    });
    std::vector<glm::mat4> skin;
    animation->evaluate(model, {}, {.clip = 1, .seconds = 0.0f}, 1.0f, skin);
    EXPECT_NEAR(skin[0][3].x, 2.0f, 1e-5f);
    EXPECT_NEAR(skin[1][3].x, 2.0f, 1e-5f);
}

TEST_F(Animation, InvalidClipIndexIsTheBindPose) {
    const anim::SkinnedModel_t model = makeArm();
    std::vector<glm::mat4> skin;
    animation->evaluate(model, {}, {.clip = 42, .seconds = 0.5f}, 1.0f, skin);
    EXPECT_EQ(skin[1], glm::mat4{1.0f});
}

// --- the building blocks evaluate is made of ---

TEST_F(Animation, SampleBlendAndSkinGiveTheSameAsEvaluate) {
    const anim::SkinnedModel_t model = makeArm();
    anim::Pose_t from;
    anim::Pose_t to;
    animation->sample(model, {}, from);
    animation->sample(model, {.clip = 0, .seconds = 0.5f}, to);
    animation->blend(from, to, 0.5f, to);
    std::vector<glm::mat4> fromParts;
    animation->skinMatrices(model, to, fromParts);
    std::vector<glm::mat4> fromEvaluate;
    animation->evaluate(model, {}, {.clip = 0, .seconds = 0.5f}, 0.5f, fromEvaluate);
    EXPECT_EQ(fromParts, fromEvaluate);
}

TEST_F(Animation, AdditiveAddsTheDifferenceToTheReference) {
    const anim::SkinnedModel_t model = makeArm();
    anim::Pose_t base;
    anim::Pose_t reference;
    anim::Pose_t pose;
    animation->sample(model, {.clip = 0, .seconds = 0.5f}, base);       // child y = 2
    animation->sample(model, {.clip = 0, .seconds = 0.0f}, reference);  // child y = 1
    animation->sample(model, {.clip = 0, .seconds = 0.25f}, pose);      // child y = 1.5: +0.5 over the reference
    anim::Pose_t out;
    animation->additive(base, pose, reference, 1.0f, out);
    EXPECT_NEAR(out.nodes[1].translation.y, 2.5f, 1e-5f);
    animation->additive(base, pose, reference, 0.5f, out);
    EXPECT_NEAR(out.nodes[1].translation.y, 2.25f, 1e-5f);
}

TEST_F(Animation, MaskBlendsOnlyTheMaskedNodes) {
    anim::SkinnedModel_t model = makeArm();
    model.clips.push_back(anim::Clip_t{
        .name = "both",
        .duration = 1.0f,
        .channels = {anim::Channel_t{.node = 0, .translations = {{0.0f, {2.0f, 0.0f, 0.0f}}}},
                     anim::Channel_t{.node = 1, .translations = {{0.0f, {0.0f, 3.0f, 0.0f}}}}},
    });
    const std::vector<float> childOnly = animation->boneMask(model, "child");
    ASSERT_EQ(childOnly, (std::vector<float>{0.0f, 1.0f}));
    EXPECT_EQ(animation->boneMask(model, "root"), (std::vector<float>{1.0f, 1.0f}));  // a node and everything under it

    anim::Pose_t bind;
    anim::Pose_t both;
    animation->bindPose(model, bind);
    animation->sample(model, {.clip = 1}, both);
    anim::Pose_t out;
    animation->mask(bind, both, 1.0f, childOnly, out);
    EXPECT_EQ(out.nodes[0].translation, glm::vec3{0.0f});
    EXPECT_NEAR(out.nodes[1].translation.y, 3.0f, 1e-5f);
}

// --- animators ---

TEST_F(Animation, CrossfadeMovesTheWeightOverTime) {
    anim::SkinnedModel_t model = makeArm();
    const int low = addHold(model, "low", 1.0f);
    const int high = addHold(model, "high", 3.0f);
    IAnimator* animator = animatorFor(model);
    ASSERT_NE(animator, nullptr);

    animator->play(0, low, {.fadeSeconds = 0.0f});
    animator->update(0.25f);
    EXPECT_NEAR(animator->pose().nodes[1].translation.y, 1.0f, 1e-5f);

    animator->play(0, high, {.fadeSeconds = 1.0f});
    animator->update(0.25f);
    EXPECT_NEAR(animator->pose().nodes[1].translation.y, 1.5f, 1e-5f);  // 25% of the way
    animator->update(0.25f);
    EXPECT_NEAR(animator->pose().nodes[1].translation.y, 2.0f, 1e-5f);
    animator->update(0.5f);
    EXPECT_NEAR(animator->pose().nodes[1].translation.y, 3.0f, 1e-5f);  // the fade is over
    animator->update(0.25f);
    EXPECT_NEAR(animator->pose().nodes[1].translation.y, 3.0f, 1e-5f);
}

TEST_F(Animation, MaskedLayerChangesOnlyItsBones) {
    anim::SkinnedModel_t model = makeArm();
    model.clips.push_back(anim::Clip_t{
        .name = "both",
        .duration = 1.0f,
        .channels = {anim::Channel_t{.node = 0, .translations = {{0.0f, {2.0f, 0.0f, 0.0f}}}},
                     anim::Channel_t{.node = 1, .translations = {{0.0f, {0.0f, 3.0f, 0.0f}}}}},
    });
    IAnimator* animator = animatorFor(model);
    ASSERT_NE(animator, nullptr);
    const int layer = animator->addLayer(1.0f, animation->boneMask(model, "child"));
    EXPECT_EQ(layer, 1);
    EXPECT_EQ(animator->layerCount(), 2);

    animator->play(layer, 1, {.fadeSeconds = 0.0f});
    animator->update(0.1f);
    EXPECT_EQ(animator->pose().nodes[0].translation, glm::vec3{0.0f});  // the root is not in the mask
    EXPECT_NEAR(animator->pose().nodes[1].translation.y, 3.0f, 1e-5f);

    animator->setLayerWeight(layer, 0.5f);
    animator->update(0.1f);
    EXPECT_NEAR(animator->pose().nodes[1].translation.y, 2.0f, 1e-5f);  // halfway between bind (1) and the layer (3)
}

TEST_F(Animation, GraphTransitionsFireOnParameters) {
    anim::SkinnedModel_t model = makeArm();
    const int idleClip = addHold(model, "idle", 1.0f);
    const int runClip = addHold(model, "run", 3.0f);
    const anim::Graph_t graph{
        .states = {{.name = "idle", .clip = idleClip}, {.name = "run", .clip = runClip}, {.name = "jump", .clip = 0, .loop = false}},
        .transitions = {
            {.from = 0, .to = 1, .conditions = {{.parameter = "speed", .test = anim::ECondition::kGreater, .value = 0.5f}}},
            {.from = 1, .to = 0, .conditions = {{.parameter = "speed", .test = anim::ECondition::kLess, .value = 0.5f}}},
            {.from = -1, .to = 2, .conditions = {{.parameter = "jump", .test = anim::ECondition::kTrigger}}},
            {.from = 2, .to = 0, .conditions = {{.test = anim::ECondition::kFinished}}, .fadeSeconds = 0.0f},
        },
    };
    IAnimator* animator = animatorFor(model);
    ASSERT_NE(animator, nullptr);
    animator->setGraph(0, graph);
    EXPECT_EQ(animator->currentState(0), 0);

    animator->update(0.1f);
    EXPECT_EQ(animator->currentState(0), 0);  // nothing asked for a change

    animator->setFloat("speed", 1.0f);
    animator->update(0.1f);
    EXPECT_EQ(animator->currentState(0), 1);

    animator->trigger("jump");
    animator->update(0.1f);
    EXPECT_EQ(animator->currentState(0), 2);
    animator->update(1.0f);  // the jump clip (1 s, no loop) ends
    EXPECT_EQ(animator->currentState(0), 2);
    animator->update(0.1f);
    EXPECT_EQ(animator->currentState(0), 0);  // back to idle; the trigger was used up

    animator->setFloat("speed", 0.0f);
    animator->update(0.1f);
    EXPECT_EQ(animator->currentState(0), 0);
}

TEST_F(Animation, BlendTreeMixesClipsByParameter) {
    anim::SkinnedModel_t model = makeArm();
    const int low = addHold(model, "low", 1.0f);
    const int high = addHold(model, "high", 3.0f);
    const anim::Graph_t graph{
        .states = {{.name = "move", .blendPoints = {{.clip = low, .threshold = 0.0f}, {.clip = high, .threshold = 2.0f}}, .blendParameter = "speed"}},
    };
    IAnimator* animator = animatorFor(model);
    ASSERT_NE(animator, nullptr);
    animator->setGraph(0, graph);
    animator->setFloat("speed", 1.0f);
    animator->update(0.1f);
    EXPECT_NEAR(animator->pose().nodes[1].translation.y, 2.0f, 1e-5f);
    animator->setFloat("speed", 5.0f);  // past the last point: only the last clip
    animator->update(0.1f);
    EXPECT_NEAR(animator->pose().nodes[1].translation.y, 3.0f, 1e-5f);
}

TEST_F(Animation, RootMotionSumsToTheClipsDisplacement) {
    anim::SkinnedModel_t model = makeArm();
    model.clips.push_back(anim::Clip_t{
        .name = "walk",
        .duration = 1.0f,
        .channels = {anim::Channel_t{.node = 0, .translations = {{0.0f, {0.0f, 0.0f, 0.0f}}, {1.0f, {0.0f, 0.0f, 2.0f}}}}},
    });
    IAnimator* animator = animatorFor(model);
    ASSERT_NE(animator, nullptr);
    animator->setRootMotionNode(0);
    animator->play(0, 1, {.fadeSeconds = 0.0f});

    glm::vec3 moved{0.0f};
    for (int i = 0; i < 20; ++i) {  // 2.5 s: two and a half loops of 2 m
        animator->update(0.125f);
        moved += animator->rootMotion();
        EXPECT_EQ(animator->pose().nodes[0].translation, glm::vec3{0.0f});  // taken out of the pose
    }
    EXPECT_NEAR(moved.z, 5.0f, 1e-4f);
    EXPECT_NEAR(moved.x, 0.0f, 1e-6f);
}

TEST_F(Animation, ClipEventsFireOncePerLoop) {
    anim::SkinnedModel_t model = makeArm();
    model.clips[0].events = {{.name = "start", .time = 0.0f}, {.name = "step", .time = 0.5f}};
    IAnimator* animator = animatorFor(model);
    ASSERT_NE(animator, nullptr);
    animator->play(0, 0, {.fadeSeconds = 0.0f});

    int starts = 0;
    int steps = 0;
    for (int i = 0; i < 24; ++i) {  // exactly three loops
        animator->update(0.125f);
        anim::AnimEvent_t event;
        while (animator->nextEvent(event)) {
            EXPECT_EQ(event.clip, 0);
            starts += event.name == "start" ? 1 : 0;
            steps += event.name == "step" ? 1 : 0;
        }
    }
    EXPECT_EQ(starts, 3);
    EXPECT_EQ(steps, 3);

    animator->update(3.0f);  // one long step crosses three loops at once
    EXPECT_EQ(countEvents(animator, "step"), 3);
}

TEST_F(Animation, TwoBoneIkReachesAReachableTarget) {
    const anim::SkinnedModel_t model = makeLimb();
    IAnimator* animator = animatorFor(model);
    ASSERT_NE(animator, nullptr);
    const glm::vec3 target{1.0f, 1.0f, 0.0f};
    animator->setTwoBoneIk({{.tip = 2, .target = target}});
    animator->update(0.0f);

    std::vector<glm::mat4> skin;
    animator->skin(skin);
    const glm::vec3 hand = jointPosition(skin, 2, {0.0f, 2.0f, 0.0f});
    EXPECT_NEAR(glm::length(hand - target), 0.0f, 1e-3f);
    // The bones keep their lengths.
    const glm::vec3 elbow = jointPosition(skin, 1, {0.0f, 1.0f, 0.0f});
    EXPECT_NEAR(glm::length(elbow), 1.0f, 1e-4f);
    EXPECT_NEAR(glm::length(hand - elbow), 1.0f, 1e-4f);
}

TEST_F(Animation, TwoBoneIkStretchesStraightTowardAnUnreachableTarget) {
    const anim::SkinnedModel_t model = makeLimb();
    IAnimator* animator = animatorFor(model);
    ASSERT_NE(animator, nullptr);
    animator->setTwoBoneIk({{.tip = 2, .target = {5.0f, 0.0f, 0.0f}}});
    animator->update(0.0f);

    std::vector<glm::mat4> skin;
    animator->skin(skin);
    const glm::vec3 hand = jointPosition(skin, 2, {0.0f, 2.0f, 0.0f});
    const glm::vec3 elbow = jointPosition(skin, 1, {0.0f, 1.0f, 0.0f});
    EXPECT_NEAR(glm::length(hand - glm::vec3{2.0f, 0.0f, 0.0f}), 0.0f, 1e-3f);  // full length, along the line to the target
    EXPECT_NEAR(elbow.x, 1.0f, 1e-3f);
    EXPECT_NEAR(glm::length(glm::vec3{0.0f, elbow.y, elbow.z}), 0.0f, 0.02f);  // nearly straight
}

TEST_F(Animation, LookAtTurnsTheNodeTowardTheTarget) {
    const anim::SkinnedModel_t model = makeLimb();
    IAnimator* animator = animatorFor(model);
    ASSERT_NE(animator, nullptr);
    // The hand's local +y (pointing up the limb) turns toward a point to the right of it.
    animator->setLookAt({{.node = 2, .target = {1.0f, 2.0f, 0.0f}, .forward = {0.0f, 1.0f, 0.0f}}});
    animator->update(0.0f);

    std::vector<glm::mat4> skin;
    animator->skin(skin);
    const glm::vec3 hand = jointPosition(skin, 2, {0.0f, 2.0f, 0.0f});
    const glm::vec3 fingers = jointPosition(skin, 2, {0.0f, 3.0f, 0.0f});  // a point 1 m along the hand's +y
    EXPECT_NEAR(glm::length(hand - glm::vec3{0.0f, 2.0f, 0.0f}), 0.0f, 1e-5f);
    EXPECT_NEAR(glm::length(fingers - glm::vec3{1.0f, 2.0f, 0.0f}), 0.0f, 1e-4f);
}

TEST_F(Animation, UpdateAllEqualsOneByOneUpdates) {
    anim::SkinnedModel_t model = makeArm();
    const int high = addHold(model, "high", 3.0f);
    std::vector<IAnimator*> together;
    std::vector<IAnimator*> alone;
    for (int i = 0; i < 16; ++i) {
        for (std::vector<IAnimator*>* group : {&together, &alone}) {
            IAnimator* animator = animatorFor(model);
            ASSERT_NE(animator, nullptr);
            animator->play(0, i % 2 == 0 ? 0 : high, {.fadeSeconds = 0.0f, .speed = 0.5f + 0.1f * static_cast<float>(i)});
            group->push_back(animator);
        }
    }
    for (int frame = 0; frame < 5; ++frame) {
        animation->updateAll(together, 0.07f);
        for (IAnimator* animator : alone) {
            animator->update(0.07f);
        }
    }
    for (std::size_t i = 0; i < together.size(); ++i) {
        ASSERT_EQ(together[i]->pose().nodes.size(), alone[i]->pose().nodes.size());
        for (std::size_t node = 0; node < together[i]->pose().nodes.size(); ++node) {
            EXPECT_EQ(together[i]->pose().nodes[node].translation, alone[i]->pose().nodes[node].translation);
            EXPECT_EQ(together[i]->pose().nodes[node].rotation, alone[i]->pose().nodes[node].rotation);
        }
    }
}

// --- 2D frame animation ---

class FramePlayer : public testing::Test {
protected:
    void SetUp() override {
        ASSERT_NE(animation, nullptr);
        player = animation->createFramePlayer();
        ASSERT_NE(player, nullptr);
    }
    void TearDown() override {
        if (animation != nullptr) {
            animation->destroyFramePlayer(player);
        }
    }

    // Frame indices seen after each of `count` updates of one frame's length.
    std::vector<int> run(int count) {
        std::vector<int> seen;
        for (int i = 0; i < count; ++i) {
            player->update(0.25f);
            seen.push_back(player->frameIndex());
        }
        return seen;
    }

    static anim::FrameClip_t clip(anim::EFrameLoop mode) {
        return {.name = "walk",
                .frames = {{.image = 10, .duration = 0.25f}, {.image = 11, .duration = 0.25f, .event = "step"}, {.image = 12, .duration = 0.25f}},
                .mode = mode};
    }

    IAnimation* animation = e2e::interfaceOf<IAnimation>("animation", kAnimationInterface);
    IFramePlayer* player = nullptr;
};

TEST_F(FramePlayer, LoopWrapsToTheFirstFrame) {
    const anim::FrameClip_t walk = clip(anim::EFrameLoop::kLoop);
    EXPECT_EQ(player->frameIndex(), -1);
    player->play(&walk);
    EXPECT_EQ(player->frameIndex(), 0);
    EXPECT_EQ(player->image(), 10);
    EXPECT_EQ(run(5), (std::vector<int>{1, 2, 0, 1, 2}));
    EXPECT_EQ(player->image(), 12);
    EXPECT_FALSE(player->finished());
}

TEST_F(FramePlayer, PingPongTurnsAtBothEnds) {
    const anim::FrameClip_t walk = clip(anim::EFrameLoop::kPingPong);
    player->play(&walk);
    EXPECT_EQ(run(6), (std::vector<int>{1, 2, 1, 0, 1, 2}));
}

TEST_F(FramePlayer, OnceStopsOnTheLastFrame) {
    const anim::FrameClip_t walk = clip(anim::EFrameLoop::kOnce);
    player->play(&walk);
    EXPECT_EQ(run(4), (std::vector<int>{1, 2, 2, 2}));
    EXPECT_TRUE(player->finished());
}

TEST_F(FramePlayer, FrameEventsFireEachTimeTheFrameIsEntered) {
    const anim::FrameClip_t walk = clip(anim::EFrameLoop::kLoop);
    player->play(&walk, 2.0f);  // twice as fast: two frames per update of 0.25 s
    int steps = 0;
    for (int i = 0; i < 6; ++i) {  // 12 frames = four loops
        player->update(0.25f);
        std::string event;
        while (player->nextEvent(event)) {
            EXPECT_EQ(event, "step");
            ++steps;
        }
    }
    EXPECT_EQ(steps, 4);
}

}  // namespace
