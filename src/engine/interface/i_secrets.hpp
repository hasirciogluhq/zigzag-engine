#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace zigzag {

// secrets.dll interface: keeps credentials and other secrets (tokens, API keys, saved logins) encrypted at rest.
//
// A VAULT is a set of named secrets that lives encrypted in one file and decrypted only in memory while unlocked.
// It is protected either by a password (stretched with Argon2id, so guessing is slow) or by a 32-byte key the
// caller keeps somewhere safe (the operating system's keychain, a hardware key). The engine does not decide what
// the secrets are or where the password comes from.
//
//   ISecrets* vault = factory->createSecrets();
//   if (vault->load(path, password) == ESecretsResult::kNoFile) vault->create(password);
//   vault->setText("backend_token", token);
//   vault->save(path);
//   ...
//   vault->lock();   // wipes the decrypted secrets and the key from memory
//
// Encryption: XChaCha20-Poly1305 with a fresh random nonce per save (libsodium). A changed or damaged file is
// detected and refused. Without the password or key the content cannot be read; the NAMES are encrypted too.

enum class ESecretsResult : uint8_t {
    kOk,
    kNoFile,    // nothing at that path
    kWrongKey,  // wrong password / key, or the data was tampered with (the two cannot be told apart)
    kCorrupt,   // not a vault
    kLocked,    // no vault is open
    kIoError,
};

// How expensive one password guess is (time and memory of the key derivation).
enum class ESecretCost : uint8_t {
    kInteractive,  // ~0.1 s, 64 MB: unlocking on every start
    kModerate,     // ~0.7 s, 256 MB
    kSensitive,    // several seconds, 1 GB: rarely opened, very valuable
};

class ISecrets {
public:
    virtual ~ISecrets() = default;

    // --- a vault ---
    // Starts a new, empty vault (dropping an open one). false: empty password / key of the wrong size.
    virtual bool create(std::string_view password) = 0;
    virtual bool createWithKey(std::span<const uint8_t> key) = 0;  // 32 bytes
    // Opens a vault file. Anything but kOk leaves this vault locked.
    [[nodiscard]] virtual ESecretsResult load(const std::string& path, std::string_view password) = 0;
    [[nodiscard]] virtual ESecretsResult loadWithKey(const std::string& path, std::span<const uint8_t> key) = 0;
    // Writes the vault (to a temporary file first, so a crash never leaves half a vault; owner-only permissions).
    [[nodiscard]] virtual ESecretsResult save(const std::string& path) = 0;
    // New protection for the open vault; takes effect at the next save().
    virtual bool changePassword(std::string_view password) = 0;
    virtual bool changeKey(std::span<const uint8_t> key) = 0;
    // Wipes the secrets and the key from memory.
    virtual void lock() = 0;
    [[nodiscard]] virtual bool unlocked() const = 0;

    // --- its secrets (false / nullopt / empty while locked) ---
    virtual bool set(const std::string& name, std::span<const uint8_t> value) = 0;
    virtual bool setText(const std::string& name, std::string_view value) = 0;
    [[nodiscard]] virtual std::optional<std::vector<uint8_t>> get(const std::string& name) const = 0;
    [[nodiscard]] virtual std::optional<std::string> getText(const std::string& name) const = 0;
    virtual bool remove(const std::string& name) = 0;
    [[nodiscard]] virtual std::vector<std::string> names() const = 0;

    // --- one value, no vault: encrypt a blob to store or send wherever the caller likes ---
    [[nodiscard]] virtual std::vector<uint8_t> sealBlob(std::string_view password, std::span<const uint8_t> plain) const = 0;
    [[nodiscard]] virtual std::optional<std::vector<uint8_t>> openBlob(std::string_view password,
                                                                       std::span<const uint8_t> sealed) const = 0;
};

// One vault per user; the factory owns them until the module exits.
class ISecretsFactory {
public:
    virtual ~ISecretsFactory() = default;
    [[nodiscard]] virtual ISecrets* createSecrets(ESecretCost cost = ESecretCost::kInteractive) = 0;
};

inline constexpr char kSecretsFactoryInterface[] = "SecretsFactory001";

}  // namespace zigzag
