#pragma once

#include "engine/interface/i_graphics.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace zigzag {

// A vertex buffer rewritten every frame; grows by doubling.
class CDynamicBuffer {
public:
    // Outside a render pass. false: the buffer could not be made (nothing uploaded).
    bool upload(IGraphics& graphics, std::span<const std::byte> bytes, const char* debugName);
    void destroy(IGraphics& graphics);
    [[nodiscard]] GpuBufferHandle_t buffer() const { return m_buffer; }

private:
    GpuBufferHandle_t m_buffer;
    uint32_t m_capacity = 0;
};

}  // namespace zigzag
