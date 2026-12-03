#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include "engine/audio/audio_system.hpp"

#include "engine/interface/i_files.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"

#include <algorithm>
#include <vector>

namespace zigzag {

struct CAudioSystem::Impl_t {
    struct Tone_t {
        ma_waveform wave;
        ma_sound sound;
    };
    // A sound file decoded from its bytes (so a file inside a pack plays like one in a folder).
    struct File_t {
        std::vector<uint8_t> bytes;  // the decoder reads from these while the sound lives
        ma_decoder decoder;
        ma_sound sound;
    };

    ma_engine engine;
    bool ready = false;
    std::list<std::unique_ptr<Tone_t>> tones;  // finished ones are cleaned up on the next play
    std::list<std::unique_ptr<File_t>> files;

    void dropFinished() {
        std::erase_if(tones, [](auto& tone) {
            if (ma_sound_is_playing(&tone->sound) != 0) {
                return false;
            }
            ma_sound_uninit(&tone->sound);
            return true;
        });
        std::erase_if(files, [](auto& file) {
            if (ma_sound_is_playing(&file->sound) != 0) {
                return false;
            }
            ma_sound_uninit(&file->sound);
            ma_decoder_uninit(&file->decoder);
            return true;
        });
    }

    // Main thread: the bytes of a sound file have arrived.
    void start(const std::string& path, ReadResult_t& bytes) {
        if (!ready) {
            return;
        }
        if (!bytes) {
            ZIGZAG_LOG_WARN("audio", "{}", bytes.error());
            return;
        }
        dropFinished();
        auto file = std::make_unique<File_t>();
        file->bytes = std::move(*bytes);
        if (ma_decoder_init_memory(file->bytes.data(), file->bytes.size(), nullptr, &file->decoder) != MA_SUCCESS) {
            ZIGZAG_LOG_WARN("audio", "not a sound file: {}", path);
            return;
        }
        if (ma_sound_init_from_data_source(&engine, &file->decoder, 0, nullptr, &file->sound) != MA_SUCCESS) {
            ma_decoder_uninit(&file->decoder);
            return;
        }
        ma_sound_start(&file->sound);
        files.push_back(std::move(file));
    }
};

CAudioSystem::CAudioSystem() : m_impl(std::make_shared<Impl_t>()) {}

CAudioSystem::~CAudioSystem() {
    shutdown();
}

bool CAudioSystem::initialize() {
    if (m_impl->ready) {
        return true;
    }
    if (ma_engine_init(nullptr, &m_impl->engine) != MA_SUCCESS) {
        ZIGZAG_LOG_WARN("audio", "audio device could not be opened, continuing silently");
        return false;
    }
    m_impl->ready = true;
    return true;
}

void CAudioSystem::shutdown() {
    if (!m_impl->ready) {
        return;
    }
    for (auto& tone : m_impl->tones) {
        ma_sound_uninit(&tone->sound);
    }
    m_impl->tones.clear();
    for (auto& file : m_impl->files) {
        ma_sound_uninit(&file->sound);
        ma_decoder_uninit(&file->decoder);
    }
    m_impl->files.clear();
    ma_engine_uninit(&m_impl->engine);
    m_impl->ready = false;
}

void CAudioSystem::playTone(float frequencyHz, float seconds, float volume) {
    if (!m_impl->ready) {
        return;
    }
    m_impl->dropFinished();

    auto tone = std::make_unique<Impl_t::Tone_t>();
    const ma_waveform_config config = ma_waveform_config_init(
        ma_format_f32, ma_engine_get_channels(&m_impl->engine), ma_engine_get_sample_rate(&m_impl->engine),
        ma_waveform_type_square, 1.0, frequencyHz);
    if (ma_waveform_init(&config, &tone->wave) != MA_SUCCESS ||
        ma_sound_init_from_data_source(&m_impl->engine, &tone->wave, 0, nullptr, &tone->sound) != MA_SUCCESS) {
        return;
    }
    ma_sound_set_volume(&tone->sound, volume);
    const auto now = ma_engine_get_time_in_milliseconds(&m_impl->engine);
    ma_sound_set_stop_time_in_milliseconds(&tone->sound, now + static_cast<ma_uint64>(seconds * 1000.0f));
    ma_sound_start(&tone->sound);
    m_impl->tones.push_back(std::move(tone));
}

void CAudioSystem::playFile(const std::string& path) {
    if (!m_impl->ready) {
        return;
    }
    // The read runs on a worker; the sound starts on the main thread at the next pumpMain(). The module may be shut
    // down or gone by then, hence the weak pointer.
    auto bytes = std::make_shared<ReadResult_t>();
    threading::runThen([bytes, path] { *bytes = files::read(path); },
                       [impl = std::weak_ptr<Impl_t>(m_impl), bytes, path] {
                           if (const std::shared_ptr<Impl_t> alive = impl.lock()) {
                               alive->start(path, *bytes);
                           }
                       });
}

uint32_t CAudioSystem::playing() const {
    if (!m_impl->ready) {
        return 0;
    }
    const auto tones = std::ranges::count_if(m_impl->tones, [](const auto& tone) { return ma_sound_is_playing(&tone->sound) != 0; });
    const auto files = std::ranges::count_if(m_impl->files, [](const auto& file) { return ma_sound_is_playing(&file->sound) != 0; });
    return static_cast<uint32_t>(tones + files);
}

}  // namespace zigzag
