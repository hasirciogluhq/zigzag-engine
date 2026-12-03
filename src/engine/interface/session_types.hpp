#pragma once

#include <cstdint>

namespace zigzag {

// Shared by IEngineToServer and IEngineToClient.

// A client of a session. It stays the same when the client's connection breaks and comes back (a resumed session),
// which is why it is not the transport's PeerId_t. 0 is invalid.
using ClientId_t = uint32_t;

// Why a session ended (or, on the server, why a client is gone for good). Events also carry a text with details.
enum class EDisconnectReason : uint8_t {
    kLeft,            // the client closed the session itself
    kKicked,          // the server's game code removed it (kick)
    kRejected,        // the server's game code did not let it in (reject)
    kTimedOut,        // nothing was heard for too long, or nobody answered a join in time
    kConnectionLost,  // the connection broke and could not be resumed
    kServerClosed,    // the server stopped
    kServerFull,
    kWrongVersion,    // protocol numbers differ
    kSessionExpired,  // a resume was asked for a session the server no longer holds
    kOverflow,        // too many reliable messages were waiting for the other end
    kBadHandshake,
};

}  // namespace zigzag
