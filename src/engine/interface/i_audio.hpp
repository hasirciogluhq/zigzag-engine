#pragma once

#include <cstdint>
#include <string>

namespace zigzag {

// audio.dll interface (miniaudio). If there is no audio device, initialize returns false and the game continues silently.
class IAudio {
public:
    virtual ~IAudio() = default;
    [[nodiscard]] virtual bool initialize() = 0;
    virtual void shutdown() = 0;
    // Generated sound: needs no file (test / feedback sounds).
    virtual void playTone(float frequencyHz, float seconds, float volume) = 0;
    // Plays a sound file (wav, mp3, flac) through files.dll: "sounds/shot.wav", in a folder or a pack. The bytes are
    // read on a worker; the sound starts at the next IThreads::pumpMain(). A missing or broken file is logged.
    virtual void playFile(const std::string& path) = 0;
    // Sounds that are playing now.
    [[nodiscard]] virtual uint32_t playing() const = 0;
};

inline constexpr char kAudioInterface[] = "Audio001";

}  // namespace zigzag
