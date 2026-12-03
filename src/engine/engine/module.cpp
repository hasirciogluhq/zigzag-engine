#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_engine.hpp"
#include "engine/engine/session.hpp"

#include <memory>
#include <vector>

namespace zigzag {
namespace {

// Interface: IEngineFactory (EngineFactory001). Keeps every end it made alive.
class CEngineFactory final : public IEngineFactory {
public:
    [[nodiscard]] IEngineToServer* createServer() override {
        m_servers.push_back(std::make_unique<CEngineServer>());
        return m_servers.back().get();
    }
    [[nodiscard]] IEngineToClient* createClient() override {
        m_clients.push_back(std::make_unique<CEngineClient>());
        return m_clients.back().get();
    }

private:
    std::vector<std::unique_ptr<CEngineServer>> m_servers;
    std::vector<std::unique_ptr<CEngineClient>> m_clients;
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CEngineFactory, IEngineFactory, kEngineFactoryInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
