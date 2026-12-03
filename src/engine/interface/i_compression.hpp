#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace zigzag {

// compression.dll interface: one door to ready-made codecs (nothing here is home-made).
//   kZstd    the default: best ratio per millisecond; the only one with dictionaries
//   kLz4     fastest, for per-frame data (LZ4 frame format)
//   kGzip    interchange with other tools (.gz)
//   kZlib    zlib-wrapped deflate (interchange, PNG-style data)
//   kBrotli  web-style assets
// Every call is stateless and safe from any thread or job. A stream object belongs to one thread at a time.
// Every decompression takes maxOutput: output larger than that is an error, so hostile input cannot expand without limit.

enum class ECompression : uint8_t { kZstd, kLz4, kGzip, kZlib, kBrotli };

// Pass as `level` for the codec's standard level.
inline constexpr int kCompressionDefaultLevel = std::numeric_limits<int>::min();

// Valid levels of a codec: min is the fastest, max the smallest output.
struct CompressionLevels_t {
    int min = 0;
    int standard = 0;
    int max = 0;
};

using CompressionResult_t = std::expected<std::vector<uint8_t>, std::string>;

// A compressor or decompressor for data that arrives in pieces. Concatenating everything write() and finish()
// return gives the same result as one compress / decompress call. After an error every call returns that error.
class ICompressionStream {
public:
    virtual ~ICompressionStream() = default;

    // Feeds the next chunk; returns the output that is ready (often empty).
    [[nodiscard]] virtual CompressionResult_t write(std::span<const uint8_t> chunk) = 0;
    // Ends the stream and returns the rest. A decompressor fails here if the compressed data stopped early.
    [[nodiscard]] virtual CompressionResult_t finish() = 0;
};

class ICompression {
public:
    virtual ~ICompression() = default;

    // level: within levels(codec), or kCompressionDefaultLevel. Empty input gives a valid (small) result.
    [[nodiscard]] virtual CompressionResult_t compress(ECompression codec, std::span<const uint8_t> bytes,
                                                       int level = kCompressionDefaultLevel) const = 0;
    // Error: corrupt, truncated or trailing data, the wrong codec, or more than maxOutput bytes.
    [[nodiscard]] virtual CompressionResult_t decompress(ECompression codec, std::span<const uint8_t> bytes,
                                                         std::size_t maxOutput) const = 0;
    // The codec by its magic bytes. Brotli has none: nullopt for Brotli data (and for anything unknown).
    [[nodiscard]] virtual std::optional<ECompression> detect(std::span<const uint8_t> bytes) const = 0;
    // decompress with the codec detect() names; Brotli when it names none.
    [[nodiscard]] virtual CompressionResult_t decompressAny(std::span<const uint8_t> bytes, std::size_t maxOutput) const = 0;

    [[nodiscard]] virtual CompressionLevels_t levels(ECompression codec) const = 0;
    // Largest possible compress() output for `size` input bytes (Brotli: for levels 2 and above).
    [[nodiscard]] virtual std::size_t bound(ECompression codec, std::size_t size) const = 0;

    // zstd dictionaries: many small, similar inputs (packets, small asset files) compress far better with one.
    // Train once from typical samples (a few hundred or more), ship the dictionary, use it on both ends.
    [[nodiscard]] virtual CompressionResult_t trainDictionary(std::span<const std::vector<uint8_t>> samples,
                                                              std::size_t maxSize) const = 0;
    [[nodiscard]] virtual CompressionResult_t compressWith(std::span<const uint8_t> dictionary, std::span<const uint8_t> bytes,
                                                           int level = kCompressionDefaultLevel) const = 0;
    [[nodiscard]] virtual CompressionResult_t decompressWith(std::span<const uint8_t> dictionary, std::span<const uint8_t> bytes,
                                                             std::size_t maxOutput) const = 0;

    // Streams for large data. nullptr: a level outside levels(codec), or out of memory. Give each one back to destroy().
    [[nodiscard]] virtual ICompressionStream* createCompressor(ECompression codec, int level = kCompressionDefaultLevel) const = 0;
    // maxOutput limits the total of all output of the stream.
    [[nodiscard]] virtual ICompressionStream* createDecompressor(ECompression codec, std::size_t maxOutput) const = 0;
    virtual void destroy(ICompressionStream* stream) const = 0;
};

inline constexpr char kCompressionInterface[] = "Compression001";

}  // namespace zigzag
