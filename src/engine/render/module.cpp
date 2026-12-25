#include "engine/interface/create_interface.hpp"
#include "engine/render/frame/render_system.hpp"

namespace zigzag {

// Renderer001 is the single renderer interface.
ZIGZAG_EXPOSE_INTERFACE(CRenderSystem, IRenderer, kRendererInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
