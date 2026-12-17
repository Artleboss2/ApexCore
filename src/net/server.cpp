#include "net/server.h"

#include <cmath>

namespace apex::net {

bool NetServer::start(const NetServerConfig &config) noexcept
{
    stop();
    config_ = config;
    if (config_.maxConnections == 0u || config_.maxConnections > kMaxServerConnections) {
        config_.maxConnections = kMaxServerConnections;
    }
    if (config_.snapshotInterval < 0.01f) {
        config_.snapshotInterval = 0.01f;
    }
    if (!transport_.bind(config_.bindAddress)) {
        return false;
    }
    for (u32 i = 0; i < kMaxServerConnections; ++i) {
        active_[i] = false;
        connections_[i] = Connection{};
    }
    stats_ = NetServerStats{};
    time_ = 0.0f;
    snapshotTimer_ = 0.0f;
    snapshotTick_ = 1u;
    running_ = true;
    return true;
}

void NetServer::stop() noexcept
{
    running_ = false;
    transport_.close();
    for (u32 i = 0; i < kMaxServerConnections; ++i) {
        active_[i] = false;
        connections_[i] = Connection{};
    }
}

void NetServer::update(f32 dt, const World &world) noexcept
{
    if (!running_) {
        return;
    }
    if (!std::isfinite(dt) || dt < 0.0f) {
        dt = 0.0f;
    }
    const f32 frameStart = time_;
    time_ += dt;

    u8 buffer[kMaxPacketSize];
    for (u32 i = 0; i < 64u; ++i) {
        NetAddress from{};
        const u32 size = transport_.receive(from, buffer, sizeof(buffer));
        if (size == 0u) {
            break;
        }
        handleDatagram(from, buffer, size, frameStart);
    }

    for (u32 i = 0; i < kMaxServerConnections; ++i) {
        if (!active_[i]) {
            continue;
        }
        connections_[i].update(dt);
        if (connections_[i].isTimedOut()) {
            active_[i] = false;
            connections_[i] = Connection{};
            ++stats_.timeouts;
        }
    }

    snapshotTimer_ += dt;
    if (snapshotTimer_ >= config_.snapshotInterval) {
        snapshotTimer_ -= config_.snapshotInterval;
        if (snapshotTimer_ < 0.0f) {
            snapshotTimer_ = 0.0f;
        }
        for (u32 i = 0; i < kMaxServerConnections; ++i) {
            if (!active_[i] || !connections_[i].isConnected()) {
                continue;
            }
            if (connections_[i].sendSnapshot(world, snapshotTick_)) {
                ++stats_.snapshotsSent;
            }
        }
        ++snapshotTick_;
    }
}

void NetServer::handleDatagram(const NetAddress &from, const u8 *data, u32 size,
                               f32 frameStart) noexcept
{
    PacketReader probe(data, size);
    if (!probe.valid()) {
        ++stats_.packetsRejected;
        return;
    }
    u32 slot = kMaxServerConnections;
    for (u32 i = 0; i < kMaxServerConnections; ++i) {
        if (active_[i] && connections_[i].remote() == from) {
            slot = i;
            break;
        }
    }
    bool created = false;
    if (slot == kMaxServerConnections) {
        if (probe.header().type != PacketType::ConnectRequest) {
            ++stats_.packetsRejected;
            return;
        }
        u32 connected = 0u;
        for (u32 i = 0; i < kMaxServerConnections; ++i) {
            if (active_[i]) {
                ++connected;
            }
        }
        if (connected >= config_.maxConnections) {
            ++stats_.packetsRejected;
            return;
        }
        for (u32 i = 0; i < kMaxServerConnections; ++i) {
            if (!active_[i]) {
                slot = i;
                break;
            }
        }
        if (slot == kMaxServerConnections) {
            ++stats_.packetsRejected;
            return;
        }
        active_[slot] = true;
        connections_[slot].configure(&transport_, from, ConnectionRole::Server,
                                     config_.connection, 0u, frameStart);
        created = true;
    }
    const bool ok = connections_[slot].handlePacket(data, size);
    if (!ok) {
        ++stats_.packetsRejected;
        if (created) {
            active_[slot] = false;
            connections_[slot] = Connection{};
        }
        return;
    }
    ++stats_.packetsReceived;
    if (created) {
        ++stats_.connectionsAccepted;
    }
}

u32 NetServer::connectedCount() const noexcept
{
    u32 count = 0u;
    for (u32 i = 0; i < kMaxServerConnections; ++i) {
        if (active_[i] && connections_[i].isConnected()) {
            ++count;
        }
    }
    return count;
}

Connection *NetServer::connectionAt(u32 index) noexcept
{
    if (index >= kMaxServerConnections || !active_[index]) {
        return nullptr;
    }
    return &connections_[index];
}

const Connection *NetServer::connectionAt(u32 index) const noexcept
{
    if (index >= kMaxServerConnections || !active_[index]) {
        return nullptr;
    }
    return &connections_[index];
}

Connection *NetServer::findConnection(const NetAddress &remote) noexcept
{
    for (u32 i = 0; i < kMaxServerConnections; ++i) {
        if (active_[i] && connections_[i].remote() == remote) {
            return &connections_[i];
        }
    }
    return nullptr;
}

} // namespace apex::net
