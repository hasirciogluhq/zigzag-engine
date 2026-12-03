#include "engine/interface/i_audio.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_threads.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <thread>
#include <vector>

namespace {

using namespace zigzag;

void put(std::vector<uint8_t>& out, uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) {
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
    }
}

// One second of a quiet 440 Hz tone: 16-bit mono PCM in a WAV container.
std::vector<uint8_t> makeWav() {
    constexpr uint32_t kRate = 8000;
    std::vector<uint8_t> wav = {'R', 'I', 'F', 'F'};
    put(wav, 36 + kRate * 2, 4);
    wav.insert(wav.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put(wav, 16, 4);         // fmt chunk size
    put(wav, 1, 2);          // PCM
    put(wav, 1, 2);          // channels
    put(wav, kRate, 4);
    put(wav, kRate * 2, 4);  // bytes per second
    put(wav, 2, 2);          // block align
    put(wav, 16, 2);         // bits per sample
    wav.insert(wav.end(), {'d', 'a', 't', 'a'});
    put(wav, kRate * 2, 4);
    for (uint32_t i = 0; i < kRate; ++i) {
        const double sample = std::sin(2.0 * std::numbers::pi * 440.0 * i / kRate) * 300.0;
        put(wav, static_cast<uint16_t>(static_cast<int16_t>(sample)), 2);
    }
    return wav;
}

bool writeBytes(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return file.good();
}

class Audio : public testing::Test {
protected:
    void SetUp() override {
        audio = e2e::interfaceOf<IAudio>("audio", kAudioInterface);
        ASSERT_NE(audio, nullptr);
        ASSERT_NE(e2e::files(), nullptr);
        ASSERT_NE(e2e::threads(), nullptr);
        if (!audio->initialize()) {
            GTEST_SKIP() << "no audio device";
        }
        folder = std::filesystem::temp_directory_path() / "zigzag_audio_test";
        std::filesystem::remove_all(folder);
        std::filesystem::create_directories(folder / "sounds");
        ASSERT_TRUE(e2e::files()->mount(folder, {.priority = 100}));
    }

    void TearDown() override {
        if (audio != nullptr) {
            audio->shutdown();
        }
        if (!folder.empty()) {
            std::ignore = e2e::files()->unmount(folder);
            std::filesystem::remove_all(folder);
        }
    }

    // Lets the read job finish and its result reach the main thread.
    bool pumpUntilPlaying(uint32_t count) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < end) {
            e2e::threads()->pumpMain();
            if (audio->playing() == count) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }

    void pumpFor(std::chrono::milliseconds time) {
        const auto end = std::chrono::steady_clock::now() + time;
        while (std::chrono::steady_clock::now() < end) {
            e2e::threads()->pumpMain();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    IAudio* audio = nullptr;
    std::filesystem::path folder;
};

TEST_F(Audio, PlaysAFileFromItsBytes) {
    ASSERT_TRUE(writeBytes(folder / "sounds" / "tone.wav", makeWav()));
    EXPECT_EQ(audio->playing(), 0u);
    audio->playFile("sounds/tone.wav");
    EXPECT_TRUE(pumpUntilPlaying(1)) << "the sound starts once its bytes have been read";
}

TEST_F(Audio, AMissingOrBrokenFilePlaysNothing) {
    const std::vector<uint8_t> junk = {'n', 'o', 't', ' ', 'a', ' ', 's', 'o', 'u', 'n', 'd'};
    ASSERT_TRUE(writeBytes(folder / "sounds" / "broken.wav", junk));
    audio->playFile("sounds/missing.wav");
    audio->playFile("sounds/broken.wav");
    pumpFor(std::chrono::milliseconds(200));
    EXPECT_EQ(audio->playing(), 0u);
}

// The read may end after the module was shut down: its result is dropped.
TEST_F(Audio, ShutdownWhileAFileIsBeingReadIsSafe) {
    ASSERT_TRUE(writeBytes(folder / "sounds" / "tone.wav", makeWav()));
    audio->playFile("sounds/tone.wav");
    audio->shutdown();
    pumpFor(std::chrono::milliseconds(100));
    EXPECT_EQ(audio->playing(), 0u);
}

TEST_F(Audio, TonesCountAsPlaying) {
    EXPECT_TRUE(audio->initialize()) << "a second call: already running";
    audio->playTone(440.0f, 0.5f, 0.0f);
    EXPECT_EQ(audio->playing(), 1u);
    audio->shutdown();
    EXPECT_EQ(audio->playing(), 0u);
}

}  // namespace
