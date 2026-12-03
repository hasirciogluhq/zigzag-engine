#include "engine/debugui/debug_ui.hpp"
#include "engine/interface/create_interface.hpp"

namespace zigzag {

ZIGZAG_EXPOSE_INTERFACE(CDebugUI, IDebugUI, kDebugUIInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
