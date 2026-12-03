#include "engine/animation/animator.hpp"
#include "engine/animation/api.hpp"
#include "engine/animation/pose.hpp"
#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_animation.hpp"

#include <algorithm>
#include <memory>

namespace zigzag {
namespace {

constexpr float kMinFrameSeconds = 0.001f;  // a frame shorter than this still lasts this long
constexpr int kMaxFramesPerUpdate = 10000;

// 2D frame playback: loop, ping-pong or once, with an event each time a frame that has one is entered.
class CFramePlayer final : public IFramePlayer {
public:
    void play(const anim::FrameClip_t* clip, float speed) override {
        m_clip = clip;
        m_speed = std::max(speed, 0.0f);
        m_index = clip != nullptr && !clip->frames.empty() ? 0 : -1;
        m_elapsed = 0.0f;
        m_direction = 1;
        m_finished = false;
        m_startPending = m_index >= 0;
    }

    void update(float seconds) override {
        m_events.clear();
        m_nextEvent = 0;
        if (m_index < 0) {
            return;
        }
        if (m_startPending) {
            m_startPending = false;
            enter(0);
        }
        m_elapsed += std::max(seconds, 0.0f) * m_speed;
        for (int steps = 0; !m_finished && steps < kMaxFramesPerUpdate; ++steps) {
            const float duration = std::max(m_clip->frames[static_cast<std::size_t>(m_index)].duration, kMinFrameSeconds);
            if (m_elapsed < duration) {
                break;
            }
            m_elapsed -= duration;
            step();
        }
    }

    [[nodiscard]] int frameIndex() const override { return m_index; }
    [[nodiscard]] int image() const override { return m_index >= 0 ? m_clip->frames[static_cast<std::size_t>(m_index)].image : -1; }
    [[nodiscard]] bool finished() const override { return m_finished; }

    bool nextEvent(std::string& out) override {
        if (m_nextEvent >= m_events.size()) {
            return false;
        }
        out = m_events[m_nextEvent++];
        return true;
    }

private:
    void enter(int index) {
        m_index = index;
        const std::string& event = m_clip->frames[static_cast<std::size_t>(index)].event;
        if (!event.empty()) {
            m_events.push_back(event);
        }
    }

    void step() {
        const int count = static_cast<int>(m_clip->frames.size());
        switch (m_clip->mode) {
        case anim::EFrameLoop::kLoop:
            enter((m_index + 1) % count);
            break;
        case anim::EFrameLoop::kOnce:
            if (m_index + 1 < count) {
                enter(m_index + 1);
            } else {
                m_finished = true;
                m_elapsed = 0.0f;
            }
            break;
        case anim::EFrameLoop::kPingPong:
            if (count == 1) {
                enter(0);
                break;
            }
            if (m_index + m_direction < 0 || m_index + m_direction >= count) {
                m_direction = -m_direction;
            }
            enter(m_index + m_direction);
            break;
        }
    }

    const anim::FrameClip_t* m_clip = nullptr;
    float m_speed = 1.0f;
    int m_index = -1;
    float m_elapsed = 0.0f;
    int m_direction = 1;
    bool m_finished = false;
    bool m_startPending = false;
    std::vector<std::string> m_events;
    std::size_t m_nextEvent = 0;
};

// Animation001.
class CAnimation final : public IAnimation {
public:
    [[nodiscard]] int findClip(const anim::SkinnedModel_t& model, std::string_view name) const override {
        return anim::findClip(model, name);
    }
    void bindPose(const anim::SkinnedModel_t& model, anim::Pose_t& out) const override { anim::bindPose(model, out); }
    void sample(const anim::SkinnedModel_t& model, const anim::ClipSample_t& sample, anim::Pose_t& out) const override {
        anim::sample(model, sample, out);
    }
    void blend(const anim::Pose_t& a, const anim::Pose_t& b, float weight, anim::Pose_t& out) const override {
        anim::blend(a, b, weight, out);
    }
    void additive(const anim::Pose_t& base, const anim::Pose_t& pose, const anim::Pose_t& reference, float weight,
                  anim::Pose_t& out) const override {
        anim::additive(base, pose, reference, weight, out);
    }
    void mask(const anim::Pose_t& a, const anim::Pose_t& b, float weight, std::span<const float> boneMask, anim::Pose_t& out) const override {
        anim::mask(a, b, weight, boneMask, out);
    }
    [[nodiscard]] std::vector<float> boneMask(const anim::SkinnedModel_t& model, std::string_view node) const override {
        return anim::boneMask(model, node);
    }
    void skinMatrices(const anim::SkinnedModel_t& model, const anim::Pose_t& pose, std::vector<glm::mat4>& out) const override {
        anim::skinMatrices(model, pose, out);
    }
    void evaluate(const anim::SkinnedModel_t& model, const anim::ClipSample_t& from, const anim::ClipSample_t& to, float blend,
                  std::vector<glm::mat4>& skin) const override {
        anim::evaluate(model, from, to, blend, skin);
    }

    [[nodiscard]] IAnimator* createAnimator(const anim::SkinnedModel_t* model) override {
        if (model == nullptr) {
            ZIGZAG_LOG_WARN("animation", "createAnimator: no model");
            return nullptr;
        }
        m_animators.push_back(std::make_unique<CAnimator>(model));
        return m_animators.back().get();
    }

    void destroyAnimator(IAnimator* animator) override {
        std::erase_if(m_animators, [&](const std::unique_ptr<CAnimator>& owned) { return owned.get() == animator; });
    }

    void updateAll(std::span<IAnimator* const> animators, float seconds) override {
        threading::forEach(static_cast<uint32_t>(animators.size()), [&](uint32_t index) {
            if (animators[index] != nullptr) {
                animators[index]->update(seconds);
            }
        });
    }

    [[nodiscard]] IFramePlayer* createFramePlayer() override {
        m_framePlayers.push_back(std::make_unique<CFramePlayer>());
        return m_framePlayers.back().get();
    }

    void destroyFramePlayer(IFramePlayer* player) override {
        std::erase_if(m_framePlayers, [&](const std::unique_ptr<CFramePlayer>& owned) { return owned.get() == player; });
    }

private:
    std::vector<std::unique_ptr<CAnimator>> m_animators;
    std::vector<std::unique_ptr<CFramePlayer>> m_framePlayers;
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CAnimation, IAnimation, kAnimationInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
