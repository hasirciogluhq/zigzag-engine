#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/render_types.hpp"
#include "engine/render/draw/draw_batches.hpp"
#include "engine/render/frame/view_history.hpp"
#include "engine/render/resources/shader_pair.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <glm/mat4x4.hpp>

namespace zigzag {

// Where the draws with a DrawItem_t::motionId were one frame ago: transforms and bones by id. Holds two frames at most, and
// nothing while store() is not called.
class CDrawHistory {
public:
    // What store() stored since the last call is now the last frame. Nothing stored in between: everything is freed.
    void beginFrame();
    // Keeps this frame's items for the next one and finds each of them in the last frame. previous[i] is empty for an item that
    // stands still, has no id or was not there with the same mesh. The pointers are valid until beginFrame().
    // Returns an id that two items share (only the first of them moves).
    std::optional<uint64_t> store(std::span<const FrameItem_t> items, std::span<const glm::mat4> bones, std::vector<PreviousDraw_t>& previous);
    [[nodiscard]] std::size_t bytes() const;

private:
    struct Draw_t {
        uint64_t id = 0;
        glm::mat4 transform{1.0f};
        MeshHandle_t mesh;
        uint32_t boneOffset = 0;
        uint32_t boneCount = 0;
    };
    struct Frame_t {
        std::vector<Draw_t> draws;  // sorted by id
        std::vector<glm::mat4> bones;
    };
    struct Key_t {
        uint64_t id = 0;
        uint32_t item = 0;
        friend auto operator<=>(const Key_t&, const Key_t&) = default;
    };

    [[nodiscard]] PreviousDraw_t find(const Draw_t* last, const FrameItem_t& item, std::span<const glm::mat4> bones) const;

    Frame_t m_last;
    Frame_t m_now;
    std::vector<Key_t> m_keys;  // scratch
};

// The motion of what stands still: a full-screen draw that works it out from the depth and the matrices of the last frame
// (render_motion.hlsl). Nothing is loaded or made before the first view that needs it.
class CCameraMotion {
public:
    void destroy(IGraphics& graphics);
    // false: not possible yet (shader still compiling) or failed (error set).
    [[nodiscard]] bool ready(IGraphics& graphics, IShaders& shaders, std::string& error);
    // Into the open render pass, a kMotionFormat target.
    void draw(IGraphics& graphics, GpuTextureHandle_t depth, const ViewHistory_t& now, const ViewHistory_t& last) const;
    [[nodiscard]] GpuSamplerHandle_t sampler() const { return m_sampler; }

private:
    CShaderPair m_shaders;
    GpuPipelineHandle_t m_pipeline;
    GpuSamplerHandle_t m_sampler;
    bool m_loaded = false;
};

}  // namespace zigzag
