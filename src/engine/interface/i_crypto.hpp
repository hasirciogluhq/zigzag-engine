#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace zigzag {

// crypto.dll interface: the cryptographic building blocks, all from libsodium (nothing here is home-made).
// It holds no state and no keys: callers own their keys and pass them in.
//
// What each block is for:
//   exchangeKeys + sessionKeys  two ends agree on secret keys over an open line (X25519)
//   seal / open                 encrypt + authenticate a message with such a key (ChaCha20-Poly1305)
//   signKeys / sign / verify    prove who sent something (Ed25519): a server's identity
//   hash                        a fingerprint of data (BLAKE2b)
// network.dll uses these to encrypt connections (INetwork::setEncryption). Secrets at rest (passwords, tokens on
// disk) are secrets.dll's job.

inline constexpr std::size_t kCryptoKeySize = 32;
inline constexpr std::size_t kCryptoSignatureSize = 64;
inline constexpr std::size_t kCryptoSealOverhead = 16;  // bytes seal() adds

using CryptoKey_t = std::array<uint8_t, kCryptoKeySize>;
using CryptoSignature_t = std::array<uint8_t, kCryptoSignatureSize>;

// One end's half of a key exchange. Make a new one per connection and forget it afterwards.
struct ExchangeKeys_t {
    CryptoKey_t publicKey{};  // send this to the other end
    CryptoKey_t secretKey{};  // never leaves this process
};

// A long-term identity: sign with the secret key, anyone checks with the public key.
struct SignKeys_t {
    CryptoKey_t publicKey{};
    CryptoKey_t secretKey{};
};

// Two keys, one per direction. One end's `send` is the other end's `receive`.
struct SessionKeys_t {
    CryptoKey_t receive{};
    CryptoKey_t send{};
};

class ICrypto {
public:
    virtual ~ICrypto() = default;

    // Unpredictable bytes from the operating system.
    virtual void randomBytes(std::span<uint8_t> out) const = 0;

    [[nodiscard]] virtual ExchangeKeys_t exchangeKeys() const = 0;
    // server: which end we are (the two ends must say different things). nullopt: the other end's key is not usable.
    [[nodiscard]] virtual std::optional<SessionKeys_t> sessionKeys(bool server, const ExchangeKeys_t& own,
                                                                   const CryptoKey_t& otherPublicKey) const = 0;

    // Encrypts `plain`. The result is kCryptoSealOverhead bytes longer and cannot be changed unnoticed.
    // nonce: a number that is NEVER used twice with the same key (a message counter).
    // associated: bytes that are not encrypted but are protected against change (a header); open() needs the same.
    [[nodiscard]] virtual std::vector<uint8_t> seal(const CryptoKey_t& key, uint64_t nonce, std::span<const uint8_t> associated,
                                                    std::span<const uint8_t> plain) const = 0;
    // nullopt: wrong key, wrong nonce, or the bytes were changed.
    [[nodiscard]] virtual std::optional<std::vector<uint8_t>> open(const CryptoKey_t& key, uint64_t nonce,
                                                                   std::span<const uint8_t> associated,
                                                                   std::span<const uint8_t> sealed) const = 0;

    [[nodiscard]] virtual SignKeys_t signKeys() const = 0;
    // The public key that belongs to a secret key.
    [[nodiscard]] virtual CryptoKey_t signPublicKey(const CryptoKey_t& secretKey) const = 0;
    [[nodiscard]] virtual CryptoSignature_t sign(const CryptoKey_t& secretKey, std::span<const uint8_t> message) const = 0;
    [[nodiscard]] virtual bool verify(const CryptoKey_t& publicKey, std::span<const uint8_t> message,
                                      const CryptoSignature_t& signature) const = 0;

    [[nodiscard]] virtual CryptoKey_t hash(std::span<const uint8_t> data) const = 0;
    // Comparison that takes the same time whatever the bytes are (use it for secrets, never ==).
    [[nodiscard]] virtual bool equal(std::span<const uint8_t> a, std::span<const uint8_t> b) const = 0;
    // Overwrites memory in a way the compiler cannot remove.
    virtual void wipe(std::span<uint8_t> bytes) const = 0;
};

inline constexpr char kCryptoInterface[] = "Crypto001";

}  // namespace zigzag
