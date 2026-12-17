#pragma once

#include "core/types.h"
#include <cstdint>

namespace apex::net {

inline constexpr u32 kMaxPacketSize = 1200u;

// Host-order IPv4 address (for example 0x7F000001 is 127.0.0.1) and port.
struct NetAddress {
    u32 address = 0u;
    u16 port = 0u;
};

constexpr bool operator==(const NetAddress &a, const NetAddress &b) noexcept
{
    return a.address == b.address && a.port == b.port;
}

constexpr bool operator!=(const NetAddress &a, const NetAddress &b) noexcept
{
    return !(a == b);
}

// Resolves "localhost", "127.0.0.1" or any numeric dotted IPv4 address.
// Returns false for host names that would need a DNS resolver.
bool resolveLocalAddress(const char *host, NetAddress &out) noexcept;

// Abstract datagram transport. receive() never blocks: it returns 0 when no
// datagram is pending, otherwise the number of bytes copied into out (bounded
// by capacity and kMaxPacketSize). Datagrams that are too large or too big for
// capacity are dropped.
class Transport {
public:
    virtual ~Transport() = default;
    virtual bool bind(const NetAddress &local) noexcept = 0;
    virtual void close() noexcept = 0;
    [[nodiscard]] virtual bool isOpen() const noexcept = 0;
    [[nodiscard]] virtual NetAddress localAddress() const noexcept = 0;
    virtual bool send(const NetAddress &to, const u8 *data, u32 size) noexcept = 0;
    virtual u32 receive(NetAddress &from, u8 *out, u32 capacity) noexcept = 0;
};

// UDP transport on system sockets: Winsock2 on Windows, POSIX sockets elsewhere.
class UdpTransport final : public Transport {
public:
    UdpTransport() = default;
    ~UdpTransport() override;
    UdpTransport(const UdpTransport &) = delete;
    UdpTransport &operator=(const UdpTransport &) = delete;

    bool bind(const NetAddress &local) noexcept override;
    void close() noexcept override;
    [[nodiscard]] bool isOpen() const noexcept override;
    [[nodiscard]] NetAddress localAddress() const noexcept override;
    bool send(const NetAddress &to, const u8 *data, u32 size) noexcept override;
    u32 receive(NetAddress &from, u8 *out, u32 capacity) noexcept override;

private:
    static constexpr std::uintptr_t kInvalidHandle = ~static_cast<std::uintptr_t>(0);
    std::uintptr_t socket_ = kInvalidHandle;
    NetAddress local_{};
};

class MemoryTransport;

// Deterministic in-memory network for loss/reorder/duplicate tests.
class MemoryBus {
public:
    static constexpr u32 kMaxTransports = 8u;
    static constexpr u32 kMaxQueued = 64u;

    bool registerEndpoint(MemoryTransport *endpoint, const NetAddress &requested,
                          NetAddress &assigned) noexcept;
    void unregisterEndpoint(MemoryTransport *endpoint) noexcept;
    bool contains(const NetAddress &address) const noexcept;
    bool send(const NetAddress &from, const NetAddress &to, const u8 *data,
              u32 size) noexcept;
    u32 receive(const NetAddress &to, NetAddress &from, u8 *out, u32 capacity) noexcept;

    // Drop every Nth send (0 disables). Sender still observes a successful send.
    void setDropEvery(u32 every) noexcept { dropEvery_ = every; }
    // Duplicate every Nth send into the queue (0 disables).
    void setDuplicateEvery(u32 every) noexcept { duplicateEvery_ = every; }
    // Swap the first two queued packets before the next receive.
    void setSwapQueued(bool enabled) noexcept { swapQueued_ = enabled; }
    void clearQueue() noexcept { queueCount_ = 0u; }
    [[nodiscard]] u32 queuedCount() const noexcept { return queueCount_; }

private:
    friend class MemoryTransport;

    struct Endpoint {
        MemoryTransport *endpoint = nullptr;
        NetAddress address{};
    };
    struct Packet {
        NetAddress from{};
        NetAddress to{};
        u32 size = 0u;
        u8 data[kMaxPacketSize]{};
    };

    bool enqueue(const Packet &packet) noexcept;

    Endpoint endpoints_[kMaxTransports]{};
    u32 endpointCount_ = 0u;
    Packet queue_[kMaxQueued]{};
    u32 queueCount_ = 0u;
    u32 nextEphemeralPort_ = 40000u;
    u32 dropEvery_ = 0u;
    u32 duplicateEvery_ = 0u;
    u32 sendCounter_ = 0u;
    bool swapQueued_ = false;
};

class MemoryTransport final : public Transport {
public:
    explicit MemoryTransport(MemoryBus *bus = nullptr) noexcept : bus_(bus) {}
    ~MemoryTransport() override;

    bool bind(const NetAddress &local) noexcept override;
    void close() noexcept override;
    [[nodiscard]] bool isOpen() const noexcept override;
    [[nodiscard]] NetAddress localAddress() const noexcept override;
    bool send(const NetAddress &to, const u8 *data, u32 size) noexcept override;
    u32 receive(NetAddress &from, u8 *out, u32 capacity) noexcept override;

private:
    MemoryBus *bus_ = nullptr;
    NetAddress local_{};
    bool open_ = false;
};

} // namespace apex::net
