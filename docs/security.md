# Encryption and secrets

Two modules, both thin layers over **libsodium** (no home-made cryptography anywhere in the engine), and one feature built on them.

| Module | Interface | For |
| --- | --- | --- |
| `crypto.dll` | `Crypto001` (`i_crypto.hpp`) | Building blocks: key exchange, authenticated encryption, signatures, hashing. Holds no keys. |
| `secrets.dll` | `SecretsFactory001` (`i_secrets.hpp`) | Credentials and other secrets encrypted **at rest** (a vault file, or a single sealed blob). |
| `network.dll` | `INetwork::setEncryption` | Encrypted connections, using `Crypto001`. |

## Encrypted connections

The host turns it on on each transport before `listen()` / `connect()`; `IEngineToServer` / `IEngineToClient` need no change, everything they send (handshake, the resume token, snapshots, inputs, messages) travels sealed.

```cpp
auto* crypto = cryptoModule.getInterface<zigzag::ICrypto>(zigzag::kCryptoInterface);
serverNetwork->setEncryption({.crypto = crypto, .identity = serverSecretKey});
clientNetwork->setEncryption({.crypto = crypto, .expectedServer = serverPublicKey});
```

- **Key exchange per connection** (X25519): two fresh keys, one per direction. Nothing long-lived encrypts traffic, so a key stolen later does not open recorded sessions.
- **Every packet is sealed** (ChaCha20-Poly1305): reliable packets and datagrams alike. A changed, forged or replayed packet is refused; on the reliable path that closes the connection, on the datagram path it is dropped silently.
- **Both ends or neither.** An encrypted end refuses a plain one, and a client that wants encryption never falls back to plain.
- **Who is the server?** Encryption alone does not answer that. A server with an `identity` (an Ed25519 secret key from `ICrypto::signKeys()`) signs its half of the key exchange. The client either pins the public key (`expectedServer`: any other server is refused) or reads `serverIdentity()` after connecting and decides itself (trust on first use, a list from a master server). How the public key reaches the client is the game's business.
- Cost on the wire: 16 bytes per reliable packet, 24 per datagram. The 1200-byte limit of a datagram is still the user's payload.

Without an identity check the traffic is hidden from listeners but not protected against someone who sits in the middle and answers as the server.

## Secrets at rest (`secrets.dll`)

A **vault** is a set of named secrets in one encrypted file, decrypted only in memory while unlocked.

```cpp
zigzag::ISecrets* vault = secretsFactory->createSecrets();
if (vault->load(path, password) == zigzag::ESecretsResult::kNoFile) vault->create(password);
vault->setText("backend_token", token);
vault->save(path);
vault->lock();   // wipes the secrets and the key from memory
```

- **Protection:** a password, stretched with Argon2id so guessing is slow (`ESecretCost`: `kInteractive`, `kModerate`, `kSensitive`), or a 32-byte key the caller keeps elsewhere (`createWithKey` / `loadWithKey`: the operating system's keychain, a hardware key).
- **Encryption:** XChaCha20-Poly1305 with a fresh random nonce per save. Names are encrypted too. A wrong password and a tampered file give the same answer (`kWrongKey`); a file that is not a vault gives `kCorrupt`.
- **Files:** written to a temporary file and renamed, owner-only permissions.
- **One value without a vault:** `sealBlob(password, bytes)` / `openBlob(password, sealed)`.
- `changePassword` / `changeKey` re-protect an open vault at the next `save()`.

The engine does not decide what the secrets are, where the password comes from, or who a player is: that stays the game's.

## Limits today

- Secrets are plain in memory while a vault is unlocked (wiped on `lock()`); the pages are not locked against swapping.
- No key rotation inside a connection: one pair of keys for its lifetime.
- The server's identity key is handed in as bytes; storing it safely (a vault, a key-management service) is the host's job.
