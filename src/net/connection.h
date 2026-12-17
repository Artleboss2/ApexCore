#pragma once

#include "core/world.h"
#include "net/packet.h"
#include "net/transport.h"

namespace apex::net {

inline constexpr u32 kMaxReliablePayload = 256u;
inline constexpr u32 kMaxReliableInFlight = 32u;
inline constexpr u32 kMaxDeliveredMessages = 32u;
inline constexpr u32 kMaxUnreliableQueue = 4u;

enum class ConnectionRole : u8 {
    Client = 0,
    Server = 1,
};

enum class ConnectionState : u8 {
    Disconnected = 0,
    Connecting = 1,
    Connected = 2,
    TimedOut = 3,
};

struct NetConfig {
    f32 heartbeatInterval = 0.25f;
    f32 timeout = 2.0f;
    f32 connectRetryInterval = 0.10f;
    f32 reliableRetransmitInterval = 0.08f;
    u32 connectNonce = 0x13572468u;
};

struct NetStats {
    u32 packetsSent = 0u;
    u32 packetsReceived = 0u;
    u32 packetsRejected = 0u;
    u32 bytesSent = 0u;
    u32 bytesReceived = 0u;
    u32 retransmits = 0u;
    u32 duplicateReliable = 0u;
    u32 outOfOrderBuffered = 0u;
    u32 snapshotsSent = 0u;
    u32 snapshotsReceived = 0u;
    u32 reliableSent = 0u;
    u32 reliableDelivered = 0u;
};

// A peer connection over a datagram transport. Handles the connect handshake,
// heartbeats/timeout, an unreliable snapshot channel and a reliable ordered
// channel with cumulative acknowledgements, retransmission and deduplication.
// All storage is fixed-size, so processing a packet never allocates.
class Connection {
public:
    Connection() = default;

    void configure(Transport *transport, const NetAddress &remote, ConnectionRole role,
                   const NetConfig &config = NetConfig{}, u32 connectNonce = 0u,
                   f32 now = 0.0f) noexcept;

    // Advances timers: handshake retries, heartbeat, reliable retransmission and
    // timeout detection. Does not read the transport (call pollTransport or feed
    // packets from a shared socket with handlePacket).
    void update(f32 dt) noexcept;
    // Drains datagrams from the transport that come from remote. Bounded to 64
    // datagrams per call. Returns the number of datagrams processed.
    u32 pollTransport() noexcept;
    // Validates and processes one raw packet from remote. Returns false and
    // increments packetsRejected for any invalid, corrupted or unexpected packet.
    bool handlePacket(const u8 *data, u32 size) noexcept;

    // Reliable ordered channel. Queues at most kMaxReliableInFlight unacked
    // messages of at most kMaxReliablePayload bytes.
    bool sendReliable(const u8 *data, u32 size) noexcept;
    bool pollReliable(u8 *out, u32 capacity, u32 &outSize) noexcept;
    [[nodiscard]] u32 deliveredCount() const noexcept { return deliveredCount_; }

    // Unreliable channel used by snapshots. Payloads are bounded to one packet.
    bool sendUnreliable(const u8 *data, u32 size) noexcept;
    bool sendSnapshot(const World &world, u32 tick) noexcept;
    bool pollUnreliable(u8 *out, u32 capacity, u32 &outSize) noexcept;

    [[nodiscard]] ConnectionState state() const noexcept { return state_; }
    [[nodiscard]] ConnectionRole role() const noexcept { return role_; }
    [[nodiscard]] bool isConnected() const noexcept { return state_ == ConnectionState::Connected; }
    [[nodiscard]] bool isConnecting() const noexcept { return state_ == ConnectionState::Connecting; }
    [[nodiscard]] bool isTimedOut() const noexcept { return state_ == ConnectionState::TimedOut; }
    [[nodiscard]] NetAddress remote() const noexcept { return remote_; }
    [[nodiscard]] f32 time() const noexcept { return now_; }
    [[nodiscard]] const NetStats &stats() const noexcept { return stats_; }
    [[nodiscard]] u32 unackedCount() const noexcept;
    [[nodiscard]] u32 queuedUnreliable() const noexcept { return unreliableCount_; }
    [[nodiscard]] u32 queuedReliable() const noexcept { return deliveredCount_; }

private:
    struct SentReliable {
        bool used = false;
        u32 seq = 0u;
        u32 packetSeq = 0u;
        u32 size = 0u;
        f32 lastSend = 0.0f;
        u8 data[kMaxReliablePayload]{};
    };
    struct RecvSlot {
        bool used = false;
        u32 seq = 0u;
        u32 size = 0u;
        u8 data[kMaxReliablePayload]{};
    };
    struct DeliveredMessage {
        u32 size = 0u;
        u8 data[kMaxReliablePayload]{};
    };
    struct UnreliableMessage {
        u32 size = 0u;
        u8 data[kMaxPacketPayload]{};
    };

    bool sendPacketWithSeq(PacketType type, u32 sequence, const u8 *payload, u32 size) noexcept;
    bool sendConnectRequest() noexcept;
    bool sendConnectAccept(u32 nonce) noexcept;
    bool sendHeartbeat() noexcept;
    bool sendReliableAck() noexcept;
    void handleReliable(u32 seq, const u8 *data, u32 size) noexcept;
    void deliverOrdered(const u8 *data, u32 size) noexcept;
    void handleReliableAck(u32 ack) noexcept;
    void queueUnreliable(const u8 *data, u32 size) noexcept;

    Transport *transport_ = nullptr;
    NetAddress remote_{};
    ConnectionRole role_ = ConnectionRole::Client;
    ConnectionState state_ = ConnectionState::Disconnected;
    NetConfig config_{};
    NetStats stats_{};
    f32 now_ = 0.0f;
    f32 lastReceiveTime_ = 0.0f;
    f32 nextConnectTime_ = 0.0f;
    f32 nextHeartbeatTime_ = 0.0f;
    u32 localNonce_ = 0u;
    u32 acceptNonce_ = 0u;
    u32 nextPacketSeq_ = 1u;

    // Reliable send state.
    SentReliable sent_[kMaxReliableInFlight]{};
    u32 nextSendSeq_ = 1u;

    // Reliable receive state.
    RecvSlot recvBuffer_[kMaxReliableInFlight]{};
    u32 nextRecvSeq_ = 1u;
    DeliveredMessage delivered_[kMaxDeliveredMessages]{};
    u32 deliveredHead_ = 0u;
    u32 deliveredCount_ = 0u;

    // Unreliable snapshot receive queue (bounded, drops oldest on overflow).
    UnreliableMessage unreliable_[kMaxUnreliableQueue]{};
    u32 unreliableHead_ = 0u;
    u32 unreliableCount_ = 0u;
};

} // namespace apex::net
