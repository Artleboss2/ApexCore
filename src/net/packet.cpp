#include "net/packet.h"

#include <cstring>

namespace apex::net {

namespace {

constexpr u32 kFnvOffset = 2166136261u;
constexpr u32 kFnvPrime = 16777619u;

inline u32 hashByte(u32 hash, u8 byte) noexcept
{
    return (hash ^ static_cast<u32>(byte)) * kFnvPrime;
}

void putU16(u8 *out, u16 value) noexcept
{
    out[0] = static_cast<u8>(value & 0xFFu);
    out[1] = static_cast<u8>((value >> 8) & 0xFFu);
}

void putU32(u8 *out, u32 value) noexcept
{
    out[0] = static_cast<u8>(value & 0xFFu);
    out[1] = static_cast<u8>((value >> 8) & 0xFFu);
    out[2] = static_cast<u8>((value >> 16) & 0xFFu);
    out[3] = static_cast<u8>((value >> 24) & 0xFFu);
}

u16 getU16(const u8 *in) noexcept
{
    return static_cast<u16>(static_cast<u16>(in[0]) | (static_cast<u16>(in[1]) << 8));
}

u32 getU32(const u8 *in) noexcept
{
    return static_cast<u32>(in[0]) | (static_cast<u32>(in[1]) << 8) |
           (static_cast<u32>(in[2]) << 16) | (static_cast<u32>(in[3]) << 24);
}

bool validPacketType(u8 type) noexcept
{
    return type >= kMinPacketType && type <= kMaxPacketType;
}

} // namespace

u32 packetChecksum(const u8 *packet, u32 size) noexcept
{
    if (packet == nullptr || size < kPacketHeaderBytes) {
        return 0u;
    }
    u32 hash = kFnvOffset;
    for (u32 i = 0; i < 24u; ++i) {
        hash = hashByte(hash, packet[i]);
    }
    for (u32 i = 0; i < 4u; ++i) {
        hash = hashByte(hash, 0u);
    }
    for (u32 i = kPacketHeaderBytes; i < size; ++i) {
        hash = hashByte(hash, packet[i]);
    }
    return hash;
}

PacketWriter::PacketWriter(u8 *buffer, u32 capacity, PacketType type) noexcept
    : buffer_(buffer), capacity_(capacity), type_(type)
{
    if (capacity > kMaxPacketSize) {
        capacity_ = kMaxPacketSize;
    }
    if (buffer_ == nullptr || capacity_ < kPacketHeaderBytes ||
        !validPacketType(static_cast<u8>(type))) {
        valid_ = false;
        overflowed_ = true;
        return;
    }
    std::memset(buffer_, 0, capacity_);
    payloadSize_ = 0u;
    valid_ = true;
    overflowed_ = false;
}

bool PacketWriter::writeBytes(const u8 *data, u32 size) noexcept
{
    if (!valid_ || data == nullptr || size == 0u) {
        overflowed_ = true;
        valid_ = false;
        return false;
    }
    const u32 payloadLimit = capacity_ - kPacketHeaderBytes;
    if (payloadSize_ > payloadLimit || size > payloadLimit - payloadSize_) {
        overflowed_ = true;
        valid_ = false;
        return false;
    }
    std::memcpy(buffer_ + kPacketHeaderBytes + payloadSize_, data, size);
    payloadSize_ += size;
    return true;
}

bool PacketWriter::writeU8(u8 value) noexcept
{
    return writeBytes(&value, 1u);
}

bool PacketWriter::writeU16(u16 value) noexcept
{
    u8 bytes[2]{};
    putU16(bytes, value);
    return writeBytes(bytes, 2u);
}

bool PacketWriter::writeU32(u32 value) noexcept
{
    u8 bytes[4]{};
    putU32(bytes, value);
    return writeBytes(bytes, 4u);
}

bool PacketWriter::writeF32(f32 value) noexcept
{
    u32 bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    return writeU32(bits);
}

u32 PacketWriter::finish() noexcept
{
    if (!valid_ || buffer_ == nullptr) {
        return 0u;
    }
    const u32 total = kPacketHeaderBytes + payloadSize_;
    if (total > kMaxPacketSize) {
        overflowed_ = true;
        valid_ = false;
        return 0u;
    }
    putU32(buffer_ + 0, kPacketMagic);
    putU16(buffer_ + 4, kProtocolVersion);
    buffer_[6] = static_cast<u8>(type_);
    buffer_[7] = 0u;
    putU32(buffer_ + 8, sequence_);
    putU32(buffer_ + 12, ack_);
    putU32(buffer_ + 16, ackBits_);
    putU32(buffer_ + 20, payloadSize_);
    putU32(buffer_ + 24, 0u);
    const u32 checksum = packetChecksum(buffer_, total);
    putU32(buffer_ + 24, checksum);
    return total;
}

PacketReader::PacketReader(const u8 *data, u32 size) noexcept
{
    valid_ = false;
    failed_ = false;
    if (data == nullptr || size < kPacketHeaderBytes || size > kMaxPacketSize) {
        return;
    }
    if (getU32(data + 0) != kPacketMagic || getU16(data + 4) != kProtocolVersion) {
        return;
    }
    const u8 type = data[6];
    if (!validPacketType(type) || data[7] != 0u) {
        return;
    }
    const u32 payloadSize = getU32(data + 20);
    if (payloadSize > kMaxPacketPayload || kPacketHeaderBytes + payloadSize != size) {
        return;
    }
    const u32 stored = getU32(data + 24);
    if (stored != packetChecksum(data, size)) {
        return;
    }
    header_.version = kProtocolVersion;
    header_.type = static_cast<PacketType>(type);
    header_.flags = 0u;
    header_.sequence = getU32(data + 8);
    header_.ack = getU32(data + 12);
    header_.ackBits = getU32(data + 16);
    header_.payloadSize = payloadSize;
    header_.checksum = stored;
    payload_ = data + kPacketHeaderBytes;
    offset_ = 0u;
    valid_ = true;
}

bool PacketReader::readBytes(u8 *out, u32 size) noexcept
{
    if (!valid_ || failed_ || (out == nullptr && size > 0u)) {
        failed_ = true;
        return false;
    }
    if (size > remaining()) {
        failed_ = true;
        return false;
    }
    if (size > 0u) {
        std::memcpy(out, payload_ + offset_, size);
        offset_ += size;
    }
    return true;
}

u8 PacketReader::readU8() noexcept
{
    if (!valid_ || failed_ || remaining() < 1u) {
        failed_ = true;
        return 0u;
    }
    return payload_[offset_++];
}

u16 PacketReader::readU16() noexcept
{
    if (!valid_ || failed_ || remaining() < 2u) {
        failed_ = true;
        return 0u;
    }
    const u16 value = getU16(payload_ + offset_);
    offset_ += 2u;
    return value;
}

u32 PacketReader::readU32() noexcept
{
    if (!valid_ || failed_ || remaining() < 4u) {
        failed_ = true;
        return 0u;
    }
    const u32 value = getU32(payload_ + offset_);
    offset_ += 4u;
    return value;
}

f32 PacketReader::readF32() noexcept
{
    const u32 bits = readU32();
    f32 value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

PacketWriter makePacketWriter(u8 *buffer, u32 capacity, PacketType type) noexcept
{
    return PacketWriter(buffer, capacity, type);
}

} // namespace apex::net
