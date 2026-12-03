#include "engine/core/engine_log.hpp"

#include <cstdio>
#include <cstdlib>

namespace zigzag {

void bindCoreLog(ILog* sink) {
    logging::bind(sink);
}

void bindCoreFiles(IFiles* fileSystem) {
    files::bind(fileSystem);
}

void exitProcess(ILog* log, int code) {
    if (log != nullptr) {
        log->flush();
    }
    std::fflush(nullptr);
    std::_Exit(code);
}

}  // namespace zigzag
