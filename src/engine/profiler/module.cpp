#include "engine/interface/create_interface.hpp"
#include "engine/profiler/profiler.hpp"

namespace zigzag {

ZIGZAG_EXPOSE_INTERFACE(CProfiler, IProfiler, kProfilerInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
