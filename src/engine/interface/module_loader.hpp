#pragma once

#include "engine/interface/create_interface.hpp"

#include <filesystem>
#include <string_view>

namespace zigzag {

// Dynamic module loader (dlopen / LoadLibrary). Loaded modules stay open until process exit.
class CModule {
public:
    CModule() = default;
    CModule(const CModule&) = delete;
    CModule& operator=(const CModule&) = delete;

    // Log sink bound to every loaded module (the host sets it when it loads log.dll; it goes to the modules' BindLog).
    static void setLogSink(ILog* sink);
    // The same for the thread pool (threads.dll -> the modules' BindThreads). Modules loaded BEFORE this call do
    // not get it: start threads right after the log.
    static void setThreads(IThreads* threads);
    // The same for the file system (files.dll -> the modules' BindFiles). Start it right after the threads.
    static void setFiles(IFiles* fileSystem);
    // The same for the profiler (profiler.dll -> the modules' BindProfiler). Modules loaded before this call get it
    // too: the log, the threads and the files are always loaded first. nullptr takes it away.
    static void setProfiler(IProfiler* profiler);

    [[nodiscard]] bool load(const std::filesystem::path& file);
    [[nodiscard]] CreateInterfaceFn factory() const { return m_factory; }

    template <typename Interface>
    [[nodiscard]] Interface* getInterface(const char* name) const {
        if (m_factory == nullptr) {
            return nullptr;
        }
        int code = kInterfaceNotFound;
        return static_cast<Interface*>(m_factory(name, &code));
    }

private:
    void* m_handle = nullptr;
    CreateInterfaceFn m_factory = nullptr;
};

// Module file name per platform. Matches the xmake prefix rule exactly:
//   Windows: client.dll      macOS: libclient.dylib      Linux: libclient.so
[[nodiscard]] std::filesystem::path moduleFileName(std::string_view moduleName);

// Host helper: loads log.dll, configures it, and binds it to this process and to modules loaded later.
// Returns nullptr on failure; logs fall back to stderr (warn+) and the host can continue.
[[nodiscard]] ILog* startLogging(CModule& module, const std::filesystem::path& engineDir, const LogConfig_t& config);

// Host helper, called on the main thread right after startLogging: loads threads.dll, starts the workers, and binds
// it to this process and to modules loaded later. The host then calls pumpMain() once per frame and shutdown()
// before leaving. Returns nullptr on failure; modules then do their background work inline.
[[nodiscard]] IThreads* startThreads(CModule& module, const std::filesystem::path& engineDir, const ThreadsConfig_t& config = {});

// Host helper, called on the main thread right after startThreads: loads files.dll, mounts every assets/ folder from
// the working directory upward (mountAssetsUpward), and binds it to this process and to modules loaded later. The
// host then calls pump() once per frame if it watches files. A host that links core also calls bindCoreFiles.
// Returns nullptr on failure; the helpers then search assets/ upward themselves.
[[nodiscard]] IFiles* startFiles(CModule& module, const std::filesystem::path& engineDir);

// Host helper, called on the main thread at any time after startThreads: loads profiler.dll and binds it to this process
// and to every module. It records only after setRecording(true) or profiler_enable. Returns nullptr on failure; the
// ZIGZAG_PROFILE_* macros then do nothing.
[[nodiscard]] IProfiler* startProfiler(CModule& module, const std::filesystem::path& engineDir);

}  // namespace zigzag
