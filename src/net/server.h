#pragma once

#include "net/connection.h"

namespace apex::net {

inline constexpr u32 kMaxServerConnections = 8u;

struct NetServerConfig {
    NetAddress bindAddress{0x7F000001u, 0u};
    u32 maxConnections = kMaxServerConnections;
    f32 snapshotInterval = 0.05f;
    NetConfig connection{};
};

struct NetServerStats {
    u32 packetsReceived = 0u;
    u32 packetsRejected = 0u;
    u32 snapshotsSent = 0u;
    u32 connectionsAccepted = 0u;
    u32 timeouts = 0u;
};

// Headless server loop over a single UDP socket. No window, no graphics and no
// allocation in update(): it validates incoming packets, manages bounded
// connections, expires silent peers and broadcasts world snapshots.
class NetServer {
public:
    NetServer() = default;
    ~NetServer() { stop(); }
    NetServer(const NetServer &) = delete;
    NetServer &operator=(const NetServer &) = delete;

    bool start(const NetServerConfig &config) noexcept;
    void stop() noexcept;
    void update(f32 dt, const World &world) noexcept;

    [[nodiscard]] bool isRunning() const noexcept { return running_; }
    [[nodiscard]] NetAddress address() const noexcept { return transport_.localAddress(); }
    [[nodiscard]] u32 connectedCount() const noexcept;
    [[nodiscard]] Connection *connectionAt(u32 index) noexcept;
    [[nodiscard]] const Connection *connectionAt(u32 index) const noexcept;
    [[nodiscard]] Connection *findConnection(const NetAddress &remote) noexcept;
    [[nodiscard]] const NetServerStats &stats() const noexcept { return stats_; }

private:
    void handleDatagram(const NetAddress &from, const u8 *data, u32 size, f32 frameStart) noexcept;

    UdpTransport transport_{};
    NetServerConfig config_{};
    Connection connections_[kMaxServerConnections]{};
    bool active_[kMaxServerConnections]{};
    bool running_ = false;
    f32 time_ = 0.0f;
    f32 snapshotTimer_ = 0.0f;
    u32 snapshotTick_ = 1u;
    NetServerStats stats_{};
};

} // namespace apex::net
