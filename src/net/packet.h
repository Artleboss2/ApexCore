#pragma once

#include "core/world.h"
#include "net/transport.h"

namespace apex::net {

inline constexpr u32 kPacketMagic = 0x4E585041u; // bytes A P X N
inline constexpr u16 kProtocolVersion = 1u;
inline constexpr u32 kPacketHeaderBytes = 28u;
inline constexpr u32 kMaxPacketPayload = kMaxPacketSize - kPacketHeaderBytes;
inline constexpr u32 kMaxSnapshotEntities = 28u;
static_assert(kWorldStateHeaderBytes + kMaxSnapshotEntities * kWorldStateEntityBytes <=
                  kMaxPacketPayload,
              "snapshot state must fit in one packet");

enum class PacketType : u8 {
    ConnectRequest = 1,
    ConnectAccept = 2,
    Heartbeat = 3,
    Snapshot = 4,
    Reliable = 5,
    ReliableAck = 6,
};

inline constexpr u8 kMinPacketType = static_cast<u8>(PacketType::ConnectRequest);
inline constexpr u8 kMaxPacketType = static_cast<u8>(PacketType::ReliableAck);

struct PacketHeader {
    u16 version = 0u;
    PacketType type = PacketType::Heartbeat;
    u8 flags = 0u;
    u32 sequence = 0u;
    u32 ack = 0u;
    u32 ackBits = 0u;
    u32 payloadSize = 0u;
    u32 checksum = 0u;
};

u32 packetChecksum(const u8 *packet, u32 size) noexcept;

// Bounded writer: capacity is clamped to kMaxPacketSize and every write checks
// the remaining payload space. finish() returns 0 on overflow/invalid state.
class PacketWriter {
public:
    PacketWriter(u8 *buffer, u32 capacity, PacketType type) noexcept;

    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] bool overflowed() const noexcept { return overflowed_; }
    void setSequence(u32 sequence) noexcept { sequence_ = sequence; }
    void setAck(u32 ack) noexcept { ack_ = ack; }
    void setAckBits(u32 ackBits) noexcept { ackBits_ = ackBits; }
    [[nodiscard]] u32 payloadSize() const noexcept { return payloadSize_; }

    bool writeU8(u8 value) noexcept;
    bool writeU16(u16 value) noexcept;
    bool writeU32(u32 value) noexcept;
    bool writeF32(f32 value) noexcept;
    bool writeBytes(const u8 *data, u32 size) noexcept;
    [[nodiscard]] u32 finish() noexcept;

private:
    u8 *buffer_ = nullptr;
    u32 capacity_ = 0u;
    PacketType type_ = PacketType::Heartbeat;
    u32 sequence_ = 0u;
    u32 ack_ = 0u;
    u32 ackBits_ = 0u;
    u32 payloadSize_ = 0u;
    bool valid_ = false;
    bool overflowed_ = false;
};

// Strict reader: validates magic, version, flags, type, exact size and FNV-1a
// checksum before any payload read. All reads are bounds checked.
class PacketReader {
public:
    PacketReader(const u8 *data, u32 size) noexcept;

    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] const PacketHeader &header() const noexcept { return header_; }
    [[nodiscard]] const u8 *payload() const noexcept { return payload_; }
    [[nodiscard]] u32 payloadSize() const noexcept { return header_.payloadSize; }
    [[nodiscard]] u32 remaining() const noexcept { return header_.payloadSize - offset_; }
    [[nodiscard]] bool atEnd() const noexcept { return offset_ == header_.payloadSize; }
    [[nodiscard]] bool failed() const noexcept { return failed_; }

    u8 readU8() noexcept;
    u16 readU16() noexcept;
    u32 readU32() noexcept;
    f32 readF32() noexcept;
    bool readBytes(u8 *out, u32 size) noexcept;

private:
    const u8 *payload_ = nullptr;
    PacketHeader header_{};
    u32 offset_ = 0u;
    bool valid_ = false;
    bool failed_ = false;
};

[[nodiscard]] PacketWriter makePacketWriter(u8 *buffer, u32 capacity,
                                            PacketType type) noexcept;

} // namespace apex::net
