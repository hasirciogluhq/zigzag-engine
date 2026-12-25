#include "engine/interface/create_interface.hpp"
#include "engine/postfx/system/post_fx.hpp"

namespace zigzag {

// PostFx001: the image after the scene. One per process; the 3D and the 2D renderer share it (a stack per camera).
ZIGZAG_EXPOSE_INTERFACE(CPostFx, IPostFx, kPostFxInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
