#pragma once

#include "engine/interface/i_animation.hpp"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace zigzag {

// One character: layers of crossfading motions, an optional graph per layer, root motion, events, IK.
class CAnimator final : public IAnimator {
public:
    explicit CAnimator(const anim::SkinnedModel_t* model);

    int addLayer(float weight, std::vector<float> boneMask) override;
    void setLayerWeight(int layer, float weight) override;
    [[nodiscard]] int layerCount() const override { return static_cast<int>(m_layers.size()); }
    void play(int layer, int clip, const anim::PlayOptions_t& options) override;

    void setGraph(int layer, const anim::Graph_t& graph) override;
    [[nodiscard]] int currentState(int layer) const override;
    void setFloat(std::string_view name, float value) override;
    void setBool(std::string_view name, bool value) override;
    void trigger(std::string_view name) override;

    void setRootMotionNode(int node) override;
    [[nodiscard]] glm::vec3 rootMotion() const override { return m_rootMotion; }

    void setTwoBoneIk(std::vector<anim::TwoBoneIk_t> chains) override { m_twoBone = std::move(chains); }
    void setLookAt(std::vector<anim::LookAt_t> lookAts) override { m_lookAts = std::move(lookAts); }

    void update(float seconds) override;
    [[nodiscard]] const anim::Pose_t& pose() const override { return m_pose; }
    void skin(std::vector<glm::mat4>& out) const override;
    bool nextEvent(anim::AnimEvent_t& out) override;

private:
    struct ClipWeight_t {
        int clip = -1;
        float weight = 0.0f;
    };

    // Something a layer plays: one clip, or a 1D blend tree. Every clip in it shares one normalized time.
    struct Motion_t {
        int clip = -1;
        std::vector<anim::BlendPoint_t> blendPoints;
        std::string blendParameter;
        float speed = 1.0f;
        bool loop = true;
        float phase = 0.0f;         // 0..1 through the motion
        bool finished = false;      // loop = false and the end was reached
        float weight = 1.0f;        // newest motion: fade-in progress 0..1; older ones: their share of the rest
        float fadeSeconds = 0.0f;
    };

    struct Layer_t {
        float weight = 1.0f;
        std::vector<float> boneMask;
        std::vector<Motion_t> motions;  // the last one is current; earlier ones are fading out
        anim::Graph_t graph;
        int state = -1;
    };

    [[nodiscard]] bool validLayer(int layer) const;
    void start(Layer_t& layer, Motion_t motion, float fadeSeconds);
    [[nodiscard]] std::vector<ClipWeight_t> clipWeights(const Motion_t& motion) const;
    [[nodiscard]] float durationOf(const std::vector<ClipWeight_t>& clips) const;
    [[nodiscard]] float motionWeight(const Layer_t& layer, std::size_t index) const;
    [[nodiscard]] bool conditionHolds(const Layer_t& layer, const anim::Condition_t& condition) const;
    void runGraph(Layer_t& layer);
    void enterState(Layer_t& layer, int state, float fadeSeconds);
    void advance(int layerIndex, float seconds);
    void advanceMotion(int layerIndex, Motion_t& motion, float motionWeight, float seconds);
    void samplePose(const Layer_t& layer, anim::Pose_t& out) const;
    [[nodiscard]] float parameter(std::string_view name) const;

    const anim::SkinnedModel_t* m_model;
    std::vector<Layer_t> m_layers;
    std::map<std::string, float, std::less<>> m_floats;
    std::map<std::string, bool, std::less<>> m_bools;
    std::set<std::string, std::less<>> m_triggers;
    int m_rootNode = -1;
    glm::vec3 m_rootMotion{0.0f};
    std::vector<anim::TwoBoneIk_t> m_twoBone;
    std::vector<anim::LookAt_t> m_lookAts;
    std::vector<anim::AnimEvent_t> m_events;
    std::size_t m_nextEvent = 0;
    anim::Pose_t m_pose;
};

}  // namespace zigzag
