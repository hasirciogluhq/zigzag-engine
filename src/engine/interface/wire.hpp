#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Little-endian bytes for packets. Header-only, shared by the modules that put things on the wire.
namespace zigzag::wire {

template <typename T>
void put(std::vector<uint8_t>& out, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        out.push_back(static_cast<uint8_t>((static_cast<uint64_t>(value) >> (8 * i)) & 0xFF));
    }
}

inline void putBytes(std::vector<uint8_t>& out, std::span<const uint8_t> bytes) {
    out.insert(out.end(), bytes.begin(), bytes.end());
}

// [u16 length][characters]; longer text is cut.
inline void putText(std::vector<uint8_t>& out, std::string_view text) {
    text = text.substr(0, 0xFFFF);
    put<uint16_t>(out, static_cast<uint16_t>(text.size()));
    out.insert(out.end(), text.begin(), text.end());
}

// Reads a packet front to back. After running off the end every read gives 0 / empty and ok() is false,
// so a caller can read everything first and check once.
class CReader {
public:
    explicit CReader(std::span<const uint8_t> bytes) : m_bytes(bytes) {}

    template <typename T>
    [[nodiscard]] T take() {
        uint64_t value = 0;
        const std::span<const uint8_t> part = takeBytes(sizeof(T));
        for (std::size_t i = 0; i < part.size(); ++i) {
            value |= static_cast<uint64_t>(part[i]) << (8 * i);
        }
        return static_cast<T>(value);
    }
    [[nodiscard]] std::span<const uint8_t> takeBytes(std::size_t count) {
        if (count > m_bytes.size()) {
            m_ok = false;
            m_bytes = {};
            return {};
        }
        const std::span<const uint8_t> part = m_bytes.first(count);
        m_bytes = m_bytes.subspan(count);
        return part;
    }
    [[nodiscard]] std::string takeText() {
        const std::span<const uint8_t> part = takeBytes(take<uint16_t>());
        return {part.begin(), part.end()};
    }
    // Everything that is left.
    [[nodiscard]] std::span<const uint8_t> rest() { return takeBytes(m_bytes.size()); }
    [[nodiscard]] bool ok() const { return m_ok; }

private:
    std::span<const uint8_t> m_bytes;
    bool m_ok = true;
};

}  // namespace zigzag::wire
