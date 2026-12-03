#pragma once

#include "engine/interface/i_engine_to_client.hpp"
#include "engine/interface/i_engine_to_server.hpp"

namespace zigzag {

// engine.dll's entry: makes the two ends of a session. Every call gives a new, independent end, so one process
// may hold any mix: a dedicated server (one server), a client (one client), a game that is its own server (one of
// each, see INetworkFactory::createLoopback), split screen (several clients), several servers.
// Each end gets its own network, variables and replication in its description; ends share nothing.
// The factory owns what it made until the module exits (no ownership transfer).
class IEngineFactory {
public:
    virtual ~IEngineFactory() = default;
    [[nodiscard]] virtual IEngineToServer* createServer() = 0;
    [[nodiscard]] virtual IEngineToClient* createClient() = 0;
};

inline constexpr char kEngineFactoryInterface[] = "EngineFactory001";

}  // namespace zigzag
