#pragma once

#include "engine/core/api.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_log.hpp"

namespace zigzag {

// core.dll is not loaded with dlopen (the host links it), so it has no BindLog export: the host calls this instead.
CORE_API void bindCoreLog(ILog* sink);
// The same for files.dll (no BindFiles export in core): core code that reads files (fonts) then goes through it.
CORE_API void bindCoreFiles(IFiles* fileSystem);

// Process end for the hosts. Flushes the log, then leaves WITHOUT running static destructors: modules log from their
// destructors, and by then the log thread pool is gone (async spdlog) -> abort. Use it as the last call of main().
[[noreturn]] CORE_API void exitProcess(ILog* log, int code);

}  // namespace zigzag
