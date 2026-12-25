#include "engine/render/resources/dynamic_buffer.hpp"

#include <algorithm>
#include <utility>

namespace zigzag {
namespace {

constexpr uint32_t kMinBufferBytes = 64 * 1024;

}  // namespace

bool CDynamicBuffer::upload(IGraphics& graphics, std::span<const std::byte> bytes, const char* debugName) {
    if (bytes.empty()) {
        return true;
    }
    if (!m_buffer.valid() || m_capacity < bytes.size()) {
        uint32_t capacity = std::max(m_capacity, kMinBufferBytes);
        while (capacity < bytes.size()) {
            capacity *= 2;
        }
        graphics.destroy(std::exchange(m_buffer, {}));
        m_buffer = graphics.createBuffer({.sizeBytes = capacity, .usage = EGpuBufferUsage::kVertex, .debugName = debugName}, {});
        m_capacity = m_buffer.valid() ? capacity : 0;
        if (!m_buffer.valid()) {
            return false;
        }
    }
    graphics.updateBuffer(m_buffer, 0, bytes, EGpuUpdateMode::kDiscard);
    return true;
}

void CDynamicBuffer::destroy(IGraphics& graphics) {
    graphics.destroy(std::exchange(m_buffer, {}));
    m_capacity = 0;
}

}  // namespace zigzag
