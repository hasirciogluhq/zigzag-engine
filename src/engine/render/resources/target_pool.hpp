#pragma once

#include "engine/interface/i_graphics.hpp"

#include <cstdint>
#include <vector>

namespace zigzag {

inline constexpr EGpuFormat kHdrFormat = EGpuFormat::kRgba16Float;
inline constexpr EGpuFormat kSurfaceFormat = EGpuFormat::kRgba16Float;  // surfaceOutput() in material_common.hlsli
inline constexpr EGpuFormat kMotionFormat = EGpuFormat::kRg16Float;     // motion_common.hlsli

enum class ETargetUse : uint8_t { kHdr, kDepth, kOutput, kSceneDepth, kSurface, kMotion, kOpaque };

// Textures by use, size and format, kept while they are used: the HDR colour and depth of each view, the
// intermediate image of a view that covers part of its target. Views are recorded one after another, so views of
// one size share their textures. A texture unused for a few frames is freed.
class CTargetPool {
public:
    [[nodiscard]] GpuTextureHandle_t acquire(IGraphics& graphics, ETargetUse use, uint32_t width, uint32_t height,
                                             EGpuFormat format);
    void endFrame(IGraphics& graphics);  // frees what was not used recently
    void destroyAll(IGraphics& graphics);

private:
    struct Entry_t {
        GpuTextureHandle_t texture;
        ETargetUse use = ETargetUse::kHdr;
        uint32_t width = 0;
        uint32_t height = 0;
        EGpuFormat format = EGpuFormat::kUndefined;
        uint64_t lastFrame = 0;
    };
    std::vector<Entry_t> m_entries;
    uint64_t m_frame = 1;
};

}  // namespace zigzag
