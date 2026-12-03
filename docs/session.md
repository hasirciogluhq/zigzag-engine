# Online sessions

Three layers, each usable on its own:

| Layer | Module | Interface | Does |
| --- | --- | --- | --- |
| Transport | `network.dll` | `NetworkFactory001` | bytes over TCP + UDP ([networking.md](networking.md)) |
| State sync | `replication.dll` | `ReplicationFactory001` | snapshots, delta, clock, interpolation, prediction; no sockets |
| Session | `engine.dll` | `EngineFactory001` (`IEngineToServer`, `IEngineToClient`) | joining, events, inputs, messages, console, replicated variables, on top of the two above |

Settings for all of it are variables ([vars.md](vars.md)). The engine knows no game rules: state, inputs and messages are the game's own structs as bytes.

## IEngineToServer / IEngineToClient (`EngineFactory001`)

`src/engine/interface/i_engine.hpp` (`IEngineFactory`), `i_engine_to_server.hpp`, `i_engine_to_client.hpp`; implementation in `src/engine/engine/`.

`IEngineFactory::createServer()` / `createClient()` give a new, independent end at every call, so one process holds whatever it needs:

| Process | Ends | Networks ([networking.md](networking.md)) |
| --- | --- | --- |
| Dedicated server | one server | sockets |
| Client | one client | sockets |
| Single player | one server + one client | loopback on both: no socket is opened |
| Listen server (the host plays too) | one server + one client | server: combined (loopback + sockets); host's client: loopback |
| Split screen | several clients | one each |

The game code is the same in every row: the host's own player joins through the same `kClientConnecting` / `accept` path as everybody else. The host creates the pieces and hands them in:

```cpp
zigzag::IEngineToServer* server = engineFactory->createServer();
zigzag::IVars* vars = varsFactory->createVars();
server->start({.network = networkFactory->createNetwork(), .vars = vars,
               .replication = replicationFactory->createServer({.tickSeconds = dt, .vars = vars}),
               .tickSeconds = dt, .protocol = 1}, port);
```

A server tick:

```cpp
server->beginTick();                          // variables commit, network is read
while (auto event = server->nextEvent()) {}   // kClientConnecting, kAuth, kClientConnected, kClientSuspended, kClientResumed,
                                              // kClientDisconnected, kInput, kMessage, kCommand
// simulate; server->setState(entity, component, bytes); server->ackInput(client, sequence);
server->endTick();                            // snapshots go out
```

A client frame:

```cpp
client->update(now);                          // variables commit, network is read, snapshots are acknowledged
while (auto event = client->nextEvent()) {}   // kAuth, kConnected, kConnectionLost, kReconnected, kDisconnected, kMessage, kPrint
client->sendInput(prediction->predict(input), input);
client->sample(now, records);                 // the world, interpolated
```

The client starts with `initialize(desc)`, `defineComponent(...)`, then `connect(host, port, connectData)`.

### Who may join is the game's decision

The engine checks only the **protocol version** (`desc.protocol`, the game's own number) and the **player limit** (`sv_maxclients`). Everything about identity is open:

1. The client calls `connect(host, port, connectData)`. `connectData` is opaque bytes: a platform ticket, a launcher token, a name, or nothing.
2. The server's game code gets `kClientConnecting` with those bytes.
3. If one step is not enough, both sides exchange more opaque bytes: `server->sendAuth(client, bytes)` ↔ `client->sendAuth(bytes)`, each arriving as a `kAuth` event.
4. The game calls `server->accept(client)` or `server->reject(client, reason)`. It may take its time (asking a backend); a client nobody answers for within `sv_connect_timeout` seconds is refused with "timed out".

Until accepted, a client receives no snapshots and its inputs, messages and commands are not heard. `setClientName(client, name)` is only a label for `status`.

### A broken connection is not the end of a client

The game sees clients as `ClientId_t`, which is **not** the transport's peer id: it stays the same when the connection breaks and comes back.

| What happens | Server event | Client event |
| --- | --- | --- |
| The connection breaks, or one end is silent for `sv_timeout` / `cl_timeout` seconds | `kClientSuspended` | `kConnectionLost` (state `kReconnecting`) |
| The client comes back within `sv_reconnect_grace` seconds | `kClientResumed` | `kReconnected` |
| It does not | `kClientDisconnected` (`kTimedOut`) | `kDisconnected` (`kSessionExpired` or `kConnectionLost`) |
| The client calls `disconnect()` | `kClientDisconnected` (`kLeft`), at once | |
| `kick`, `reject`, server `stop()` | `kClientDisconnected` | `kDisconnected` with the reason; no resume is tried |

Who does what:

- **The engine** keeps the session: the `ClientId_t`, its name, its visibility settings, its acknowledged input number and its place among `sv_maxclients`. On accepting a client the server gives it a secret token; showing that token on a new connection is what resumes the session. After a resume the client gets a **full snapshot**, so its picture of the world is whole again without the game doing anything.
- **Reliable traffic is not lost and not doubled.** Reliable game messages, prints, commands and variable changes are numbered and acknowledged above TCP. What was on the wire when the connection broke, and what either side sent while it was down, arrives after the resume, once and in order. While a client is suspended, `sendMessage(..., kReliable)` and `print` still return true: they wait (at most `net_reliable_buffer` of them; beyond that the session ends with `kOverflow`). Unreliable sends return false.
- **The game** decides what a suspended player *is*: on `kClientSuspended` keep its entity (freeze it, hand it to a bot, make it invulnerable, whatever the rules say), on `kClientResumed` give control back, on `kClientDisconnected` clean up. Anything that must outlive the grace period or a server restart (inventory, progress) is the game's own storage, keyed by the identity it learned from the connect data.
- **The client** reconnects by itself (`cl_reconnect`, `cl_reconnect_attempts`, `cl_reconnect_delay`) or when the game calls `reconnect()`. Meanwhile `sample()` keeps returning the last known world and reliable sends wait. `setConnectData()` replaces the bytes shown on a resume (a ticket that expires).
- With `sv_resume_auth 1` the token alone is not enough: a returning client arrives as `kClientConnecting` with `resuming = true` and its connect data, and resumes only on `accept()`.

`EDisconnectReason` (`session_types.hpp`) says why a session ended: `kLeft`, `kKicked`, `kRejected`, `kTimedOut`, `kConnectionLost`, `kServerClosed`, `kServerFull`, `kWrongVersion`, `kSessionExpired`, `kOverflow`, `kBadHandshake`.

| Variable | Default | |
| --- | --- | --- |
| `sv_timeout` / `cl_timeout` | 10 | seconds of silence before the connection counts as lost |
| `sv_reconnect_grace` | 30 | seconds a suspended client is kept; 0 = a broken connection ends the session |
| `sv_resume_auth` | 0 | 1 = the game must `accept()` a returning client again |
| `cl_reconnect` | 1 | reconnect without being asked |
| `cl_reconnect_attempts` | 10 | tries before giving up |
| `cl_reconnect_delay` | 1.0 | seconds between tries |
| `net_reliable_buffer` | 1024 | reliable messages that may wait for the other end |

### Other traffic

- **Game messages:** `sendMessage(channel, bytes, deliver)` both ways; the channel is the game's own message type.
- **Inputs:** `client->sendInput(sequence, bytes)` (unreliable) → `kInput` on the server. The game applies it and calls `ackInput(client, sequence)`; the client reads it back as `ackedInput()`.
- **Console:** `client->serverCommand(line)` → `kCommand` (the game decides what a client may run); `server->print(client, text)` → `kPrint`.
- **Variables:** `kReplicated` variables are sent on join and whenever they change. `sv_cheats` is one of them.
- **Leaving:** `kick(client, reason)`; the client's `kDisconnected` event carries the reason.

Other server variables: `sv_maxclients`, `sv_connect_timeout`, `sv_snapshot_interval`, `sv_cheats`. Commands: `status`, `kick <client> [reason]`, `say <text>`.

## Replication (`replication.dll`)

`src/engine/interface/i_replication.hpp`. State is a set of **records**: (entity, component) → a fixed number of bytes. Each component is described once, on both ends:

```cpp
zigzag::ComponentDesc_t transform{
    .id = 1, .name = "transform", .size = sizeof(Transform_t),
    .fields = {{.offset = 0, .type = zigzag::EFieldType::kVec3}, {.offset = 12, .type = zigzag::EFieldType::kAngle}},
    .sendInterval = 1, .priority = 5, .interpolation = zigzag::EInterpolation::kLinear};
```

This is the per-component policy; the variables only set global defaults and limits.

| Policy | Meaning |
| --- | --- |
| `sendInterval` | in ticks: 1 = every tick, 4 = every fourth (a new record is always sent at once) |
| `priority` | when the packet is full, higher goes first; the rest waits for the next packet |
| `interpolation` | `kSnap` (no blending), `kLinear` (blend the fields), `kExtrapolate` (blend, and keep moving when news stops) |
| `fields` | which bytes blend: `kFloat`, `kVec3`, `kQuat` (slerp), `kAngle` (short way around); other bytes are copied |

- **Delta:** the server remembers what each client acknowledged and sends only records that differ from that snapshot, plus removals. Lost packets need no resend: the next one is built on the last acknowledged snapshot. Granularity is one record (a changed record is sent whole).
- **Relevance:** `setEntityVisible(peer, entity, false)` makes an entity not exist for that client.
- **Clock:** the client estimates the server clock from snapshot arrivals and the round trip from echoed timestamps: `serverTime(localTime)`, `rttSeconds()`.
- **Interpolation:** `sample(localTime, out)` returns the state `net_interp_delay` behind the newest snapshot, blended per component.
- **Prediction (`IPrediction`):** the game gives its own state struct, input struct and step function. `predict(input)` applies and remembers an input; `reconcile(sequence, serverState)` compares with what was predicted and, on a mismatch, resets to the server's state and replays the unconfirmed inputs. `setEqual` allows a tolerance.

| Variable | Default | |
| --- | --- | --- |
| `net_delta` | 1 | 0 = send everything every time |
| `net_max_packet_bytes` | 1150 | budget of one snapshot |
| `net_snapshot_history` | 64 | snapshots kept per side |
| `net_interpolate` | 1 | 0 = always show the newest snapshot |
| `net_interp_delay` | 0.1 | seconds behind the newest snapshot |
| `net_extrapolate_max` | 0.25 | seconds `kExtrapolate` continues without news |
| `net_predict` | 1 | 0 = show only what the server confirmed |
| `net_predict_max_inputs` | 128 | unconfirmed inputs kept |

Profiles: `lan`, `wan`, `bad` (the last one also turns on fake lag, jitter and loss).

## Limits today

- Encryption is off unless the host turns it on on the two transports (`INetwork::setEncryption`, see [security.md](security.md)); without it the resume token travels in the clear, like everything else. No NAT traversal.
- A session lives in the server's memory: it survives a broken connection, not a server restart.
- Delta is per record, not per field or bit-packed.
- The server keeps a full copy of each client's view per remembered snapshot; fine for hundreds of records, not tuned for tens of thousands.
- No server-side lag compensation (rewinding the world for hit tests).
- The host's own player still pays serialization and the snapshot delay: loopback removes the sockets, not the session.
