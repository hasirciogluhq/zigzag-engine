#pragma once

#include "engine/interface/graphics_types.hpp"

#include <cstdint>
#include <span>
#include <string>

#include <glm/mat3x2.hpp>
#include <glm/vec2.hpp>

namespace zigzag {

class IGraphics;
class IShaders;

// draw2d.dll: the one low-level 2D drawer. The retained GUI (gui.dll), the debug UI (debugui.dll) and the 2D world
// renderer (render2d.dll) all hand it triangle lists; none of them touches the GPU.
//
// Coordinates are pixels of the target: origin top-left, +x right, +y down. A command's transform is applied to its
// vertices first, so a user that works in other units (world units, a scaled UI) passes its own matrix.
// Colors are straight (not premultiplied) alpha.

// 0: no texture (white). Made by IDraw2D::createTexture.
using Draw2DTexture_t = uint32_t;
inline constexpr Draw2DTexture_t kNoDraw2DTexture = 0;

struct Draw2DVertex_t {
    glm::vec2 position{0.0f};
    glm::vec2 uv{0.0f};
    uint32_t color = 0xFFFFFFFFu;  // bytes in memory: r, g, b, a (r is the lowest byte of the number)
};

[[nodiscard]] constexpr uint32_t packColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) | (static_cast<uint32_t>(b) << 16) | (static_cast<uint32_t>(a) << 24);
}

// How the texture is read.
enum class EDraw2DMode : uint8_t {
    kColor,  // texture rgba * vertex color (no texture: the vertex color)
    kAlpha,  // one-channel texture is the coverage: vertex rgb, vertex a * texture r (bitmap glyphs)
    kSdf,    // one-channel signed distance field: sharp at any scale (SDF glyphs)
};

enum class EDraw2DBlend : uint8_t {
    kAlpha,     // normal transparency
    kAdditive,  // adds light (glows, particles)
    kOpaque,    // replaces the target
    kMultiply,  // target rgb * source rgb, target alpha kept (2D light maps, shading)
};

enum class EDraw2DFormat : uint8_t { kRgba8, kR8 };
enum class EDraw2DFilter : uint8_t { kLinear, kNearest };  // kNearest for pixel art
enum class EDraw2DWrap : uint8_t { kClamp, kRepeat };

struct Draw2DRect_t {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

// One draw: a run of indices with one state. The drawer merges neighbouring commands whose state is equal.
struct Draw2DCommand_t {
    Draw2DTexture_t texture = kNoDraw2DTexture;
    EDraw2DMode mode = EDraw2DMode::kColor;
    EDraw2DBlend blend = EDraw2DBlend::kAlpha;
    // Cuts everything outside (target pixels, after the transform). width <= 0: no scissor.
    Draw2DRect_t scissor;
    // A rounded mask on top of the scissor (target pixels): pixels outside the rounded rectangle are dropped, with a
    // soft edge. clip.width <= 0: no mask.
    Draw2DRect_t clip;
    float clipRadius = 0.0f;
    glm::mat3x2 transform{1.0f};  // 2D affine: position' = transform * vec3(position, 1)
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    uint32_t baseVertex = 0;  // added to every index of this command
};

// A list is plain data owned by the caller; submit() copies it.
struct Draw2DList_t {
    std::span<const Draw2DVertex_t> vertices;
    std::span<const uint32_t> indices;
    std::span<const Draw2DCommand_t> commands;  // drawn in this order
};

struct Draw2DTextureDesc_t {
    uint32_t width = 0;
    uint32_t height = 0;
    EDraw2DFormat format = EDraw2DFormat::kRgba8;
    EDraw2DFilter filter = EDraw2DFilter::kLinear;
    EDraw2DWrap wrap = EDraw2DWrap::kClamp;
    std::string name;  // debug name
};

struct Draw2DDesc_t {
    IGraphics* graphics = nullptr;
    IShaders* shaders = nullptr;
};

struct Draw2DStats_t {
    uint32_t lists = 0;           // submitted since the last flush
    uint32_t commands = 0;        // as submitted
    uint32_t drawCalls = 0;       // after merging
    uint32_t vertices = 0;
    uint32_t indices = 0;
    uint32_t textureSwitches = 0;
    uint32_t textures = 0;        // alive
};

class IDraw2D {
public:
    virtual ~IDraw2D() = default;

    [[nodiscard]] virtual bool initialize(const Draw2DDesc_t& desc) = 0;
    virtual void shutdown() = 0;
    [[nodiscard]] virtual const std::string& lastError() const = 0;

    // --- textures. pixels may be empty (then update it later). 0 on error ---
    [[nodiscard]] virtual Draw2DTexture_t createTexture(const Draw2DTextureDesc_t& desc, std::span<const std::byte> pixels) = 0;
    // A part of a texture (a dirty rectangle of a glyph atlas). pixels: width * height * bytes per pixel, rows top to bottom.
    virtual bool updateTexture(Draw2DTexture_t texture, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                               std::span<const std::byte> pixels) = 0;
    virtual void destroyTexture(Draw2DTexture_t texture) = 0;
    // A texture that IGraphics already owns (a render target, the 3D scene) as something lists can draw.
    // graphicsTexture: the value of the IGraphics texture handle. destroyTexture forgets it without destroying it.
    [[nodiscard]] virtual Draw2DTexture_t wrapTexture(uint64_t graphicsTexture, uint32_t width, uint32_t height) = 0;

    // --- drawing. Lists are drawn in submit order at the next flush ---
    virtual void submit(const Draw2DList_t& list) = 0;
    // Draws everything submitted into a target and forgets it. Once per layer, between IGraphics::beginFrame and
    // endFrame. graphicsTexture 0: this frame's swapchain image. Nothing is cleared: what is there stays under it.
    virtual void flush(uint64_t graphicsTexture, uint32_t width, uint32_t height) = 0;

    [[nodiscard]] virtual Draw2DStats_t stats() const = 0;  // of the last flush
};

// The uint64 that wrapTexture and flush take for an IGraphics texture: generation in the high 32 bits, index in the
// low 32 bits. 0 is never a valid handle (generation 0 is invalid), so flush(0, ...) can mean the swapchain image.
[[nodiscard]] constexpr uint64_t packGraphicsTexture(GpuTextureHandle_t texture) {
    return (static_cast<uint64_t>(texture.generation) << 32) | texture.index;
}

[[nodiscard]] constexpr GpuTextureHandle_t unpackGraphicsTexture(uint64_t value) {
    return GpuTextureHandle_t{.index = static_cast<uint32_t>(value & 0xFFFFFFFFu), .generation = static_cast<uint32_t>(value >> 32)};
}

inline constexpr char kDraw2DInterface[] = "Draw2D001";

}  // namespace zigzag
