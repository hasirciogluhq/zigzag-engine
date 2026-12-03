#include "engine/interface/create_interface.hpp"
#include "engine/replication/replication_system.hpp"

namespace zigzag {

ZIGZAG_EXPOSE_INTERFACE(CReplicationFactory, IReplicationFactory, kReplicationFactoryInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
