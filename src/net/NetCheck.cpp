#include "core/arena.h"
#include "core/math.h"
#include "core/world.h"
#include "net/connection.h"
#include "net/packet.h"
#include "net/server.h"
#include "net/snapshot.h"
#include "net/transport.h"

#include <cmath>
#include <cstdio>
#include <cstring>

using namespace apex;
using namespace apex::net;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char *name)
{
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL: %s\n", name);
    }
}

bool approx(f32 a, f32 b, f32 epsilon = 1e-4f)
{
    return std::fabs(a - b) <= epsilon;
}

bool sameVec(Vec3 a, Vec3 b, f32 epsilon = 1e-4f)
{
    return approx(a.x, b.x, epsilon) && approx(a.y, b.y, epsilon) &&
           approx(a.z, b.z, epsilon);
}

void putU32(u8 *out, u32 value)
{
    out[0] = static_cast<u8>(value & 0xFFu);
    out[1] = static_cast<u8>((value >> 8) & 0xFFu);
    out[2] = static_cast<u8>((value >> 16) & 0xFFu);
    out[3] = static_cast<u8>((value >> 24) & 0xFFu);
}

NetConfig testConfig()
{
    NetConfig cfg;
    cfg.heartbeatInterval = 10.0f;
    cfg.timeout = 5.0f;
    cfg.connectRetryInterval = 0.02f;
    cfg.reliableRetransmitInterval = 0.05f;
    return cfg;
}

bool handshakeMemory(MemoryTransport &clientTransport, MemoryTransport &serverTransport,
                     Connection &client, Connection &server, const NetConfig &cfg)
{
    client.configure(&clientTransport, serverTransport.localAddress(), ConnectionRole::Client,
                     cfg, 0x1234u);
    server.configure(&serverTransport, clientTransport.localAddress(), ConnectionRole::Server,
                     cfg);
    for (u32 i = 0; i < 50u; ++i) {
        client.update(0.01f);
        server.pollTransport();
        server.update(0.01f);
        client.pollTransport();
        if (client.isConnected() && server.isConnected()) {
            return true;
        }
    }
    return client.isConnected() && server.isConnected();
}

void testPackets()
{
    u8 buffer[kMaxPacketSize + 64]{};
    u8 bigBuffer[kMaxPacketSize + 128]{};
    {
        PacketWriter writer(buffer, sizeof(buffer), PacketType::Reliable);
        check(writer.valid(), "packet: writer valid");
        writer.setSequence(7u);
        writer.setAck(3u);
        writer.setAckBits(0xA5A5u);
        check(writer.writeU8(0x42u), "packet: write u8");
        check(writer.writeU16(0xBEEFu), "packet: write u16");
        check(writer.writeU32(0x12345678u), "packet: write u32");
        check(writer.writeF32(1.5f), "packet: write f32");
        const u8 tail[3] = {1u, 2u, 3u};
        check(writer.writeBytes(tail, 3u), "packet: write bytes");
        const u32 size = writer.finish();
        check(size == kPacketHeaderBytes + 1u + 2u + 4u + 4u + 3u, "packet: finish size");
        check(size <= kMaxPacketSize, "packet: bounded size");
        PacketReader reader(buffer, size);
        check(reader.valid(), "packet: reader valid");
        check(reader.header().type == PacketType::Reliable, "packet: type roundtrip");
        check(reader.header().sequence == 7u, "packet: sequence roundtrip");
        check(reader.header().ack == 3u, "packet: ack roundtrip");
        check(reader.header().ackBits == 0xA5A5u, "packet: ackBits roundtrip");
        check(reader.header().version == kProtocolVersion, "packet: version roundtrip");
        check(reader.header().flags == 0u, "packet: flags roundtrip");
        check(reader.readU8() == 0x42u, "packet: read u8");
        check(reader.readU16() == 0xBEEFu, "packet: read u16");
        check(reader.readU32() == 0x12345678u, "packet: read u32");
        check(approx(reader.readF32(), 1.5f), "packet: read f32");
        u8 tailOut[3]{};
        check(reader.readBytes(tailOut, 3u), "packet: read bytes");
        check(tailOut[0] == 1u && tailOut[1] == 2u && tailOut[2] == 3u, "packet: bytes value");
        check(reader.atEnd(), "packet: reader at end");
        check(reader.readU8() == 0u && reader.failed(), "packet: over-read reports failure");
    }
    {
        PacketWriter writer(buffer, kPacketHeaderBytes, PacketType::Heartbeat);
        check(!writer.writeU8(1u) && writer.overflowed(), "packet: write into header-only capacity");
        check(writer.finish() == 0u, "packet: finish fails after overflow");
    }
    {
        PacketWriter writer(bigBuffer, sizeof(bigBuffer), PacketType::Snapshot);
        static u8 payload[kMaxPacketPayload];
        check(writer.writeBytes(payload, kMaxPacketPayload), "packet: max payload accepted");
        check(writer.finish() == kMaxPacketSize, "packet: writer clamps capacity to max");
        PacketWriter small(bigBuffer, sizeof(bigBuffer), PacketType::Snapshot);
        static u8 tooMuch[kMaxPacketPayload + 1u];
        check(!small.writeBytes(tooMuch, sizeof(tooMuch)), "packet: over max payload rejected");
        check(small.finish() == 0u, "packet: over max finish rejected");
    }
    {
        PacketWriter writer(buffer, sizeof(buffer), PacketType::Snapshot);
        writer.setSequence(11u);
        const u8 data[4] = {9u, 8u, 7u, 6u};
        check(writer.writeBytes(data, 4u), "packet: corrupt fixture write");
        const u32 size = writer.finish();
        check(size == kPacketHeaderBytes + 4u, "packet: corrupt fixture size");
        for (u32 i = 0; i < 7u; ++i) {
            u8 copy[kMaxPacketSize];
            std::memcpy(copy, buffer, size);
            const u32 positions[7] = {0u, 4u, 6u, 7u, 8u, 20u, 24u};
            copy[positions[i]] ^= 0x01u;
            PacketReader reader(copy, size);
            check(!reader.valid(), "packet: corruption rejected");
        }
        PacketReader truncated(buffer, size - 1u);
        check(!truncated.valid(), "packet: truncated packet rejected");
        u8 extended[kMaxPacketSize + 1u]{};
        std::memcpy(extended, buffer, size);
        extended[size] = 0u;
        PacketReader tooBig(extended, size + 1u);
        check(!tooBig.valid(), "packet: trailing byte rejected");
        PacketReader empty(nullptr, 0u);
        check(!empty.valid(), "packet: null rejected");
        PacketWriter badType(buffer, sizeof(buffer), static_cast<PacketType>(99u));
        check(!badType.valid() && badType.finish() == 0u, "packet: invalid type writer");
        u8 nullBuffer[4]{};
        PacketWriter tiny(nullBuffer, sizeof(nullBuffer), PacketType::Heartbeat);
        check(!tiny.valid() && tiny.finish() == 0u, "packet: capacity under header rejected");
    }
}

void testWorldSerialization()
{
    memory::ArenaAllocator arena(8u * 1024u * 1024u);
    World world;
    check(world.init(arena, 64u), "world: init");
    Entity a = world.createEntity();
    Entity b = world.createEntity();
    Entity c = world.createEntity();
    check(a.valid() && b.valid() && c.valid(), "world: entities created");
    world.setLocalPosition(a, Vec3(1.0f, 2.0f, 3.0f));
    world.setLocalRotation(a, quatFromEulerYXZ(Vec3(0.1f, 0.2f, 0.3f)));
    world.setSimpleAnimation(a, 2u, 0.75f);
    world.setLocalPosition(c, Vec3(-4.0f, 5.0f, 6.0f));
    world.setSimpleAnimation(c, 1u, 1.5f);
    world.destroyEntity(b);
    check(world.aliveCount() == 2u, "world: sparse alive count");

    u8 buffer[kMaxPacketSize]{};
    const u32 size = world.serializeState(buffer, sizeof(buffer), 42u);
    check(size == kWorldStateHeaderBytes + 2u * kWorldStateEntityBytes,
          "world: serialize sparse entities");
    check(size <= kMaxPacketPayload, "world: state fits snapshot payload");
    check(world.serializeState(buffer, 8u, 42u) == 0u, "world: serialize capacity too small");
    check(world.serializeState(nullptr, sizeof(buffer), 42u) == 0u,
          "world: serialize null rejected");
    {
        // A world larger than one packet keeps the lowest slots that fit.
        memory::ArenaAllocator bigArena(8u * 1024u * 1024u);
        World big;
        check(big.init(bigArena, 64u), "snapshot cap: big world init");
        for (u32 i = 0; i < 40u; ++i) {
            const Entity e = big.createEntity();
            big.setLocalPosition(e, Vec3(static_cast<f32>(i), 0.0f, 0.0f));
        }
        u8 small[kWorldStateHeaderBytes + 5u * kWorldStateEntityBytes]{};
        const u32 smallSize = big.serializeState(small, sizeof(small), 9u);
        check(smallSize == sizeof(small) && smallSize <= kMaxPacketPayload,
              "snapshot cap: oversized world keeps the slots that fit");
        u32 smallTick = 0u;
        WorldEntityState kept[5]{};
        u32 keptCount = 0u;
        check(World::parseState(small, smallSize, smallTick, kept, 5u, keptCount) &&
                  keptCount == 5u && kept[0].position.x == 0.0f &&
                  kept[4].position.x == 4.0f,
              "snapshot cap: surviving slots are the first five");
    }

    u32 tick = 0u;
    WorldEntityState parsed[2]{};
    u32 count = 0u;
    check(World::parseState(buffer, size, tick, parsed, 2u, count), "world: parse state");
    check(tick == 42u && count == 2u, "world: parse tick and count");
    check(parsed[0].slot == a.index && parsed[0].generation == a.generation,
          "world: parse slot/generation");
    check(parsed[1].slot == c.index && parsed[1].generation == c.generation,
          "world: parse sparse slot order");
    check(parsed[0].position.x == 1.0f && parsed[0].position.y == 2.0f &&
              parsed[0].position.z == 3.0f,
          "world: parse position");
    check(parsed[0].animationClip == 2u && approx(parsed[0].animationTime, 0.75f),
          "world: parse simple animation");
    check(!World::parseState(buffer, size, tick, parsed, 1u, count),
          "world: parse maxEntities bound");
    check(!World::parseState(buffer, size - 1u, tick, parsed, 2u, count),
          "world: parse truncated rejected");

    World restored;
    check(restored.init(arena, 64u), "world: restored init");
    u32 restoredTick = 0u;
    check(restored.deserializeState(buffer, size, &restoredTick), "world: deserialize");
    check(restoredTick == 42u, "world: deserialize tick");
    check(restored.aliveCount() == 2u, "world: deserialize alive count");
    Entity ra = restored.entityAt(a.index);
    Entity rc = restored.entityAt(c.index);
    check(ra.valid() && ra.generation == a.generation, "world: deserialize generation a");
    check(rc.valid() && rc.generation == c.generation, "world: deserialize generation c");
    check(sameVec(restored.localPosition(ra), Vec3(1.0f, 2.0f, 3.0f)),
          "world: deserialize position");
    check(approx(restored.localRotation(ra).y, 0.2f), "world: deserialize rotation");
    check(restored.simpleAnimationClip(ra) == 2u &&
              approx(restored.simpleAnimationTime(ra), 0.75f),
          "world: deserialize simple animation");
    check(sameVec(restored.localPosition(rc), Vec3(-4.0f, 5.0f, 6.0f)),
          "world: deserialize sparse position");
    check(!restored.isAlive(b.index), "world: deserialize keeps destroyed slot empty");

    // Invalid states must be rejected without modifying the world.
    u8 bad[kMaxPacketSize];
    std::memcpy(bad, buffer, size);
    bad[0] ^= 0xFFu;
    check(!restored.deserializeState(bad, size), "world: bad magic rejected");
    std::memcpy(bad, buffer, size);
    bad[4] = 2u;
    check(!restored.deserializeState(bad, size), "world: bad version rejected");
    std::memcpy(bad, buffer, size);
    putU32(bad + kWorldStateHeaderBytes + 8u, 0x7FC00000u); // NaN x
    tick = 0u;
    check(!World::parseState(bad, size, tick, parsed, 2u, count),
          "world: NaN position rejected");
    check(!restored.deserializeState(bad, size), "world: NaN deserialize rejected");
    check(restored.aliveCount() == 2u, "world: failed deserialize leaves world intact");
    std::memcpy(bad, buffer, size);
    putU32(bad + kWorldStateHeaderBytes + 0u, 5u);
    putU32(bad + kWorldStateHeaderBytes + kWorldStateEntityBytes + 0u, 5u);
    check(!restored.deserializeState(bad, size), "world: duplicate slot rejected");
    std::memcpy(bad, buffer, size);
    putU32(bad + 12u, World::kMaxEntities + 1u);
    check(!restored.deserializeState(bad, size), "world: huge count rejected");

    const WorldEntityState single = parsed[0];
    check(restored.applyState(&single, 1u), "world: applyState single");
    check(restored.aliveCount() == 1u && !restored.isAlive(c.index),
          "world: applyState replaces world");
    WorldEntityState invalidEntity = single;
    invalidEntity.generation = 0u;
    check(!restored.applyState(&invalidEntity, 1u), "world: applyState zero generation");
    check(!restored.applyState(nullptr, 1u), "world: applyState null rejected");
    invalidEntity = single;
    invalidEntity.slot = 64u;
    check(!restored.applyState(&invalidEntity, 1u), "world: applyState slot bound");
    check(restored.aliveCount() == 1u, "world: failed applyState leaves world intact");
    check(world.simpleAnimationClip(Entity::invalid()) == 0u &&
              world.simpleAnimationTime(Entity::invalid()) == 0.0f,
          "world: invalid entity animation getters safe");
    world.setSimpleAnimation(Entity::invalid(), 3u, 2.0f);
    world.setSimpleAnimation(a, 4u, -1.0f);
    check(world.simpleAnimationClip(a) == 4u && world.simpleAnimationTime(a) == 0.0f,
          "world: negative animation time clamped");
}

void testTransportMemory()
{
    NetAddress local{};
    check(resolveLocalAddress("localhost", local) && local.address == 0x7F000001u,
          "transport: resolve localhost");
    check(resolveLocalAddress("127.0.0.1", local) && local.address == 0x7F000001u,
          "transport: resolve numeric local");
    check(!resolveLocalAddress("example.invalid", local), "transport: host names rejected");
    check(!resolveLocalAddress(nullptr, local), "transport: null host rejected");

    MemoryBus bus;
    MemoryTransport a(&bus);
    MemoryTransport b(&bus);
    check(a.bind(NetAddress{0x7F000001u, 0u}), "transport: memory bind a");
    check(b.bind(NetAddress{0x7F000001u, 0u}), "transport: memory bind b");
    check(a.localAddress().port != 0u && b.localAddress().port != 0u &&
              a.localAddress().port != b.localAddress().port,
          "transport: memory ephemeral distinct ports");
    check(bus.contains(a.localAddress()) && bus.contains(b.localAddress()),
          "transport: memory registered endpoints");
    const u8 message[5] = {1u, 2u, 3u, 4u, 5u};
    check(a.send(b.localAddress(), message, sizeof(message)), "transport: memory send");
    u8 out[64]{};
    NetAddress from{};
    check(a.receive(from, out, sizeof(out)) == 0u, "transport: memory receive nonblocking empty");
    const u32 got = b.receive(from, out, sizeof(out));
    check(got == sizeof(message), "transport: memory receive size");
    check(from == a.localAddress(), "transport: memory receive from address");
    check(std::memcmp(out, message, sizeof(message)) == 0, "transport: memory payload");
    check(!a.send(NetAddress{0x7F000001u, 1u}, message, sizeof(message)),
          "transport: memory send unknown endpoint fails");

    // Loss simulation.
    bus.setDropEvery(1u);
    check(a.send(b.localAddress(), message, sizeof(message)), "transport: memory dropped send reports ok");
    check(b.receive(from, out, sizeof(out)) == 0u, "transport: memory loss drops packet");
    bus.setDropEvery(0u);
    check(a.send(b.localAddress(), message, sizeof(message)), "transport: memory send after loss");
    check(b.receive(from, out, sizeof(out)) == sizeof(message), "transport: memory delivery after loss");
    bus.clearQueue();

    // Reorder simulation.
    const u8 first[4] = {10u, 11u, 12u, 13u};
    const u8 second[4] = {20u, 21u, 22u, 23u};
    check(a.send(b.localAddress(), first, sizeof(first)), "transport: memory send first");
    check(a.send(b.localAddress(), second, sizeof(second)), "transport: memory send second");
    bus.setSwapQueued(true);
    check(b.receive(from, out, sizeof(out)) == sizeof(second) && out[0] == 20u,
          "transport: memory reorder delivers second first");
    check(b.receive(from, out, sizeof(out)) == sizeof(first) && out[0] == 10u,
          "transport: memory reorder delivers first second");
    bus.clearQueue();

    // Duplicate simulation.
    bus.setDuplicateEvery(1u);
    check(a.send(b.localAddress(), message, sizeof(message)), "transport: memory duplicate send");
    bus.setDuplicateEvery(0u);
    check(b.receive(from, out, sizeof(out)) == sizeof(message), "transport: memory duplicate first");
    check(b.receive(from, out, sizeof(out)) == sizeof(message), "transport: memory duplicate copy");
    check(b.receive(from, out, sizeof(out)) == 0u, "transport: memory duplicate exhausted");
    bus.clearQueue();

    // Capacity bound on receive.
    const u8 ten[10]{};
    check(a.send(b.localAddress(), ten, sizeof(ten)), "transport: memory send ten");
    check(b.receive(from, out, 3u) == 0u, "transport: memory receive drops too-small buffer");
    check(b.receive(from, out, sizeof(out)) == 0u, "transport: memory dropped packet consumed");
    b.close();
    check(!b.isOpen(), "transport: memory closed");
    check(!a.send(b.localAddress(), message, sizeof(message)),
          "transport: memory send to closed fails");
}

void testConnectionHandshake()
{
    NetConfig cfg = testConfig();
    MemoryBus bus;
    MemoryTransport ct(&bus);
    MemoryTransport st(&bus);
    check(ct.bind(NetAddress{0x7F000001u, 0u}) && st.bind(NetAddress{0x7F000001u, 0u}),
          "conn: memory bind");
    Connection client;
    Connection server;
    check(handshakeMemory(ct, st, client, server, cfg), "conn: handshake completes");
    check(client.isConnected() && server.isConnected(), "conn: both connected");
    check(client.stats().packetsSent >= 1u && client.stats().packetsReceived >= 1u &&
              server.stats().packetsReceived >= 1u,
          "conn: handshake traffic stats");

    // Wrong nonce accept is rejected without dropping the handshake state.
    Connection client2;
    MemoryTransport ct2(&bus);
    MemoryTransport st2(&bus);
    check(ct2.bind(NetAddress{0x7F000001u, 0u}) && st2.bind(NetAddress{0x7F000001u, 0u}),
          "conn: second pair bind");
    client2.configure(&ct2, st2.localAddress(), ConnectionRole::Client, cfg, 0x1111u);
    u8 badAccept[kMaxPacketSize]{};
    PacketWriter writer(badAccept, sizeof(badAccept), PacketType::ConnectAccept);
    u8 noncePayload[4]{};
    putU32(noncePayload, 0x2222u);
    (void)writer.writeBytes(noncePayload, sizeof(noncePayload));
    const u32 badSize = writer.finish();
    check(badSize > 0u, "conn: bad accept fixture");
    check(!client2.handlePacket(badAccept, badSize), "conn: wrong nonce accept rejected");
    check(client2.isConnecting() && client2.stats().packetsRejected == 1u,
          "conn: wrong nonce leaves client connecting");

    // Heartbeat keeps both peers alive past the timeout window.
    NetConfig hbCfg = cfg;
    hbCfg.heartbeatInterval = 0.05f;
    hbCfg.timeout = 0.30f;
    MemoryTransport ct3(&bus);
    MemoryTransport st3(&bus);
    check(ct3.bind(NetAddress{0x7F000001u, 0u}) && st3.bind(NetAddress{0x7F000001u, 0u}),
          "conn: heartbeat pair bind");
    Connection hbClient;
    Connection hbServer;
    check(handshakeMemory(ct3, st3, hbClient, hbServer, hbCfg), "conn: heartbeat handshake");
    for (u32 i = 0; i < 40u; ++i) {
        hbClient.update(0.02f);
        hbServer.pollTransport();
        hbServer.update(0.02f);
        hbClient.pollTransport();
    }
    check(hbClient.isConnected() && hbServer.isConnected(),
          "conn: heartbeat keeps connection alive past timeout");
    check(hbClient.stats().packetsSent > 2u, "conn: heartbeat sent packets");
    // Stop feeding the client: its timeout must fire.
    hbClient.update(hbCfg.timeout + 0.05f);
    check(hbClient.isTimedOut(), "conn: timeout marks peer timed out");
    check(!hbClient.sendReliable(noncePayload, sizeof(noncePayload)),
          "conn: timed out peer refuses traffic");
}

void testConnectionReliable()
{
    NetConfig cfg = testConfig();
    {
        MemoryBus bus;
        MemoryTransport ct(&bus);
        MemoryTransport st(&bus);
        check(ct.bind(NetAddress{0x7F000001u, 0u}) && st.bind(NetAddress{0x7F000001u, 0u}),
              "reliable: loss pair bind");
        Connection client;
        Connection server;
        check(handshakeMemory(ct, st, client, server, cfg), "reliable: handshake loss pair");
        const u8 msg[5] = {'h', 'e', 'l', 'l', 'o'};
        check(client.sendReliable(msg, sizeof(msg)), "reliable: send queued");
        check(client.unackedCount() == 1u, "reliable: unacked queued");
        u8 discarded[kMaxPacketSize];
        NetAddress tmp{};
        check(st.receive(tmp, discarded, sizeof(discarded)) > 0u, "reliable: simulated first loss");
        check(server.pollTransport() == 0u, "reliable: lost packet not delivered");
        check(server.deliveredCount() == 0u, "reliable: delivery empty after loss");
        client.update(cfg.reliableRetransmitInterval + 0.01f);
        check(client.stats().retransmits >= 1u, "reliable: retransmit counter");
        server.pollTransport();
        check(server.deliveredCount() == 1u, "reliable: retransmit delivered");
        u8 received[kMaxReliablePayload]{};
        u32 receivedSize = 0u;
        check(server.pollReliable(received, sizeof(received), receivedSize) &&
                  receivedSize == sizeof(msg) &&
                  std::memcmp(received, msg, sizeof(msg)) == 0,
              "reliable: payload delivered intact");
        check(!server.pollReliable(received, sizeof(received), receivedSize),
              "reliable: queue drained");
        client.pollTransport();
        check(client.unackedCount() == 0u, "reliable: ack clears in-flight");
    }
    {
        MemoryBus bus;
        MemoryTransport ct(&bus);
        MemoryTransport st(&bus);
        check(ct.bind(NetAddress{0x7F000001u, 0u}) && st.bind(NetAddress{0x7F000001u, 0u}),
              "reliable: order pair bind");
        Connection client;
        Connection server;
        check(handshakeMemory(ct, st, client, server, cfg), "reliable: order handshake");
        const u8 m1[2] = {1u, 1u};
        const u8 m2[2] = {2u, 2u};
        const u8 m3[2] = {3u, 3u};
        check(client.sendReliable(m1, 2u), "reliable: order send 1");
        check(client.sendReliable(m2, 2u), "reliable: order send 2");
        check(client.sendReliable(m3, 2u), "reliable: order send 3");
        bus.setSwapQueued(true);
        server.pollTransport();
        check(server.stats().outOfOrderBuffered >= 1u, "reliable: out-of-order buffered");
        check(server.deliveredCount() == 3u, "reliable: all three delivered");
        u8 received[kMaxReliablePayload]{};
        u32 receivedSize = 0u;
        for (u8 expected = 1u; expected <= 3u; ++expected) {
            check(server.pollReliable(received, sizeof(received), receivedSize) &&
                      receivedSize == 2u && received[0] == expected && received[1] == expected,
                  "reliable: ordered application delivery");
        }
        check(!server.pollReliable(received, sizeof(received), receivedSize),
              "reliable: ordered queue empty");
        client.pollTransport();
        check(client.unackedCount() == 0u, "reliable: order acks clear in-flight");
    }
    {
        MemoryBus bus;
        MemoryTransport ct(&bus);
        MemoryTransport st(&bus);
        check(ct.bind(NetAddress{0x7F000001u, 0u}) && st.bind(NetAddress{0x7F000001u, 0u}),
              "reliable: dup pair bind");
        Connection client;
        Connection server;
        check(handshakeMemory(ct, st, client, server, cfg), "reliable: dup handshake");
        const u8 msg[3] = {7u, 8u, 9u};
        check(client.sendReliable(msg, sizeof(msg)), "reliable: dup send");
        server.pollTransport();
        // Drop the acknowledgement to force a duplicate retransmission.
        u8 discarded[kMaxPacketSize];
        NetAddress tmp{};
        check(ct.receive(tmp, discarded, sizeof(discarded)) > 0u, "reliable: drop ack");
        u8 received[kMaxReliablePayload]{};
        u32 receivedSize = 0u;
        check(server.pollReliable(received, sizeof(received), receivedSize),
              "reliable: original delivered once");
        check(!server.pollReliable(received, sizeof(received), receivedSize),
              "reliable: no duplicate before retransmit");
        client.update(cfg.reliableRetransmitInterval + 0.01f);
        server.pollTransport();
        check(server.stats().duplicateReliable >= 1u, "reliable: duplicate detected");
        check(!server.pollReliable(received, sizeof(received), receivedSize),
              "reliable: duplicate not delivered again");
        client.pollTransport();
        check(client.unackedCount() == 0u, "reliable: duplicate ack clears in-flight");
    }
    {
        MemoryBus bus;
        MemoryTransport ct(&bus);
        MemoryTransport st(&bus);
        check(ct.bind(NetAddress{0x7F000001u, 0u}) && st.bind(NetAddress{0x7F000001u, 0u}),
              "reliable: window pair bind");
        Connection client;
        Connection server;
        check(handshakeMemory(ct, st, client, server, cfg), "reliable: window handshake");
        const u8 one = 1u;
        u32 accepted = 0u;
        for (u32 i = 0; i < kMaxReliableInFlight; ++i) {
            if (client.sendReliable(&one, 1u)) {
                ++accepted;
            }
        }
        check(accepted == kMaxReliableInFlight, "reliable: bounded window accepts max");
        check(!client.sendReliable(&one, 1u), "reliable: window overflow refused");
        check(!client.sendReliable(nullptr, 1u) && !client.sendReliable(&one, 0u) &&
                  !client.sendReliable(nullptr, kMaxReliablePayload + 1u),
              "reliable: invalid payload sizes refused");
        check(client.unackedCount() == kMaxReliableInFlight, "reliable: unacked count bounded");
    }
    {
        MemoryBus bus;
        MemoryTransport ct(&bus);
        MemoryTransport st(&bus);
        check(ct.bind(NetAddress{0x7F000001u, 0u}) && st.bind(NetAddress{0x7F000001u, 0u}),
              "unreliable: pair bind");
        Connection client;
        Connection server;
        check(handshakeMemory(ct, st, client, server, cfg), "unreliable: handshake");
        memory::ArenaAllocator arena(2u * 1024u * 1024u);
        World world;
        check(world.init(arena, 8u), "unreliable: world init");
        Entity e = world.createEntity();
        world.setLocalPosition(e, Vec3(3.0f, 0.0f, -1.0f));
        u8 snap[kMaxPacketPayload]{};
        const u32 snapSize = world.serializeState(snap, sizeof(snap), 5u);
        check(snapSize > 0u, "unreliable: snapshot serialize");
        bus.setDropEvery(1u);
        check(client.sendUnreliable(snap, snapSize), "unreliable: send dropped");
        server.pollTransport();
        check(server.queuedUnreliable() == 0u, "unreliable: loss drops snapshot");
        bus.setDropEvery(0u);
        check(client.sendUnreliable(snap, snapSize), "unreliable: send delivered");
        server.pollTransport();
        u8 out[kMaxPacketPayload]{};
        u32 outSize = 0u;
        check(server.pollUnreliable(out, sizeof(out), outSize) && outSize == snapSize &&
                  std::memcmp(out, snap, snapSize) == 0,
              "unreliable: snapshot delivered intact");
        check(!server.pollUnreliable(out, sizeof(out), outSize), "unreliable: queue drained");
    }
}

void testConnectionRejectsGarbage()
{
    NetConfig cfg = testConfig();
    MemoryBus bus;
    MemoryTransport ct(&bus);
    MemoryTransport st(&bus);
    check(ct.bind(NetAddress{0x7F000001u, 0u}) && st.bind(NetAddress{0x7F000001u, 0u}),
          "reject: bind");
    Connection client;
    Connection server;
    check(handshakeMemory(ct, st, client, server, cfg), "reject: handshake");
    const u32 beforeRejected = server.stats().packetsRejected;
    const u8 garbage[37] = {1, 2, 3, 4, 5, 6, 7, 8};
    check(!server.handlePacket(nullptr, 0u), "reject: null packet");
    check(!server.handlePacket(garbage, sizeof(garbage)), "reject: random garbage");
    u8 valid[kMaxPacketSize]{};
    PacketWriter writer(valid, sizeof(valid), PacketType::Heartbeat);
    const u32 validSize = writer.finish();
    u8 corrupt[kMaxPacketSize];
    std::memcpy(corrupt, valid, validSize);
    corrupt[validSize - 1u] ^= 0x55u;
    check(!server.handlePacket(corrupt, validSize), "reject: corrupt heartbeat");
    for (u32 i = 0; i < 128u; ++i) {
        u8 fuzz[80]{};
        u32 state = 0x9E3779B9u * (i + 1u);
        for (u32 j = 0; j < sizeof(fuzz); ++j) {
            state = state * 1664525u + 1013904223u;
            fuzz[j] = static_cast<u8>(state >> 24);
        }
        (void)server.handlePacket(fuzz, (i % sizeof(fuzz)) + 1u);
    }
    check(server.stats().packetsRejected >= beforeRejected + 3u,
          "reject: rejected counter grows");
    check(server.isConnected(), "reject: garbage does not disconnect peer");
    u8 msg[2] = {4u, 2u};
    check(client.sendReliable(msg, 2u), "reject: peer still usable after garbage");
    server.pollTransport();
    u8 received[kMaxReliablePayload]{};
    u32 receivedSize = 0u;
    check(server.pollReliable(received, sizeof(received), receivedSize) &&
              receivedSize == 2u && received[0] == 4u && received[1] == 2u,
          "reject: reliable still works after garbage");
}

void testSnapshotsAndPrediction()
{
    memory::ArenaAllocator arena(8u * 1024u * 1024u);
    World source;
    check(source.init(arena, 32u), "snapshot: source world init");
    Entity e0 = source.createEntity();
    Entity e1 = source.createEntity();
    check(e0.index == 0u && e1.index == 1u, "snapshot: entity slots");
    source.setLocalPosition(e0, Vec3(0.0f, 0.0f, 0.0f));
    source.setLocalRotation(e0, quatFromEulerYXZ(Vec3(0.0f, 0.0f, 0.0f)));
    source.setSimpleAnimation(e0, 2u, 0.0f);
    source.setLocalPosition(e1, Vec3(10.0f, 5.0f, 0.0f));

    u8 older[kMaxPacketPayload]{};
    const u32 olderSize = source.serializeState(older, sizeof(older), 10u);
    check(olderSize > 0u, "snapshot: serialize older");

    source.setLocalPosition(e0, Vec3(4.0f, 0.0f, 0.0f));
    source.setLocalRotation(e0, quatFromEulerYXZ(Vec3(0.0f, 1.0f, 0.0f)));
    source.setSimpleAnimation(e0, 2u, 1.0f);
    source.setLocalPosition(e1, Vec3(10.0f, 5.0f, 0.0f));
    u8 newer[kMaxPacketPayload]{};
    const u32 newerSize = source.serializeState(newer, sizeof(newer), 12u);
    check(newerSize > 0u, "snapshot: serialize newer");

    SnapshotInterpolator interp;
    check(!interp.hasSnapshot(), "snapshot: empty interpolator");
    check(interp.ingest(older, olderSize), "snapshot: ingest older");
    check(interp.latestTick() == 10u && interp.entityCount() == 2u,
          "snapshot: tick and count after first ingest");
    check(interp.ingest(newer, newerSize), "snapshot: ingest newer");
    check(interp.latestTick() == 12u && interp.previousTick() == 10u && interp.hasPrevious(),
          "snapshot: interpolation history");
    check(!interp.ingest(older, olderSize), "snapshot: stale tick rejected");
    check(!interp.ingest(newer, newerSize), "snapshot: duplicate tick rejected");
    u8 corruptOlder[kMaxPacketPayload];
    std::memcpy(corruptOlder, older, olderSize);
    corruptOlder[2] ^= 0xFFu;
    check(!interp.ingest(corruptOlder, olderSize), "snapshot: corrupt state rejected");

    World clientWorld;
    check(clientWorld.init(arena, 32u), "snapshot: client world init");
    check(interp.apply(11.0f, clientWorld), "snapshot: apply mid tick");
    Entity c0 = clientWorld.entityAt(0u);
    check(clientWorld.aliveCount() == 2u && c0.valid(), "snapshot: applied entity count");
    check(approx(clientWorld.localPosition(c0).x, 2.0f), "snapshot: position interpolated");
    check(approx(clientWorld.localRotation(c0).y, 0.5f), "snapshot: rotation interpolated");
    check(approx(clientWorld.simpleAnimationTime(c0), 0.5f),
          "snapshot: animation time interpolated");
    check(clientWorld.simpleAnimationClip(c0) == 2u, "snapshot: animation clip preserved");
    check(interp.apply(0.0f, clientWorld), "snapshot: apply before range clamps");
    c0 = clientWorld.entityAt(0u);
    check(approx(clientWorld.localPosition(c0).x, 0.0f), "snapshot: alpha clamped to older");
    check(interp.apply(100.0f, clientWorld), "snapshot: apply after range clamps");
    c0 = clientWorld.entityAt(0u);
    check(approx(clientWorld.localPosition(c0).x, 4.0f), "snapshot: alpha clamped to newer");
    check(!interp.apply(NAN, clientWorld), "snapshot: NaN render tick rejected");

    // Minimal client prediction and reconciliation.
    ClientPrediction prediction;
    WorldEntityState initial{};
    initial.slot = 0u;
    initial.generation = 1u;
    initial.position = Vec3(0.0f, 0.0f, 0.0f);
    check(prediction.initialize(initial), "prediction: initialize");
    const f32 dt = 1.0f / 60.0f;
    check(prediction.pushInput(Vec3(1.0f, 0.0f, 0.0f), dt), "prediction: input 1");
    check(prediction.pushInput(Vec3(1.0f, 0.0f, 0.0f), dt), "prediction: input 2");
    check(prediction.pendingCount() == 2u && prediction.nextInputTick() == 3u,
          "prediction: pending inputs tracked");
    const f32 stepDistance = kPredictionSpeed * dt;
    check(approx(prediction.state().position.x, stepDistance * 2.0f),
          "prediction: local movement applied immediately");
    WorldEntityState authoritative{};
    authoritative.slot = 0u;
    authoritative.generation = 1u;
    authoritative.position = Vec3(stepDistance, 0.0f, 0.0f);
    check(prediction.reconcile(1u, authoritative), "prediction: reconcile tick 1");
    check(prediction.pendingCount() == 1u, "prediction: acknowledged input dropped");
    check(approx(prediction.state().position.x, stepDistance * 2.0f),
          "prediction: unacknowledged input replayed");
    authoritative.position = Vec3(0.5f, 0.0f, 0.0f);
    check(prediction.reconcile(2u, authoritative), "prediction: reconcile tick 2");
    check(prediction.pendingCount() == 0u, "prediction: all inputs acknowledged");
    check(approx(prediction.state().position.x, 0.5f), "prediction: authoritative corrected");
    authoritative.slot = 5u;
    check(!prediction.reconcile(3u, authoritative), "prediction: mismatched entity rejected");
    check(!ClientPrediction().reconcile(1u, initial), "prediction: uninitialized reconcile rejected");
    check(!prediction.pushInput(Vec3(NAN, 0.0f, 0.0f), dt), "prediction: NaN input rejected");
    check(!prediction.pushInput(Vec3(1.0f, 0.0f, 0.0f), -1.0f), "prediction: negative dt rejected");
    for (u32 i = 0; i < kMaxPendingInputs + 10u; ++i) {
        (void)prediction.pushInput(Vec3(1.0f, 0.0f, 0.0f), dt);
    }
    check(prediction.pendingCount() == kMaxPendingInputs, "prediction: pending buffer bounded");

    World predictWorld;
    check(predictWorld.init(arena, 8u), "prediction: local world init");
    Entity localEntity = predictWorld.createEntity();
    check(localEntity.index == 0u && localEntity.generation == 1u,
          "prediction: local entity matches slot/generation");
    WorldEntityState predState = prediction.state();
    predState.slot = localEntity.index;
    predState.generation = localEntity.generation;
    predState.position = Vec3(1.0f, 2.0f, 3.0f);
    predState.rotation = Vec3(0.0f, 0.5f, 0.0f);
    predState.animationClip = 3u;
    predState.animationTime = 0.25f;
    check(prediction.initialize(predState), "prediction: reinitialize for world apply");
    check(prediction.applyTo(predictWorld), "prediction: applyTo world");
    check(sameVec(predictWorld.localPosition(localEntity), Vec3(1.0f, 2.0f, 3.0f)),
          "prediction: world position applied");
    check(approx(predictWorld.localRotation(localEntity).y, 0.5f),
          "prediction: world rotation applied");
    check(predictWorld.simpleAnimationClip(localEntity) == 3u &&
              approx(predictWorld.simpleAnimationTime(localEntity), 0.25f),
          "prediction: world animation applied");
}

void testUdpLoopback()
{
    NetAddress loopback{};
    check(resolveLocalAddress("127.0.0.1", loopback), "udp: resolve loopback");

    memory::ArenaAllocator serverArena(4u * 1024u * 1024u);
    World serverWorld;
    check(serverWorld.init(serverArena, 32u), "udp: server world init");
    Entity se0 = serverWorld.createEntity();
    Entity se1 = serverWorld.createEntity();
    serverWorld.setLocalPosition(se0, Vec3(1.0f, 2.0f, 3.0f));
    serverWorld.setLocalRotation(se0, quatFromEulerYXZ(Vec3(0.1f, 0.2f, 0.3f)));
    serverWorld.setSimpleAnimation(se0, 3u, 0.5f);
    serverWorld.setLocalPosition(se1, Vec3(-2.0f, 0.0f, 4.0f));
    serverWorld.setLocalRotation(se1, quatFromEulerYXZ(Vec3(0.0f, 1.0f, 0.0f)));
    serverWorld.setSimpleAnimation(se1, 1u, 1.25f);

    static NetServer server;
    NetServerConfig serverCfg;
    serverCfg.bindAddress = loopback;
    serverCfg.bindAddress.port = 0u;
    serverCfg.snapshotInterval = 0.02f;
    serverCfg.connection.heartbeatInterval = 0.2f;
    serverCfg.connection.timeout = 3.0f;
    check(server.start(serverCfg), "udp: headless server starts without window");
    check(server.isRunning(), "udp: headless server running");
    const NetAddress serverAddress = server.address();
    check(serverAddress.address == 0x7F000001u && serverAddress.port != 0u,
          "udp: server bound on local ephemeral port");

    UdpTransport clientTransport;
    check(clientTransport.bind(NetAddress{0x7F000001u, 0u}), "udp: client bind local port");
    check(clientTransport.isOpen() && clientTransport.localAddress().port != 0u,
          "udp: client ephemeral port resolved");
    NetConfig clientCfg = serverCfg.connection;
    clientCfg.connectNonce = 0xC0FFEE01u;
    Connection client;
    client.configure(&clientTransport, serverAddress, ConnectionRole::Client, clientCfg,
                     0xC0FFEE01u);
    SnapshotInterpolator interp;
    u8 snapPayload[kMaxPacketPayload]{};
    u32 snapPayloadSize = 0u;
    u32 steps = 0u;
    for (; steps < 120u; ++steps) {
        client.update(0.01f);
        (void)client.pollTransport();
        server.update(0.01f, serverWorld);
        (void)client.pollTransport();
        while (client.pollUnreliable(snapPayload, sizeof(snapPayload), snapPayloadSize)) {
            if (interp.ingest(snapPayload, snapPayloadSize)) {
                break;
            }
        }
        if (client.isConnected() && interp.hasSnapshot()) {
            break;
        }
    }
    check(client.isConnected(), "udp: loopback handshake completes");
    check(server.connectedCount() == 1u, "udp: server has one connected client");
    check(interp.hasSnapshot(), "udp: snapshot delivered");
    check(interp.latestTick() >= 1u, "udp: snapshot tick advanced");
    check(interp.entityCount() == 2u, "udp: snapshot contains both entities");
    check(server.stats().snapshotsSent >= 1u && client.stats().snapshotsReceived >= 1u,
          "udp: snapshot stats");

    memory::ArenaAllocator clientArena(4u * 1024u * 1024u);
    World clientWorld;
    check(clientWorld.init(clientArena, 32u), "udp: client world init");
    check(interp.apply(static_cast<f32>(interp.latestTick()), clientWorld),
          "udp: snapshot applied to client world");
    Entity ce0 = clientWorld.entityAt(0u);
    Entity ce1 = clientWorld.entityAt(1u);
    check(ce0.valid() && ce1.valid() && clientWorld.aliveCount() == 2u,
          "udp: client world entities");
    check(sameVec(clientWorld.localPosition(ce0), Vec3(1.0f, 2.0f, 3.0f)),
          "udp: client entity position");
    check(approx(clientWorld.localRotation(ce0).y, 0.2f), "udp: client entity rotation");
    check(clientWorld.simpleAnimationClip(ce0) == 3u &&
              approx(clientWorld.simpleAnimationTime(ce0), 0.5f),
          "udp: client entity animation");
    check(sameVec(clientWorld.localPosition(ce1), Vec3(-2.0f, 0.0f, 4.0f)),
          "udp: client second entity position");

    // Corrupted and garbage datagrams are rejected without crashing or dropping
    // the live connection.
    const u32 rejectedBefore = server.stats().packetsRejected;
    UdpTransport attacker;
    check(attacker.bind(NetAddress{0x7F000001u, 0u}), "udp: attacker bind");
    u8 garbage[48]{};
    for (u32 i = 0; i < sizeof(garbage); ++i) {
        garbage[i] = static_cast<u8>(i * 7u + 3u);
    }
    check(attacker.send(serverAddress, garbage, sizeof(garbage)), "udp: garbage send");
    attacker.close();
    u8 stateFixture[kMaxPacketPayload]{};
    const u32 validSnapSize = serverWorld.serializeState(stateFixture, sizeof(stateFixture), 99u);
    check(validSnapSize > 0u, "udp: corrupt snapshot fixture");
    {
        u8 validSnap[kMaxPacketSize]{};
        PacketWriter writer(validSnap, sizeof(validSnap), PacketType::Snapshot);
        writer.setSequence(1000u);
        (void)writer.writeBytes(stateFixture, validSnapSize);
        const u32 total = writer.finish();
        check(total == kPacketHeaderBytes + validSnapSize, "udp: corrupt snapshot built");
        u8 corrupted[kMaxPacketSize];
        std::memcpy(corrupted, validSnap, total);
        corrupted[total / 2u] ^= 0x80u;
        check(clientTransport.send(serverAddress, corrupted, total),
              "udp: corrupted snapshot sent");
    }
    server.update(0.01f, serverWorld);
    check(server.stats().packetsRejected >= rejectedBefore + 2u,
          "udp: corrupted and garbage packets rejected");
    check(server.isRunning() && server.connectedCount() == 1u,
          "udp: server survives invalid packets");
    check(!client.handlePacket(garbage, sizeof(garbage)),
          "udp: client rejects direct garbage packet");
    check(client.isConnected(), "udp: client stays connected after garbage");

    // A valid snapshot still arrives after the rejected packets.
    bool stillReceiving = false;
    for (u32 i = 0; i < 20u && !stillReceiving; ++i) {
        client.update(0.01f);
        (void)client.pollTransport();
        server.update(0.01f, serverWorld);
        (void)client.pollTransport();
        while (client.pollUnreliable(snapPayload, sizeof(snapPayload), snapPayloadSize)) {
            if (interp.ingest(snapPayload, snapPayloadSize)) {
                stillReceiving = true;
            }
        }
    }
    check(stillReceiving, "udp: snapshots still delivered after invalid packets");
    server.stop();
    check(!server.isRunning(), "udp: headless server stops cleanly");
    client.update(0.01f);
    clientTransport.close();
    attacker.close();
}

} // namespace

int main()
{
    testPackets();
    testWorldSerialization();
    testTransportMemory();
    testConnectionHandshake();
    testConnectionReliable();
    testConnectionRejectsGarbage();
    testSnapshotsAndPrediction();
    testUdpLoopback();
    std::printf("ApexNetCheck: %d checks, %d failures\n", g_checks, g_failures);
    if (g_failures == 0) {
        std::printf("network module OK: loopback, bounded packets, reliable/unreliable, snapshots, headless server\n");
    }
    return g_failures == 0 ? 0 : 1;
}
