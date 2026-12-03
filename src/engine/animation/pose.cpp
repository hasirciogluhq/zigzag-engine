#include "engine/animation/pose.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

namespace zigzag::anim {
namespace {

constexpr float kEpsilon = 1e-5f;

// Value at time `time` in the key array. A single key gives a constant value. lerp: (a, b, t) -> value.
template <typename T, typename Lerp>
T sampleKeys(const std::vector<Key_t<T>>& keys, float time, Lerp lerp) {
    if (keys.size() == 1 || time <= keys.front().time) {
        return keys.front().value;
    }
    if (time >= keys.back().time) {
        return keys.back().value;
    }
    const auto next = std::ranges::upper_bound(keys, time, {}, &Key_t<T>::time);
    const auto previous = next - 1;
    const float t = (time - previous->time) / (next->time - previous->time);
    return lerp(previous->value, next->value, t);
}

bool validClip(const SkinnedModel_t& model, int clip) {
    return clip >= 0 && clip < static_cast<int>(model.clips.size());
}

LocalTransform_t bindLocal(const Node_t& node) {
    return {.translation = node.translation, .rotation = node.rotation, .scale = node.scale};
}

LocalTransform_t sampleNode(const Node_t& node, const Channel_t& channel, float time) {
    LocalTransform_t local = bindLocal(node);
    if (!channel.translations.empty()) {
        local.translation = sampleKeys(channel.translations, time, [](const glm::vec3& a, const glm::vec3& b, float t) { return glm::mix(a, b, t); });
    }
    if (!channel.rotations.empty()) {
        local.rotation = sampleKeys(channel.rotations, time, [](const glm::quat& a, const glm::quat& b, float t) { return glm::slerp(a, b, t); });
    }
    if (!channel.scales.empty()) {
        local.scale = sampleKeys(channel.scales, time, [](const glm::vec3& a, const glm::vec3& b, float t) { return glm::mix(a, b, t); });
    }
    return local;
}

glm::mat4 toMatrix(const LocalTransform_t& local) {
    return glm::translate(glm::mat4{1.0f}, local.translation) * glm::mat4_cast(local.rotation) * glm::scale(glm::mat4{1.0f}, local.scale);
}

bool validNode(const SkinnedModel_t& model, const Pose_t& pose, int node) {
    return node >= 0 && node < static_cast<int>(model.nodes.size()) && node < static_cast<int>(pose.nodes.size());
}

// Rotation of a node in model space (scale ignored). node < 0: identity.
glm::quat worldRotation(const SkinnedModel_t& model, const Pose_t& pose, int node) {
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    for (int current = node; current >= 0; current = model.nodes[static_cast<std::size_t>(current)].parent) {
        rotation = pose.nodes[static_cast<std::size_t>(current)].rotation * rotation;
    }
    return rotation;
}

// Turns a node by `turn`, given in model space.
void rotateInModelSpace(const SkinnedModel_t& model, Pose_t& pose, int node, const glm::quat& turn) {
    const glm::quat parent = worldRotation(model, pose, model.nodes[static_cast<std::size_t>(node)].parent);
    glm::quat& local = pose.nodes[static_cast<std::size_t>(node)].rotation;
    local = glm::normalize(glm::inverse(parent) * turn * parent * local);
}

glm::vec3 perpendicular(const glm::vec3& v) {
    const glm::vec3 axis = glm::cross(v, glm::vec3{1.0f, 0.0f, 0.0f});
    return glm::length(axis) > kEpsilon ? axis : glm::cross(v, glm::vec3{0.0f, 1.0f, 0.0f});
}

// The shortest rotation that turns direction `from` into direction `to` (both normalized).
glm::quat fromTo(const glm::vec3& from, const glm::vec3& to) {
    const float cosine = std::clamp(glm::dot(from, to), -1.0f, 1.0f);
    if (cosine > 1.0f - kEpsilon) {
        return glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    if (cosine < -1.0f + kEpsilon) {
        return glm::angleAxis(std::numbers::pi_v<float>, glm::normalize(perpendicular(from)));
    }
    return glm::angleAxis(std::acos(cosine), glm::normalize(glm::cross(from, to)));
}

glm::vec3 positionOf(const glm::mat4& matrix) {
    return glm::vec3{matrix[3]};
}

float safeRatio(float a, float b) {
    return std::abs(b) > kEpsilon ? a / b : 1.0f;
}

}  // namespace

int findClip(const SkinnedModel_t& model, std::string_view name) {
    const auto found = std::ranges::find(model.clips, name, &Clip_t::name);
    return found != model.clips.end() ? static_cast<int>(found - model.clips.begin()) : -1;
}

void bindPose(const SkinnedModel_t& model, Pose_t& out) {
    out.nodes.resize(model.nodes.size());
    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        out.nodes[i] = bindLocal(model.nodes[i]);
    }
}

void samplePose(const SkinnedModel_t& model, int clip, float seconds, Pose_t& out) {
    bindPose(model, out);
    if (!validClip(model, clip)) {
        return;
    }
    for (const Channel_t& channel : model.clips[static_cast<std::size_t>(clip)].channels) {
        if (channel.node >= 0 && channel.node < static_cast<int>(model.nodes.size())) {
            const auto node = static_cast<std::size_t>(channel.node);
            out.nodes[node] = sampleNode(model.nodes[node], channel, seconds);
        }
    }
}

void sample(const SkinnedModel_t& model, const ClipSample_t& sample, Pose_t& out) {
    float seconds = 0.0f;
    if (validClip(model, sample.clip)) {
        const float duration = model.clips[static_cast<std::size_t>(sample.clip)].duration;
        seconds = duration > 0.0f ? std::fmod(std::max(sample.seconds, 0.0f), duration) : 0.0f;
    }
    samplePose(model, sample.clip, seconds, out);
}

glm::vec3 nodeTranslation(const SkinnedModel_t& model, int clip, int node, float seconds) {
    const Node_t& bind = model.nodes[static_cast<std::size_t>(node)];
    if (!validClip(model, clip)) {
        return bind.translation;
    }
    for (const Channel_t& channel : model.clips[static_cast<std::size_t>(clip)].channels) {
        if (channel.node == node) {
            return sampleNode(bind, channel, seconds).translation;
        }
    }
    return bind.translation;
}

LocalTransform_t mixLocal(const LocalTransform_t& a, const LocalTransform_t& b, float weight) {
    return {.translation = glm::mix(a.translation, b.translation, weight),
            .rotation = glm::slerp(a.rotation, b.rotation, weight),
            .scale = glm::mix(a.scale, b.scale, weight)};
}

void blend(const Pose_t& a, const Pose_t& b, float weight, Pose_t& out) {
    mask(a, b, weight, {}, out);
}

void mask(const Pose_t& a, const Pose_t& b, float weight, std::span<const float> boneMask, Pose_t& out) {
    const std::size_t count = std::min(a.nodes.size(), b.nodes.size());
    out.nodes.resize(a.nodes.size());
    for (std::size_t i = 0; i < a.nodes.size(); ++i) {
        float nodeWeight = std::clamp(weight, 0.0f, 1.0f);
        if (i < boneMask.size()) {
            nodeWeight *= std::clamp(boneMask[i], 0.0f, 1.0f);
        }
        // weight 1 copies b exactly (the same result the old single-pass evaluate gave).
        if (i >= count || nodeWeight <= 0.0f) {
            out.nodes[i] = a.nodes[i];
        } else if (nodeWeight >= 1.0f) {
            out.nodes[i] = b.nodes[i];
        } else {
            out.nodes[i] = mixLocal(a.nodes[i], b.nodes[i], nodeWeight);
        }
    }
}

void additive(const Pose_t& base, const Pose_t& pose, const Pose_t& reference, float weight, Pose_t& out) {
    const std::size_t count = std::min({base.nodes.size(), pose.nodes.size(), reference.nodes.size()});
    out.nodes.resize(base.nodes.size());
    const glm::quat identity{1.0f, 0.0f, 0.0f, 0.0f};
    for (std::size_t i = 0; i < base.nodes.size(); ++i) {
        const LocalTransform_t from = base.nodes[i];
        if (i >= count) {
            out.nodes[i] = from;
            continue;
        }
        const LocalTransform_t& add = pose.nodes[i];
        const LocalTransform_t& ref = reference.nodes[i];
        const glm::vec3 ratio{safeRatio(add.scale.x, ref.scale.x), safeRatio(add.scale.y, ref.scale.y), safeRatio(add.scale.z, ref.scale.z)};
        out.nodes[i] = {.translation = from.translation + weight * (add.translation - ref.translation),
                        .rotation = glm::normalize(from.rotation * glm::slerp(identity, glm::inverse(ref.rotation) * add.rotation, weight)),
                        .scale = from.scale * glm::mix(glm::vec3{1.0f}, ratio, weight)};
    }
}

std::vector<float> boneMask(const SkinnedModel_t& model, std::string_view node) {
    std::vector<float> weights(model.nodes.size(), 0.0f);
    const auto found = std::ranges::find(model.nodes, node, &Node_t::name);
    if (found == model.nodes.end()) {
        return weights;
    }
    const auto root = static_cast<std::size_t>(found - model.nodes.begin());
    weights[root] = 1.0f;
    // Parent-first order: a node's parent is decided before the node.
    for (std::size_t i = root + 1; i < model.nodes.size(); ++i) {
        const int parent = model.nodes[i].parent;
        if (parent >= 0 && weights[static_cast<std::size_t>(parent)] > 0.0f) {
            weights[i] = 1.0f;
        }
    }
    return weights;
}

void worldMatrices(const SkinnedModel_t& model, const Pose_t& pose, std::vector<glm::mat4>& out) {
    out.resize(model.nodes.size());
    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        const LocalTransform_t local = i < pose.nodes.size() ? pose.nodes[i] : bindLocal(model.nodes[i]);
        const glm::mat4 matrix = toMatrix(local);
        const int parent = model.nodes[i].parent;
        out[i] = parent < 0 ? matrix : out[static_cast<std::size_t>(parent)] * matrix;
    }
}

void skinMatrices(const SkinnedModel_t& model, const Pose_t& pose, std::vector<glm::mat4>& out) {
    std::vector<glm::mat4> world;
    worldMatrices(model, pose, world);
    out.resize(model.joints.size());
    for (std::size_t i = 0; i < model.joints.size(); ++i) {
        out[i] = world[static_cast<std::size_t>(model.joints[i].node)] * model.joints[i].inverseBind;
    }
}

void evaluate(const SkinnedModel_t& model, const ClipSample_t& from, const ClipSample_t& to, float blendWeight, std::vector<glm::mat4>& skin) {
    Pose_t fromPose;
    Pose_t toPose;
    sample(model, from, fromPose);
    sample(model, to, toPose);
    blend(fromPose, toPose, blendWeight, toPose);
    skinMatrices(model, toPose, skin);
}

void solveTwoBone(const SkinnedModel_t& model, const TwoBoneIk_t& chain, Pose_t& pose) {
    const float weight = std::clamp(chain.weight, 0.0f, 1.0f);
    if (weight <= 0.0f || !validNode(model, pose, chain.tip)) {
        return;
    }
    const int mid = model.nodes[static_cast<std::size_t>(chain.tip)].parent;
    const int root = mid >= 0 ? model.nodes[static_cast<std::size_t>(mid)].parent : -1;
    if (root < 0) {
        return;
    }
    std::vector<glm::mat4> world;
    worldMatrices(model, pose, world);
    const glm::vec3 a = positionOf(world[static_cast<std::size_t>(root)]);
    const glm::vec3 b = positionOf(world[static_cast<std::size_t>(mid)]);
    const glm::vec3 c = positionOf(world[static_cast<std::size_t>(chain.tip)]);
    const float upper = glm::length(b - a);
    const float lower = glm::length(c - b);
    if (upper < kEpsilon || lower < kEpsilon) {
        return;
    }
    const glm::quat rootBefore = pose.nodes[static_cast<std::size_t>(root)].rotation;
    const glm::quat midBefore = pose.nodes[static_cast<std::size_t>(mid)].rotation;

    // 1. Bend at the middle joint until root -> tip is as long as root -> target (law of cosines).
    const float reach = std::clamp(glm::length(chain.target - a), kEpsilon, std::max(upper + lower - 1e-4f, kEpsilon));
    const glm::vec3 toRoot = a - b;
    const glm::vec3 toTip = c - b;
    const float angleNow = std::acos(std::clamp(glm::dot(glm::normalize(toRoot), glm::normalize(toTip)), -1.0f, 1.0f));
    const float angleWanted = std::acos(std::clamp((upper * upper + lower * lower - reach * reach) / (2.0f * upper * lower), -1.0f, 1.0f));
    glm::vec3 axis = glm::cross(toRoot, toTip);
    if (glm::length(axis) < kEpsilon) {
        axis = glm::cross(toRoot, chain.target - a);  // a straight chain: bend in the plane of the target
    }
    if (glm::length(axis) < kEpsilon) {
        axis = perpendicular(toRoot);
    }
    const glm::quat bend = glm::angleAxis(angleWanted - angleNow, glm::normalize(axis));
    rotateInModelSpace(model, pose, mid, bend);
    const glm::vec3 tip = b + bend * toTip;

    // 2. Turn the root joint so the tip points at the target.
    if (glm::length(chain.target - a) > kEpsilon && glm::length(tip - a) > kEpsilon) {
        rotateInModelSpace(model, pose, root, fromTo(glm::normalize(tip - a), glm::normalize(chain.target - a)));
    }

    if (weight < 1.0f) {
        glm::quat& rootRotation = pose.nodes[static_cast<std::size_t>(root)].rotation;
        glm::quat& midRotation = pose.nodes[static_cast<std::size_t>(mid)].rotation;
        rootRotation = glm::slerp(rootBefore, rootRotation, weight);
        midRotation = glm::slerp(midBefore, midRotation, weight);
    }
}

void solveLookAt(const SkinnedModel_t& model, const LookAt_t& lookAt, Pose_t& pose) {
    const float weight = std::clamp(lookAt.weight, 0.0f, 1.0f);
    if (weight <= 0.0f || !validNode(model, pose, lookAt.node) || glm::length(lookAt.forward) < kEpsilon) {
        return;
    }
    std::vector<glm::mat4> world;
    worldMatrices(model, pose, world);
    const glm::vec3 toTarget = lookAt.target - positionOf(world[static_cast<std::size_t>(lookAt.node)]);
    if (glm::length(toTarget) < kEpsilon) {
        return;
    }
    const glm::vec3 forward = worldRotation(model, pose, lookAt.node) * glm::normalize(lookAt.forward);
    const glm::quat turn = fromTo(glm::normalize(forward), glm::normalize(toTarget));
    rotateInModelSpace(model, pose, lookAt.node, glm::slerp(glm::quat{1.0f, 0.0f, 0.0f, 0.0f}, turn, weight));
}

}  // namespace zigzag::anim
