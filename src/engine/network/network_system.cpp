#include "engine/network/network_system.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"

#include <array>
#include <random>
#include <string>
#include <tuple>
#include <utility>

#if defined(_WIN32)
    #include <winsock2.h>
    #include <ws2tcpip.h>
    using SockLen_t = int;
#else
    #include <arpa/inet.h>
    #include <fcntl.h>
    #include <netdb.h>
    #include <netinet/in.h>
    #include <netinet/tcp.h>
    #include <poll.h>
    #include <sys/socket.h>
    #include <unistd.h>
    using SockLen_t = socklen_t;
#endif

namespace zigzag {
namespace {

constexpr uint32_t kMaxFrameSize = 16u * 1024u * 1024u;
constexpr std::size_t kMaxOutBuffer = 8u * 1024u * 1024u;
constexpr std::size_t kTokenSize = 4;
constexpr std::size_t kHandshakeSize = 8;  // peer id + token
constexpr auto kBindInterval = std::chrono::milliseconds(100);
constexpr auto kHandshakeTimeout = std::chrono::seconds(10);
constexpr uint8_t kHelloPlain = 0;
constexpr uint8_t kHelloSecure = 1;
constexpr std::size_t kCounterSize = 8;
// TCP frames and datagrams share a key, so they must never share a nonce: datagram nonces have the top bit set.
constexpr uint64_t kDatagramNonce = 1ull << 63;

void putU64(std::vector<uint8_t>& out, uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        out.push_back(static_cast<uint8_t>((value >> shift) & 0xFFu));
    }
}

[[nodiscard]] uint64_t getU64(const uint8_t* bytes) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(bytes[i]) << (8 * i);
    }
    return value;
}

// Replay window over the last 64 datagram counters.
[[nodiscard]] bool freshDatagram(const Connection_t& connection, uint64_t counter) {
    if (counter > connection.udpNewest) {
        return true;
    }
    const uint64_t age = connection.udpNewest - counter;
    return age < 64 && (connection.udpSeen & (1ull << age)) == 0;
}

void markDatagram(Connection_t& connection, uint64_t counter) {
    if (counter > connection.udpNewest) {
        const uint64_t step = counter - connection.udpNewest;
        connection.udpSeen = step >= 64 ? 0 : connection.udpSeen << step;
        connection.udpNewest = counter;
        connection.udpSeen |= 1;
    } else {
        connection.udpSeen |= 1ull << (connection.udpNewest - counter);
    }
}

#if defined(_WIN32)
void closeFd(int fd) {
    if (fd >= 0) {
        closesocket(fd);
    }
}

bool wouldBlock() {
    const int code = WSAGetLastError();
    return code == WSAEWOULDBLOCK || code == WSAEINPROGRESS;
}

void ensureWsa() {
    static const bool ready = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    std::ignore = ready;
}

void setNonBlocking(int fd) {
    u_long mode = 1;
    ioctlsocket(fd, FIONBIO, &mode);
}

void setNoSigpipe(int) {}
constexpr int kSendFlags = 0;
#else
void closeFd(int fd) {
    if (fd >= 0) {
        ::close(fd);
    }
}

bool wouldBlock() {
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS;
}

void ensureWsa() {}

void setNonBlocking(int fd) {
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

// Avoid dying from SIGPIPE when writing to a closed connection: macOS socket option, Linux send flag.
void setNoSigpipe([[maybe_unused]] int fd) {
    #if defined(SO_NOSIGPIPE)
    const int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
    #endif
}
    #if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
    #else
constexpr int kSendFlags = 0;
    #endif
#endif

// Don't let small packets wait because of Nagle's algorithm.
void setNoDelay(int fd) {
    const int yes = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof(yes));
}

[[nodiscard]] CSocketFd openSocket(int type, int protocol) {
    ensureWsa();
    return CSocketFd(static_cast<int>(::socket(AF_INET, type, protocol)));
}

[[nodiscard]] bool bindPort(int fd, uint16_t port) {
    const int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);
    return ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
}

void putU32(std::vector<uint8_t>& out, uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<uint8_t>((value >> shift) & 0xFFu));
    }
}

[[nodiscard]] uint32_t getU32(const uint8_t* bytes) {
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) | (static_cast<uint32_t>(bytes[2]) << 16) |
           (static_cast<uint32_t>(bytes[3]) << 24);
}

}  // namespace

// --- CSocketFd ---

CSocketFd& CSocketFd::operator=(CSocketFd&& other) noexcept {
    if (this != &other) {
        reset();
        m_fd = other.release();
    }
    return *this;
}

CSocketFd::~CSocketFd() {
    reset();
}

int CSocketFd::release() {
    return std::exchange(m_fd, -1);
}

void CSocketFd::reset() {
    closeFd(m_fd);
    m_fd = -1;
}

// --- Start / shutdown ---

CNetworkSystem::~CNetworkSystem() = default;

bool CNetworkSystem::listen(uint16_t port) {
    shutdown();
    CSocketFd tcp = openSocket(SOCK_STREAM, IPPROTO_TCP);
    CSocketFd udp = openSocket(SOCK_DGRAM, IPPROTO_UDP);
    const bool ok = tcp.valid() && udp.valid() && bindPort(tcp.get(), port) && bindPort(udp.get(), port) && ::listen(tcp.get(), 64) == 0;
    if (!ok) {
        ZIGZAG_LOG_ERROR("net", "could not open port {} (TCP+UDP)", port);
        return false;
    }
    setNonBlocking(tcp.get());
    setNonBlocking(udp.get());
    m_listener = std::move(tcp);
    m_udp = std::move(udp);
    ZIGZAG_LOG_INFO("net", "listening: port {} (TCP+UDP)", port);
    return true;
}

// Nothing here waits: a name is looked up on a worker (threads.dll), the TCP connection is opened without blocking
// and both are followed up in pump(). The outcome is an event: kConnected, or kDisconnected when it failed.
bool CNetworkSystem::connect(const std::string& host, uint16_t port) {
    shutdown();
    ensureWsa();

    in_addr numeric{};
    if (inet_pton(AF_INET, host.c_str(), &numeric) == 1) {
        return beginConnect(numeric.s_addr, port);  // an address needs no lookup
    }
    auto lookup = std::make_shared<Lookup_t>();
    lookup->port = port;
    m_lookup = lookup;
    // The job owns a share of the result, so it does not matter if this network is shut down meanwhile.
    threading::run([lookup, host] {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* result = nullptr;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &result) == 0 && result != nullptr) {
            lookup->address = reinterpret_cast<const sockaddr_in*>(result->ai_addr)->sin_addr.s_addr;
            lookup->found = true;
            freeaddrinfo(result);
        }
        lookup->done.store(true);
    });
    return true;
}

void CNetworkSystem::followLookup() {
    if (m_lookup == nullptr || !m_lookup->done.load()) {
        return;
    }
    const std::shared_ptr<Lookup_t> lookup = std::exchange(m_lookup, nullptr);
    if (!lookup->found || !beginConnect(lookup->address, lookup->port)) {
        ZIGZAG_LOG_ERROR("net", "could not resolve or reach the server");
        pushEvent({.type = ENetEvent::kDisconnected, .peer = kServerPeer});
    }
}

bool CNetworkSystem::beginConnect(uint32_t address, uint16_t port) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = address;
    to.sin_port = htons(port);

    // UDP is connected too: only datagrams from the server are read, and send() does not need an address.
    CSocketFd tcp = openSocket(SOCK_STREAM, IPPROTO_TCP);
    CSocketFd udp = openSocket(SOCK_DGRAM, IPPROTO_UDP);
    if (!tcp.valid() || !udp.valid()) {
        return false;
    }
    setNoDelay(tcp.get());
    setNoSigpipe(tcp.get());
    setNonBlocking(tcp.get());
    setNonBlocking(udp.get());
    const auto* target = reinterpret_cast<const sockaddr*>(&to);
    const bool started = ::connect(tcp.get(), target, sizeof(to)) == 0 || wouldBlock();
    if (!started || ::connect(udp.get(), target, sizeof(to)) != 0) {
        ZIGZAG_LOG_ERROR("net", "could not connect to port {}", port);
        return false;
    }

    m_connection.emplace();
    m_connection->opened = std::chrono::steady_clock::now();
    m_connection->connecting = true;
    m_connection->tcp = std::move(tcp);
    m_udp = std::move(udp);
    return true;
}

// false: the connection attempt failed.
bool CNetworkSystem::followConnect(Connection_t& connection) {
#if defined(_WIN32)
    WSAPOLLFD state{.fd = static_cast<SOCKET>(connection.tcp.get()), .events = POLLOUT};
    const int changed = WSAPoll(&state, 1, 0);
#else
    pollfd state{.fd = connection.tcp.get(), .events = POLLOUT, .revents = 0};
    const int changed = ::poll(&state, 1, 0);
#endif
    if (changed == 0) {
        return true;  // still on its way
    }
    int error = 0;
    SockLen_t length = sizeof(error);
    if (changed < 0 || getsockopt(connection.tcp.get(), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 ||
        error != 0) {
        ZIGZAG_LOG_ERROR("net", "could not connect to the server");
        return false;
    }
    connection.connecting = false;
    connection.opened = std::chrono::steady_clock::now();  // the handshake's time starts now
    ZIGZAG_LOG_INFO("net", "connected (waiting for handshake)");
    return true;
}

void CNetworkSystem::shutdown() {
    m_lookup.reset();
    m_connection.reset();
    m_clients.clear();
    m_tokens.clear();
    m_listener.reset();
    m_udp.reset();
    m_events.clear();
    m_delayed.clear();
    m_waiter = {};
    m_localPeer = 0;
    m_nextPeer = 1;
    m_serverIdentity.reset();
}

void CNetworkSystem::disconnect(PeerId_t peer) {
    if (findConnection(peer) != nullptr) {
        // Last words must not be lost: what fake lag still holds back for this peer leaves now.
        for (auto item = m_delayed.begin(); item != m_delayed.end();) {
            if (item->peer != peer) {
                ++item;
                continue;
            }
            std::ignore = sendNow(peer, item->data, item->deliver);
            item = m_delayed.erase(item);
        }
    }
    if (Connection_t* connection = findConnection(peer)) {
        std::ignore = flush(*connection);  // try to send pending data
        peer == kServerPeer ? dropConnection() : dropClient(peer);
    }
}

Connection_t* CNetworkSystem::findConnection(PeerId_t peer) {
    if (peer == kServerPeer) {
        return m_connection ? &*m_connection : nullptr;
    }
    const auto it = m_clients.find(peer);
    return it != m_clients.end() ? &it->second.connection : nullptr;
}

// --- Sending ---

void defineConditionVars(IVars& vars) {
    vars.define({.name = "net_fake_lag_ms", .description = "testing: delay added to everything this end sends",
                 .defaultValue = 0.0f, .minimum = 0.0f, .maximum = 5000.0f});
    vars.define({.name = "net_fake_jitter_ms", .description = "testing: random extra delay of unreliable packets",
                 .defaultValue = 0.0f, .minimum = 0.0f, .maximum = 5000.0f});
    vars.define({.name = "net_fake_loss", .description = "testing: share of unreliable packets thrown away (0..1)",
                 .defaultValue = 0.0f, .minimum = 0.0f, .maximum = 1.0f});
}

NetConditions_t readConditions(const IVars& vars) {
    return {.lagMs = vars.getFloat("net_fake_lag_ms"),
            .jitterMs = vars.getFloat("net_fake_jitter_ms"),
            .loss = vars.getFloat("net_fake_loss")};
}

void CNetworkSystem::bindVars(IVars* vars) {
    m_vars = vars;
    if (vars != nullptr) {
        defineConditionVars(*vars);
    }
}

bool CNetworkSystem::send(PeerId_t peer, std::span<const uint8_t> data, EDeliver deliver) {
    const bool unreliable = deliver == EDeliver::kUnreliable;
    if (m_conditions.lagMs <= 0.0f && m_conditions.jitterMs <= 0.0f && m_conditions.loss <= 0.0f) {
        return sendNow(peer, data, deliver);
    }
    // Refuse now what the real send would refuse, so the caller sees the same answers with and without conditions.
    const Connection_t* connection = findConnection(peer);
    if (connection == nullptr || connection->broken || !connection->ready ||
        (unreliable && (!connection->udpBound || data.size() > kMaxUnreliableSize))) {
        return false;
    }
    std::uniform_real_distribution<float> chance{0.0f, 1.0f};
    if (unreliable && chance(m_random) < m_conditions.loss) {
        return true;  // "sent", and lost on the way
    }
    const float delayMs = m_conditions.lagMs + (unreliable ? chance(m_random) * m_conditions.jitterMs : 0.0f);
    m_delayed.push_back({.release = std::chrono::steady_clock::now() + std::chrono::microseconds(static_cast<int64_t>(delayMs * 1000.0f)),
                         .peer = peer,
                         .deliver = deliver,
                         .data = {data.begin(), data.end()}});
    return true;
}

void CNetworkSystem::releaseDelayed() {
    if (m_vars != nullptr) {
        m_conditions = readConditions(*m_vars);
    }
    const auto now = std::chrono::steady_clock::now();
    for (auto item = m_delayed.begin(); item != m_delayed.end();) {
        if (item->release > now) {
            ++item;
            continue;
        }
        std::ignore = sendNow(item->peer, item->data, item->deliver);
        item = m_delayed.erase(item);
    }
}

bool CNetworkSystem::sendNow(PeerId_t peer, std::span<const uint8_t> data, EDeliver deliver) {
    Connection_t* connection = findConnection(peer);
    if (connection == nullptr || connection->broken || !connection->ready) {
        return false;
    }
    return deliver == EDeliver::kReliable ? sendReliable(*connection, data) : sendUnreliable(*connection, data);
}

void CNetworkSystem::broadcast(std::span<const uint8_t> data, EDeliver deliver) {
    for (const auto& [id, client] : m_clients) {
        std::ignore = send(id, data, deliver);
    }
}

bool CNetworkSystem::sendReliable(Connection_t& connection, std::span<const uint8_t> data) {
    if (!connection.secure) {
        return writeFrame(connection, data);
    }
    if (data.size() > kMaxFrameSize - kCryptoSealOverhead) {
        return false;
    }
    return writeFrame(connection, m_encryption.crypto->seal(connection.keys.send, ++connection.tcpOut, {}, data));
}

bool CNetworkSystem::writeFrame(Connection_t& connection, std::span<const uint8_t> data) {
    if (data.size() > kMaxFrameSize) {
        return false;
    }
    if (connection.out.size() + kTokenSize + data.size() > kMaxOutBuffer) {
        connection.broken = true;  // the remote end is not reading
        return false;
    }
    putU32(connection.out, static_cast<uint32_t>(data.size()));
    connection.out.insert(connection.out.end(), data.begin(), data.end());
    connection.broken = !flush(connection);
    return !connection.broken;
}

bool CNetworkSystem::sendUnreliable(Connection_t& connection, std::span<const uint8_t> data) {
    if (!connection.udpBound || data.size() > kMaxUnreliableSize) {
        return false;
    }
    return writeDatagram(connection, data);
}

bool CNetworkSystem::writeDatagram(Connection_t& connection, std::span<const uint8_t> payload) {
    if (!m_udp.valid()) {
        return false;
    }
    std::vector<uint8_t> packet;
    packet.reserve(kTokenSize + kCounterSize + payload.size() + kCryptoSealOverhead);
    putU32(packet, connection.token);
    if (connection.secure) {
        // [token][counter][sealed payload]; the token is protected too (as associated data).
        const uint64_t counter = ++connection.udpOut;
        const std::vector<uint8_t> sealed =
            m_encryption.crypto->seal(connection.keys.send, counter | kDatagramNonce, {packet.data(), kTokenSize}, payload);
        putU64(packet, counter);
        packet.insert(packet.end(), sealed.begin(), sealed.end());
    } else {
        packet.insert(packet.end(), payload.begin(), payload.end());
    }

    const char* bytes = reinterpret_cast<const char*>(packet.data());
    if (m_listener.valid()) {
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = connection.udpAddress;
        to.sin_port = connection.udpPort;
        return ::sendto(m_udp.get(), bytes, packet.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to)) >= 0;
    }
    return ::send(m_udp.get(), bytes, packet.size(), 0) >= 0;
}

bool CNetworkSystem::flush(Connection_t& connection) {
    std::size_t sent = 0;
    bool ok = true;
    while (sent < connection.out.size()) {
        const auto n = ::send(connection.tcp.get(), reinterpret_cast<const char*>(connection.out.data() + sent),
                              connection.out.size() - sent, kSendFlags);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
        } else {
            ok = wouldBlock();  // full: continue on the next pump()
            break;
        }
    }
    connection.out.erase(connection.out.begin(), connection.out.begin() + static_cast<std::ptrdiff_t>(sent));
    return ok;
}

// --- Every tick ---

void CNetworkSystem::pump() {
    acceptClients();
    releaseDelayed();

    std::vector<PeerId_t> dead;
    for (auto& [id, client] : m_clients) {
        if (!service(id, client.connection) || handshakeExpired(client.connection)) {
            dead.push_back(id);
        }
    }
    followLookup();
    if (m_connection) {
        Connection_t& connection = *m_connection;
        const bool alive = connection.connecting ? followConnect(connection) : service(kServerPeer, connection);
        if (!alive || handshakeExpired(connection)) {
            dropConnection();
        }
    }

    readUdp();
    sendBindRequest();
    for (const PeerId_t id : dead) {
        dropClient(id);
    }
    wakeWaiter();
}

bool CNetworkSystem::service(PeerId_t peer, Connection_t& connection) {
    return readTcp(peer, connection) && flush(connection) && !connection.broken;
}

void CNetworkSystem::acceptClients() {
    if (!m_listener.valid()) {
        return;
    }
    while (true) {
        const int fd = static_cast<int>(::accept(m_listener.get(), nullptr, nullptr));
        if (fd < 0) {
            break;
        }
        Client_t client;
        client.id = m_nextPeer++;
        client.connection.tcp = CSocketFd(fd);
        client.connection.token = makeToken();
        setNoDelay(fd);
        setNoSigpipe(fd);
        setNonBlocking(fd);
        client.connection.opened = std::chrono::steady_clock::now();

        const PeerId_t id = client.id;
        m_tokens[client.connection.token] = id;
        sendServerHello(id, m_clients.emplace(id, std::move(client)).first->second.connection);
    }
}

bool CNetworkSystem::handshakeExpired(const Connection_t& connection) const {
    return !connection.ready && std::chrono::steady_clock::now() - connection.opened > kHandshakeTimeout;
}

void CNetworkSystem::sendServerHello(PeerId_t id, Connection_t& connection) {
    std::vector<uint8_t> hello;
    const ICrypto* crypto = m_encryption.crypto;
    if (crypto == nullptr) {
        hello.push_back(kHelloPlain);
        putU32(hello, id);
        putU32(hello, connection.token);
        std::ignore = writeFrame(connection, hello);
        connection.ready = true;
        pushEvent({.type = ENetEvent::kConnected, .peer = id});
        ZIGZAG_LOG_INFO("net", "client {} connected", id);
        return;
    }
    // Encrypted: our half of the key exchange, signed with the server's identity when it has one. The client is
    // only "connected" once its half arrived (onClientKey).
    connection.exchange = crypto->exchangeKeys();
    hello.push_back(kHelloSecure);
    hello.insert(hello.end(), connection.exchange.publicKey.begin(), connection.exchange.publicKey.end());
    hello.push_back(m_encryption.identity ? 1 : 0);
    if (m_encryption.identity) {
        const CryptoKey_t identity = crypto->signPublicKey(*m_encryption.identity);
        const CryptoSignature_t signature = crypto->sign(*m_encryption.identity, connection.exchange.publicKey);
        hello.insert(hello.end(), identity.begin(), identity.end());
        hello.insert(hello.end(), signature.begin(), signature.end());
    }
    std::ignore = writeFrame(connection, hello);
}

void CNetworkSystem::onClientKey(PeerId_t peer, Connection_t& connection, std::span<const uint8_t> frame) {
    const ICrypto* crypto = m_encryption.crypto;
    CryptoKey_t clientKey{};
    std::optional<SessionKeys_t> keys;
    if (frame.size() == clientKey.size() && crypto != nullptr) {
        std::copy(frame.begin(), frame.end(), clientKey.begin());
        keys = crypto->sessionKeys(true, connection.exchange, clientKey);
    }
    if (!keys) {
        connection.broken = true;
        ZIGZAG_LOG_WARN("net", "client {}: bad key exchange", peer);
        return;
    }
    connection.keys = *keys;
    connection.secure = true;
    crypto->wipe(connection.exchange.secretKey);

    std::vector<uint8_t> hello;
    putU32(hello, peer);
    putU32(hello, connection.token);
    std::ignore = sendReliable(connection, hello);  // the first encrypted frame
    connection.ready = true;
    pushEvent({.type = ENetEvent::kConnected, .peer = peer});
    ZIGZAG_LOG_INFO("net", "client {} connected (encrypted)", peer);
}

void CNetworkSystem::onServerHello(Connection_t& connection, std::span<const uint8_t> frame) {
    const ICrypto* crypto = m_encryption.crypto;
    const auto refuse = [&connection](const char* why) {
        connection.broken = true;
        ZIGZAG_LOG_WARN("net", "handshake refused: {}", why);
    };
    const auto finish = [&](std::span<const uint8_t> body) {
        m_localPeer = getU32(body.data());
        connection.token = getU32(body.data() + kTokenSize);
        connection.ready = true;
        pushEvent({.type = ENetEvent::kConnected, .peer = kServerPeer});
    };

    if (connection.secure) {  // second step: the server's encrypted [peer id][token]
        frame.size() == kHandshakeSize ? finish(frame) : refuse("bad handshake");
        return;
    }
    if (frame.empty()) {
        refuse("bad handshake");
        return;
    }
    const std::span<const uint8_t> body = frame.subspan(1);
    if (frame[0] == kHelloPlain) {
        if (crypto != nullptr) {
            refuse("the server is not encrypted");  // never fall back to plain
        } else {
            body.size() == kHandshakeSize ? finish(body) : refuse("bad handshake");
        }
        return;
    }
    if (frame[0] != kHelloSecure || crypto == nullptr) {
        refuse(crypto == nullptr ? "the server wants encryption" : "bad handshake");
        return;
    }

    constexpr std::size_t kKey = kCryptoKeySize;
    const bool hasIdentity = body.size() > kKey && body[kKey] == 1;
    if (body.size() != kKey + 1 + (hasIdentity ? kKey + kCryptoSignatureSize : 0)) {
        refuse("bad handshake");
        return;
    }
    CryptoKey_t serverKey{};
    std::copy_n(body.begin(), kKey, serverKey.begin());
    std::optional<CryptoKey_t> identity;
    if (hasIdentity) {
        CryptoSignature_t signature{};
        identity.emplace();
        std::copy_n(body.begin() + kKey + 1, kKey, identity->begin());
        std::copy_n(body.begin() + kKey + 1 + kKey, signature.size(), signature.begin());
        if (!crypto->verify(*identity, serverKey, signature)) {
            refuse("the server's signature is wrong");
            return;
        }
    }
    if (m_encryption.expectedServer && identity != m_encryption.expectedServer) {
        refuse("this is not the expected server");
        return;
    }

    connection.exchange = crypto->exchangeKeys();
    const auto keys = crypto->sessionKeys(false, connection.exchange, serverKey);
    if (!keys || !writeFrame(connection, connection.exchange.publicKey)) {
        refuse("bad key exchange");
        return;
    }
    connection.keys = *keys;
    connection.secure = true;  // everything after our key is sealed, in both directions
    crypto->wipe(connection.exchange.secretKey);
    m_serverIdentity = identity;
}

bool CNetworkSystem::readTcp(PeerId_t peer, Connection_t& connection) {
    std::array<uint8_t, 4096> chunk{};
    bool open = true;
    while (true) {
        const auto n = ::recv(connection.tcp.get(), reinterpret_cast<char*>(chunk.data()), chunk.size(), 0);
        if (n > 0) {
            connection.in.insert(connection.in.end(), chunk.begin(), chunk.begin() + n);
            continue;
        }
        open = n < 0 && wouldBlock();  // 0: the remote end closed the connection
        break;
    }
    return extractFrames(peer, connection) && open;
}

bool CNetworkSystem::extractFrames(PeerId_t peer, Connection_t& connection) {
    std::size_t offset = 0;
    while (connection.in.size() - offset >= kTokenSize) {
        const uint32_t size = getU32(connection.in.data() + offset);
        if (size > kMaxFrameSize) {
            return false;
        }
        if (connection.in.size() - offset - kTokenSize < size) {
            break;
        }
        onFrame(peer, connection, {connection.in.data() + offset + kTokenSize, size});
        if (connection.broken) {
            return false;
        }
        offset += kTokenSize + size;
    }
    connection.in.erase(connection.in.begin(), connection.in.begin() + static_cast<std::ptrdiff_t>(offset));
    return true;
}

void CNetworkSystem::onFrame(PeerId_t peer, Connection_t& connection, std::span<const uint8_t> frame) {
    std::vector<uint8_t> plain;
    if (connection.secure) {
        std::optional<std::vector<uint8_t>> opened = m_encryption.crypto->open(connection.keys.receive, ++connection.tcpIn, {}, frame);
        if (!opened) {
            connection.broken = true;  // wrong key or changed on the way: nothing after it can be trusted
            ZIGZAG_LOG_WARN("net", "a packet failed its integrity check: closing");
            return;
        }
        plain = std::move(*opened);
        frame = plain;
    }
    if (!connection.ready) {
        peer == kServerPeer ? onServerHello(connection, frame) : onClientKey(peer, connection, frame);
        return;
    }
    pushEvent({.type = ENetEvent::kPacket, .peer = peer, .deliver = EDeliver::kReliable, .data = {frame.begin(), frame.end()}});
}

void CNetworkSystem::readUdp() {
    if (!m_udp.valid()) {
        return;
    }
    std::array<uint8_t, 2048> buffer{};
    while (true) {
        sockaddr_in from{};
        SockLen_t length = sizeof(from);
        const auto n = ::recvfrom(m_udp.get(), reinterpret_cast<char*>(buffer.data()), buffer.size(), 0,
                                  reinterpret_cast<sockaddr*>(&from), &length);
        if (n < 0) {
            break;
        }
        if (static_cast<std::size_t>(n) >= kTokenSize) {
            onDatagram(getU32(buffer.data()), {buffer.data() + kTokenSize, static_cast<std::size_t>(n) - kTokenSize},
                       from.sin_addr.s_addr, from.sin_port);
        }
    }
}

void CNetworkSystem::onDatagram(uint32_t token, std::span<const uint8_t> payload, uint32_t fromAddress, uint16_t fromPort) {
    const bool isServer = m_listener.valid();
    PeerId_t peer = kServerPeer;
    Connection_t* connection = nullptr;
    if (isServer) {
        const auto tokenIt = m_tokens.find(token);
        const auto clientIt = tokenIt != m_tokens.end() ? m_clients.find(tokenIt->second) : m_clients.end();
        if (clientIt != m_clients.end()) {
            peer = clientIt->first;
            connection = &clientIt->second.connection;
        }
    } else if (m_connection && m_localPeer != 0 && m_connection->token == token) {
        connection = &*m_connection;
    }
    if (connection == nullptr) {
        return;  // unknown token: ignore
    }

    std::vector<uint8_t> plain;
    if (connection->secure) {
        // Forged, changed and replayed datagrams are dropped silently: on UDP anyone can send us anything.
        if (payload.size() < kCounterSize) {
            return;
        }
        const uint64_t counter = getU64(payload.data());
        std::vector<uint8_t> tokenBytes;
        putU32(tokenBytes, token);
        std::optional<std::vector<uint8_t>> opened =
            freshDatagram(*connection, counter)
                ? m_encryption.crypto->open(connection->keys.receive, counter | kDatagramNonce, tokenBytes, payload.subspan(kCounterSize))
                : std::nullopt;
        if (!opened) {
            return;
        }
        markDatagram(*connection, counter);
        plain = std::move(*opened);
        payload = plain;
    }

    if (payload.empty()) {  // bind request (to the server) or acknowledgement (to the client)
        if (isServer) {
            connection->udpAddress = fromAddress;
            connection->udpPort = fromPort;
            std::ignore = writeDatagram(*connection, {});
        }
        connection->udpBound = true;
        return;
    }
    const bool fromBoundAddress = !isServer || (fromAddress == connection->udpAddress && fromPort == connection->udpPort);
    if (connection->udpBound && fromBoundAddress) {
        pushEvent({.type = ENetEvent::kPacket, .peer = peer, .deliver = EDeliver::kUnreliable, .data = {payload.begin(), payload.end()}});
    }
}

void CNetworkSystem::sendBindRequest() {
    if (!m_connection || m_localPeer == 0 || m_connection->udpBound) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - m_lastBindRequest < kBindInterval) {
        return;  // UDP can get lost: repeat periodically until the acknowledgement arrives
    }
    m_lastBindRequest = now;
    std::ignore = writeDatagram(*m_connection, {});
}

// --- Events ---

void CNetworkSystem::dropClient(PeerId_t id) {
    const auto it = m_clients.find(id);
    if (it == m_clients.end()) {
        return;
    }
    const bool known = it->second.connection.ready;  // the user heard kConnected, so it hears the end too
    m_tokens.erase(it->second.connection.token);
    m_clients.erase(it);
    if (known) {
        pushEvent({.type = ENetEvent::kDisconnected, .peer = id});
        ZIGZAG_LOG_INFO("net", "client {} left", id);
    }
}

void CNetworkSystem::dropConnection() {
    m_connection.reset();
    m_udp.reset();
    m_localPeer = 0;
    pushEvent({.type = ENetEvent::kDisconnected, .peer = kServerPeer});
    ZIGZAG_LOG_INFO("net", "server connection lost");
}

void CNetworkSystem::pushEvent(NetEvent_t event) {
    m_events.push_back(std::move(event));
}

std::optional<NetEvent_t> CNetworkSystem::nextEvent() {
    if (m_events.empty()) {
        return std::nullopt;
    }
    NetEvent_t event = std::move(m_events.front());
    m_events.pop_front();
    return event;
}

void CNetworkSystem::wakeWaiter() {
    if (m_waiter && !m_events.empty()) {
        std::exchange(m_waiter, {}).resume();
    }
}

uint32_t CNetworkSystem::makeToken() const {
    std::random_device random;
    uint32_t token = 0;
    while (token == 0 || m_tokens.contains(token)) {
        token = random();
    }
    return token;
}

}  // namespace zigzag
