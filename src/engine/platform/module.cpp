#include "engine/interface/create_interface.hpp"
#include "engine/platform/platform.hpp"

namespace zigzag {

ZIGZAG_EXPOSE_INTERFACE(CPlatform, IPlatform, kPlatformInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
