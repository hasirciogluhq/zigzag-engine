#include "engine/network/network_factory.hpp"

#include "engine/network/loopback_network.hpp"
#include "engine/network/network_system.hpp"

namespace zigzag {

INetwork* CNetworkFactory::createNetwork() {
    m_networks.push_back(std::make_unique<CNetworkSystem>());
    return m_networks.back().get();
}

INetwork* CNetworkFactory::createLoopback() {
    m_networks.push_back(std::make_unique<CLoopbackNetwork>());
    return m_networks.back().get();
}

INetwork* CNetworkFactory::createCombined(INetwork* local, INetwork* remote) {
    if (local == nullptr || remote == nullptr) {
        return nullptr;
    }
    m_networks.push_back(std::make_unique<CCombinedNetwork>(local, remote));
    return m_networks.back().get();
}

}  // namespace zigzag
