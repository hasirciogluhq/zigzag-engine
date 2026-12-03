#pragma once

#include "engine/core/anim/skinned_model.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace zigzag {

// animation.dll interface: sampling, blending, animators (layers, crossfades, a graph as data, root motion, clip
// events, IK) and 2D frame playback. The data types live in core (engine/core/anim/skinned_model.hpp).
//
// The engine never decides which clip plays: the caller calls play() or sets the parameters its own graph reads.
//
// Threads: the pure calls on IAnimation are safe from any job. An animator or frame player is used by one thread at a
// time; updateAll() updates many animators in parallel on the shared pool. create / destroy on the main thread.

namespace anim {

// play() settings.
struct PlayOptions_t {
    float fadeSeconds = 0.2f;  // crossfade from what the layer played before; 0 = cut
    float speed = 1.0f;        // >= 0 (backwards playback is not supported)
    bool loop = true;
};

// A point of a 1D blend tree: this clip has full weight when the parameter equals threshold.
struct BlendPoint_t {
    int clip = -1;
    float threshold = 0.0f;
};

// A graph state plays one clip, or (when blendPoints is not empty) a 1D blend tree driven by a float parameter.
// Blend tree clips play in step (same normalized time).
struct GraphState_t {
    std::string name;
    int clip = -1;
    std::vector<BlendPoint_t> blendPoints;  // sorted by threshold
    std::string blendParameter;
    float speed = 1.0f;
    bool loop = true;
};

enum class ECondition : uint8_t {
    kGreater,   // float parameter > value
    kLess,      // float parameter < value
    kTrue,      // bool parameter is true
    kFalse,     // bool parameter is false
    kTrigger,   // trigger is set (consumed when the transition fires)
    kFinished,  // the current state's motion has ended (loop = false); parameter unused
};

struct Condition_t {
    std::string parameter;
    ECondition test = ECondition::kTrue;
    float value = 0.0f;
};

// from = -1: from any state (never into the state already playing). All conditions must hold.
// Transitions are checked in order once per update; the first that holds fires.
struct Transition_t {
    int from = -1;
    int to = 0;
    std::vector<Condition_t> conditions;
    float fadeSeconds = 0.2f;
};

// The caller's state machine, as plain data. Indices are into states.
struct Graph_t {
    std::vector<GraphState_t> states;
    std::vector<Transition_t> transitions;
    int entry = 0;
};

// A clip event that was crossed during the last update().
struct AnimEvent_t {
    std::string name;
    int layer = 0;
    int clip = -1;
};

// Bends the chain parent(parent(tip)) -> parent(tip) -> tip so that tip reaches target (model space). An unreachable
// target leaves the chain straight, pointing at it. The bend keeps the chain's current bend plane.
struct TwoBoneIk_t {
    int tip = -1;  // node index
    glm::vec3 target{0.0f};
    float weight = 1.0f;
};

// Turns node so that its local axis `forward` points at target (model space).
struct LookAt_t {
    int node = -1;
    glm::vec3 target{0.0f};
    glm::vec3 forward{0.0f, 0.0f, -1.0f};
    float weight = 1.0f;
};

}  // namespace anim

// One character's animation state. Created from a model, which must outlive it.
class IAnimator {
public:
    virtual ~IAnimator() = default;

    // --- layers: layer 0 (full body, weight 1) always exists; later layers are blended over the earlier ones ---
    // boneMask: one weight per node (0..1), empty = every node. Returns the layer index.
    virtual int addLayer(float weight, std::vector<float> boneMask) = 0;
    virtual void setLayerWeight(int layer, float weight) = 0;
    [[nodiscard]] virtual int layerCount() const = 0;
    // clip < 0: the bind pose. Removes the layer's graph, if it has one.
    virtual void play(int layer, int clip, const anim::PlayOptions_t& options) = 0;

    // --- graph: drives one layer through play-like transitions; parameters are shared by every layer ---
    // Enters graph.entry at once (no fade). An empty graph removes it.
    virtual void setGraph(int layer, const anim::Graph_t& graph) = 0;
    // The layer's current graph state, -1 if it has no graph.
    [[nodiscard]] virtual int currentState(int layer) const = 0;
    virtual void setFloat(std::string_view name, float value) = 0;
    virtual void setBool(std::string_view name, bool value) = 0;
    // Stays set until a transition consumes it.
    virtual void trigger(std::string_view name) = 0;

    // --- root motion: the node's translation is taken out of the pose and returned by rootMotion() ---
    // node = -1 (default): off.
    virtual void setRootMotionNode(int node) = 0;
    // The root's movement during the last update() (layer 0 only, in the root's parent space).
    [[nodiscard]] virtual glm::vec3 rootMotion() const = 0;

    // --- IK, applied after the layers in this order: two-bone entries, then look-at entries. Empty = off. ---
    virtual void setTwoBoneIk(std::vector<anim::TwoBoneIk_t> chains) = 0;
    virtual void setLookAt(std::vector<anim::LookAt_t> lookAts) = 0;

    // Advances time, fires transitions, computes the pose. Events from the previous update are dropped.
    virtual void update(float seconds) = 0;
    [[nodiscard]] virtual const anim::Pose_t& pose() const = 0;
    // One skin matrix per joint (model space), ready for DrawItem_t::bones.
    virtual void skin(std::vector<glm::mat4>& out) const = 0;
    // The events of the last update, one per call; false when there are no more.
    virtual bool nextEvent(anim::AnimEvent_t& out) = 0;
};

// Plays one 2D frame clip (sprite sheet animation).
class IFramePlayer {
public:
    virtual ~IFramePlayer() = default;
    // clip must outlive the player (or the next play()). Starts at frame 0; its event is reported by the next update.
    virtual void play(const anim::FrameClip_t* clip, float speed = 1.0f) = 0;
    virtual void update(float seconds) = 0;
    // Position in clip->frames, and that frame's image. -1 before play().
    [[nodiscard]] virtual int frameIndex() const = 0;
    [[nodiscard]] virtual int image() const = 0;
    // kOnce reached the end of its last frame.
    [[nodiscard]] virtual bool finished() const = 0;
    // Frame events of the last update, one per call; false when there are no more.
    virtual bool nextEvent(std::string& out) = 0;
};

class IAnimation {
public:
    virtual ~IAnimation() = default;

    // --- pure calls (safe from any job) ---
    // Index of the clip by name; -1 if it does not exist.
    [[nodiscard]] virtual int findClip(const anim::SkinnedModel_t& model, std::string_view name) const = 0;
    virtual void bindPose(const anim::SkinnedModel_t& model, anim::Pose_t& out) const = 0;
    // The clip at sample.seconds, wrapped by its duration (clips loop). clip < 0 or out of range: the bind pose.
    virtual void sample(const anim::SkinnedModel_t& model, const anim::ClipSample_t& sample, anim::Pose_t& out) const = 0;
    // Per node: mix of a and b (weight 0 = a, 1 = b). out may be a or b.
    virtual void blend(const anim::Pose_t& a, const anim::Pose_t& b, float weight, anim::Pose_t& out) const = 0;
    // out = base + weight * (pose - reference): adds the difference of an additive clip to its reference pose.
    virtual void additive(const anim::Pose_t& base, const anim::Pose_t& pose, const anim::Pose_t& reference, float weight,
                          anim::Pose_t& out) const = 0;
    // Like blend, with the weight of each node multiplied by boneMask[node] (empty mask = blend). out may be a or b.
    virtual void mask(const anim::Pose_t& a, const anim::Pose_t& b, float weight, std::span<const float> boneMask,
                      anim::Pose_t& out) const = 0;
    // A bone mask: 1 for the named node and everything under it, 0 elsewhere. All zero if the name is unknown.
    [[nodiscard]] virtual std::vector<float> boneMask(const anim::SkinnedModel_t& model, std::string_view node) const = 0;
    // Resolves the hierarchy and writes node world * inverseBind per joint (model space). out.size() == joints.
    virtual void skinMatrices(const anim::SkinnedModel_t& model, const anim::Pose_t& pose, std::vector<glm::mat4>& out) const = 0;
    // sample(from), sample(to), blend(blend: 0 = from, 1 = to), skinMatrices.
    virtual void evaluate(const anim::SkinnedModel_t& model, const anim::ClipSample_t& from, const anim::ClipSample_t& to,
                          float blend, std::vector<glm::mat4>& skin) const = 0;

    // --- animators (owned by the module; destroy them before the model goes away) ---
    [[nodiscard]] virtual IAnimator* createAnimator(const anim::SkinnedModel_t* model) = 0;
    virtual void destroyAnimator(IAnimator* animator) = 0;
    // update(seconds) on every animator, in parallel on the shared pool. Returns when all are done.
    virtual void updateAll(std::span<IAnimator* const> animators, float seconds) = 0;

    // --- 2D frame players ---
    [[nodiscard]] virtual IFramePlayer* createFramePlayer() = 0;
    virtual void destroyFramePlayer(IFramePlayer* player) = 0;
};

inline constexpr char kAnimationInterface[] = "Animation001";

}  // namespace zigzag
