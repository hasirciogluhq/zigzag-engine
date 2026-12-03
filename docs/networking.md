# Networking (`network.dll`, `NetworkFactory001`)

Interface: `src/engine/interface/i_network.hpp` (`INetwork`, created by `INetworkFactory`). Implementation: `src/engine/network/`.

The module carries **bytes only**. What the bytes mean, how they are serialized and whether they are compressed is the user's business (`compression.dll` is there if wanted, see [compression.md](compression.md)).

## One port, two transports

| `EDeliver` | Transport | Behaviour |
| --- | --- | --- |
| `kReliable` | TCP (`TCP_NODELAY`) | Ordered, guaranteed |
| `kUnreliable` | UDP | May be lost or reordered. At most `kMaxUnreliableSize` (1200 bytes); `send` returns false for more, or before the UDP path is bound |

Both use the same port number.

## API

- Server: `listen(port)`. Client: `connect(host, port)`, `connected()`, `localPeer()`.
- **Nothing blocks.** `connect()` only starts the attempt: a host name is looked up in a job on the shared pool ([threads.md](threads.md)), the TCP connection is opened non-blocking, and both are followed up in `pump()`. The outcome is an event: `kConnected`, or `kDisconnected` when it failed (unknown host, nobody listening, handshake refused or not finished in 10 seconds).
- `setEncryption({crypto, identity, expectedServer})` before `listen()` / `connect()` encrypts the connection ([security.md](security.md)).
- `send(peer, bytes, deliver)`, `broadcast(bytes, deliver)`, `disconnect(peer)`, `shutdown()`.
- `pump()` once per tick reads and writes the sockets and queues events; it does not block. `nextEvent()` / `hasEvent()` take them out.
- Events (`NetEvent_t`): `kConnected`, `kDisconnected`, `kPacket` (with `peer`, `deliver`, `data`). The client addresses the server as `kServerPeer`.

A process that is both a server and a client asks the factory twice; each call gives its own instance.

## A game that is its own server (loopback)

The factory makes three kinds of `INetwork`; the user code on top (the session, a game) cannot tell them apart.

| Call | What it is |
| --- | --- |
| `createNetwork()` | Sockets: TCP + UDP on one port |
| `createLoopback()` | Inside the process only: no socket, no port of the operating system, nothing leaves the process |
| `createCombined(local, remote)` | One server-side network over two: `local` for the host's own client, `remote` for everybody else |

```cpp
// Single player: no sockets at all.
INetwork* serverNet = factory->createLoopback();
INetwork* clientNet = factory->createLoopback();

// Listen server: the host plays on loopback, other players come in over sockets.
INetwork* serverNet = factory->createCombined(factory->createLoopback(), factory->createNetwork());
INetwork* clientNet = factory->createLoopback();

serverNet->listen(port);
clientNet->connect("", port);   // the number only pairs the two ends; the host name is ignored
```

- **Loopback** gives the same events and the same answers as sockets (`kConnected`, `kDisconnected`, the 1200-byte limit of `kUnreliable`, nobody listening → `kDisconnected`). A packet becomes an event at the other end's next `pump()`. Both kinds of delivery arrive and stay in order.
- **Fake lag, jitter and loss work on loopback exactly as on sockets** (`setConditions`, `net_fake_*`), so netcode is tested the same way in single player.
- Loopback numbers are their own number space: they do not collide with real ports. Encryption is not applied on loopback (the bytes never leave the process's memory).
- **Combined:** `listen(port)` opens both on the same number; events come as one stream; ids of loopback peers carry `kLocalPeerBit`, so the two never collide. Encryption applies to the socket side. It cannot `connect()`.

This module is the transport only. Joining, snapshots, inputs and replicated variables on top of it are in [session.md](session.md).

## A worse connection on purpose

`setConditions(NetConditions_t{lagMs, jitterMs, loss})` delays and drops what this end sends, to test netcode on one machine: lag applies to everything, jitter and loss only to `kUnreliable`. `bindVars(vars)` defines `net_fake_lag_ms`, `net_fake_jitter_ms` and `net_fake_loss` and follows them instead ([vars.md](vars.md)).

## Handshake and wire format

Plain: the server's first TCP frame is `[0][peer id][UDP token]`.

Encrypted: the server sends `[1][its exchange key][has identity][identity public key][signature]`, the client answers `[its exchange key]`, and the server's `[peer id][UDP token]` follows as the first sealed frame. The server's user hears `kConnected` only after that.

Either way the client then sends its token over UDP until the server acknowledges it; that datagram is how the server learns the client's UDP address (with encryption it is sealed, so the address cannot be claimed by someone else). Until then `kUnreliable` sends fail.

Wire: TCP `[u32 length][data]`, UDP `[u32 token][data]`. Encrypted: TCP `[u32 length][sealed data]` (the nonce is the frame count), UDP `[u32 token][u64 counter][sealed data]` (a replay window of 64 counters).

State: a client owns at most one `Connection_t`; the server owns `m_clients`, a map of `Client_t` each holding its `Connection_t` (TCP socket + buffers + UDP token and address).

## Coroutines (`engine/interface/network_task.hpp`)

```cpp
zigzag::net::Task serve(zigzag::INetwork& network) {
    while (true) {
        const zigzag::NetEvent_t event = co_await zigzag::net::nextEvent(network);
        // handle it
    }
}
```

`net::Task` starts at once and destroys itself when it finishes. `pump()` resumes the waiting coroutine when events arrive. One waiter at a time.
