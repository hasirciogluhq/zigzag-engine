#include "engine/interface/i_compression.hpp"
#include "engine/interface/i_threads.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <random>
#include <string>
#include <string_view>

namespace {

using namespace zigzag;

constexpr std::array kCodecs{ECompression::kZstd, ECompression::kLz4, ECompression::kGzip, ECompression::kZlib, ECompression::kBrotli};
constexpr std::size_t kLimit = 64 * 1024 * 1024;

std::string nameOf(ECompression codec) {
    switch (codec) {
        case ECompression::kZstd: return "zstd";
        case ECompression::kLz4: return "lz4";
        case ECompression::kGzip: return "gzip";
        case ECompression::kZlib: return "zlib";
        case ECompression::kBrotli: return "brotli";
    }
    return "?";
}

// Text-like data that compresses well, but not to nothing.
std::vector<uint8_t> sampleData(std::size_t size, uint32_t seed = 1) {
    std::mt19937 random(seed);
    constexpr std::array<std::string_view, 8> kWords{"player ", "moves ", "to ", "the ", "left ", "jumps ", "health=100 ", "ammo=30\n"};
    std::vector<uint8_t> data;
    while (data.size() < size) {
        const std::string_view word = kWords[random() % kWords.size()];
        data.insert(data.end(), word.begin(), word.end());
    }
    data.resize(size);
    return data;
}

std::vector<uint8_t> randomData(std::size_t size) {
    std::mt19937 random(7);
    std::vector<uint8_t> data(size);
    for (uint8_t& byte : data) {
        byte = static_cast<uint8_t>(random());
    }
    return data;
}

class Compression : public testing::Test {
protected:
    void SetUp() override { ASSERT_NE(compression, nullptr); }
    ICompression* compression = e2e::interfaceOf<ICompression>("compression", kCompressionInterface);
};

TEST_F(Compression, EveryCodecRoundTripsAtItsLevels) {
    const std::vector<uint8_t> input = sampleData(100 * 1024);
    for (const ECompression codec : kCodecs) {
        const CompressionLevels_t range = compression->levels(codec);
        EXPECT_LE(range.min, range.standard) << nameOf(codec);
        EXPECT_LE(range.standard, range.max) << nameOf(codec);
        for (const int level : {range.min, range.standard, range.max, kCompressionDefaultLevel}) {
            const auto packed = compression->compress(codec, input, level);
            ASSERT_TRUE(packed) << nameOf(codec) << " level " << level << ": " << packed.error();
            if (level != range.min) {  // gzip / zlib level 0 only stores
                EXPECT_LT(packed->size(), input.size()) << nameOf(codec) << " level " << level;
            }
            const auto unpacked = compression->decompress(codec, *packed, input.size());
            ASSERT_TRUE(unpacked) << nameOf(codec) << " level " << level << ": " << unpacked.error();
            EXPECT_EQ(*unpacked, input) << nameOf(codec) << " level " << level;
        }
        EXPECT_FALSE(compression->compress(codec, input, range.max + 1)) << nameOf(codec);
        EXPECT_FALSE(compression->compress(codec, input, range.min - 1)) << nameOf(codec);
    }
}

TEST_F(Compression, EmptyAndLargeInputs) {
    const std::vector<uint8_t> large = sampleData(8 * 1024 * 1024);
    for (const ECompression codec : kCodecs) {
        const auto packedEmpty = compression->compress(codec, {});
        ASSERT_TRUE(packedEmpty) << nameOf(codec);
        EXPECT_FALSE(packedEmpty->empty()) << nameOf(codec) << ": an empty input still gives a valid frame";
        const auto unpackedEmpty = compression->decompress(codec, *packedEmpty, 0);
        ASSERT_TRUE(unpackedEmpty) << nameOf(codec) << ": " << unpackedEmpty.error();
        EXPECT_TRUE(unpackedEmpty->empty());

        const auto packed = compression->compress(codec, large);
        ASSERT_TRUE(packed) << nameOf(codec);
        const auto unpacked = compression->decompress(codec, *packed, large.size());
        ASSERT_TRUE(unpacked) << nameOf(codec) << ": " << unpacked.error();
        EXPECT_EQ(*unpacked, large) << nameOf(codec);
    }
}

TEST_F(Compression, IncompressibleDataStaysWithinTheBound) {
    const std::vector<uint8_t> input = randomData(300 * 1024);
    for (const ECompression codec : kCodecs) {
        const auto packed = compression->compress(codec, input);
        ASSERT_TRUE(packed) << nameOf(codec);
        EXPECT_LE(packed->size(), compression->bound(codec, input.size())) << nameOf(codec);
        EXPECT_GE(compression->bound(codec, input.size()), input.size()) << nameOf(codec);
        const auto unpacked = compression->decompress(codec, *packed, input.size());
        ASSERT_TRUE(unpacked) << nameOf(codec);
        EXPECT_EQ(*unpacked, input) << nameOf(codec);
    }
}

TEST_F(Compression, CorruptInputFailsCleanly) {
    const std::vector<uint8_t> input = sampleData(50 * 1024);
    const std::vector<uint8_t> garbage = randomData(1000);
    for (const ECompression codec : kCodecs) {
        EXPECT_FALSE(compression->decompress(codec, garbage, kLimit)) << nameOf(codec) << ": random bytes";
        EXPECT_FALSE(compression->decompress(codec, {}, kLimit)) << nameOf(codec) << ": nothing";

        const auto packed = compression->compress(codec, input);
        ASSERT_TRUE(packed);
        const std::vector<uint8_t> cut(packed->begin(), packed->begin() + static_cast<std::ptrdiff_t>(packed->size() / 2));
        EXPECT_FALSE(compression->decompress(codec, cut, kLimit)) << nameOf(codec) << ": cut in half";

        std::vector<uint8_t> trailing = *packed;
        trailing.insert(trailing.end(), garbage.begin(), garbage.begin() + 16);
        EXPECT_FALSE(compression->decompress(codec, trailing, kLimit)) << nameOf(codec) << ": garbage after the end";

        // A flipped byte in the middle: an error or (for codecs without a checksum) different bytes, never a crash.
        std::vector<uint8_t> flipped = *packed;
        flipped[flipped.size() / 2] ^= 0x55;
        const auto result = compression->decompress(codec, flipped, kLimit);
        EXPECT_TRUE(!result || *result != input) << nameOf(codec);
    }
}

TEST_F(Compression, MaxOutputStopsABomb) {
    const std::vector<uint8_t> zeros(16 * 1024 * 1024, 0);
    for (const ECompression codec : kCodecs) {
        const auto bomb = compression->compress(codec, zeros);
        ASSERT_TRUE(bomb) << nameOf(codec);
        EXPECT_LT(bomb->size(), zeros.size() / 100) << nameOf(codec);

        const auto stopped = compression->decompress(codec, *bomb, 1024 * 1024);
        ASSERT_FALSE(stopped) << nameOf(codec);
        EXPECT_NE(stopped.error().find("maxOutput"), std::string::npos) << nameOf(codec) << ": " << stopped.error();
        EXPECT_FALSE(compression->decompress(codec, *bomb, zeros.size() - 1)) << nameOf(codec) << ": one byte too many";
        EXPECT_TRUE(compression->decompress(codec, *bomb, zeros.size())) << nameOf(codec) << ": exactly the limit";
        EXPECT_FALSE(compression->decompressAny(*bomb, 1024)) << nameOf(codec);
    }
}

TEST_F(Compression, DetectNamesEachFormat) {
    const std::vector<uint8_t> input = sampleData(4096);
    for (const ECompression codec : kCodecs) {
        for (const auto& bytes : {input, std::vector<uint8_t>{}}) {
            const auto packed = compression->compress(codec, bytes);
            ASSERT_TRUE(packed);
            if (codec == ECompression::kBrotli) {
                EXPECT_FALSE(compression->detect(*packed)) << "Brotli has no magic bytes";
            } else {
                EXPECT_EQ(compression->detect(*packed), codec) << nameOf(codec);
            }
            const auto unpacked = compression->decompressAny(*packed, bytes.size());
            ASSERT_TRUE(unpacked) << nameOf(codec) << ": " << unpacked.error();
            EXPECT_EQ(*unpacked, bytes) << nameOf(codec);
        }
    }
    const std::string plain = "just some text";
    EXPECT_FALSE(compression->detect({reinterpret_cast<const uint8_t*>(plain.data()), plain.size()}));
    EXPECT_FALSE(compression->detect({}));
}

TEST_F(Compression, AStreamGivesTheSameDataInPieces) {
    const std::vector<uint8_t> input = sampleData(1024 * 1024 + 123);
    const std::size_t piece = 10000;
    for (const ECompression codec : kCodecs) {
        ICompressionStream* compressor = compression->createCompressor(codec);
        ASSERT_NE(compressor, nullptr) << nameOf(codec);
        std::vector<uint8_t> packed;
        for (std::size_t pos = 0; pos < input.size(); pos += piece) {
            const auto chunk = compressor->write(std::span{input}.subspan(pos, std::min(piece, input.size() - pos)));
            ASSERT_TRUE(chunk) << nameOf(codec);
            packed.insert(packed.end(), chunk->begin(), chunk->end());
        }
        const auto tail = compressor->finish();
        ASSERT_TRUE(tail) << nameOf(codec);
        packed.insert(packed.end(), tail->begin(), tail->end());
        EXPECT_FALSE(compressor->write(input)) << nameOf(codec) << ": a finished stream takes nothing more";
        compression->destroy(compressor);

        // The streamed bytes decompress in one call...
        const auto whole = compression->decompress(codec, packed, input.size());
        ASSERT_TRUE(whole) << nameOf(codec) << ": " << whole.error();
        EXPECT_EQ(*whole, input) << nameOf(codec);

        // ...and through a decompressor fed in small, odd-sized pieces.
        ICompressionStream* decompressor = compression->createDecompressor(codec, input.size());
        ASSERT_NE(decompressor, nullptr) << nameOf(codec);
        std::vector<uint8_t> unpacked;
        for (std::size_t pos = 0; pos < packed.size(); pos += 777) {
            const auto chunk = decompressor->write(std::span{packed}.subspan(pos, std::min<std::size_t>(777, packed.size() - pos)));
            ASSERT_TRUE(chunk) << nameOf(codec) << ": " << chunk.error();
            unpacked.insert(unpacked.end(), chunk->begin(), chunk->end());
        }
        const auto rest = decompressor->finish();
        ASSERT_TRUE(rest) << nameOf(codec) << ": " << rest.error();
        unpacked.insert(unpacked.end(), rest->begin(), rest->end());
        compression->destroy(decompressor);
        EXPECT_EQ(unpacked, input) << nameOf(codec);

        // A decompressor whose input stops early says so at finish(), and its limit covers the whole stream.
        ICompressionStream* early = compression->createDecompressor(codec, input.size());
        ASSERT_TRUE(early->write(std::span{packed}.first(packed.size() / 2)));
        EXPECT_FALSE(early->finish()) << nameOf(codec);
        compression->destroy(early);

        ICompressionStream* limited = compression->createDecompressor(codec, input.size() / 2);
        bool stopped = false;
        for (std::size_t pos = 0; pos < packed.size() && !stopped; pos += 777) {
            stopped = !limited->write(std::span{packed}.subspan(pos, std::min<std::size_t>(777, packed.size() - pos)));
        }
        EXPECT_TRUE(stopped || !limited->finish()) << nameOf(codec);
        compression->destroy(limited);
    }
    EXPECT_EQ(compression->createCompressor(ECompression::kGzip, 99), nullptr);
}

TEST_F(Compression, ADictionaryShrinksManySmallSimilarInputs) {
    std::vector<std::vector<uint8_t>> samples;
    for (uint32_t i = 0; i < 2000; ++i) {
        const std::string text = "{\"type\":\"snapshot\",\"tick\":" + std::to_string(1000 + i * 3) + ",\"player\":{\"id\":" +
                                 std::to_string(i % 64) + ",\"health\":" + std::to_string(i % 100) +
                                 ",\"position\":[12.5,0.0,-3.25],\"weapon\":\"rifle\",\"state\":\"running\"}}";
        samples.emplace_back(text.begin(), text.end());
    }
    const auto dictionary = compression->trainDictionary(samples, 4096);
    ASSERT_TRUE(dictionary) << dictionary.error();
    EXPECT_FALSE(dictionary->empty());
    EXPECT_LE(dictionary->size(), 4096u);

    std::size_t plain = 0;
    std::size_t withDictionary = 0;
    for (std::size_t i = 0; i < samples.size(); i += 10) {
        const auto alone = compression->compress(ECompression::kZstd, samples[i]);
        const auto shared = compression->compressWith(*dictionary, samples[i]);
        ASSERT_TRUE(alone && shared);
        plain += alone->size();
        withDictionary += shared->size();

        const auto unpacked = compression->decompressWith(*dictionary, *shared, samples[i].size());
        ASSERT_TRUE(unpacked) << unpacked.error();
        EXPECT_EQ(*unpacked, samples[i]);
        EXPECT_FALSE(compression->decompress(ECompression::kZstd, *shared, kLimit)) << "needs its dictionary";
        EXPECT_FALSE(compression->decompressWith(*dictionary, *shared, samples[i].size() - 1)) << "maxOutput holds here too";
    }
    EXPECT_LT(withDictionary, plain * 2 / 3) << "a dictionary must clearly shrink small packets";

    EXPECT_FALSE(compression->trainDictionary({}, 4096)) << "nothing to learn from";
}

TEST_F(Compression, CallsFromManyJobsAtOnce) {
    ASSERT_NE(e2e::threads(), nullptr);
    constexpr uint32_t kJobs = 64;
    std::atomic<uint32_t> good = 0;
    threading::forEach(kJobs, [&](uint32_t index) {
        const ECompression codec = kCodecs[index % kCodecs.size()];
        const std::vector<uint8_t> input = sampleData(64 * 1024 + index, index);
        const auto packed = compression->compress(codec, input);
        if (!packed) {
            return;
        }
        const auto unpacked = compression->decompressAny(*packed, input.size());
        if (unpacked && *unpacked == input) {
            good.fetch_add(1);
        }
    });
    EXPECT_EQ(good.load(), kJobs);
}

}  // namespace
