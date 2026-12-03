#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_crypto.hpp"

#include <sodium.h>

namespace zigzag {
namespace {

// ChaCha20-Poly1305 (IETF) takes a 12-byte nonce: ours is the 64-bit counter, little-endian, after four zero bytes.
std::array<uint8_t, crypto_aead_chacha20poly1305_IETF_NPUBBYTES> nonceBytes(uint64_t nonce) {
    std::array<uint8_t, crypto_aead_chacha20poly1305_IETF_NPUBBYTES> bytes{};
    for (std::size_t i = 0; i < 8; ++i) {
        bytes[4 + i] = static_cast<uint8_t>(nonce >> (8 * i));
    }
    return bytes;
}

// Crypto001: libsodium behind the engine's interface.
class CCrypto final : public ICrypto {
public:
    CCrypto() { m_ready = sodium_init() >= 0; }

    void randomBytes(std::span<uint8_t> out) const override { randombytes_buf(out.data(), out.size()); }

    [[nodiscard]] ExchangeKeys_t exchangeKeys() const override {
        ExchangeKeys_t keys;
        crypto_kx_keypair(keys.publicKey.data(), keys.secretKey.data());
        return keys;
    }

    [[nodiscard]] std::optional<SessionKeys_t> sessionKeys(bool server, const ExchangeKeys_t& own,
                                                           const CryptoKey_t& otherPublicKey) const override {
        SessionKeys_t keys;
        const auto derive = server ? crypto_kx_server_session_keys : crypto_kx_client_session_keys;
        if (derive(keys.receive.data(), keys.send.data(), own.publicKey.data(), own.secretKey.data(), otherPublicKey.data()) != 0) {
            return std::nullopt;
        }
        return keys;
    }

    [[nodiscard]] std::vector<uint8_t> seal(const CryptoKey_t& key, uint64_t nonce, std::span<const uint8_t> associated,
                                            std::span<const uint8_t> plain) const override {
        std::vector<uint8_t> sealed(plain.size() + kCryptoSealOverhead);
        unsigned long long size = 0;
        crypto_aead_chacha20poly1305_ietf_encrypt(sealed.data(), &size, plain.data(), plain.size(), associated.data(),
                                                  associated.size(), nullptr, nonceBytes(nonce).data(), key.data());
        sealed.resize(size);
        return sealed;
    }

    [[nodiscard]] std::optional<std::vector<uint8_t>> open(const CryptoKey_t& key, uint64_t nonce, std::span<const uint8_t> associated,
                                                           std::span<const uint8_t> sealed) const override {
        if (sealed.size() < kCryptoSealOverhead) {
            return std::nullopt;
        }
        std::vector<uint8_t> plain(sealed.size() - kCryptoSealOverhead);
        unsigned long long size = 0;
        if (crypto_aead_chacha20poly1305_ietf_decrypt(plain.data(), &size, nullptr, sealed.data(), sealed.size(), associated.data(),
                                                      associated.size(), nonceBytes(nonce).data(), key.data()) != 0) {
            return std::nullopt;
        }
        plain.resize(size);
        return plain;
    }

    [[nodiscard]] SignKeys_t signKeys() const override {
        SignKeys_t keys;
        randomBytes(keys.secretKey);
        keys.publicKey = signPublicKey(keys.secretKey);
        return keys;
    }

    [[nodiscard]] CryptoKey_t signPublicKey(const CryptoKey_t& secretKey) const override {
        CryptoKey_t publicKey{};
        std::array<uint8_t, crypto_sign_SECRETKEYBYTES> expanded{};
        crypto_sign_seed_keypair(publicKey.data(), expanded.data(), secretKey.data());
        sodium_memzero(expanded.data(), expanded.size());
        return publicKey;
    }

    [[nodiscard]] CryptoSignature_t sign(const CryptoKey_t& secretKey, std::span<const uint8_t> message) const override {
        // Our secret key is libsodium's 32-byte seed; the 64-byte form it signs with is rebuilt and wiped each time.
        CryptoKey_t publicKey{};
        std::array<uint8_t, crypto_sign_SECRETKEYBYTES> expanded{};
        crypto_sign_seed_keypair(publicKey.data(), expanded.data(), secretKey.data());
        CryptoSignature_t signature{};
        crypto_sign_detached(signature.data(), nullptr, message.data(), message.size(), expanded.data());
        sodium_memzero(expanded.data(), expanded.size());
        return signature;
    }

    [[nodiscard]] bool verify(const CryptoKey_t& publicKey, std::span<const uint8_t> message,
                              const CryptoSignature_t& signature) const override {
        return crypto_sign_verify_detached(signature.data(), message.data(), message.size(), publicKey.data()) == 0;
    }

    [[nodiscard]] CryptoKey_t hash(std::span<const uint8_t> data) const override {
        CryptoKey_t digest{};
        crypto_generichash(digest.data(), digest.size(), data.data(), data.size(), nullptr, 0);
        return digest;
    }

    [[nodiscard]] bool equal(std::span<const uint8_t> a, std::span<const uint8_t> b) const override {
        return a.size() == b.size() && sodium_memcmp(a.data(), b.data(), a.size()) == 0;
    }

    void wipe(std::span<uint8_t> bytes) const override { sodium_memzero(bytes.data(), bytes.size()); }

private:
    bool m_ready = false;
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CCrypto, ICrypto, kCryptoInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
