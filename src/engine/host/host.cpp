#include "engine/host/host.hpp"

#include "engine/core/engine_log.hpp"
#include "engine/interface/i_network.hpp"

namespace zigzag {

bool CHost::start(const HostDesc_t& desc) {
    m_engineDir = desc.engineDir;
    const auto addModule = [this](const char* name) -> CModule& {
        return *(m_modules[name] = std::make_unique<CModule>());
    };
    const auto share = [this](const char* name) {
        if (const CreateInterfaceFn factory = m_modules[name]->factory(); factory != nullptr) {
            registerModuleFactory(factory);
        }
    };
    m_log = startLogging(addModule("log"), m_engineDir, desc.log);
    bindCoreLog(m_log);
    share("log");
    m_threads = startThreads(addModule("threads"), m_engineDir, desc.threads);
    share("threads");
    m_files = startFiles(addModule("files"), m_engineDir);
    bindCoreFiles(m_files);
    share("files");
    if (desc.profiler) {
        m_profiler = startProfiler(addModule("profiler"), m_engineDir);
        share("profiler");
    }
    return m_log != nullptr && m_threads != nullptr && m_files != nullptr;
}

CModule& CHost::module(const std::string& name) {
    auto& slot = m_modules[name];
    if (slot == nullptr) {
        slot = std::make_unique<CModule>();
        if (slot->load(m_engineDir / moduleFileName(name))) {
            registerModuleFactory(slot->factory());
        }
    }
    return *slot;
}

void CHost::pump() {
    if (m_files != nullptr) {
        m_files->pump();
    }
    if (m_threads != nullptr) {
        m_threads->pumpMain();
    }
}

void CHost::exit(int code) {
    if (m_threads != nullptr) {
        m_threads->shutdown();
    }
    exitProcess(m_log, code);
}

SessionNetworks_t createSessionNetworks(INetworkFactory& factory, ESessionMode mode) {
    switch (mode) {
        case ESessionMode::kOffline: return {.server = factory.createLoopback(), .client = factory.createLoopback()};
        case ESessionMode::kListen:
            return {.server = factory.createCombined(factory.createLoopback(), factory.createNetwork()),
                    .client = factory.createLoopback()};
        case ESessionMode::kClient: return {.client = factory.createNetwork()};
        case ESessionMode::kDedicated: return {.server = factory.createNetwork()};
    }
    return {};
}

}  // namespace zigzag
