#include "engine/render/resources/target_pool.hpp"

namespace zigzag {
namespace {

constexpr uint64_t kTargetKeepFrames = 3;  // a pooled texture unused this many frames is freed

[[nodiscard]] const char* debugName(ETargetUse use) {
    switch (use) {
        case ETargetUse::kHdr: return "render-hdr";
        case ETargetUse::kDepth: return "render-depth";
        case ETargetUse::kOutput: return "render-output";
        case ETargetUse::kSceneDepth: return "render-scene-depth";
        case ETargetUse::kSurface: return "render-surface";
        case ETargetUse::kMotion: return "render-motion";
        case ETargetUse::kOpaque: return "render-opaque";
    }
    return "";
}

}  // namespace

GpuTextureHandle_t CTargetPool::acquire(IGraphics& graphics, ETargetUse use, uint32_t width, uint32_t height, EGpuFormat format) {
    for (Entry_t& entry : m_entries) {
        if (entry.use == use && entry.width == width && entry.height == height && entry.format == format) {
            entry.lastFrame = m_frame;
            return entry.texture;
        }
    }
    const EGpuTextureUsage target = use == ETargetUse::kDepth ? EGpuTextureUsage::kDepthTarget : EGpuTextureUsage::kColorTarget;
    const GpuTextureHandle_t texture = graphics.createTexture(
        {.width = width, .height = height, .format = format, .usage = target | EGpuTextureUsage::kSampled, .debugName = debugName(use)}, {});
    if (texture.valid()) {
        m_entries.push_back({.texture = texture, .use = use, .width = width, .height = height, .format = format, .lastFrame = m_frame});
    }
    return texture;
}

void CTargetPool::endFrame(IGraphics& graphics) {
    std::erase_if(m_entries, [&](const Entry_t& entry) {
        if (m_frame - entry.lastFrame < kTargetKeepFrames) {
            return false;
        }
        graphics.destroy(entry.texture);
        return true;
    });
    ++m_frame;
}

void CTargetPool::destroyAll(IGraphics& graphics) {
    for (const Entry_t& entry : m_entries) {
        graphics.destroy(entry.texture);
    }
    m_entries.clear();
}

}  // namespace zigzag
