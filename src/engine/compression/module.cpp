#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_compression.hpp"

#include <algorithm>
#include <initializer_list>
#include <memory>

#include <brotli/decode.h>
#include <brotli/encode.h>
#include <lz4frame.h>
#include <zdict.h>
#include <zlib.h>
#include <zstd.h>

namespace zigzag {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr std::size_t kChunkSize = 64 * 1024;
constexpr std::size_t kZlibPiece = 1u << 30;  // zlib counts in 32 bits: large input is fed in pieces
constexpr int kZlibWindow = 15;
constexpr int kGzipWindow = 15 + 16;
constexpr int kBrotliStandard = 6;  // Brotli's own default (11) is far too slow for a game
constexpr char kTooLarge[] = "output is larger than maxOutput";
constexpr char kEndsEarly[] = "compressed data ends early";
constexpr char kTrailing[] = "data after the end of the compressed data";

// Libraries may refuse a null pointer even for zero bytes.
const uint8_t* dataOf(std::span<const uint8_t> bytes) {
    static constexpr uint8_t kNothing = 0;
    return bytes.empty() ? &kNothing : bytes.data();
}

// Shared by every codec: error state, the output buffer and the maxOutput limit.
class CStream : public ICompressionStream {
public:
    CStream() = default;
    CStream(const CStream&) = delete;
    CStream& operator=(const CStream&) = delete;

    [[nodiscard]] CompressionResult_t write(std::span<const uint8_t> chunk) final { return run(chunk, false); }
    [[nodiscard]] CompressionResult_t finish() final { return run({}, true); }
    [[nodiscard]] bool failed() const { return !m_error.empty(); }

protected:
    // One step of the codec. Returns an error text, empty when all went well.
    virtual std::string step(std::span<const uint8_t> in, bool end, Bytes& out) = 0;

    // Moves the first `size` bytes of m_buffer to out. false once the total output passes the limit.
    bool take(Bytes& out, std::size_t size) {
        m_total += size;
        if (m_total > m_maxOutput) {
            return false;
        }
        out.insert(out.end(), m_buffer.begin(), m_buffer.begin() + static_cast<std::ptrdiff_t>(size));
        return true;
    }

    Bytes m_buffer = Bytes(kChunkSize);
    std::size_t m_maxOutput = std::numeric_limits<std::size_t>::max();
    std::string m_error;

private:
    CompressionResult_t run(std::span<const uint8_t> in, bool end) {
        if (failed()) {
            return std::unexpected(m_error);
        }
        if (m_finished) {
            return std::unexpected(std::string{"the stream is finished"});
        }
        Bytes out;
        m_error = step(in, end, out);
        if (failed()) {
            return std::unexpected(m_error);
        }
        m_finished = end;
        return out;
    }

    std::size_t m_total = 0;
    bool m_finished = false;
};

// --- zstd ---

class CZstdEncoder final : public CStream {
public:
    CZstdEncoder(int level, std::span<const uint8_t> dictionary, unsigned long long size) : m_ctx(ZSTD_createCCtx()) {
        if (m_ctx == nullptr || ZSTD_isError(ZSTD_CCtx_setParameter(m_ctx, ZSTD_c_compressionLevel, level)) ||
            ZSTD_isError(ZSTD_CCtx_setPledgedSrcSize(m_ctx, size)) ||
            (!dictionary.empty() && ZSTD_isError(ZSTD_CCtx_loadDictionary(m_ctx, dictionary.data(), dictionary.size())))) {
            m_error = "zstd: could not start";
        }
    }
    ~CZstdEncoder() override { ZSTD_freeCCtx(m_ctx); }

protected:
    std::string step(std::span<const uint8_t> in, bool end, Bytes& out) override {
        ZSTD_inBuffer input{dataOf(in), in.size(), 0};
        const ZSTD_EndDirective mode = end ? ZSTD_e_end : ZSTD_e_continue;
        std::size_t remaining = 0;
        do {
            ZSTD_outBuffer output{m_buffer.data(), m_buffer.size(), 0};
            remaining = ZSTD_compressStream2(m_ctx, &output, &input, mode);
            if (ZSTD_isError(remaining)) {
                return ZSTD_getErrorName(remaining);
            }
            take(out, output.pos);
        } while (end ? remaining != 0 : input.pos < input.size);
        return {};
    }

private:
    ZSTD_CCtx* m_ctx;
};

class CZstdDecoder final : public CStream {
public:
    CZstdDecoder(std::size_t maxOutput, std::span<const uint8_t> dictionary) : m_ctx(ZSTD_createDCtx()) {
        m_maxOutput = maxOutput;
        if (m_ctx == nullptr ||
            (!dictionary.empty() && ZSTD_isError(ZSTD_DCtx_loadDictionary(m_ctx, dictionary.data(), dictionary.size())))) {
            m_error = "zstd: could not start";
        }
    }
    ~CZstdDecoder() override { ZSTD_freeDCtx(m_ctx); }

protected:
    std::string step(std::span<const uint8_t> in, bool end, Bytes& out) override {
        ZSTD_inBuffer input{dataOf(in), in.size(), 0};
        ZSTD_outBuffer output{};
        do {
            output = {m_buffer.data(), m_buffer.size(), 0};
            const std::size_t before = input.pos;
            const std::size_t hint = ZSTD_decompressStream(m_ctx, &output, &input);
            if (ZSTD_isError(hint)) {
                return ZSTD_getErrorName(hint);
            }
            // A call that did nothing (after the last frame) must not turn "complete" back into "expecting more".
            if (input.pos > before || output.pos > 0) {
                m_remaining = hint;
            }
            if (!take(out, output.pos)) {
                return kTooLarge;
            }
        } while (input.pos < input.size || output.pos == output.size);
        return end && m_remaining != 0 ? kEndsEarly : "";
    }

private:
    ZSTD_DCtx* m_ctx;
    std::size_t m_remaining = 1;  // 0: the last frame is complete
};

// --- LZ4 (frame format) ---

class CLz4Encoder final : public CStream {
public:
    explicit CLz4Encoder(int level) {
        m_preferences.compressionLevel = level;
        if (LZ4F_isError(LZ4F_createCompressionContext(&m_ctx, LZ4F_VERSION))) {
            m_error = "lz4: could not start";
        }
    }
    ~CLz4Encoder() override { LZ4F_freeCompressionContext(m_ctx); }

protected:
    std::string step(std::span<const uint8_t> in, bool end, Bytes& out) override {
        if (!m_started) {
            const std::size_t size = LZ4F_compressBegin(m_ctx, m_buffer.data(), m_buffer.size(), &m_preferences);
            if (LZ4F_isError(size)) {
                return LZ4F_getErrorName(size);
            }
            take(out, size);
            m_started = true;
        }
        for (std::size_t pos = 0; pos < in.size();) {
            const std::size_t piece = std::min(in.size() - pos, kChunkSize);
            makeRoom(piece);
            const std::size_t size = LZ4F_compressUpdate(m_ctx, m_buffer.data(), m_buffer.size(), in.data() + pos, piece, nullptr);
            if (LZ4F_isError(size)) {
                return LZ4F_getErrorName(size);
            }
            take(out, size);
            pos += piece;
        }
        if (end) {
            makeRoom(0);
            const std::size_t size = LZ4F_compressEnd(m_ctx, m_buffer.data(), m_buffer.size(), nullptr);
            if (LZ4F_isError(size)) {
                return LZ4F_getErrorName(size);
            }
            take(out, size);
        }
        return {};
    }

private:
    // LZ4F_compressBound covers `size` new bytes plus whatever the context still buffers.
    void makeRoom(std::size_t size) {
        m_buffer.resize(std::max(m_buffer.size(), LZ4F_compressBound(size, &m_preferences)));
    }

    LZ4F_cctx* m_ctx = nullptr;
    LZ4F_preferences_t m_preferences{};
    bool m_started = false;
};

class CLz4Decoder final : public CStream {
public:
    explicit CLz4Decoder(std::size_t maxOutput) {
        m_maxOutput = maxOutput;
        if (LZ4F_isError(LZ4F_createDecompressionContext(&m_ctx, LZ4F_VERSION))) {
            m_error = "lz4: could not start";
        }
    }
    ~CLz4Decoder() override { LZ4F_freeDecompressionContext(m_ctx); }

protected:
    std::string step(std::span<const uint8_t> in, bool end, Bytes& out) override {
        std::size_t pos = 0;
        std::size_t produced = 0;
        do {
            produced = m_buffer.size();
            std::size_t consumed = in.size() - pos;
            const std::size_t hint = LZ4F_decompress(m_ctx, m_buffer.data(), &produced, dataOf(in) + pos, &consumed, nullptr);
            if (LZ4F_isError(hint)) {
                return LZ4F_getErrorName(hint);
            }
            if (consumed > 0 || produced > 0) {
                m_hint = hint;
            }
            pos += consumed;
            if (!take(out, produced)) {
                return kTooLarge;
            }
        } while (pos < in.size() || produced == m_buffer.size());
        return end && m_hint != 0 ? kEndsEarly : "";
    }

private:
    LZ4F_dctx* m_ctx = nullptr;
    std::size_t m_hint = 1;  // 0: the last frame is complete
};

// --- gzip and zlib (deflate) ---

class CDeflateEncoder final : public CStream {
public:
    CDeflateEncoder(int level, int window) {
        m_ready = deflateInit2(&m_stream, level, Z_DEFLATED, window, 8, Z_DEFAULT_STRATEGY) == Z_OK;
        if (!m_ready) {
            m_error = "zlib: could not start";
        }
    }
    ~CDeflateEncoder() override {
        if (m_ready) deflateEnd(&m_stream);
    }

protected:
    std::string step(std::span<const uint8_t> in, bool end, Bytes& out) override {
        std::size_t pos = 0;
        do {
            const std::size_t piece = std::min(in.size() - pos, kZlibPiece);
            const bool last = end && pos + piece == in.size();
            m_stream.next_in = const_cast<Bytef*>(dataOf(in) + pos);  // zlib's API is not const, it does not write
            m_stream.avail_in = static_cast<uInt>(piece);
            int status = Z_OK;
            do {
                m_stream.next_out = m_buffer.data();
                m_stream.avail_out = static_cast<uInt>(m_buffer.size());
                status = deflate(&m_stream, last ? Z_FINISH : Z_NO_FLUSH);
                if (status == Z_STREAM_ERROR) {
                    return "zlib: deflate failed";
                }
                take(out, m_buffer.size() - m_stream.avail_out);
            } while (m_stream.avail_out == 0);
            if (last && status != Z_STREAM_END) {
                return "zlib: deflate did not finish";
            }
            pos += piece;
        } while (pos < in.size());
        return {};
    }

private:
    z_stream m_stream{};
    bool m_ready = false;
};

class CInflateDecoder final : public CStream {
public:
    CInflateDecoder(std::size_t maxOutput, int window) {
        m_maxOutput = maxOutput;
        m_ready = inflateInit2(&m_stream, window) == Z_OK;
        if (!m_ready) {
            m_error = "zlib: could not start";
        }
    }
    ~CInflateDecoder() override {
        if (m_ready) inflateEnd(&m_stream);
    }

protected:
    std::string step(std::span<const uint8_t> in, bool end, Bytes& out) override {
        std::size_t pos = 0;
        do {
            const std::size_t piece = std::min(in.size() - pos, kZlibPiece);
            m_stream.next_in = const_cast<Bytef*>(dataOf(in) + pos);  // zlib's API is not const, it does not write
            m_stream.avail_in = static_cast<uInt>(piece);
            do {
                m_stream.next_out = m_buffer.data();
                m_stream.avail_out = static_cast<uInt>(m_buffer.size());
                const int status = inflate(&m_stream, Z_NO_FLUSH);
                if (status == Z_STREAM_END) {
                    m_done = true;
                } else if (status != Z_OK && status != Z_BUF_ERROR) {
                    return m_stream.msg != nullptr ? std::string{"zlib: "} + m_stream.msg : "zlib: corrupt data";
                }
                if (!take(out, m_buffer.size() - m_stream.avail_out)) {
                    return kTooLarge;
                }
            } while (!m_done && (m_stream.avail_out == 0 || m_stream.avail_in > 0));
            if (m_done && m_stream.avail_in > 0) {
                return kTrailing;
            }
            pos += piece;
        } while (pos < in.size());
        return end && !m_done ? kEndsEarly : "";
    }

private:
    z_stream m_stream{};
    bool m_ready = false;
    bool m_done = false;
};

// --- Brotli ---

class CBrotliEncoder final : public CStream {
public:
    explicit CBrotliEncoder(int level) : m_state(BrotliEncoderCreateInstance(nullptr, nullptr, nullptr)) {
        if (m_state == nullptr || !BrotliEncoderSetParameter(m_state, BROTLI_PARAM_QUALITY, static_cast<uint32_t>(level))) {
            m_error = "brotli: could not start";
        }
    }
    ~CBrotliEncoder() override {
        if (m_state != nullptr) BrotliEncoderDestroyInstance(m_state);
    }

protected:
    std::string step(std::span<const uint8_t> in, bool end, Bytes& out) override {
        std::size_t availableIn = in.size();
        const uint8_t* nextIn = dataOf(in);
        const BrotliEncoderOperation operation = end ? BROTLI_OPERATION_FINISH : BROTLI_OPERATION_PROCESS;
        do {
            std::size_t availableOut = m_buffer.size();
            uint8_t* nextOut = m_buffer.data();
            if (!BrotliEncoderCompressStream(m_state, operation, &availableIn, &nextIn, &availableOut, &nextOut, nullptr)) {
                return "brotli: compression failed";
            }
            take(out, m_buffer.size() - availableOut);
        } while (availableIn > 0 || BrotliEncoderHasMoreOutput(m_state) || (end && !BrotliEncoderIsFinished(m_state)));
        return {};
    }

private:
    BrotliEncoderState* m_state;
};

class CBrotliDecoder final : public CStream {
public:
    explicit CBrotliDecoder(std::size_t maxOutput) : m_state(BrotliDecoderCreateInstance(nullptr, nullptr, nullptr)) {
        m_maxOutput = maxOutput;
        if (m_state == nullptr) {
            m_error = "brotli: could not start";
        }
    }
    ~CBrotliDecoder() override {
        if (m_state != nullptr) BrotliDecoderDestroyInstance(m_state);
    }

protected:
    std::string step(std::span<const uint8_t> in, bool end, Bytes& out) override {
        if (m_result == BROTLI_DECODER_RESULT_SUCCESS) {
            return in.empty() ? "" : kTrailing;
        }
        std::size_t availableIn = in.size();
        const uint8_t* nextIn = dataOf(in);
        do {
            std::size_t availableOut = m_buffer.size();
            uint8_t* nextOut = m_buffer.data();
            m_result = BrotliDecoderDecompressStream(m_state, &availableIn, &nextIn, &availableOut, &nextOut, nullptr);
            if (m_result == BROTLI_DECODER_RESULT_ERROR) {
                return std::string{"brotli: "} + BrotliDecoderErrorString(BrotliDecoderGetErrorCode(m_state));
            }
            if (!take(out, m_buffer.size() - availableOut)) {
                return kTooLarge;
            }
        } while (m_result == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT);
        if (m_result == BROTLI_DECODER_RESULT_SUCCESS && availableIn > 0) {
            return kTrailing;
        }
        return end && m_result != BROTLI_DECODER_RESULT_SUCCESS ? kEndsEarly : "";
    }

private:
    BrotliDecoderState* m_state;
    BrotliDecoderResult m_result = BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT;
};

// --- shared helpers ---

CompressionLevels_t levelsOf(ECompression codec) {
    switch (codec) {
        case ECompression::kZstd: return {ZSTD_minCLevel(), ZSTD_CLEVEL_DEFAULT, ZSTD_maxCLevel()};
        case ECompression::kLz4: return {0, 0, LZ4F_compressionLevel_max()};
        case ECompression::kGzip:
        case ECompression::kZlib: return {Z_NO_COMPRESSION, 6, Z_BEST_COMPRESSION};
        case ECompression::kBrotli: return {BROTLI_MIN_QUALITY, kBrotliStandard, BROTLI_MAX_QUALITY};
    }
    return {};
}

// nullopt: outside the codec's range.
std::optional<int> levelFor(ECompression codec, int level) {
    const CompressionLevels_t range = levelsOf(codec);
    if (level == kCompressionDefaultLevel) {
        return range.standard;
    }
    if (level < range.min || level > range.max) {
        return std::nullopt;
    }
    return level;
}

// The codec's compressor at a checked level; `size` lets zstd pick parameters for a known input size.
std::unique_ptr<CStream> makeEncoder(ECompression codec, int level, unsigned long long size = ZSTD_CONTENTSIZE_UNKNOWN) {
    switch (codec) {
        case ECompression::kZstd: return std::make_unique<CZstdEncoder>(level, std::span<const uint8_t>{}, size);
        case ECompression::kLz4: return std::make_unique<CLz4Encoder>(level);
        case ECompression::kGzip: return std::make_unique<CDeflateEncoder>(level, kGzipWindow);
        case ECompression::kZlib: return std::make_unique<CDeflateEncoder>(level, kZlibWindow);
        case ECompression::kBrotli: return std::make_unique<CBrotliEncoder>(level);
    }
    return nullptr;
}

std::unique_ptr<CStream> makeDecoder(ECompression codec, std::size_t maxOutput) {
    switch (codec) {
        case ECompression::kZstd: return std::make_unique<CZstdDecoder>(maxOutput, std::span<const uint8_t>{});
        case ECompression::kLz4: return std::make_unique<CLz4Decoder>(maxOutput);
        case ECompression::kGzip: return std::make_unique<CInflateDecoder>(maxOutput, kGzipWindow);
        case ECompression::kZlib: return std::make_unique<CInflateDecoder>(maxOutput, kZlibWindow);
        case ECompression::kBrotli: return std::make_unique<CBrotliDecoder>(maxOutput);
    }
    return nullptr;
}

// All of `bytes` through a stream in one go.
CompressionResult_t runOnce(const std::unique_ptr<CStream>& stream, std::span<const uint8_t> bytes) {
    if (stream == nullptr) {
        return std::unexpected(std::string{"unknown codec"});
    }
    CompressionResult_t out = stream->write(bytes);
    if (!out) {
        return out;
    }
    const CompressionResult_t tail = stream->finish();
    if (!tail) {
        return tail;
    }
    out->insert(out->end(), tail->begin(), tail->end());
    return out;
}

bool startsWith(std::span<const uint8_t> bytes, std::initializer_list<uint8_t> magic) {
    return bytes.size() >= magic.size() && std::ranges::equal(bytes.first(magic.size()), magic);
}

// Compression001: zstd, LZ4, zlib and Brotli behind the engine's interface. Holds no state.
class CCompression final : public ICompression {
public:
    [[nodiscard]] CompressionResult_t compress(ECompression codec, std::span<const uint8_t> bytes, int level) const override {
        const std::optional<int> checked = levelFor(codec, level);
        if (!checked) {
            return std::unexpected(std::string{"level out of range"});
        }
        return runOnce(makeEncoder(codec, *checked, bytes.size()), bytes);
    }

    [[nodiscard]] CompressionResult_t decompress(ECompression codec, std::span<const uint8_t> bytes,
                                                 std::size_t maxOutput) const override {
        return runOnce(makeDecoder(codec, maxOutput), bytes);
    }

    [[nodiscard]] std::optional<ECompression> detect(std::span<const uint8_t> bytes) const override {
        if (startsWith(bytes, {0x28, 0xB5, 0x2F, 0xFD})) {
            return ECompression::kZstd;
        }
        if (startsWith(bytes, {0x04, 0x22, 0x4D, 0x18})) {
            return ECompression::kLz4;
        }
        if (startsWith(bytes, {0x1F, 0x8B})) {
            return ECompression::kGzip;
        }
        // zlib: method 8 (deflate), window up to 32 KiB, and the two header bytes are a multiple of 31.
        if (bytes.size() >= 2 && (bytes[0] & 0x0F) == 8 && (bytes[0] >> 4) <= 7 && ((bytes[0] << 8) | bytes[1]) % 31 == 0) {
            return ECompression::kZlib;
        }
        return std::nullopt;
    }

    [[nodiscard]] CompressionResult_t decompressAny(std::span<const uint8_t> bytes, std::size_t maxOutput) const override {
        return decompress(detect(bytes).value_or(ECompression::kBrotli), bytes, maxOutput);
    }

    [[nodiscard]] CompressionLevels_t levels(ECompression codec) const override { return levelsOf(codec); }

    [[nodiscard]] std::size_t bound(ECompression codec, std::size_t size) const override {
        switch (codec) {
            case ECompression::kZstd: return ZSTD_compressBound(size);
            case ECompression::kLz4: return LZ4F_compressFrameBound(size, nullptr);
            case ECompression::kGzip: return compressBound(static_cast<uLong>(size)) + 12;  // gzip's header and trailer are 12 bytes longer
            case ECompression::kZlib: return compressBound(static_cast<uLong>(size));
            case ECompression::kBrotli: return BrotliEncoderMaxCompressedSize(size);
        }
        return 0;
    }

    [[nodiscard]] CompressionResult_t trainDictionary(std::span<const std::vector<uint8_t>> samples,
                                                      std::size_t maxSize) const override {
        Bytes joined;
        std::vector<std::size_t> sizes;
        for (const Bytes& sample : samples) {
            joined.insert(joined.end(), sample.begin(), sample.end());
            sizes.push_back(sample.size());
        }
        Bytes dictionary(maxSize);
        const std::size_t size = ZDICT_trainFromBuffer(dictionary.data(), dictionary.size(), dataOf(joined), sizes.data(),
                                                       static_cast<unsigned>(sizes.size()));
        if (ZDICT_isError(size)) {
            return std::unexpected(std::string{"zstd: "} + ZDICT_getErrorName(size));
        }
        dictionary.resize(size);
        return dictionary;
    }

    [[nodiscard]] CompressionResult_t compressWith(std::span<const uint8_t> dictionary, std::span<const uint8_t> bytes,
                                                   int level) const override {
        const std::optional<int> checked = levelFor(ECompression::kZstd, level);
        if (!checked) {
            return std::unexpected(std::string{"level out of range"});
        }
        return runOnce(std::make_unique<CZstdEncoder>(*checked, dictionary, bytes.size()), bytes);
    }

    [[nodiscard]] CompressionResult_t decompressWith(std::span<const uint8_t> dictionary, std::span<const uint8_t> bytes,
                                                     std::size_t maxOutput) const override {
        return runOnce(std::make_unique<CZstdDecoder>(maxOutput, dictionary), bytes);
    }

    [[nodiscard]] ICompressionStream* createCompressor(ECompression codec, int level) const override {
        const std::optional<int> checked = levelFor(codec, level);
        if (!checked) {
            return nullptr;
        }
        return usable(makeEncoder(codec, *checked));
    }

    [[nodiscard]] ICompressionStream* createDecompressor(ECompression codec, std::size_t maxOutput) const override {
        return usable(makeDecoder(codec, maxOutput));
    }

    // Takes back a stream handed out above.
    void destroy(ICompressionStream* stream) const override { std::unique_ptr<ICompressionStream>{stream}.reset(); }

private:
    // Hands the stream to the caller (who gives it back to destroy), or nullptr if it could not start.
    static ICompressionStream* usable(std::unique_ptr<CStream> stream) {
        if (stream == nullptr || stream->failed()) {
            return nullptr;
        }
        return stream.release();
    }
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CCompression, ICompression, kCompressionInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
