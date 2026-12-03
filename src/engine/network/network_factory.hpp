#pragma once

#include "engine/interface/i_network.hpp"

#include <memory>
#include <vector>

namespace zigzag {

// Interface: INetworkFactory (NetworkFactory001). Keeps every network instance it created alive.
class CNetworkFactory final : public INetworkFactory {
public:
    [[nodiscard]] INetwork* createNetwork() override;
    [[nodiscard]] INetwork* createLoopback() override;
    [[nodiscard]] INetwork* createCombined(INetwork* local, INetwork* remote) override;

private:
    std::vector<std::unique_ptr<INetwork>> m_networks;
};

}  // namespace zigzag
