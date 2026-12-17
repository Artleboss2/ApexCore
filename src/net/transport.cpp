#include "net/transport.h"

#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace apex::net {

namespace {

#ifdef _WIN32
struct WinsockGuard {
    bool ok = false;
    WinsockGuard() noexcept
    {
        WSADATA data{};
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~WinsockGuard() noexcept
    {
        if (ok) {
            WSACleanup();
        }
    }
};

bool ensureWinsock() noexcept
{
    static const WinsockGuard guard;
    return guard.ok;
}
#endif

bool parseIPv4(const char *host, u32 &out) noexcept
{
    if (host == nullptr) {
        return false;
    }
    u32 result = 0u;
    u32 part = 0u;
    u32 digits = 0u;
    u32 parts = 0u;
    for (const char *p = host;; ++p) {
        const char c = *p;
        if (c >= '0' && c <= '9') {
            if (++digits > 3u) {
                return false;
            }
            part = part * 10u + static_cast<u32>(c - '0');
            if (part > 255u) {
                return false;
            }
        } else if (c == '.' || c == '\0') {
            if (digits == 0u || parts >= 4u) {
                return false;
            }
            result = (result << 8) | part;
            ++parts;
            part = 0u;
            digits = 0u;
            if (c == '\0') {
                break;
            }
        } else {
            return false;
        }
    }
    if (parts != 4u) {
        return false;
    }
    out = result;
    return true;
}

} // namespace

bool resolveLocalAddress(const char *host, NetAddress &out) noexcept
{
    if (host == nullptr) {
        return false;
    }
    if (std::strcmp(host, "localhost") == 0) {
        out.address = 0x7F000001u;
        return true;
    }
    u32 address = 0u;
    if (!parseIPv4(host, address)) {
        return false;
    }
    out.address = address;
    return true;
}

UdpTransport::~UdpTransport()
{
    close();
}

bool UdpTransport::bind(const NetAddress &local) noexcept
{
    close();
    if (local.port == 0u && local.address == 0u) {
        local_.address = 0x7F000001u;
    }
#ifdef _WIN32
    if (!ensureWinsock()) {
        return false;
    }
    SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        return false;
    }
    u_long nonBlocking = 1;
    if (::ioctlsocket(sock, FIONBIO, &nonBlocking) != 0) {
        ::closesocket(sock);
        return false;
    }
#endif
#ifndef _WIN32
    int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        return false;
    }
    const int flags = ::fcntl(sock, F_GETFL, 0);
    if (flags < 0 || ::fcntl(sock, F_SETFL, flags | O_NONBLOCK) != 0) {
        ::close(sock);
        return false;
    }
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(local.port);
    addr.sin_addr.s_addr = htonl(local.address == 0u ? 0x7F000001u : local.address);
#ifdef _WIN32
    const int bound = ::bind(sock, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
    if (bound != 0) {
        ::closesocket(sock);
        return false;
    }
    sockaddr_in actual{};
    int actualLen = sizeof(actual);
    if (::getsockname(sock, reinterpret_cast<sockaddr *>(&actual), &actualLen) != 0) {
        ::closesocket(sock);
        return false;
    }
    socket_ = static_cast<std::uintptr_t>(sock);
#endif
#ifndef _WIN32
    const int bound = ::bind(sock, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
    if (bound != 0) {
        ::close(sock);
        return false;
    }
    sockaddr_in actual{};
    socklen_t actualLen = sizeof(actual);
    if (::getsockname(sock, reinterpret_cast<sockaddr *>(&actual), &actualLen) != 0) {
        ::close(sock);
        return false;
    }
    socket_ = static_cast<std::uintptr_t>(sock);
#endif
    local_.address = ntohl(actual.sin_addr.s_addr);
    local_.port = ntohs(actual.sin_port);
    return true;
}

void UdpTransport::close() noexcept
{
    if (socket_ == kInvalidHandle) {
        return;
    }
#ifdef _WIN32
    ::closesocket(static_cast<SOCKET>(socket_));
#else
    ::close(static_cast<int>(socket_));
#endif
    socket_ = kInvalidHandle;
}

bool UdpTransport::isOpen() const noexcept
{
    return socket_ != kInvalidHandle;
}

NetAddress UdpTransport::localAddress() const noexcept
{
    return local_;
}

bool UdpTransport::send(const NetAddress &to, const u8 *data, u32 size) noexcept
{
    if (socket_ == kInvalidHandle || data == nullptr || size == 0u ||
        size > kMaxPacketSize || to.port == 0u) {
        return false;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(to.port);
    addr.sin_addr.s_addr = htonl(to.address);
#ifdef _WIN32
    const int sent = ::sendto(static_cast<SOCKET>(socket_),
                              reinterpret_cast<const char *>(data), static_cast<int>(size),
                              0, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
    return sent == static_cast<int>(size);
#else
    const auto sent = ::sendto(static_cast<int>(socket_), data, size, 0,
                               reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
    return sent >= 0 && static_cast<u32>(sent) == size;
#endif
}

u32 UdpTransport::receive(NetAddress &from, u8 *out, u32 capacity) noexcept
{
    if (socket_ == kInvalidHandle || out == nullptr || capacity == 0u) {
        return 0u;
    }
    if (capacity > kMaxPacketSize) {
        capacity = kMaxPacketSize;
    }
    // Read with one extra byte so an oversized datagram is detected and drained.
    u8 scratch[kMaxPacketSize + 1u];
    sockaddr_in addr{};
#ifdef _WIN32
    int addrLen = sizeof(addr);
    const int got = ::recvfrom(static_cast<SOCKET>(socket_),
                               reinterpret_cast<char *>(scratch),
                               static_cast<int>(sizeof(scratch)), 0,
                               reinterpret_cast<sockaddr *>(&addr), &addrLen);
    if (got <= 0) {
        return 0u;
    }
#else
    socklen_t addrLen = sizeof(addr);
    const auto got = ::recvfrom(static_cast<int>(socket_), scratch, sizeof(scratch), 0,
                                reinterpret_cast<sockaddr *>(&addr), &addrLen);
    if (got <= 0) {
        return 0u;
    }
#endif
    const u32 size = static_cast<u32>(got);
    if (size > capacity || size > kMaxPacketSize) {
        return 0u;
    }
    from.address = ntohl(addr.sin_addr.s_addr);
    from.port = ntohs(addr.sin_port);
    std::memcpy(out, scratch, size);
    return size;
}

MemoryTransport::~MemoryTransport()
{
    close();
}

bool MemoryTransport::bind(const NetAddress &local) noexcept
{
    close();
    if (bus_ == nullptr) {
        return false;
    }
    NetAddress requested = local;
    if (requested.address == 0u) {
        requested.address = 0x7F000001u;
    }
    NetAddress assigned{};
    if (!bus_->registerEndpoint(this, requested, assigned)) {
        return false;
    }
    local_ = assigned;
    open_ = true;
    return true;
}

void MemoryTransport::close() noexcept
{
    if (open_ && bus_ != nullptr) {
        bus_->unregisterEndpoint(this);
    }
    open_ = false;
}

bool MemoryTransport::isOpen() const noexcept
{
    return open_;
}

NetAddress MemoryTransport::localAddress() const noexcept
{
    return local_;
}

bool MemoryTransport::send(const NetAddress &to, const u8 *data, u32 size) noexcept
{
    if (!open_ || bus_ == nullptr || data == nullptr || size == 0u ||
        size > kMaxPacketSize) {
        return false;
    }
    return bus_->send(local_, to, data, size);
}

u32 MemoryTransport::receive(NetAddress &from, u8 *out, u32 capacity) noexcept
{
    if (!open_ || bus_ == nullptr || out == nullptr || capacity == 0u) {
        return 0u;
    }
    return bus_->receive(local_, from, out, capacity);
}

bool MemoryBus::registerEndpoint(MemoryTransport *endpoint, const NetAddress &requested,
                                 NetAddress &assigned) noexcept
{
    if (endpoint == nullptr || endpointCount_ >= kMaxTransports) {
        return false;
    }
    NetAddress address = requested;
    if (address.port == 0u) {
        address.port = static_cast<u16>(nextEphemeralPort_++);
    }
    for (u32 i = 0; i < endpointCount_; ++i) {
        if (endpoints_[i].address == address) {
            return false;
        }
    }
    endpoints_[endpointCount_].endpoint = endpoint;
    endpoints_[endpointCount_].address = address;
    ++endpointCount_;
    assigned = address;
    return true;
}

void MemoryBus::unregisterEndpoint(MemoryTransport *endpoint) noexcept
{
    for (u32 i = 0; i < endpointCount_; ++i) {
        if (endpoints_[i].endpoint == endpoint) {
            endpoints_[i] = endpoints_[endpointCount_ - 1u];
            endpoints_[endpointCount_ - 1u] = Endpoint{};
            --endpointCount_;
            return;
        }
    }
}

bool MemoryBus::contains(const NetAddress &address) const noexcept
{
    for (u32 i = 0; i < endpointCount_; ++i) {
        if (endpoints_[i].address == address && endpoints_[i].endpoint != nullptr &&
            endpoints_[i].endpoint->isOpen()) {
            return true;
        }
    }
    return false;
}

bool MemoryBus::enqueue(const Packet &packet) noexcept
{
    if (queueCount_ >= kMaxQueued) {
        return false;
    }
    queue_[queueCount_] = packet;
    ++queueCount_;
    return true;
}

bool MemoryBus::send(const NetAddress &from, const NetAddress &to, const u8 *data,
                     u32 size) noexcept
{
    if (!contains(to)) {
        return false;
    }
    ++sendCounter_;
    if (dropEvery_ > 0u && (sendCounter_ % dropEvery_) == 0u) {
        return true;
    }
    Packet packet{};
    packet.from = from;
    packet.to = to;
    packet.size = size;
    std::memcpy(packet.data, data, size);
    const bool queued = enqueue(packet);
    if (duplicateEvery_ > 0u && (sendCounter_ % duplicateEvery_) == 0u) {
        (void)enqueue(packet);
    }
    return queued;
}

u32 MemoryBus::receive(const NetAddress &to, NetAddress &from, u8 *out, u32 capacity) noexcept
{
    if (out == nullptr || capacity == 0u) {
        return 0u;
    }
    if (swapQueued_) {
        swapQueued_ = false;
        if (queueCount_ >= 2u) {
            const Packet tmp = queue_[0];
            queue_[0] = queue_[1];
            queue_[1] = tmp;
        }
    }
    for (u32 i = 0; i < queueCount_; ++i) {
        if (queue_[i].to != to) {
            continue;
        }
        const Packet packet = queue_[i];
        for (u32 j = i + 1u; j < queueCount_; ++j) {
            queue_[j - 1u] = queue_[j];
        }
        --queueCount_;
        if (packet.size > capacity || packet.size > kMaxPacketSize) {
            return 0u;
        }
        std::memcpy(out, packet.data, packet.size);
        from = packet.from;
        return packet.size;
    }
    return 0u;
}

} // namespace apex::net
