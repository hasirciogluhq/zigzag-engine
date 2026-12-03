#include "engine/animation/animator.hpp"

#include "engine/animation/pose.hpp"

#include <algorithm>
#include <cmath>

namespace zigzag {
namespace {

constexpr float kMinShare = 1e-4f;  // a fading motion with less weight than this is dropped
constexpr int kMaxLoopsPerUpdate = 1000;

// The node's movement in a clip from phase p0 to phase p1 (p1 > 1 when the clip looped during the step).
glm::vec3 rootDelta(const anim::SkinnedModel_t& model, int clip, int node, float duration, float p0, float p1) {
    const auto at = [&](float phase) { return anim::nodeTranslation(model, clip, node, phase * duration); };
    if (p1 < 1.0f) {
        return at(p1) - at(p0);
    }
    const float loops = std::floor(p1);
    return (at(1.0f) - at(p0)) + (loops - 1.0f) * (at(1.0f) - at(0.0f)) + (at(p1 - loops) - at(0.0f));
}

}  // namespace

CAnimator::CAnimator(const anim::SkinnedModel_t* model) : m_model(model) {
    m_layers.push_back(Layer_t{});
    anim::bindPose(*m_model, m_pose);
}

bool CAnimator::validLayer(int layer) const {
    return layer >= 0 && layer < static_cast<int>(m_layers.size());
}

int CAnimator::addLayer(float weight, std::vector<float> boneMask) {
    m_layers.push_back(Layer_t{.weight = weight, .boneMask = std::move(boneMask)});
    return static_cast<int>(m_layers.size()) - 1;
}

void CAnimator::setLayerWeight(int layer, float weight) {
    if (validLayer(layer)) {
        m_layers[static_cast<std::size_t>(layer)].weight = weight;
    }
}

void CAnimator::play(int layer, int clip, const anim::PlayOptions_t& options) {
    if (!validLayer(layer)) {
        return;
    }
    Layer_t& target = m_layers[static_cast<std::size_t>(layer)];
    target.graph = {};
    target.state = -1;
    start(target, Motion_t{.clip = clip, .speed = options.speed, .loop = options.loop}, options.fadeSeconds);
}

void CAnimator::start(Layer_t& layer, Motion_t motion, float fadeSeconds) {
    if (fadeSeconds <= 0.0f || layer.motions.empty()) {
        motion.weight = 1.0f;
        layer.motions.clear();
        layer.motions.push_back(std::move(motion));
        return;
    }
    // Freeze what plays now: every motion's share becomes its current weight, the new one fades in over them.
    const float current = layer.motions.back().weight;
    for (std::size_t i = 0; i + 1 < layer.motions.size(); ++i) {
        layer.motions[i].weight *= 1.0f - current;
    }
    std::erase_if(layer.motions, [](const Motion_t& old) { return old.weight < kMinShare; });
    motion.weight = 0.0f;
    motion.fadeSeconds = fadeSeconds;
    layer.motions.push_back(std::move(motion));
}

void CAnimator::setGraph(int layer, const anim::Graph_t& graph) {
    if (!validLayer(layer)) {
        return;
    }
    Layer_t& target = m_layers[static_cast<std::size_t>(layer)];
    target.graph = graph;
    target.state = -1;
    if (graph.entry >= 0 && graph.entry < static_cast<int>(graph.states.size())) {
        enterState(target, graph.entry, 0.0f);
    }
}

int CAnimator::currentState(int layer) const {
    return validLayer(layer) ? m_layers[static_cast<std::size_t>(layer)].state : -1;
}

void CAnimator::setFloat(std::string_view name, float value) {
    const auto found = m_floats.find(name);
    if (found != m_floats.end()) {
        found->second = value;
    } else {
        m_floats.emplace(std::string{name}, value);
    }
}

void CAnimator::setBool(std::string_view name, bool value) {
    const auto found = m_bools.find(name);
    if (found != m_bools.end()) {
        found->second = value;
    } else {
        m_bools.emplace(std::string{name}, value);
    }
}

void CAnimator::trigger(std::string_view name) {
    m_triggers.emplace(name);
}

float CAnimator::parameter(std::string_view name) const {
    const auto found = m_floats.find(name);
    return found != m_floats.end() ? found->second : 0.0f;
}

void CAnimator::setRootMotionNode(int node) {
    m_rootNode = node;
}

bool CAnimator::conditionHolds(const Layer_t& layer, const anim::Condition_t& condition) const {
    const auto boolValue = [&] {
        const auto found = m_bools.find(condition.parameter);
        return found != m_bools.end() && found->second;
    };
    switch (condition.test) {
    case anim::ECondition::kGreater: return parameter(condition.parameter) > condition.value;
    case anim::ECondition::kLess: return parameter(condition.parameter) < condition.value;
    case anim::ECondition::kTrue: return boolValue();
    case anim::ECondition::kFalse: return !boolValue();
    case anim::ECondition::kTrigger: return m_triggers.contains(condition.parameter);
    case anim::ECondition::kFinished: return !layer.motions.empty() && layer.motions.back().finished;
    }
    return false;
}

void CAnimator::enterState(Layer_t& layer, int state, float fadeSeconds) {
    const anim::GraphState_t& data = layer.graph.states[static_cast<std::size_t>(state)];
    layer.state = state;
    start(layer,
          Motion_t{.clip = data.clip, .blendPoints = data.blendPoints, .blendParameter = data.blendParameter, .speed = data.speed, .loop = data.loop},
          fadeSeconds);
}

void CAnimator::runGraph(Layer_t& layer) {
    const int stateCount = static_cast<int>(layer.graph.states.size());
    for (const anim::Transition_t& transition : layer.graph.transitions) {
        if (transition.to < 0 || transition.to >= stateCount) {
            continue;
        }
        const bool fromHere = transition.from >= 0 ? transition.from == layer.state : transition.to != layer.state;
        if (!fromHere || !std::ranges::all_of(transition.conditions, [&](const anim::Condition_t& c) { return conditionHolds(layer, c); })) {
            continue;
        }
        for (const anim::Condition_t& condition : transition.conditions) {
            if (condition.test == anim::ECondition::kTrigger) {
                m_triggers.erase(condition.parameter);
            }
        }
        enterState(layer, transition.to, transition.fadeSeconds);
        return;
    }
}

std::vector<CAnimator::ClipWeight_t> CAnimator::clipWeights(const Motion_t& motion) const {
    const std::vector<anim::BlendPoint_t>& points = motion.blendPoints;
    if (points.empty()) {
        return {{.clip = motion.clip, .weight = 1.0f}};
    }
    const float value = parameter(motion.blendParameter);
    if (value <= points.front().threshold) {
        return {{.clip = points.front().clip, .weight = 1.0f}};
    }
    for (std::size_t i = 0; i + 1 < points.size(); ++i) {
        const anim::BlendPoint_t& low = points[i];
        const anim::BlendPoint_t& high = points[i + 1];
        if (value <= high.threshold) {
            const float span = high.threshold - low.threshold;
            const float t = span > 0.0f ? (value - low.threshold) / span : 1.0f;
            return {{.clip = low.clip, .weight = 1.0f - t}, {.clip = high.clip, .weight = t}};
        }
    }
    return {{.clip = points.back().clip, .weight = 1.0f}};
}

float CAnimator::durationOf(const std::vector<ClipWeight_t>& clips) const {
    float duration = 0.0f;
    for (const ClipWeight_t& entry : clips) {
        if (entry.clip >= 0 && entry.clip < static_cast<int>(m_model->clips.size())) {
            duration += entry.weight * m_model->clips[static_cast<std::size_t>(entry.clip)].duration;
        }
    }
    return duration;
}

float CAnimator::motionWeight(const Layer_t& layer, std::size_t index) const {
    const float newest = layer.motions.back().weight;
    return index + 1 == layer.motions.size() ? newest : layer.motions[index].weight * (1.0f - newest);
}

void CAnimator::advanceMotion(int layerIndex, Motion_t& motion, float weight, float seconds) {
    const std::vector<ClipWeight_t> clips = clipWeights(motion);
    const float duration = durationOf(clips);
    if (duration <= 0.0f || motion.finished) {
        return;
    }
    const float p0 = motion.phase;
    float p1 = p0 + seconds * std::max(motion.speed, 0.0f) / duration;
    if (!motion.loop && p1 >= 1.0f) {
        p1 = 1.0f;
        motion.finished = true;
    }
    p1 = std::min(p1, static_cast<float>(kMaxLoopsPerUpdate));

    if (layerIndex == 0 && m_rootNode >= 0 && m_rootNode < static_cast<int>(m_model->nodes.size())) {
        for (const ClipWeight_t& entry : clips) {
            if (entry.clip >= 0 && entry.clip < static_cast<int>(m_model->clips.size())) {
                const float clipDuration = m_model->clips[static_cast<std::size_t>(entry.clip)].duration;
                m_rootMotion += weight * entry.weight * rootDelta(*m_model, entry.clip, m_rootNode, clipDuration, p0, p1);
            }
        }
    }

    // Events come from the newest motion only, from its heaviest clip.
    const Layer_t& layer = m_layers[static_cast<std::size_t>(layerIndex)];
    if (&motion == &layer.motions.back() && layer.weight > 0.0f) {
        const auto heaviest = std::ranges::max_element(clips, {}, &ClipWeight_t::weight);
        if (heaviest->clip >= 0 && heaviest->clip < static_cast<int>(m_model->clips.size())) {
            const anim::Clip_t& clip = m_model->clips[static_cast<std::size_t>(heaviest->clip)];
            const int loops = static_cast<int>(std::floor(p1));
            for (int n = 0; n <= loops; ++n) {
                for (const anim::ClipEvent_t& event : clip.events) {
                    const float at = (clip.duration > 0.0f ? event.time / clip.duration : 0.0f) + static_cast<float>(n);
                    if (at >= p0 && at < p1) {
                        m_events.push_back({.name = event.name, .layer = layerIndex, .clip = heaviest->clip});
                    }
                }
            }
        }
    }
    motion.phase = motion.loop ? p1 - std::floor(p1) : p1;
}

void CAnimator::advance(int layerIndex, float seconds) {
    Layer_t& layer = m_layers[static_cast<std::size_t>(layerIndex)];
    if (layer.motions.empty()) {
        return;
    }
    Motion_t& newest = layer.motions.back();
    if (newest.weight < 1.0f) {
        newest.weight = newest.fadeSeconds > 0.0f ? std::min(1.0f, newest.weight + seconds / newest.fadeSeconds) : 1.0f;
    }
    if (layer.motions.back().weight >= 1.0f && layer.motions.size() > 1) {
        layer.motions.erase(layer.motions.begin(), layer.motions.end() - 1);
    }
    for (std::size_t i = 0; i < layer.motions.size(); ++i) {
        advanceMotion(layerIndex, layer.motions[i], motionWeight(layer, i), seconds);
    }
}

void CAnimator::samplePose(const Layer_t& layer, anim::Pose_t& out) const {
    // A running weighted mean: each new pose is blended in by its weight over the total so far.
    anim::bindPose(*m_model, out);
    anim::Pose_t motionPose;
    anim::Pose_t clipPose;
    float layerTotal = 0.0f;
    for (std::size_t i = 0; i < layer.motions.size(); ++i) {
        const Motion_t& motion = layer.motions[i];
        const float weight = motionWeight(layer, i);
        if (weight <= 0.0f) {
            continue;
        }
        // The motion's own pose: its clips at the shared normalized time, blended by their weights.
        anim::bindPose(*m_model, motionPose);
        float clipTotal = 0.0f;
        for (const ClipWeight_t& entry : clipWeights(motion)) {
            if (entry.weight <= 0.0f) {
                continue;
            }
            const bool valid = entry.clip >= 0 && entry.clip < static_cast<int>(m_model->clips.size());
            const float seconds = valid ? motion.phase * m_model->clips[static_cast<std::size_t>(entry.clip)].duration : 0.0f;
            anim::samplePose(*m_model, entry.clip, seconds, clipPose);
            clipTotal += entry.weight;
            anim::blend(motionPose, clipPose, entry.weight / clipTotal, motionPose);
        }
        layerTotal += weight;
        anim::blend(out, motionPose, weight / layerTotal, out);
    }
}

void CAnimator::update(float seconds) {
    seconds = std::max(seconds, 0.0f);
    m_events.clear();
    m_nextEvent = 0;
    m_rootMotion = glm::vec3{0.0f};

    for (Layer_t& layer : m_layers) {
        if (!layer.graph.states.empty()) {
            runGraph(layer);
        }
    }
    for (int i = 0; i < static_cast<int>(m_layers.size()); ++i) {
        advance(i, seconds);
    }

    anim::bindPose(*m_model, m_pose);
    anim::Pose_t layerPose;
    for (const Layer_t& layer : m_layers) {
        if (!layer.motions.empty()) {
            samplePose(layer, layerPose);
            anim::mask(m_pose, layerPose, layer.weight, layer.boneMask, m_pose);
        }
    }

    if (m_rootNode >= 0 && m_rootNode < static_cast<int>(m_model->nodes.size())) {
        m_pose.nodes[static_cast<std::size_t>(m_rootNode)].translation = m_model->nodes[static_cast<std::size_t>(m_rootNode)].translation;
    }
    for (const anim::TwoBoneIk_t& chain : m_twoBone) {
        anim::solveTwoBone(*m_model, chain, m_pose);
    }
    for (const anim::LookAt_t& lookAt : m_lookAts) {
        anim::solveLookAt(*m_model, lookAt, m_pose);
    }
}

void CAnimator::skin(std::vector<glm::mat4>& out) const {
    anim::skinMatrices(*m_model, m_pose, out);
}

bool CAnimator::nextEvent(anim::AnimEvent_t& out) {
    if (m_nextEvent >= m_events.size()) {
        return false;
    }
    out = m_events[m_nextEvent++];
    return true;
}

}  // namespace zigzag
