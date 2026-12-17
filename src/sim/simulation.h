#pragma once

// Lightweight deterministic simulation module: units, projectiles and
// machines in structure-of-arrays storage, with a spatial hash for local
// neighbourhood queries, simple separation collisions and projectile hits.
//
// The simulation is renderer-independent and advances at a fixed 1/60 s step.
// All buffers are allocated in init()/setup; step() and the order queue do not
// allocate. Parallel work uses persistent workers and writes disjoint outputs
// from a read-only snapshot of the tick, so the result is bit-identical for a
// fixed thread count (and in fact for any thread count).

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <thread>
#include <vector>

#include "core/math.h"
#include "core/types.h"

namespace apex::sim {

inline constexpr u32 kInvalidUnit = 0xFFFFFFFFu;
inline constexpr u32 kMaxSimThreads = 8u;

enum class SimOrderType : u8 {
    Auto = 0u,
    Move = 1u,
    Attack = 2u,
    Hold = 3u,
};

struct SimOrder {
    u32 unit = kInvalidUnit;
    SimOrderType type = SimOrderType::Auto;
    u32 target = kInvalidUnit;
    f32 x = 0.0f;
    f32 z = 0.0f;
};

struct SimConfig {
    // World bounds and spatial hash resolution.
    f32 minX = 0.0f;
    f32 minZ = 0.0f;
    f32 maxX = 1200.0f;
    f32 maxZ = 1200.0f;
    f32 cellSize = 8.0f;

    // Fixed capacities, all allocated once.
    u32 maxUnits = 50000u;
    u32 maxProjectiles = 65536u;
    u32 maxMachines = 128u;
    u32 maxOrders = 4096u;

    u32 seed = 0x5EED1234u;

    // Unit and combat tunables.
    f32 unitHp = 100.0f;
    f32 unitDamage = 6.0f;
    f32 unitSpeed = 3.0f;
    f32 fireRange = 18.0f;
    f32 acquireRange = 20.0f;
    f32 loseRange = 24.0f;
    f32 stopRange = 14.0f;
    f32 separationRadius = 1.0f;
    f32 fireInterval = 0.75f;
    f32 retargetInterval = 0.5f;
    f32 respawnDelay = 1.5f;
    f32 projectileSpeed = 70.0f;
    f32 projectileHitRadius = 0.7f;
    f32 leashRadius = 22.0f;
};

struct SimStats {
    u32 tick = 0u;
    u32 aliveUnits = 0u;
    u32 activeProjectiles = 0u;
    u32 activeMachines = 0u;
    u64 ordersApplied = 0u;
    u64 shotsFired = 0u;
    u64 hits = 0u;
    u64 deaths = 0u;
    u64 respawns = 0u;
};

class SimWorld {
public:
    SimWorld() = default;
    ~SimWorld();
    SimWorld(const SimWorld &) = delete;
    SimWorld &operator=(const SimWorld &) = delete;

    // Allocates all fixed buffers and resets the world. No allocation happens
    // after this call except thread creation in setThreadCount().
    [[nodiscard]] bool init(const SimConfig &config) noexcept;
    void shutdown() noexcept;

    // Persistent workers: 1 runs on the main thread, N uses N-1 workers plus the
    // main thread. Call outside step().
    void setThreadCount(u32 count) noexcept;
    [[nodiscard]] u32 threadCount() const noexcept { return threadCount_; }

    // Scenario setup. addUnit/addMachine append to the fixed arrays and return
    // the new index, or kInvalidUnit when full. setupBattle() clears the world
    // and generates a deterministic 50 000-unit battle.
    void reset() noexcept;
    [[nodiscard]] u32 addUnit(u8 team, f32 x, f32 z) noexcept;
    [[nodiscard]] u32 addMachine(u8 team, f32 x, f32 z, f32 range, f32 fireInterval,
                                 f32 damage) noexcept;
    void setupBattle(u32 unitCount) noexcept;

    // Order queue for the next tick. Orders are applied in enqueue order at the
    // start of step(), then the queue is emptied. Single-threaded submission.
    [[nodiscard]] bool enqueueOrder(const SimOrder &order) noexcept;
    [[nodiscard]] u32 pendingOrders() const noexcept { return orderCount_; }

    // Fixed 1/60 s simulation step. No heap allocation.
    void step() noexcept;

    // State access for checks and tools.
    [[nodiscard]] u32 unitCount() const noexcept { return unitCount_; }
    [[nodiscard]] u32 aliveUnits() const noexcept { return aliveUnits_; }
    [[nodiscard]] u32 projectileCount() const noexcept { return projectileCount_; }
    [[nodiscard]] u32 machineCount() const noexcept { return machineCount_; }
    [[nodiscard]] const SimStats &stats() const noexcept { return stats_; }
    [[nodiscard]] const SimConfig &config() const noexcept { return config_; }

    [[nodiscard]] f32 unitX(u32 unit) const noexcept;
    [[nodiscard]] f32 unitZ(u32 unit) const noexcept;
    [[nodiscard]] f32 unitHp(u32 unit) const noexcept;
    [[nodiscard]] u8 unitTeam(u32 unit) const noexcept;
    [[nodiscard]] bool unitAlive(u32 unit) const noexcept;
    [[nodiscard]] SimOrderType unitOrderType(u32 unit) const noexcept;
    [[nodiscard]] f32 projectileX(u32 projectile) const noexcept;
    [[nodiscard]] f32 projectileZ(u32 projectile) const noexcept;

    // Deterministic neighbourhood query on the spatial hash built at the start
    // of the last step (or by setupBattle/reset). Writes up to capacity indices
    // and returns the number written. No allocation.
    [[nodiscard]] u32 queryUnitsInRadius(f32 x, f32 z, f32 radius, u32 *outIndices,
                                         u32 capacity) const noexcept;

    // Bit-exact state comparison and FNV-1a hash over the SoA arrays.
    [[nodiscard]] bool bitIdentical(const SimWorld &other) const noexcept;
    [[nodiscard]] u64 stateHash() const noexcept;
    [[nodiscard]] usize memoryBytes() const noexcept;

private:
    void workerMain(u32 workerId) noexcept;
    void startWorkers() noexcept;
    void stopWorkers() noexcept;
    void dispatchParallel() noexcept;
    void parallelTick(u32 workerId) noexcept;

    [[nodiscard]] u32 cellFromPosition(f32 x, f32 z) const noexcept;
    void rebuildHash() noexcept;
    void applyOrders() noexcept;
    [[nodiscard]] u32 findNearestEnemy(u8 team, f32 x, f32 z, f32 radius) const noexcept;
    [[nodiscard]] bool spawnProjectile(u8 team, f32 x, f32 z, u32 target, f32 damage,
                                       f32 range) noexcept;
    void serialAfterParallel(u32 oldProjectileCount) noexcept;

    SimConfig config_{};
    bool initialized_ = false;
    u32 gridWidth_ = 0u;
    u32 gridHeight_ = 0u;
    f32 invCellSize_ = 0.0f;

    // Unit SoA.
    std::vector<f32> posX_;
    std::vector<f32> posZ_;
    std::vector<f32> velX_;
    std::vector<f32> velZ_;
    std::vector<f32> pushX_;
    std::vector<f32> pushZ_;
    std::vector<f32> hp_;
    std::vector<f32> homeX_;
    std::vector<f32> homeZ_;
    std::vector<f32> orderX_;
    std::vector<f32> orderZ_;
    std::vector<f32> cooldown_;
    std::vector<f32> fireIntervalPerUnit_;
    std::vector<f32> retargetTimer_;
    std::vector<f32> respawnTimer_;
    std::vector<u32> target_;
    std::vector<u32> fireTarget_;
    std::vector<u32> orderTarget_;
    std::vector<u8> team_;
    std::vector<u8> alive_;
    std::vector<u8> orderType_;

    // Projectile SoA (dense, stable compaction preserves spawn order).
    std::vector<f32> projX_;
    std::vector<f32> projZ_;
    std::vector<f32> projVx_;
    std::vector<f32> projVz_;
    std::vector<f32> projLife_;
    std::vector<f32> projDamage_;
    std::vector<u32> projHit_;
    std::vector<u8> projTeam_;

    // Machine SoA.
    std::vector<f32> machineX_;
    std::vector<f32> machineZ_;
    std::vector<f32> machineRange_;
    std::vector<f32> machineInterval_;
    std::vector<f32> machineDamage_;
    std::vector<f32> machineCooldown_;
    std::vector<u8> machineTeam_;

    // Spatial hash: cellStart_ has gridWidth_*gridHeight_+1 entries; cellCounts_
    // doubles as cursor during insertion; cellItems_ holds unit indices in
    // ascending unit order inside each cell.
    std::vector<u32> cellCounts_;
    std::vector<u32> cellStart_;
    std::vector<u32> cellItems_;
    std::vector<u32> cellOf_;

    // Order queue (drained at the start of each step).
    std::vector<SimOrder> orders_;
    u32 orderCount_ = 0u;

    u32 unitCount_ = 0u;
    u32 aliveUnits_ = 0u;
    u32 projectileCount_ = 0u;
    u32 machineCount_ = 0u;
    SimStats stats_{};

    // Worker pool.
    u32 threadCount_ = 1u;
    u32 workerCount_ = 0u;
    std::thread workers_[kMaxSimThreads - 1u];
    std::mutex mutex_;
    std::condition_variable cvStart_;
    std::condition_variable cvDone_;
    u32 generation_ = 0u;
    bool quit_ = false;
    u32 doneCount_ = 0u;
};

} // namespace apex::sim
