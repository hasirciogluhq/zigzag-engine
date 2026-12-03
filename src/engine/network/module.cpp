#include "engine/network/network_factory.hpp"
#include "engine/interface/create_interface.hpp"

namespace zigzag {

ZIGZAG_EXPOSE_INTERFACE(CNetworkFactory, INetworkFactory, kNetworkFactoryInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
