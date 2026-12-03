#pragma once

#include "engine/audio/api.hpp"
#include "engine/interface/i_audio.hpp"

#include <list>
#include <memory>

namespace zigzag {

// miniaudio wrapper. Interface: IAudio (Audio001).
class AUDIO_API CAudioSystem final : public IAudio {
public:
    CAudioSystem();
    ~CAudioSystem() override;

    [[nodiscard]] bool initialize() override;
    void shutdown() override;
    void playTone(float frequencyHz, float seconds, float volume) override;
    void playFile(const std::string& path) override;
    [[nodiscard]] uint32_t playing() const override;

private:
    struct Impl_t;  // keep miniaudio types out of the header
    std::shared_ptr<Impl_t> m_impl;  // shared: a file read that ends after shutdown must find nothing
};

}  // namespace zigzag
