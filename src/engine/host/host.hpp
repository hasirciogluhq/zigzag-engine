#pragma once

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/module_loader.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>

// The host library (static, linked by an executable, optional): what every program that uses the engine does the same
// way. docs/host.md. It knows no game rules; everything it does can also be done by hand with module_loader.hpp.
namespace zigzag {

class INetwork;
class INetworkFactory;

struct HostDesc_t {
    std::filesystem::path engineDir;  // where the engine modules are
    LogConfig_t log;
    ThreadsConfig_t threads;
    bool profiler = false;  // also load profiler.dll (docs/profiler.md); the host starts without it when it is missing
};

// The three shared services (log, threads, files) and the engine modules, loaded by name on first use.
// One per process: the services are bound to the whole process. Main thread only.
class CHost {
public:
    CHost() = default;
    CHost(const CHost&) = delete;
    CHost& operator=(const CHost&) = delete;

    // Starts log, then threads, then files (modules loaded later are handed all three). false: one is missing.
    [[nodiscard]] bool start(const HostDesc_t& desc);

    // Loads the module on first use. Check factory(): nullptr when it could not be loaded.
    [[nodiscard]] CModule& module(const std::string& name);
    // The interface of a module; nullptr (and a log line) when the module or the interface is missing.
    template <typename Interface>
    [[nodiscard]] Interface* get(const std::string& moduleName, const char* interfaceName) {
        auto* found = module(moduleName).template getInterface<Interface>(interfaceName);
        if (found == nullptr) {
            ZIGZAG_LOG_ERROR("host", "no interface {} in module {}", interfaceName, moduleName);
        }
        return found;
    }

    // Once per frame or tick: watched files are checked, finished background work reaches the main thread.
    void pump();
    // Stops the workers, flushes the log and leaves without static destructors (modules log from theirs).
    [[noreturn]] void exit(int code);

    [[nodiscard]] ILog* log() const { return m_log; }
    [[nodiscard]] IThreads* threads() const { return m_threads; }
    [[nodiscard]] IFiles* files() const { return m_files; }
    // nullptr: not asked for, or not there.
    [[nodiscard]] IProfiler* profiler() const { return m_profiler; }

private:
    std::filesystem::path m_engineDir;
    ILog* m_log = nullptr;
    IThreads* m_threads = nullptr;
    IFiles* m_files = nullptr;
    IProfiler* m_profiler = nullptr;
    std::map<std::string, std::unique_ptr<CModule>> m_modules;
};

// Where the two ends of a session are. The game's code is the same in all four: only the transports differ.
enum class ESessionMode : uint8_t {
    kOffline,    // server and client in this process, no socket at all
    kListen,     // the same, and others may join over the network
    kClient,     // the server is somewhere else
    kDedicated,  // only the server
};

[[nodiscard]] constexpr bool hasServer(ESessionMode mode) { return mode != ESessionMode::kClient; }
[[nodiscard]] constexpr bool hasClient(ESessionMode mode) { return mode != ESessionMode::kDedicated; }

// For EngineServerDesc_t::network and EngineClientDesc_t::network. nullptr: the mode has no such end.
// The local client of kOffline and kListen connects to ("", the server's port).
struct SessionNetworks_t {
    INetwork* server = nullptr;
    INetwork* client = nullptr;
};

[[nodiscard]] SessionNetworks_t createSessionNetworks(INetworkFactory& factory, ESessionMode mode);

}  // namespace zigzag
