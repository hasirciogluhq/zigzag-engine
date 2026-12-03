#include "engine/graphics/sdl_gpu_device.hpp"
#include "engine/interface/create_interface.hpp"

namespace zigzag {

// Graphics001: the GPU device. One per process; every drawing module is handed this pointer by the host.
ZIGZAG_EXPOSE_INTERFACE(CSdlGpuDevice, IGraphics, kGraphicsInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
