#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_secrets.hpp"
#include "engine/interface/wire.hpp"

#include <sodium.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>

namespace zigzag {
namespace {

// Sealed data (a vault file or a blob), little-endian:
//   [4 "ZZSV"][u8 version 1][u8 protection][16 salt][u64 ops limit][u64 memory limit][24 nonce][ciphertext + tag]
// Everything before the ciphertext is authenticated with it, so a changed header is refused too.
// Vault content before encryption: [u32 count] then count x { [text name][u32 size][bytes] }.
constexpr std::array<uint8_t, 4> kMagic{'Z', 'Z', 'S', 'V'};
constexpr uint8_t kVersion = 1;
constexpr std::size_t kKeySize = crypto_aead_xchacha20poly1305_ietf_KEYBYTES;
constexpr std::size_t kNonceSize = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES;
constexpr std::size_t kSaltSize = crypto_pwhash_SALTBYTES;
constexpr std::size_t kHeaderSize = 4 + 1 + 1 + kSaltSize + 8 + 8 + kNonceSize;
constexpr uint64_t kMaxMemoryLimit = 2ull * 1024 * 1024 * 1024;  // a file asking for more is not ours
constexpr uint64_t kMaxOpsLimit = 16;

enum class EProtection : uint8_t { kPassword, kKey };

using Key_t = std::array<uint8_t, kKeySize>;
using Salt_t = std::array<uint8_t, kSaltSize>;

// How the key of some sealed data is made.
struct Protection_t {
    EProtection kind = EProtection::kPassword;
    Salt_t salt{};
    uint64_t opsLimit = 0;
    uint64_t memoryLimit = 0;
};

void wipe(std::vector<uint8_t>& bytes) {
    sodium_memzero(bytes.data(), bytes.size());
    bytes.clear();
}

Protection_t passwordProtection(ESecretCost cost) {
    Protection_t protection{.kind = EProtection::kPassword};
    randombytes_buf(protection.salt.data(), protection.salt.size());
    switch (cost) {
        case ESecretCost::kInteractive:
            protection.opsLimit = crypto_pwhash_OPSLIMIT_INTERACTIVE;
            protection.memoryLimit = crypto_pwhash_MEMLIMIT_INTERACTIVE;
            break;
        case ESecretCost::kModerate:
            protection.opsLimit = crypto_pwhash_OPSLIMIT_MODERATE;
            protection.memoryLimit = crypto_pwhash_MEMLIMIT_MODERATE;
            break;
        case ESecretCost::kSensitive:
            protection.opsLimit = crypto_pwhash_OPSLIMIT_SENSITIVE;
            protection.memoryLimit = crypto_pwhash_MEMLIMIT_SENSITIVE;
            break;
    }
    return protection;
}

// Argon2id: slow and memory-hungry on purpose. false: not enough memory.
bool deriveKey(const Protection_t& protection, std::string_view password, Key_t& key) {
    return crypto_pwhash(key.data(), key.size(), password.data(), password.size(), protection.salt.data(), protection.opsLimit,
                         protection.memoryLimit, crypto_pwhash_ALG_ARGON2ID13) == 0;
}

std::vector<uint8_t> sealData(const Protection_t& protection, const Key_t& key, std::span<const uint8_t> plain) {
    std::vector<uint8_t> out(kMagic.begin(), kMagic.end());
    wire::put<uint8_t>(out, kVersion);
    wire::put<uint8_t>(out, static_cast<uint8_t>(protection.kind));
    wire::putBytes(out, protection.salt);
    wire::put<uint64_t>(out, protection.opsLimit);
    wire::put<uint64_t>(out, protection.memoryLimit);
    std::array<uint8_t, kNonceSize> nonce{};
    randombytes_buf(nonce.data(), nonce.size());  // 192 random bits: never the same twice
    wire::putBytes(out, nonce);

    std::vector<uint8_t> sealed(plain.size() + crypto_aead_xchacha20poly1305_ietf_ABYTES);
    unsigned long long size = 0;
    crypto_aead_xchacha20poly1305_ietf_encrypt(sealed.data(), &size, plain.data(), plain.size(), out.data(), out.size(), nullptr,
                                               nonce.data(), key.data());
    out.insert(out.end(), sealed.begin(), sealed.begin() + static_cast<std::ptrdiff_t>(size));
    return out;
}

// The header of sealed data. nullopt: not ours.
std::optional<Protection_t> readProtection(std::span<const uint8_t> sealed) {
    if (sealed.size() < kHeaderSize + crypto_aead_xchacha20poly1305_ietf_ABYTES ||
        !std::equal(kMagic.begin(), kMagic.end(), sealed.begin()) || sealed[4] != kVersion || sealed[5] > 1) {
        return std::nullopt;
    }
    wire::CReader reader{sealed.subspan(6)};
    Protection_t protection{.kind = static_cast<EProtection>(sealed[5])};
    const std::span<const uint8_t> salt = reader.takeBytes(kSaltSize);
    std::copy(salt.begin(), salt.end(), protection.salt.begin());
    protection.opsLimit = reader.take<uint64_t>();
    protection.memoryLimit = reader.take<uint64_t>();
    const bool sane = protection.kind == EProtection::kKey ||
                      (protection.opsLimit >= 1 && protection.opsLimit <= kMaxOpsLimit &&
                       protection.memoryLimit >= crypto_pwhash_MEMLIMIT_MIN && protection.memoryLimit <= kMaxMemoryLimit);
    return sane ? std::optional{protection} : std::nullopt;
}

std::optional<std::vector<uint8_t>> openData(std::span<const uint8_t> sealed, const Key_t& key) {
    const std::span<const uint8_t> header = sealed.first(kHeaderSize);
    const std::span<const uint8_t> nonce = header.last(kNonceSize);
    const std::span<const uint8_t> body = sealed.subspan(kHeaderSize);
    std::vector<uint8_t> plain(body.size() - crypto_aead_xchacha20poly1305_ietf_ABYTES);
    unsigned long long size = 0;
    if (crypto_aead_xchacha20poly1305_ietf_decrypt(plain.data(), &size, nullptr, body.data(), body.size(), header.data(), header.size(),
                                                   nonce.data(), key.data()) != 0) {
        return std::nullopt;
    }
    plain.resize(size);
    return plain;
}

std::optional<std::vector<uint8_t>> readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    return std::vector<uint8_t>{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// SecretsFactory001's vault.
class CSecrets final : public ISecrets {
public:
    explicit CSecrets(ESecretCost cost) : m_cost(cost) {}
    ~CSecrets() override { lock(); }

    bool create(std::string_view password) override {
        lock();
        if (password.empty()) {
            return false;
        }
        m_protection = passwordProtection(m_cost);
        m_unlocked = deriveKey(m_protection, password, m_key);
        return m_unlocked;
    }

    bool createWithKey(std::span<const uint8_t> key) override {
        lock();
        if (key.size() != kKeySize) {
            return false;
        }
        m_protection = {.kind = EProtection::kKey};
        std::copy(key.begin(), key.end(), m_key.begin());
        m_unlocked = true;
        return true;
    }

    [[nodiscard]] ESecretsResult load(const std::string& path, std::string_view password) override {
        return loadFile(path, EProtection::kPassword, [&](const Protection_t& protection, Key_t& key) {
            return deriveKey(protection, password, key);
        });
    }

    [[nodiscard]] ESecretsResult loadWithKey(const std::string& path, std::span<const uint8_t> given) override {
        return loadFile(path, EProtection::kKey, [&](const Protection_t&, Key_t& key) {
            if (given.size() != kKeySize) {
                return false;
            }
            std::copy(given.begin(), given.end(), key.begin());
            return true;
        });
    }

    [[nodiscard]] ESecretsResult save(const std::string& path) override {
        if (!m_unlocked) {
            return ESecretsResult::kLocked;
        }
        std::vector<uint8_t> plain;
        wire::put<uint32_t>(plain, static_cast<uint32_t>(m_values.size()));
        for (const auto& [name, value] : m_values) {
            wire::putText(plain, name);
            wire::put<uint32_t>(plain, static_cast<uint32_t>(value.size()));
            wire::putBytes(plain, value);
        }
        const std::vector<uint8_t> sealed = sealData(m_protection, m_key, plain);
        wipe(plain);

        // Temporary file first: a crash in the middle leaves the old vault, never half a new one.
        const std::string temporary = path + ".tmp";
        {
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            file.write(reinterpret_cast<const char*>(sealed.data()), static_cast<std::streamsize>(sealed.size()));
            if (!file) {
                return ESecretsResult::kIoError;
            }
        }
        std::error_code error;
        std::filesystem::permissions(temporary, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, error);
        std::filesystem::rename(temporary, path, error);
        return error ? ESecretsResult::kIoError : ESecretsResult::kOk;
    }

    bool changePassword(std::string_view password) override {
        if (!m_unlocked || password.empty()) {
            return false;
        }
        const Protection_t protection = passwordProtection(m_cost);
        Key_t key{};
        if (!deriveKey(protection, password, key)) {
            return false;
        }
        m_protection = protection;
        m_key = key;
        sodium_memzero(key.data(), key.size());
        return true;
    }

    bool changeKey(std::span<const uint8_t> key) override {
        if (!m_unlocked || key.size() != kKeySize) {
            return false;
        }
        m_protection = {.kind = EProtection::kKey};
        std::copy(key.begin(), key.end(), m_key.begin());
        return true;
    }

    void lock() override {
        for (auto& [name, value] : m_values) {
            wipe(value);
        }
        m_values.clear();
        sodium_memzero(m_key.data(), m_key.size());
        m_unlocked = false;
    }

    [[nodiscard]] bool unlocked() const override { return m_unlocked; }

    bool set(const std::string& name, std::span<const uint8_t> value) override {
        if (!m_unlocked || name.empty()) {
            return false;
        }
        std::vector<uint8_t>& slot = m_values[name];
        wipe(slot);
        slot.assign(value.begin(), value.end());
        return true;
    }

    bool setText(const std::string& name, std::string_view value) override {
        return set(name, {reinterpret_cast<const uint8_t*>(value.data()), value.size()});
    }

    [[nodiscard]] std::optional<std::vector<uint8_t>> get(const std::string& name) const override {
        const auto found = m_values.find(name);
        return found != m_values.end() ? std::optional{found->second} : std::nullopt;
    }

    [[nodiscard]] std::optional<std::string> getText(const std::string& name) const override {
        const auto found = m_values.find(name);
        return found != m_values.end() ? std::optional{std::string{found->second.begin(), found->second.end()}} : std::nullopt;
    }

    bool remove(const std::string& name) override {
        const auto found = m_values.find(name);
        if (found == m_values.end()) {
            return false;
        }
        wipe(found->second);
        m_values.erase(found);
        return true;
    }

    [[nodiscard]] std::vector<std::string> names() const override {
        std::vector<std::string> result;
        for (const auto& [name, value] : m_values) {
            result.push_back(name);
        }
        return result;
    }

    [[nodiscard]] std::vector<uint8_t> sealBlob(std::string_view password, std::span<const uint8_t> plain) const override {
        const Protection_t protection = passwordProtection(m_cost);
        Key_t key{};
        if (password.empty() || !deriveKey(protection, password, key)) {
            return {};
        }
        std::vector<uint8_t> sealed = sealData(protection, key, plain);
        sodium_memzero(key.data(), key.size());
        return sealed;
    }

    [[nodiscard]] std::optional<std::vector<uint8_t>> openBlob(std::string_view password,
                                                               std::span<const uint8_t> sealed) const override {
        const std::optional<Protection_t> protection = readProtection(sealed);
        Key_t key{};
        if (!protection || protection->kind != EProtection::kPassword || !deriveKey(*protection, password, key)) {
            return std::nullopt;
        }
        std::optional<std::vector<uint8_t>> plain = openData(sealed, key);
        sodium_memzero(key.data(), key.size());
        return plain;
    }

private:
    // makeKey(protection, key): fills the key for a file with that protection. false: cannot.
    template <typename MakeKey>
    ESecretsResult loadFile(const std::string& path, EProtection expected, MakeKey makeKey) {
        lock();
        const std::optional<std::vector<uint8_t>> sealed = readFile(path);
        if (!sealed) {
            return ESecretsResult::kNoFile;
        }
        const std::optional<Protection_t> protection = readProtection(*sealed);
        if (!protection) {
            return ESecretsResult::kCorrupt;
        }
        Key_t key{};
        if (protection->kind != expected || !makeKey(*protection, key)) {
            return ESecretsResult::kWrongKey;
        }
        std::optional<std::vector<uint8_t>> plain = openData(*sealed, key);
        if (!plain) {
            sodium_memzero(key.data(), key.size());
            return ESecretsResult::kWrongKey;
        }

        wire::CReader reader{*plain};
        const auto count = reader.take<uint32_t>();
        for (uint32_t i = 0; i < count && reader.ok(); ++i) {
            std::string name = reader.takeText();
            const std::span<const uint8_t> value = reader.takeBytes(reader.take<uint32_t>());
            if (reader.ok()) {
                m_values[std::move(name)].assign(value.begin(), value.end());
            }
        }
        wipe(*plain);
        if (!reader.ok()) {
            lock();
            return ESecretsResult::kCorrupt;
        }
        m_protection = *protection;
        m_key = key;
        sodium_memzero(key.data(), key.size());
        m_unlocked = true;
        return ESecretsResult::kOk;
    }

    ESecretCost m_cost;
    bool m_unlocked = false;
    Protection_t m_protection;
    Key_t m_key{};
    std::map<std::string, std::vector<uint8_t>> m_values;
};

class CSecretsFactory final : public ISecretsFactory {
public:
    CSecretsFactory() {
        if (sodium_init() < 0) {
            ZIGZAG_LOG_ERROR("secrets", "libsodium could not start");
        }
    }

    [[nodiscard]] ISecrets* createSecrets(ESecretCost cost) override {
        return m_vaults.emplace_back(std::make_unique<CSecrets>(cost)).get();
    }

private:
    std::vector<std::unique_ptr<CSecrets>> m_vaults;
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CSecretsFactory, ISecretsFactory, kSecretsFactoryInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
