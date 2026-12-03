#pragma once

#include "engine/interface/i_animation.hpp"

#include <span>
#include <string_view>
#include <vector>

#include <glm/mat4x4.hpp>

// The pure pose math of animation.dll. No state; safe from any thread.
namespace zigzag::anim {

[[nodiscard]] int findClip(const SkinnedModel_t& model, std::string_view name);
void bindPose(const SkinnedModel_t& model, Pose_t& out);
// The clip at `seconds` without wrapping (keys are clamped at both ends). Invalid clip: the bind pose.
void samplePose(const SkinnedModel_t& model, int clip, float seconds, Pose_t& out);
// The clip at sample.seconds wrapped by its duration (clips loop).
void sample(const SkinnedModel_t& model, const ClipSample_t& sample, Pose_t& out);
// One node's translation in a clip at `seconds` (clamped); the bind translation without a channel.
[[nodiscard]] glm::vec3 nodeTranslation(const SkinnedModel_t& model, int clip, int node, float seconds);

[[nodiscard]] LocalTransform_t mixLocal(const LocalTransform_t& a, const LocalTransform_t& b, float weight);
void blend(const Pose_t& a, const Pose_t& b, float weight, Pose_t& out);
void additive(const Pose_t& base, const Pose_t& pose, const Pose_t& reference, float weight, Pose_t& out);
void mask(const Pose_t& a, const Pose_t& b, float weight, std::span<const float> boneMask, Pose_t& out);
[[nodiscard]] std::vector<float> boneMask(const SkinnedModel_t& model, std::string_view node);

// Node transforms in model space (parent-first, one pass).
void worldMatrices(const SkinnedModel_t& model, const Pose_t& pose, std::vector<glm::mat4>& out);
void skinMatrices(const SkinnedModel_t& model, const Pose_t& pose, std::vector<glm::mat4>& out);
void evaluate(const SkinnedModel_t& model, const ClipSample_t& from, const ClipSample_t& to, float blend, std::vector<glm::mat4>& skin);

// IK on a pose, in model space. Scale is ignored when placing the joints (meant for unscaled skeletons).
void solveTwoBone(const SkinnedModel_t& model, const TwoBoneIk_t& chain, Pose_t& pose);
void solveLookAt(const SkinnedModel_t& model, const LookAt_t& lookAt, Pose_t& pose);

}  // namespace zigzag::anim
