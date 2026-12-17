#include "net/connection.h"

#include <cmath>
#include <cstring>

namespace apex::net {

namespace {

void putU32(u8 *out, u32 value) noexcept
{
    out[0] = static_cast<u8>(value & 0xFFu);
    out[1] = static_cast<u8>((value >> 8) & 0xFFu);
    out[2] = static_cast<u8>((value >> 16) & 0xFFu);
    out[3] = static_cast<u8>((value >> 24) & 0xFFu);
}

} // namespace

void Connection::configure(Transport *transport, const NetAddress &remote,
                           ConnectionRole role, const NetConfig &config,
                           u32 connectNonce, f32 now) noexcept
{
    *this = Connection{};
    transport_ = transport;
    remote_ = remote;
    role_ = role;
    config_ = config;
    if (config_.heartbeatInterval < 0.01f) {
        config_.heartbeatInterval = 0.01f;
    }
    if (config_.timeout < 0.05f) {
        config_.timeout = 0.05f;
    }
    if (config_.connectRetryInterval < 0.01f) {
        config_.connectRetryInterval = 0.01f;
    }
    if (config_.reliableRetransmitInterval < 0.01f) {
        config_.reliableRetransmitInterval = 0.01f;
    }
    localNonce_ = connectNonce != 0u ? connectNonce : config_.connectNonce;
    if (localNonce_ == 0u) {
        localNonce_ = 0x13572468u;
    }
    now_ = now;
    lastReceiveTime_ = now;
    nextConnectTime_ = now;
    nextHeartbeatTime_ = now + config_.heartbeatInterval;
    state_ = ConnectionState::Connecting;
}

bool Connection::sendPacketWithSeq(PacketType type, u32 sequence, const u8 *payload,
                                   u32 size) noexcept
{
    if (transport_ == nullptr || size > kMaxPacketPayload) {
        return false;
    }
    u8 buffer[kMaxPacketSize];
    PacketWriter writer(buffer, sizeof(buffer), type);
    writer.setSequence(sequence);
    writer.setAck(state_ == ConnectionState::Connected ? nextRecvSeq_ : 0u);
    writer.setAckBits(0u);
    if (size > 0u && !writer.writeBytes(payload, size)) {
        return false;
    }
    const u32 total = writer.finish();
    if (total == 0u) {
        return false;
    }
    if (!transport_->send(remote_, buffer, total)) {
        return false;
    }
    ++stats_.packetsSent;
    stats_.bytesSent += total;
    return true;
}

bool Connection::sendConnectRequest() noexcept
{
    u8 payload[4]{};
    putU32(payload, localNonce_);
    const u32 seq = nextPacketSeq_++;
    return sendPacketWithSeq(PacketType::ConnectRequest, seq, payload, sizeof(payload));
}

bool Connection::sendConnectAccept(u32 nonce) noexcept
{
    u8 payload[4]{};
    putU32(payload, nonce);
    const u32 seq = nextPacketSeq_++;
    return sendPacketWithSeq(PacketType::ConnectAccept, seq, payload, sizeof(payload));
}

bool Connection::sendHeartbeat() noexcept
{
    const u32 seq = nextPacketSeq_++;
    return sendPacketWithSeq(PacketType::Heartbeat, seq, nullptr, 0u);
}

bool Connection::sendReliableAck() noexcept
{
    u8 payload[4]{};
    putU32(payload, nextRecvSeq_);
    const u32 seq = nextPacketSeq_++;
    return sendPacketWithSeq(PacketType::ReliableAck, seq, payload, sizeof(payload));
}

void Connection::update(f32 dt) noexcept
{
    if (state_ != ConnectionState::Connecting && state_ != ConnectionState::Connected) {
        return;
    }
    if (!std::isfinite(dt) || dt < 0.0f) {
        dt = 0.0f;
    }
    now_ += dt;
    if (now_ - lastReceiveTime_ > config_.timeout) {
        state_ = ConnectionState::TimedOut;
        return;
    }
    if (state_ == ConnectionState::Connecting) {
        if (role_ == ConnectionRole::Client && now_ >= nextConnectTime_) {
            (void)sendConnectRequest();
            nextConnectTime_ = now_ + config_.connectRetryInterval;
        }
        return;
    }
    if (now_ >= nextHeartbeatTime_) {
        (void)sendHeartbeat();
        nextHeartbeatTime_ = now_ + config_.heartbeatInterval;
    }
    for (u32 i = 0; i < kMaxReliableInFlight; ++i) {
        SentReliable &entry = sent_[i];
        if (!entry.used || now_ - entry.lastSend < config_.reliableRetransmitInterval) {
            continue;
        }
        u8 payload[4u + kMaxReliablePayload];
        putU32(payload, entry.seq);
        if (entry.size > 0u) {
            std::memcpy(payload + 4u, entry.data, entry.size);
        }
        if (sendPacketWithSeq(PacketType::Reliable, entry.packetSeq, payload,
                              4u + entry.size)) {
            ++stats_.retransmits;
        }
        entry.lastSend = now_;
    }
}

u32 Connection::pollTransport() noexcept
{
    if (transport_ == nullptr) {
        return 0u;
    }
    u8 buffer[kMaxPacketSize];
    u32 processed = 0u;
    for (u32 i = 0; i < 64u; ++i) {
        NetAddress from{};
        const u32 size = transport_->receive(from, buffer, sizeof(buffer));
        if (size == 0u) {
            break;
        }
        if (from != remote_) {
            continue;
        }
        (void)handlePacket(buffer, size);
        ++processed;
    }
    return processed;
}

bool Connection::handlePacket(const u8 *data, u32 size) noexcept
{
    PacketReader reader(data, size);
    if (!reader.valid() || transport_ == nullptr ||
        state_ == ConnectionState::Disconnected || state_ == ConnectionState::TimedOut) {
        ++stats_.packetsRejected;
        return false;
    }
    stats_.bytesReceived += size;
    const PacketHeader &header = reader.header();
    bool handled = false;
    switch (header.type) {
    case PacketType::ConnectRequest: {
        if (header.payloadSize != 4u) {
            break;
        }
        const u32 nonce = reader.readU32();
        if (reader.failed() || !reader.atEnd() || nonce == 0u) {
            break;
        }
        if (role_ == ConnectionRole::Server) {
            if (state_ == ConnectionState::Connecting) {
                acceptNonce_ = nonce;
                state_ = ConnectionState::Connected;
                nextHeartbeatTime_ = now_ + config_.heartbeatInterval;
                (void)sendConnectAccept(nonce);
                handled = true;
            } else if (state_ == ConnectionState::Connected && nonce == acceptNonce_) {
                (void)sendConnectAccept(nonce);
                handled = true;
            }
        }
        break;
    }
    case PacketType::ConnectAccept: {
        if (header.payloadSize != 4u) {
            break;
        }
        const u32 nonce = reader.readU32();
        if (reader.failed() || !reader.atEnd() || nonce == 0u ||
            role_ != ConnectionRole::Client) {
            break;
        }
        if (state_ == ConnectionState::Connecting && nonce == localNonce_) {
            state_ = ConnectionState::Connected;
            nextHeartbeatTime_ = now_ + config_.heartbeatInterval;
            handled = true;
        } else if (state_ == ConnectionState::Connected && nonce == localNonce_) {
            handled = true;
        }
        break;
    }
    case PacketType::Heartbeat: {
        if (header.payloadSize == 0u && state_ == ConnectionState::Connected) {
            handled = true;
        }
        break;
    }
    case PacketType::Snapshot: {
        if (state_ != ConnectionState::Connected || header.payloadSize < kWorldStateHeaderBytes ||
            header.payloadSize > kMaxPacketPayload) {
            break;
        }
        u32 tick = 0u;
        u32 count = 0u;
        WorldEntityState scratch[kMaxSnapshotEntities]{};
        if (!World::parseState(reader.payload(), header.payloadSize, tick, scratch,
                               kMaxSnapshotEntities, count)) {
            break;
        }
        queueUnreliable(reader.payload(), header.payloadSize);
        ++stats_.snapshotsReceived;
        handled = true;
        break;
    }
    case PacketType::Reliable: {
        if (state_ != ConnectionState::Connected || header.payloadSize <= 4u) {
            break;
        }
        const u32 seq = reader.readU32();
        const u32 dataSize = reader.remaining();
        if (reader.failed() || seq == 0u || dataSize == 0u ||
            dataSize > kMaxReliablePayload) {
            break;
        }
        u8 payload[kMaxReliablePayload];
        if (!reader.readBytes(payload, dataSize) || !reader.atEnd()) {
            break;
        }
        handleReliable(seq, payload, dataSize);
        handled = true;
        break;
    }
    case PacketType::ReliableAck: {
        if (state_ != ConnectionState::Connected || header.payloadSize != 4u) {
            break;
        }
        const u32 ack = reader.readU32();
        if (reader.failed() || !reader.atEnd() || ack == 0u || ack > nextSendSeq_) {
            break;
        }
        handleReliableAck(ack);
        handled = true;
        break;
    }
    default:
        break;
    }
    if (!handled) {
        ++stats_.packetsRejected;
        return false;
    }
    lastReceiveTime_ = now_;
    ++stats_.packetsReceived;
    return true;
}

bool Connection::sendReliable(const u8 *data, u32 size) noexcept
{
    if (state_ != ConnectionState::Connected || data == nullptr || size == 0u ||
        size > kMaxReliablePayload) {
        return false;
    }
    u32 slot = kMaxReliableInFlight;
    for (u32 i = 0; i < kMaxReliableInFlight; ++i) {
        if (!sent_[i].used) {
            slot = i;
            break;
        }
    }
    if (slot == kMaxReliableInFlight) {
        return false;
    }
    const u32 seq = nextSendSeq_;
    const u32 packetSeq = nextPacketSeq_++;
    u8 payload[4u + kMaxReliablePayload];
    putU32(payload, seq);
    std::memcpy(payload + 4u, data, size);
    if (!sendPacketWithSeq(PacketType::Reliable, packetSeq, payload, 4u + size)) {
        return false;
    }
    ++nextSendSeq_;
    SentReliable &entry = sent_[slot];
    entry = SentReliable{};
    entry.used = true;
    entry.seq = seq;
    entry.packetSeq = packetSeq;
    entry.size = size;
    entry.lastSend = now_;
    std::memcpy(entry.data, data, size);
    ++stats_.reliableSent;
    return true;
}

void Connection::deliverOrdered(const u8 *data, u32 size) noexcept
{
    if (size > kMaxReliablePayload) {
        return;
    }
    if (deliveredCount_ >= kMaxDeliveredMessages) {
        deliveredHead_ = (deliveredHead_ + 1u) % kMaxDeliveredMessages;
        --deliveredCount_;
    }
    const u32 tail = (deliveredHead_ + deliveredCount_) % kMaxDeliveredMessages;
    delivered_[tail].size = size;
    std::memcpy(delivered_[tail].data, data, size);
    ++deliveredCount_;
    ++stats_.reliableDelivered;
}

void Connection::handleReliable(u32 seq, const u8 *data, u32 size) noexcept
{
    if (seq == nextRecvSeq_) {
        deliverOrdered(data, size);
        ++nextRecvSeq_;
        for (;;) {
            const u32 index = nextRecvSeq_ % kMaxReliableInFlight;
            RecvSlot &slot = recvBuffer_[index];
            if (!slot.used || slot.seq != nextRecvSeq_) {
                break;
            }
            deliverOrdered(slot.data, slot.size);
            slot = RecvSlot{};
            ++nextRecvSeq_;
        }
    } else if (seq > nextRecvSeq_ && seq < nextRecvSeq_ + kMaxReliableInFlight) {
        const u32 index = seq % kMaxReliableInFlight;
        RecvSlot &slot = recvBuffer_[index];
        if (slot.used && slot.seq == seq) {
            ++stats_.duplicateReliable;
        } else if (!slot.used) {
            slot = RecvSlot{};
            slot.used = true;
            slot.seq = seq;
            slot.size = size;
            std::memcpy(slot.data, data, size);
            ++stats_.outOfOrderBuffered;
        } else {
            ++stats_.duplicateReliable;
        }
    } else {
        // Already delivered (duplicate) or outside the bounded window.
        ++stats_.duplicateReliable;
    }
    (void)sendReliableAck();
}

void Connection::handleReliableAck(u32 ack) noexcept
{
    for (u32 i = 0; i < kMaxReliableInFlight; ++i) {
        SentReliable &entry = sent_[i];
        if (entry.used && entry.seq < ack) {
            entry.used = false;
        }
    }
}

bool Connection::pollReliable(u8 *out, u32 capacity, u32 &outSize) noexcept
{
    outSize = 0u;
    if (deliveredCount_ == 0u) {
        return false;
    }
    const DeliveredMessage &front = delivered_[deliveredHead_];
    outSize = front.size;
    if (out == nullptr || capacity < front.size) {
        return false;
    }
    std::memcpy(out, front.data, front.size);
    delivered_[deliveredHead_] = DeliveredMessage{};
    deliveredHead_ = (deliveredHead_ + 1u) % kMaxDeliveredMessages;
    --deliveredCount_;
    return true;
}

bool Connection::sendUnreliable(const u8 *data, u32 size) noexcept
{
    if (state_ != ConnectionState::Connected || data == nullptr || size == 0u ||
        size > kMaxPacketPayload) {
        return false;
    }
    const u32 seq = nextPacketSeq_++;
    return sendPacketWithSeq(PacketType::Snapshot, seq, data, size);
}

bool Connection::sendSnapshot(const World &world, u32 tick) noexcept
{
    u8 payload[kMaxPacketPayload];
    const u32 size = world.serializeState(payload, sizeof(payload), tick);
    if (size == 0u) {
        return false;
    }
    if (!sendUnreliable(payload, size)) {
        return false;
    }
    ++stats_.snapshotsSent;
    return true;
}

void Connection::queueUnreliable(const u8 *data, u32 size) noexcept
{
    if (size == 0u || size > kMaxPacketPayload) {
        return;
    }
    if (unreliableCount_ >= kMaxUnreliableQueue) {
        unreliableHead_ = (unreliableHead_ + 1u) % kMaxUnreliableQueue;
        --unreliableCount_;
    }
    const u32 tail = (unreliableHead_ + unreliableCount_) % kMaxUnreliableQueue;
    unreliable_[tail].size = size;
    std::memcpy(unreliable_[tail].data, data, size);
    ++unreliableCount_;
}

bool Connection::pollUnreliable(u8 *out, u32 capacity, u32 &outSize) noexcept
{
    outSize = 0u;
    if (unreliableCount_ == 0u) {
        return false;
    }
    const UnreliableMessage &front = unreliable_[unreliableHead_];
    outSize = front.size;
    if (out == nullptr || capacity < front.size) {
        return false;
    }
    std::memcpy(out, front.data, front.size);
    unreliable_[unreliableHead_] = UnreliableMessage{};
    unreliableHead_ = (unreliableHead_ + 1u) % kMaxUnreliableQueue;
    --unreliableCount_;
    return true;
}

u32 Connection::unackedCount() const noexcept
{
    u32 count = 0u;
    for (u32 i = 0; i < kMaxReliableInFlight; ++i) {
        if (sent_[i].used) {
            ++count;
        }
    }
    return count;
}

} // namespace apex::net
