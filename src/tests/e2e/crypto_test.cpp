#include "engine/interface/i_crypto.hpp"
#include "engine/interface/i_network.hpp"
#include "engine/interface/i_secrets.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

namespace {

using namespace zigzag;

std::span<const uint8_t> bytesOf(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

std::string textOf(const std::vector<uint8_t>& data) {
    return {data.begin(), data.end()};
}

ICrypto* cryptoModule() {
    return e2e::interfaceOf<ICrypto>("crypto", kCryptoInterface);
}

// --- crypto.dll ---

class Crypto : public testing::Test {
protected:
    void SetUp() override { ASSERT_NE(crypto, nullptr); }
    ICrypto* crypto = cryptoModule();
};

TEST_F(Crypto, TwoEndsAgreeOnKeysWithoutSendingThem) {
    const ExchangeKeys_t client = crypto->exchangeKeys();
    const ExchangeKeys_t server = crypto->exchangeKeys();
    EXPECT_NE(client.publicKey, server.publicKey);

    const auto clientKeys = crypto->sessionKeys(false, client, server.publicKey);
    const auto serverKeys = crypto->sessionKeys(true, server, client.publicKey);
    ASSERT_TRUE(clientKeys && serverKeys);
    EXPECT_EQ(clientKeys->send, serverKeys->receive);
    EXPECT_EQ(clientKeys->receive, serverKeys->send);
    EXPECT_NE(clientKeys->send, clientKeys->receive) << "one key per direction";

    // Someone who only saw the public keys gets something else.
    const ExchangeKeys_t eavesdropper = crypto->exchangeKeys();
    const auto guess = crypto->sessionKeys(false, eavesdropper, server.publicKey);
    ASSERT_TRUE(guess);
    EXPECT_NE(guess->send, clientKeys->send);
}

TEST_F(Crypto, SealedMessagesOpenOnlyUnchangedAndWithTheSameKeyNonceAndHeader) {
    CryptoKey_t key{};
    crypto->randomBytes(key);
    const std::vector<uint8_t> sealed = crypto->seal(key, 7, bytesOf("header"), bytesOf("attack at dawn"));
    EXPECT_EQ(sealed.size(), 14 + kCryptoSealOverhead);
    EXPECT_EQ(std::ranges::search(sealed, bytesOf("attack")).size(), 0u) << "the text must not be readable";

    const auto opened = crypto->open(key, 7, bytesOf("header"), sealed);
    ASSERT_TRUE(opened);
    EXPECT_EQ(textOf(*opened), "attack at dawn");

    EXPECT_FALSE(crypto->open(key, 8, bytesOf("header"), sealed)) << "another nonce";
    EXPECT_FALSE(crypto->open(key, 7, bytesOf("HEADER"), sealed)) << "a changed header";
    CryptoKey_t other = key;
    other[0] ^= 1;
    EXPECT_FALSE(crypto->open(other, 7, bytesOf("header"), sealed)) << "another key";
    std::vector<uint8_t> changed = sealed;
    changed[3] ^= 0x40;
    EXPECT_FALSE(crypto->open(key, 7, bytesOf("header"), changed)) << "one flipped bit";
    EXPECT_FALSE(crypto->open(key, 7, bytesOf("header"), std::span{sealed}.first(4))) << "too short";

    const auto empty = crypto->open(key, 1, {}, crypto->seal(key, 1, {}, {}));
    ASSERT_TRUE(empty);
    EXPECT_TRUE(empty->empty());
}

TEST_F(Crypto, SignaturesProveTheSender) {
    const SignKeys_t keys = crypto->signKeys();
    EXPECT_EQ(crypto->signPublicKey(keys.secretKey), keys.publicKey);
    const CryptoSignature_t signature = crypto->sign(keys.secretKey, bytesOf("i am the server"));
    EXPECT_TRUE(crypto->verify(keys.publicKey, bytesOf("i am the server"), signature));
    EXPECT_FALSE(crypto->verify(keys.publicKey, bytesOf("i am the Server"), signature));
    EXPECT_FALSE(crypto->verify(crypto->signKeys().publicKey, bytesOf("i am the server"), signature));
}

TEST_F(Crypto, HashRandomCompareAndWipe) {
    EXPECT_EQ(crypto->hash(bytesOf("abc")), crypto->hash(bytesOf("abc")));
    EXPECT_NE(crypto->hash(bytesOf("abc")), crypto->hash(bytesOf("abd")));

    CryptoKey_t a{};
    CryptoKey_t b{};
    crypto->randomBytes(a);
    crypto->randomBytes(b);
    EXPECT_NE(a, b);
    EXPECT_TRUE(crypto->equal(a, a));
    EXPECT_FALSE(crypto->equal(a, b));
    EXPECT_FALSE(crypto->equal(a, std::span{a}.first(8)));

    crypto->wipe(a);
    EXPECT_EQ(a, CryptoKey_t{});
}

// --- network.dll with encryption ---

// A server and a client of their own per test.
class SecureNetwork : public testing::Test {
protected:
    void SetUp() override {
        auto* factory = e2e::interfaceOf<INetworkFactory>("network", kNetworkFactoryInterface);
        crypto = cryptoModule();
        ASSERT_NE(factory, nullptr);
        ASSERT_NE(crypto, nullptr);
        server = factory->createNetwork();
        client = factory->createNetwork();
        port = s_nextPort++;
    }

    void TearDown() override {
        client->shutdown();
        server->shutdown();
        client->setEncryption({});
        server->setEncryption({});
    }

    void pump() {
        server->pump();
        client->pump();
        while (auto event = server->nextEvent()) {
            serverEvents.push_back(std::move(*event));
        }
        while (auto event = client->nextEvent()) {
            clientEvents.push_back(std::move(*event));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    template <typename Done>
    bool waitUntil(Done done) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            pump();
            if (done()) {
                return true;
            }
        }
        return false;
    }

    static bool has(const std::vector<NetEvent_t>& events, ENetEvent type) {
        return std::ranges::contains(events, type, &NetEvent_t::type);
    }
    static bool heard(const std::vector<NetEvent_t>& events, std::string_view text, EDeliver deliver) {
        return std::ranges::any_of(events, [&](const NetEvent_t& event) {
            return event.type == ENetEvent::kPacket && event.deliver == deliver && textOf(event.data) == text;
        });
    }

    // Starts both ends and waits for the outcome. true: connected.
    bool connect(const NetEncryption_t& serverSide, const NetEncryption_t& clientSide) {
        server->setEncryption(serverSide);
        client->setEncryption(clientSide);
        if (!server->listen(port) || !client->connect("127.0.0.1", port)) {
            return false;
        }
        waitUntil([&] { return has(clientEvents, ENetEvent::kConnected) || has(clientEvents, ENetEvent::kDisconnected); });
        return has(clientEvents, ENetEvent::kConnected);
    }

    static inline uint16_t s_nextPort = 47900;

    ICrypto* crypto = nullptr;
    INetwork* server = nullptr;
    INetwork* client = nullptr;
    uint16_t port = 0;
    std::vector<NetEvent_t> serverEvents;
    std::vector<NetEvent_t> clientEvents;
};

TEST_F(SecureNetwork, EncryptedTrafficArrivesBothWaysOnBothPaths) {
    ASSERT_TRUE(connect({.crypto = crypto}, {.crypto = crypto}));
    ASSERT_TRUE(waitUntil([&] { return has(serverEvents, ENetEvent::kConnected); }));
    EXPECT_NE(client->localPeer(), 0u);
    EXPECT_FALSE(client->serverIdentity()) << "this server showed no identity";
    const PeerId_t peer = client->localPeer();

    ASSERT_TRUE(client->send(kServerPeer, bytesOf("to server"), EDeliver::kReliable));
    ASSERT_TRUE(server->send(peer, bytesOf("to client"), EDeliver::kReliable));
    ASSERT_TRUE(waitUntil([&] {
        return heard(serverEvents, "to server", EDeliver::kReliable) && heard(clientEvents, "to client", EDeliver::kReliable);
    }));

    // The datagram path opens a moment later (bind request), and is sealed as well.
    ASSERT_TRUE(waitUntil([&] {
        std::ignore = client->send(kServerPeer, bytesOf("fast up"), EDeliver::kUnreliable);
        std::ignore = server->send(peer, bytesOf("fast down"), EDeliver::kUnreliable);
        return heard(serverEvents, "fast up", EDeliver::kUnreliable) && heard(clientEvents, "fast down", EDeliver::kUnreliable);
    }));

    // Many packets in a row: the counters on both ends stay in step.
    for (int i = 0; i < 200; ++i) {
        ASSERT_TRUE(client->send(kServerPeer, bytesOf(std::to_string(i)), EDeliver::kReliable));
    }
    ASSERT_TRUE(waitUntil([&] { return heard(serverEvents, "199", EDeliver::kReliable); }));
    EXPECT_FALSE(has(clientEvents, ENetEvent::kDisconnected));

    // The size limit of a datagram is the user's payload, with or without encryption.
    const std::vector<uint8_t> largest(kMaxUnreliableSize, 0x5A);
    EXPECT_TRUE(client->send(kServerPeer, largest, EDeliver::kUnreliable));
    ASSERT_TRUE(waitUntil([&] {
        return std::ranges::any_of(serverEvents, [&](const NetEvent_t& event) { return event.data == largest; });
    }));
}

TEST_F(SecureNetwork, AnEncryptedEndRefusesAPlainOne) {
    EXPECT_FALSE(connect({.crypto = crypto}, {}));
    EXPECT_FALSE(has(serverEvents, ENetEvent::kConnected)) << "the server's user never hears of it";
    EXPECT_FALSE(client->connected());
}

TEST_F(SecureNetwork, AClientThatWantsEncryptionNeverFallsBackToPlain) {
    EXPECT_FALSE(connect({}, {.crypto = crypto}));
    EXPECT_FALSE(client->connected());
}

TEST_F(SecureNetwork, TheServerProvesItsIdentity) {
    const SignKeys_t identity = crypto->signKeys();
    ASSERT_TRUE(connect({.crypto = crypto, .identity = identity.secretKey}, {.crypto = crypto, .expectedServer = identity.publicKey}));
    ASSERT_TRUE(client->serverIdentity());
    EXPECT_EQ(*client->serverIdentity(), identity.publicKey);
}

// Without a pin the client still learns which key the server proved, and can decide itself (trust on first use).
TEST_F(SecureNetwork, AnUnpinnedClientCanReadTheIdentity) {
    const SignKeys_t identity = crypto->signKeys();
    ASSERT_TRUE(connect({.crypto = crypto, .identity = identity.secretKey}, {.crypto = crypto}));
    ASSERT_TRUE(client->serverIdentity());
    EXPECT_EQ(*client->serverIdentity(), identity.publicKey);
}

TEST_F(SecureNetwork, AnImpostorIsRefused) {
    const SignKeys_t real = crypto->signKeys();
    const SignKeys_t impostor = crypto->signKeys();
    EXPECT_FALSE(connect({.crypto = crypto, .identity = impostor.secretKey}, {.crypto = crypto, .expectedServer = real.publicKey}));
    EXPECT_FALSE(client->serverIdentity());
    EXPECT_FALSE(has(serverEvents, ENetEvent::kConnected));
}

TEST_F(SecureNetwork, AServerWithoutIdentityIsRefusedByAPinnedClient) {
    EXPECT_FALSE(connect({.crypto = crypto}, {.crypto = crypto, .expectedServer = crypto->signKeys().publicKey}));
}

// --- secrets.dll ---

class Secrets : public testing::Test {
protected:
    void SetUp() override {
        factory = e2e::interfaceOf<ISecretsFactory>("secrets", kSecretsFactoryInterface);
        ASSERT_NE(factory, nullptr);
        vault = factory->createSecrets();
        path = (std::filesystem::path(testing::TempDir()) /
                (std::string{"zigzag_"} + testing::UnitTest::GetInstance()->current_test_info()->name() + ".vault"))
                   .string();
        std::filesystem::remove(path);
    }
    void TearDown() override { std::filesystem::remove(path); }

    std::vector<uint8_t> fileBytes() const {
        std::ifstream file(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }
    void writeFile(const std::vector<uint8_t>& bytes) const {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    ISecretsFactory* factory = nullptr;
    ISecrets* vault = nullptr;
    std::string path;
};

TEST_F(Secrets, AVaultKeepsSecretsAcrossSaveAndLoad) {
    EXPECT_FALSE(vault->unlocked());
    EXPECT_EQ(vault->load(path, "correct horse"), ESecretsResult::kNoFile);
    ASSERT_TRUE(vault->create("correct horse"));
    EXPECT_TRUE(vault->setText("backend_token", "tok-12345"));
    const std::vector<uint8_t> binary{0, 1, 2, 255};
    EXPECT_TRUE(vault->set("device_key", binary));
    EXPECT_FALSE(vault->set("", binary));
    ASSERT_EQ(vault->save(path), ESecretsResult::kOk);

    ISecrets* other = factory->createSecrets();
    ASSERT_EQ(other->load(path, "correct horse"), ESecretsResult::kOk);
    EXPECT_EQ(other->getText("backend_token"), "tok-12345");
    EXPECT_EQ(other->get("device_key"), binary);
    EXPECT_EQ(other->names(), (std::vector<std::string>{"backend_token", "device_key"}));
    EXPECT_FALSE(other->get("nothing"));
    EXPECT_TRUE(other->remove("device_key"));
    EXPECT_FALSE(other->remove("device_key"));
    EXPECT_EQ(other->names().size(), 1u);
}

TEST_F(Secrets, NothingReadableIsOnDisk) {
    ASSERT_TRUE(vault->create("pw"));
    vault->setText("backend_token", "tok-12345");
    ASSERT_EQ(vault->save(path), ESecretsResult::kOk);
    const std::vector<uint8_t> first = fileBytes();
    EXPECT_EQ(std::ranges::search(first, bytesOf("tok-12345")).size(), 0u);
    EXPECT_EQ(std::ranges::search(first, bytesOf("backend_token")).size(), 0u) << "names are secret too";

    // The same content saved again looks different: nothing can be learned by comparing files.
    ASSERT_EQ(vault->save(path), ESecretsResult::kOk);
    EXPECT_NE(fileBytes(), first);
    EXPECT_FALSE(std::filesystem::exists(path + ".tmp"));
#if !defined(_WIN32)
    const auto permissions = std::filesystem::status(path).permissions();
    EXPECT_EQ(permissions & (std::filesystem::perms::group_all | std::filesystem::perms::others_all), std::filesystem::perms::none);
#endif
}

TEST_F(Secrets, TheWrongPasswordOpensNothing) {
    ASSERT_TRUE(vault->create("right"));
    vault->setText("a", "b");
    ASSERT_EQ(vault->save(path), ESecretsResult::kOk);

    EXPECT_EQ(vault->load(path, "wrong"), ESecretsResult::kWrongKey);
    EXPECT_FALSE(vault->unlocked());
    EXPECT_FALSE(vault->get("a")) << "a failed load leaves nothing in memory";
    EXPECT_EQ(vault->save(path), ESecretsResult::kLocked);
    EXPECT_FALSE(vault->setText("a", "c"));
    const CryptoKey_t key{};
    EXPECT_EQ(vault->loadWithKey(path, key), ESecretsResult::kWrongKey) << "a password vault is not opened with a key";
}

TEST_F(Secrets, AChangedOrForeignFileIsRefused) {
    ASSERT_TRUE(vault->create("pw"));
    vault->setText("a", "b");
    ASSERT_EQ(vault->save(path), ESecretsResult::kOk);
    const std::vector<uint8_t> good = fileBytes();

    std::vector<uint8_t> flipped = good;
    flipped.back() ^= 1;
    writeFile(flipped);
    EXPECT_EQ(vault->load(path, "pw"), ESecretsResult::kWrongKey) << "content changed";

    std::vector<uint8_t> cheaper = good;
    cheaper[6] ^= 1;  // a byte of the salt: the header is protected as well
    writeFile(cheaper);
    EXPECT_EQ(vault->load(path, "pw"), ESecretsResult::kWrongKey);

    writeFile({'n', 'o', 't', ' ', 'a', ' ', 'v', 'a', 'u', 'l', 't'});
    EXPECT_EQ(vault->load(path, "pw"), ESecretsResult::kCorrupt);

    writeFile(good);
    EXPECT_EQ(vault->load(path, "pw"), ESecretsResult::kOk);
}

TEST_F(Secrets, AVaultCanBeProtectedByAKeyInsteadOfAPassword) {
    CryptoKey_t key{};
    cryptoModule()->randomBytes(key);
    EXPECT_FALSE(vault->createWithKey(std::span{key}.first(16))) << "32 bytes or nothing";
    ASSERT_TRUE(vault->createWithKey(key));
    vault->setText("refresh_token", "r-1");
    ASSERT_EQ(vault->save(path), ESecretsResult::kOk);

    ISecrets* other = factory->createSecrets();
    CryptoKey_t wrong = key;
    wrong[31] ^= 1;
    EXPECT_EQ(other->loadWithKey(path, wrong), ESecretsResult::kWrongKey);
    EXPECT_EQ(other->load(path, "a password"), ESecretsResult::kWrongKey);
    ASSERT_EQ(other->loadWithKey(path, key), ESecretsResult::kOk);
    EXPECT_EQ(other->getText("refresh_token"), "r-1");
}

TEST_F(Secrets, ThePasswordCanBeChanged) {
    ASSERT_TRUE(vault->create("old"));
    vault->setText("a", "b");
    EXPECT_FALSE(vault->changePassword(""));
    ASSERT_TRUE(vault->changePassword("new"));
    ASSERT_EQ(vault->save(path), ESecretsResult::kOk);

    EXPECT_EQ(vault->load(path, "old"), ESecretsResult::kWrongKey);
    ASSERT_EQ(vault->load(path, "new"), ESecretsResult::kOk);
    EXPECT_EQ(vault->getText("a"), "b");
}

TEST_F(Secrets, LockingForgetsEverything) {
    EXPECT_FALSE(vault->create("")) << "an empty password protects nothing";
    ASSERT_TRUE(vault->create("pw"));
    vault->setText("a", "b");
    vault->lock();
    EXPECT_FALSE(vault->unlocked());
    EXPECT_FALSE(vault->get("a"));
    EXPECT_TRUE(vault->names().empty());
    EXPECT_FALSE(vault->changePassword("x"));
}

TEST_F(Secrets, ASingleValueCanBeSealedWithoutAVault) {
    const std::vector<uint8_t> sealed = vault->sealBlob("pw", bytesOf("card 4111"));
    ASSERT_FALSE(sealed.empty());
    EXPECT_EQ(std::ranges::search(sealed, bytesOf("4111")).size(), 0u);
    const auto opened = vault->openBlob("pw", sealed);
    ASSERT_TRUE(opened);
    EXPECT_EQ(textOf(*opened), "card 4111");
    EXPECT_FALSE(vault->openBlob("other", sealed));
    EXPECT_FALSE(vault->openBlob("pw", bytesOf("garbage")));
    EXPECT_TRUE(vault->sealBlob("", bytesOf("x")).empty());
}

}  // namespace
