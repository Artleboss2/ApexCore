// ApexSimCheck: headless deterministic simulation benchmark.
//
// Checks:
// - order queue per tick, Move/Hold/Attack orders, queue capacity
// - spatial hash neighbourhood query against a brute-force scan
// - simple separation collision and machine projectile hits
// - 50 000-unit battle with projectiles, machines, scripted orders, fixed 1/60 s
// - bit-identical final state for two runs at 1 thread and 4 threads, and
//   across 1 vs 4 threads
// - per-step average/median/worst time and zero allocations in the step loop
// - memory footprint of the simulation world

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

#include "sim/simulation.h"

#pragma GCC diagnostic ignored "-Wmismatched-new-delete"

namespace {

std::atomic<bool> g_countAllocations{false};
std::atomic<unsigned long long> g_allocations{0};
std::atomic<bool> g_trackMemory{false};
std::atomic<long long> g_currentBytes{0};
std::atomic<unsigned long long> g_peakBytes{0};

struct AllocHeader {
    void *raw = nullptr;
    std::size_t size = 0u;
};

void *simAlloc(std::size_t size, std::size_t alignment)
{
    if (g_countAllocations.load(std::memory_order_relaxed)) {
        g_allocations.fetch_add(1u, std::memory_order_relaxed);
    }
    if (size == 0u) {
        size = 1u;
    }
    const std::size_t need = size + alignment + sizeof(AllocHeader);
    void *raw = std::malloc(need);
    if (raw == nullptr) {
        std::abort();
    }
    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(raw) + sizeof(AllocHeader);
    const std::uintptr_t aligned = (base + alignment - 1u) & ~(alignment - 1u);
    auto *header = reinterpret_cast<AllocHeader *>(aligned - sizeof(AllocHeader));
    header->raw = raw;
    header->size = size;
    if (g_trackMemory.load(std::memory_order_relaxed)) {
        const long long current =
            g_currentBytes.fetch_add(static_cast<long long>(size), std::memory_order_relaxed) +
            static_cast<long long>(size);
        unsigned long long peak = g_peakBytes.load(std::memory_order_relaxed);
        const unsigned long long value =
            current > 0 ? static_cast<unsigned long long>(current) : 0ull;
        while (value > peak &&
               !g_peakBytes.compare_exchange_weak(peak, value, std::memory_order_relaxed)) {
        }
    }
    return reinterpret_cast<void *>(aligned);
}

void simFree(void *p) noexcept
{
    if (p == nullptr) {
        return;
    }
    auto *header = reinterpret_cast<AllocHeader *>(reinterpret_cast<std::uintptr_t>(p) -
                                                   sizeof(AllocHeader));
    if (g_trackMemory.load(std::memory_order_relaxed)) {
        g_currentBytes.fetch_sub(static_cast<long long>(header->size),
                                 std::memory_order_relaxed);
    }
    std::free(header->raw);
}

} // namespace

void *operator new(std::size_t size) { return simAlloc(size, sizeof(void *)); }
void *operator new[](std::size_t size) { return simAlloc(size, sizeof(void *)); }
void *operator new(std::size_t size, std::align_val_t alignment)
{
    return simAlloc(size, static_cast<std::size_t>(alignment));
}
void *operator new[](std::size_t size, std::align_val_t alignment)
{
    return simAlloc(size, static_cast<std::size_t>(alignment));
}
void operator delete(void *p) noexcept { simFree(p); }
void operator delete[](void *p) noexcept { simFree(p); }
void operator delete(void *p, std::size_t) noexcept { simFree(p); }
void operator delete[](void *p, std::size_t) noexcept { simFree(p); }
void operator delete(void *p, std::align_val_t) noexcept { simFree(p); }
void operator delete[](void *p, std::align_val_t) noexcept { simFree(p); }
void operator delete(void *p, std::size_t, std::align_val_t) noexcept { simFree(p); }
void operator delete[](void *p, std::size_t, std::align_val_t) noexcept { simFree(p); }

namespace {

using namespace apex;
using namespace apex::sim;

int failures = 0;
int checks = 0;

void check(bool condition, const char *what) noexcept
{
    if (condition) {
        ++checks;
    } else {
        ++failures;
        std::printf("[sim check] FAIL: %s\n", what);
    }
}

bool near(f32 a, f32 b, f32 eps = 1.0e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

constexpr u32 kBattleUnits = 50000u;
constexpr u32 kBattleTicks = 600u; // 10 s at 60 Hz (timed)
constexpr u32 kWarmupTicks = 16u;
constexpr u32 kFixedThreads = 4u;

struct StepTiming {
    double avgMs = 0.0;
    double medianMs = 0.0;
    double worstMs = 0.0;
    double minMs = 0.0;
    double totalMs = 0.0;
};

StepTiming computeTiming(const std::vector<double> &samples)
{
    StepTiming result;
    if (samples.empty()) {
        return result;
    }
    std::vector<double> sorted(samples.begin(), samples.end());
    std::sort(sorted.begin(), sorted.end());
    double sum = 0.0;
    for (double v : sorted) {
        sum += v;
    }
    result.avgMs = sum / static_cast<double>(sorted.size());
    result.medianMs = sorted[sorted.size() / 2u];
    result.worstMs = sorted.back();
    result.minMs = sorted.front();
    result.totalMs = sum;
    return result;
}

SimConfig battleConfig()
{
    SimConfig cfg;
    cfg.maxUnits = kBattleUnits;
    cfg.maxProjectiles = 65536u;
    cfg.maxMachines = 128u;
    cfg.maxOrders = 4096u;
    cfg.cellSize = 6.0f;
    cfg.retargetInterval = 0.7f;
    cfg.seed = 0x5EED1234u;
    return cfg;
}

void enqueueScriptedOrders(SimWorld &world, u32 tick) noexcept
{
    if (tick % 120u != 30u) {
        return;
    }
    const u32 batch = tick / 120u;
    for (u32 k = 0u; k < 64u; ++k) {
        const u32 unit = (batch * 977u + k * 617u) % world.unitCount();
        if (!world.unitAlive(unit)) {
            continue;
        }
        SimOrder order;
        order.unit = unit;
        order.type = (k & 1u) == 0u ? SimOrderType::Move : SimOrderType::Hold;
        order.x = world.unitX(unit) + ((k & 2u) == 0u ? 4.0f : -4.0f);
        order.z = world.unitZ(unit) + 2.0f;
        (void)world.enqueueOrder(order);
    }
}

struct RunResult {
    StepTiming timing;
    u64 hash = 0u;
    u32 allocations = 0u;
    u32 finalAlive = 0u;
    u32 finalProjectiles = 0u;
    SimStats stats{};
};

RunResult runBattle(SimWorld &world, u32 threads, u32 ticks)
{
    RunResult result;
    if (!world.init(battleConfig())) {
        check(false, "battle world init");
        return result;
    }
    world.setThreadCount(threads);
    world.setupBattle(kBattleUnits);
    for (u32 tick = 0u; tick < kWarmupTicks; ++tick) {
        world.step();
    }
    std::vector<double> samples(ticks);
    g_allocations.store(0u, std::memory_order_relaxed);
    g_countAllocations.store(true, std::memory_order_relaxed);
    for (u32 tick = 0u; tick < ticks; ++tick) {
        enqueueScriptedOrders(world, tick);
        const auto start = std::chrono::steady_clock::now();
        world.step();
        const auto end = std::chrono::steady_clock::now();
        samples[tick] =
            std::chrono::duration<double, std::milli>(end - start).count();
    }
    g_countAllocations.store(false, std::memory_order_relaxed);
    result.allocations = static_cast<u32>(g_allocations.load(std::memory_order_relaxed));
    result.timing = computeTiming(samples);
    result.hash = world.stateHash();
    result.finalAlive = world.aliveUnits();
    result.finalProjectiles = world.projectileCount();
    result.stats = world.stats();
    return result;
}

void testOrdersSpatialCollision() noexcept
{
    SimConfig cfg;
    cfg.minX = 0.0f;
    cfg.minZ = 0.0f;
    cfg.maxX = 256.0f;
    cfg.maxZ = 256.0f;
    cfg.cellSize = 8.0f;
    cfg.maxUnits = 32u;
    cfg.maxProjectiles = 32u;
    cfg.maxMachines = 4u;
    cfg.maxOrders = 4u;
    cfg.unitHp = 100.0f;
    cfg.unitDamage = 0.0f;
    cfg.unitSpeed = 10.0f;
    cfg.fireRange = 0.0f;
    cfg.acquireRange = 0.0f;
    cfg.loseRange = 0.0f;
    cfg.stopRange = 0.0f;
    cfg.separationRadius = 1.0f;
    cfg.leashRadius = 100.0f;

    SimWorld world;
    check(world.init(cfg), "small setup: init");
    const u32 mover = world.addUnit(0u, 10.0f, 10.0f);
    const u32 hold = world.addUnit(1u, 11.0f, 20.0f);
    const u32 far = world.addUnit(0u, 100.0f, 100.0f);
    check(mover != kInvalidUnit && hold != kInvalidUnit && far != kInvalidUnit,
          "small setup: add units");

    // Queue capacity and per-tick drain: four Move orders fit, the fifth is
    // refused; orders apply in enqueue order, so the last Move wins.
    for (u32 i = 0u; i < 4u; ++i) {
        SimOrder order;
        order.unit = mover;
        order.type = SimOrderType::Move;
        order.x = 20.0f + static_cast<f32>(i) * 5.0f;
        order.z = 10.0f;
        check(world.enqueueOrder(order), "order queue accepts up to capacity");
    }
    SimOrder overflow;
    overflow.unit = mover;
    overflow.type = SimOrderType::Hold;
    check(!world.enqueueOrder(overflow), "order queue refuses overflow");
    check(world.pendingOrders() == 4u, "order queue pending count");
    world.step();
    check(world.pendingOrders() == 0u, "order queue drained each tick");
    check(world.stats().ordersApplied == 4u, "all queued orders applied");
    check(world.unitOrderType(mover) == SimOrderType::Move,
          "last enqueued Move order wins");
    bool arrived = false;
    for (u32 i = 0u; i < 200u && !arrived; ++i) {
        world.step();
        arrived = world.unitOrderType(mover) == SimOrderType::Auto;
    }
    check(arrived && near(world.unitX(mover), 35.0f, 0.6f) &&
              near(world.unitZ(mover), 10.0f, 0.2f),
          "Move order walks the unit to its destination");
    check(world.unitOrderType(mover) == SimOrderType::Auto,
          "Move order returns to Auto on arrival");

    // Hold order stops movement and keeps the unit in place.
    SimOrder holdOrder;
    holdOrder.unit = mover;
    holdOrder.type = SimOrderType::Hold;
    check(world.enqueueOrder(holdOrder), "Hold order enqueue");
    world.step();
    const f32 holdX = world.unitX(mover);
    const f32 holdZ = world.unitZ(mover);
    for (u32 i = 0u; i < 30u; ++i) {
        world.step();
    }
    check(world.unitOrderType(mover) == SimOrderType::Hold &&
              near(world.unitX(mover), holdX) && near(world.unitZ(mover), holdZ),
          "Hold order keeps the unit stationary");

    // Separation collision: two close units are pushed apart by the next step.
    SimWorld collide;
    check(collide.init(cfg), "collision setup: init");
    const u32 a = collide.addUnit(0u, 50.0f, 50.0f);
    const u32 b = collide.addUnit(0u, 50.4f, 50.0f);
    (void)a;
    (void)b;
    for (u32 i = 0u; i < 8u; ++i) {
        collide.step();
    }
    const f32 dx = collide.unitX(0u) - collide.unitX(1u);
    const f32 dz = collide.unitZ(0u) - collide.unitZ(1u);
    const f32 dist = std::sqrt(dx * dx + dz * dz);
    check(dist > 0.8f, "separation collision pushes overlapping units apart");

    // Spatial hash query vs a brute-force scan.
    SimWorld query;
    check(query.init(cfg), "query setup: init");
    for (u32 i = 0u; i < 24u; ++i) {
        const f32 x = 40.0f + static_cast<f32>(i % 8u) * 3.0f;
        const f32 z = 40.0f + static_cast<f32>(i / 8u) * 3.0f;
        (void)query.addUnit(static_cast<u8>(i & 1u), x, z);
    }
    query.step();
    u32 found[32]{};
    const f32 qx = 50.0f;
    const f32 qz = 43.0f;
    const f32 radius = 9.0f;
    const u32 count = query.queryUnitsInRadius(qx, qz, radius, found, 32u);
    u32 brute = 0u;
    bool allInside = true;
    for (u32 i = 0u; i < query.unitCount(); ++i) {
        if (!query.unitAlive(i)) {
            continue;
        }
        const f32 ddx = query.unitX(i) - qx;
        const f32 ddz = query.unitZ(i) - qz;
        if (ddx * ddx + ddz * ddz <= radius * radius) {
            ++brute;
        }
    }
    for (u32 i = 0u; i < count; ++i) {
        if (found[i] >= query.unitCount() || !query.unitAlive(found[i])) {
            allInside = false;
            continue;
        }
        const f32 ddx = query.unitX(found[i]) - qx;
        const f32 ddz = query.unitZ(found[i]) - qz;
        if (ddx * ddx + ddz * ddz > radius * radius + 1.0e-3f) {
            allInside = false;
        }
    }
    check(count > 0u && count == brute && allInside,
          "spatial hash query matches brute-force radius scan");

    // Machine fires a projectile that damages an enemy unit.
    SimConfig machineCfg = cfg;
    machineCfg.maxProjectiles = 64u;
    machineCfg.unitHp = 50.0f;
    machineCfg.unitDamage = 0.0f;
    SimWorld machine;
    check(machine.init(machineCfg), "machine setup: init");
    const u32 victim = machine.addUnit(1u, 60.0f, 50.0f);
    const u32 machineId = machine.addMachine(0u, 50.0f, 50.0f, 20.0f, 0.5f, 10.0f);
    check(victim != kInvalidUnit && machineId != kInvalidUnit, "machine setup: add");
    machine.step();
    check(machine.stats().shotsFired >= 1u && machine.projectileCount() >= 1u,
          "machine fires a projectile");
    for (u32 i = 0u; i < 30u; ++i) {
        machine.step();
    }
    check(machine.stats().hits >= 1u && machine.unitHp(victim) < 50.0f,
          "machine projectile hits and damages the enemy unit");
    check(machine.machineCount() == 1u && machine.stats().activeMachines == 1u,
          "machine count reported");
    world.shutdown();
    collide.shutdown();
    query.shutdown();
    machine.shutdown();
}

void testBattle() noexcept
{
    const auto runStart = std::chrono::steady_clock::now();
    RunResult result1;
    RunResult result1b;
    RunResult result4;
    RunResult result4b;
    u64 hash4 = 0u;
    {
        SimWorld world1;
        result1 = runBattle(world1, 1u, kBattleTicks);
        check(world1.unitCount() == kBattleUnits && world1.machineCount() == 64u,
              "battle setup: 50 000 units and 64 machines");
        check(result1.stats.tick == kBattleTicks + kWarmupTicks, "battle tick count");
        check(result1.stats.shotsFired > 1000u && result1.stats.hits > 0u &&
                  result1.stats.deaths > 0u,
              "battle has projectiles, hits and deaths");
        check(result1.stats.ordersApplied > 0u, "battle applies scripted orders");
        check(result1.stats.activeProjectiles > 100u && result1.finalProjectiles > 100u,
              "battle has active projectiles");
        check(result1.finalAlive > 40000u && result1.finalAlive <= kBattleUnits,
              "battle keeps tens of thousands of units alive");
        check(world1.pendingOrders() == 0u, "battle drains its order queue");

        SimWorld world1b;
        result1b = runBattle(world1b, 1u, kBattleTicks);
        check(world1.bitIdentical(world1b),
              "two 1-thread runs are bit-identical");
        check(result1.hash == result1b.hash, "two 1-thread runs have the same hash");
        check(result1.allocations == 0u && result1b.allocations == 0u,
              "1-thread step loop allocates nothing");

        SimWorld world4;
        result4 = runBattle(world4, kFixedThreads, kBattleTicks);
        hash4 = result4.hash;
        check(world1.bitIdentical(world4),
              "1-thread and fixed-thread runs are bit-identical");
        check(result1.hash == hash4, "1-thread and fixed-thread runs have the same hash");
        check(result4.allocations == 0u, "fixed-thread step loop allocates nothing");

        SimWorld world4b;
        result4b = runBattle(world4b, kFixedThreads, kBattleTicks);
        check(world4.bitIdentical(world4b),
              "two fixed-thread runs are bit-identical");
        check(hash4 == result4b.hash, "two fixed-thread runs have the same hash");
        check(result4b.allocations == 0u, "second fixed-thread loop allocates nothing");
        world1.shutdown();
        world4.shutdown();
    }
    const auto runEnd = std::chrono::steady_clock::now();
    const double totalSeconds =
        std::chrono::duration<double>(runEnd - runStart).count();

    std::printf("[sim check] battle: %u units, %u timed ticks + %u warmup (%.2f s timed), "
                "4 runs, %.2f s wall\n",
                static_cast<unsigned>(kBattleUnits), static_cast<unsigned>(kBattleTicks),
                static_cast<unsigned>(kWarmupTicks),
                static_cast<double>(kBattleTicks) / 60.0, totalSeconds);
    std::printf("[sim check] final: alive %u, projectiles %u, shots %llu, hits %llu, "
                "deaths %llu, respawns %llu, orders %llu\n",
                static_cast<unsigned>(result4.finalAlive),
                static_cast<unsigned>(result4.finalProjectiles),
                static_cast<unsigned long long>(result4.stats.shotsFired),
                static_cast<unsigned long long>(result4.stats.hits),
                static_cast<unsigned long long>(result4.stats.deaths),
                static_cast<unsigned long long>(result4.stats.respawns),
                static_cast<unsigned long long>(result4.stats.ordersApplied));
    std::printf("[sim check] hashes: 1t=%016llx 1t-b=%016llx 4t=%016llx 4t-b=%016llx\n",
                static_cast<unsigned long long>(result1.hash),
                static_cast<unsigned long long>(result1b.hash),
                static_cast<unsigned long long>(hash4),
                static_cast<unsigned long long>(result4b.hash));
    std::printf("[sim check] 1 thread: avg %.3f ms, median %.3f ms, worst %.3f ms, "
                "min %.3f ms (%u steps, 0 alloc)\n",
                result1.timing.avgMs, result1.timing.medianMs, result1.timing.worstMs,
                result1.timing.minMs, static_cast<unsigned>(kBattleTicks));
    std::printf("[sim check] %u threads: avg %.3f ms, median %.3f ms, worst %.3f ms, "
                "min %.3f ms (%u steps, 0 alloc)\n",
                static_cast<unsigned>(kFixedThreads), result4.timing.avgMs,
                result4.timing.medianMs, result4.timing.worstMs, result4.timing.minMs,
                static_cast<unsigned>(kBattleTicks));
    std::printf("[sim check] target <= 8 ms/step: 1t %s (%.3f ms), %ut %s (%.3f ms)\n",
                result1.timing.avgMs <= 8.0 ? "OK" : "MISS", result1.timing.avgMs,
                static_cast<unsigned>(kFixedThreads),
                result4.timing.avgMs <= 8.0 ? "OK" : "MISS", result4.timing.avgMs);

    // Memory footprint: world arrays plus tracked heap peak over init/setup/run.
    g_allocations.store(0u, std::memory_order_relaxed);
    g_currentBytes.store(0, std::memory_order_relaxed);
    g_peakBytes.store(0u, std::memory_order_relaxed);
    g_trackMemory.store(true, std::memory_order_relaxed);
    usize worldBytes = 0u;
    {
        SimWorld memoryWorld;
        check(memoryWorld.init(battleConfig()), "memory world init");
        memoryWorld.setThreadCount(kFixedThreads);
        memoryWorld.setupBattle(kBattleUnits);
        for (u32 tick = 0u; tick < 60u; ++tick) {
            memoryWorld.step();
        }
        worldBytes = memoryWorld.memoryBytes();
        check(memoryWorld.unitCount() == kBattleUnits &&
                  memoryWorld.aliveUnits() > 40000u,
              "memory run simulates 50 000 units");
        memoryWorld.shutdown();
    }
    g_trackMemory.store(false, std::memory_order_relaxed);
    const unsigned long long peakBytes = g_peakBytes.load(std::memory_order_relaxed);
    const long long remainingBytes = g_currentBytes.load(std::memory_order_relaxed);
    std::printf("[sim check] memory: world arrays %zu bytes (%.2f MiB), tracked heap peak "
                "%llu bytes (%.2f MiB), remaining %lld bytes\n",
                worldBytes, static_cast<double>(worldBytes) / (1024.0 * 1024.0), peakBytes,
                static_cast<double>(peakBytes) / (1024.0 * 1024.0), remainingBytes);
    check(worldBytes > 0u && peakBytes > 0u, "memory footprint measured");
}

} // namespace

int main()
{
    testOrdersSpatialCollision();
    testBattle();
    if (failures == 0 && checks > 0) {
        std::printf("[sim check] OK: %d checks passed\n", checks);
        return 0;
    }
    std::printf("[sim check] FAILED: %d failure(s), %d passed\n", failures, checks);
    return 1;
}
