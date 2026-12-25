#include "engine/interface/module_loader.hpp"

#include <string>
#include <vector>

#if defined(_WIN32)
    #include <windows.h>
#else
    #include <dlfcn.h>
#endif

namespace zigzag {
namespace {

ILog* g_logSink = nullptr;

IThreads* g_threads = nullptr;

IFiles* g_files = nullptr;

using BindLogFn = void (*)(ILog*);
using BindThreadsFn = void (*)(IThreads*);
using BindFilesFn = void (*)(IFiles*);
using BindProfilerFn = void (*)(IProfiler*);

// Of every module loaded so far: the profiler may be started after them.
std::vector<BindProfilerFn>& profilerBinders() {
    static std::vector<BindProfilerFn> binders;
    return binders;
}

}  // namespace

void CModule::setProfiler(IProfiler* profiler) {
    profiling::bind(profiler);
    for (const BindProfilerFn bindProfiler : profilerBinders()) {
        bindProfiler(profiler);
    }
}

void CModule::setThreads(IThreads* threads) {
    g_threads = threads;
    threading::bind(threads);
}

void CModule::setFiles(IFiles* fileSystem) {
    g_files = fileSystem;
    files::bind(fileSystem);
}

void CModule::setLogSink(ILog* sink) {
    g_logSink = sink;
    logging::bind(sink);
}

bool CModule::load(const std::filesystem::path& file) {
    BindLogFn bindLog = nullptr;
    BindThreadsFn bindThreads = nullptr;
    BindFilesFn bindFiles = nullptr;
    BindProfilerFn bindProfiler = nullptr;
#if defined(_WIN32)
    // The libraries a module links (core.dll, SDL3.dll) are looked for next to the module, not only next to the program.
    // Windows does that for an absolute path only.
    m_handle = LoadLibraryExW(std::filesystem::absolute(file).lexically_normal().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (m_handle == nullptr) {
        ZIGZAG_LOG_ERROR("module", "failed to load: {} (error {})", file.string(), GetLastError());
        return false;
    }
    m_factory = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(static_cast<HMODULE>(m_handle), "CreateInterface"));
    bindLog = reinterpret_cast<BindLogFn>(GetProcAddress(static_cast<HMODULE>(m_handle), "BindLog"));
    bindThreads = reinterpret_cast<BindThreadsFn>(GetProcAddress(static_cast<HMODULE>(m_handle), "BindThreads"));
    bindFiles = reinterpret_cast<BindFilesFn>(GetProcAddress(static_cast<HMODULE>(m_handle), "BindFiles"));
    bindProfiler = reinterpret_cast<BindProfilerFn>(GetProcAddress(static_cast<HMODULE>(m_handle), "BindProfiler"));
#else
    m_handle = dlopen(file.string().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (m_handle == nullptr) {
        ZIGZAG_LOG_ERROR("module", "failed to load: {} ({})", file.string(), dlerror());
        return false;
    }
    m_factory = reinterpret_cast<CreateInterfaceFn>(dlsym(m_handle, "CreateInterface"));
    bindLog = reinterpret_cast<BindLogFn>(dlsym(m_handle, "BindLog"));
    bindThreads = reinterpret_cast<BindThreadsFn>(dlsym(m_handle, "BindThreads"));
    bindFiles = reinterpret_cast<BindFilesFn>(dlsym(m_handle, "BindFiles"));
    bindProfiler = reinterpret_cast<BindProfilerFn>(dlsym(m_handle, "BindProfiler"));
#endif
    if (m_factory == nullptr) {
        ZIGZAG_LOG_ERROR("module", "CreateInterface not found: {}", file.string());
        return false;
    }
    if (bindLog != nullptr && g_logSink != nullptr) {
        bindLog(g_logSink);
    }
    if (bindThreads != nullptr && g_threads != nullptr) {
        bindThreads(g_threads);
    }
    if (bindFiles != nullptr && g_files != nullptr) {
        bindFiles(g_files);
    }
    if (bindProfiler != nullptr) {
        profilerBinders().push_back(bindProfiler);
        bindProfiler(profiling::get());
    }
    ZIGZAG_LOG_DEBUG("module", "loaded: {}", file.filename().string());
    return true;
}

std::filesystem::path moduleFileName(std::string_view moduleName) {
    const std::string base{moduleName};
#if defined(_WIN32)
    return base + ".dll";
#elif defined(__APPLE__)
    return "lib" + base + ".dylib";
#else
    return "lib" + base + ".so";
#endif
}

ILog* startLogging(CModule& module, const std::filesystem::path& engineDir, const LogConfig_t& config) {
    if (!module.load(engineDir / moduleFileName("log"))) {
        return nullptr;
    }
    auto* sink = module.getInterface<ILog>(kLogInterface);
    if (sink == nullptr) {
        return nullptr;
    }
    sink->configure(config);
    CModule::setLogSink(sink);
    return sink;
}

IThreads* startThreads(CModule& module, const std::filesystem::path& engineDir, const ThreadsConfig_t& config) {
    if (!module.load(engineDir / moduleFileName("threads"))) {
        return nullptr;
    }
    auto* threads = module.getInterface<IThreads>(kThreadsInterface);
    if (threads == nullptr) {
        return nullptr;
    }
    threads->configure(config);
    CModule::setThreads(threads);
    return threads;
}

IFiles* startFiles(CModule& module, const std::filesystem::path& engineDir) {
    if (!module.load(engineDir / moduleFileName("files"))) {
        return nullptr;
    }
    auto* fileSystem = module.getInterface<IFiles>(kFilesInterface);
    if (fileSystem == nullptr) {
        return nullptr;
    }
    fileSystem->mountAssetsUpward();
    CModule::setFiles(fileSystem);
    return fileSystem;
}

IProfiler* startProfiler(CModule& module, const std::filesystem::path& engineDir) {
    if (!module.load(engineDir / moduleFileName("profiler"))) {
        return nullptr;
    }
    auto* profiler = module.getInterface<IProfiler>(kProfilerInterface);
    if (profiler != nullptr) {
        CModule::setProfiler(profiler);
    }
    return profiler;
}

}  // namespace zigzag
