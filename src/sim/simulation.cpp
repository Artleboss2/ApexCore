#include "sim/simulation.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace apex::sim {

namespace {

constexpr f32 kCoverageSlack = 0.08f;
constexpr u32 kBattleZoneGrid = 25u;
constexpr f32 kBattleZonePitch = 48.0f;
constexpr u32 kBattleZoneCount = kBattleZoneGrid * kBattleZoneGrid;
constexpr u32 kSquadColumns = 8u;
constexpr f32 kSquadSpacing = 1.4f;
constexpr f32 kSquadFrontOffset = 3.0f;

f32 hash01(u32 index, u32 seed) noexcept
{
    u32 h = index * 0x9E3779B1u + seed;
    h ^= h >> 16u;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13u;
    h *= 0xC2B2AE35u;
    h ^= h >> 16u;
    return static_cast<f32>(h & 0xFFFFFFu) * (1.0f / 16777216.0f);
}

} // namespace

SimWorld::~SimWorld()
{
    shutdown();
}

bool SimWorld::init(const SimConfig &config) noexcept
{
    stopWorkers();
    initialized_ = false;
    if (config.maxUnits == 0u || config.maxProjectiles == 0u || config.maxMachines == 0u ||
        config.maxOrders == 0u || config.cellSize <= 0.0f || config.maxX <= config.minX ||
        config.maxZ <= config.minZ) {
        return false;
    }
    u32 gw = static_cast<u32>(std::ceil((config.maxX - config.minX) / config.cellSize));
    u32 gh = static_cast<u32>(std::ceil((config.maxZ - config.minZ) / config.cellSize));
    if (gw == 0u || gh == 0u || static_cast<u64>(gw) * static_cast<u64>(gh) > (1u << 22)) {
        return false;
    }
    config_ = config;
    gridWidth_ = gw;
    gridHeight_ = gh;
    invCellSize_ = 1.0f / config.cellSize;

    posX_.assign(config.maxUnits, 0.0f);
    posZ_.assign(config.maxUnits, 0.0f);
    velX_.assign(config.maxUnits, 0.0f);
    velZ_.assign(config.maxUnits, 0.0f);
    pushX_.assign(config.maxUnits, 0.0f);
    pushZ_.assign(config.maxUnits, 0.0f);
    hp_.assign(config.maxUnits, 0.0f);
    homeX_.assign(config.maxUnits, 0.0f);
    homeZ_.assign(config.maxUnits, 0.0f);
    orderX_.assign(config.maxUnits, 0.0f);
    orderZ_.assign(config.maxUnits, 0.0f);
    cooldown_.assign(config.maxUnits, 0.0f);
    fireIntervalPerUnit_.assign(config.maxUnits, 0.0f);
    retargetTimer_.assign(config.maxUnits, 0.0f);
    respawnTimer_.assign(config.maxUnits, 0.0f);
    target_.assign(config.maxUnits, kInvalidUnit);
    fireTarget_.assign(config.maxUnits, kInvalidUnit);
    orderTarget_.assign(config.maxUnits, kInvalidUnit);
    team_.assign(config.maxUnits, 0u);
    alive_.assign(config.maxUnits, 0u);
    orderType_.assign(config.maxUnits, static_cast<u8>(SimOrderType::Auto));

    projX_.assign(config.maxProjectiles, 0.0f);
    projZ_.assign(config.maxProjectiles, 0.0f);
    projVx_.assign(config.maxProjectiles, 0.0f);
    projVz_.assign(config.maxProjectiles, 0.0f);
    projLife_.assign(config.maxProjectiles, 0.0f);
    projDamage_.assign(config.maxProjectiles, 0.0f);
    projHit_.assign(config.maxProjectiles, kInvalidUnit);
    projTeam_.assign(config.maxProjectiles, 0u);

    machineX_.assign(config.maxMachines, 0.0f);
    machineZ_.assign(config.maxMachines, 0.0f);
    machineRange_.assign(config.maxMachines, 0.0f);
    machineInterval_.assign(config.maxMachines, 0.0f);
    machineDamage_.assign(config.maxMachines, 0.0f);
    machineCooldown_.assign(config.maxMachines, 0.0f);
    machineTeam_.assign(config.maxMachines, 0u);

    const u32 cells = gridWidth_ * gridHeight_;
    cellCounts_.assign(cells, 0u);
    cellStart_.assign(cells + 1u, 0u);
    cellItems_.assign(config.maxUnits, 0u);
    cellOf_.assign(config.maxUnits, 0u);
    orders_.assign(config.maxOrders, SimOrder{});

    initialized_ = true;
    reset();
    if (threadCount_ > 1u) {
        startWorkers();
    }
    return true;
}

void SimWorld::shutdown() noexcept
{
    stopWorkers();
    posX_.clear();
    posZ_.clear();
    velX_.clear();
    velZ_.clear();
    pushX_.clear();
    pushZ_.clear();
    hp_.clear();
    homeX_.clear();
    homeZ_.clear();
    orderX_.clear();
    orderZ_.clear();
    cooldown_.clear();
    fireIntervalPerUnit_.clear();
    retargetTimer_.clear();
    respawnTimer_.clear();
    target_.clear();
    fireTarget_.clear();
    orderTarget_.clear();
    team_.clear();
    alive_.clear();
    orderType_.clear();
    projX_.clear();
    projZ_.clear();
    projVx_.clear();
    projVz_.clear();
    projLife_.clear();
    projDamage_.clear();
    projHit_.clear();
    projTeam_.clear();
    machineX_.clear();
    machineZ_.clear();
    machineRange_.clear();
    machineInterval_.clear();
    machineDamage_.clear();
    machineCooldown_.clear();
    machineTeam_.clear();
    cellCounts_.clear();
    cellStart_.clear();
    cellItems_.clear();
    cellOf_.clear();
    orders_.clear();
    initialized_ = false;
    gridWidth_ = 0u;
    gridHeight_ = 0u;
    invCellSize_ = 0.0f;
    unitCount_ = 0u;
    aliveUnits_ = 0u;
    projectileCount_ = 0u;
    machineCount_ = 0u;
    orderCount_ = 0u;
    stats_ = SimStats{};
    threadCount_ = 1u;
}

void SimWorld::reset() noexcept
{
    if (!initialized_) {
        return;
    }
    std::fill(posX_.begin(), posX_.end(), 0.0f);
    std::fill(posZ_.begin(), posZ_.end(), 0.0f);
    std::fill(velX_.begin(), velX_.end(), 0.0f);
    std::fill(velZ_.begin(), velZ_.end(), 0.0f);
    std::fill(pushX_.begin(), pushX_.end(), 0.0f);
    std::fill(pushZ_.begin(), pushZ_.end(), 0.0f);
    std::fill(hp_.begin(), hp_.end(), 0.0f);
    std::fill(homeX_.begin(), homeX_.end(), 0.0f);
    std::fill(homeZ_.begin(), homeZ_.end(), 0.0f);
    std::fill(orderX_.begin(), orderX_.end(), 0.0f);
    std::fill(orderZ_.begin(), orderZ_.end(), 0.0f);
    std::fill(cooldown_.begin(), cooldown_.end(), 0.0f);
    std::fill(fireIntervalPerUnit_.begin(), fireIntervalPerUnit_.end(), 0.0f);
    std::fill(retargetTimer_.begin(), retargetTimer_.end(), 0.0f);
    std::fill(respawnTimer_.begin(), respawnTimer_.end(), 0.0f);
    std::fill(target_.begin(), target_.end(), kInvalidUnit);
    std::fill(fireTarget_.begin(), fireTarget_.end(), kInvalidUnit);
    std::fill(orderTarget_.begin(), orderTarget_.end(), kInvalidUnit);
    std::fill(team_.begin(), team_.end(), 0u);
    std::fill(alive_.begin(), alive_.end(), 0u);
    std::fill(orderType_.begin(), orderType_.end(), static_cast<u8>(SimOrderType::Auto));
    std::fill(projX_.begin(), projX_.end(), 0.0f);
    std::fill(projZ_.begin(), projZ_.end(), 0.0f);
    std::fill(projVx_.begin(), projVx_.end(), 0.0f);
    std::fill(projVz_.begin(), projVz_.end(), 0.0f);
    std::fill(projLife_.begin(), projLife_.end(), 0.0f);
    std::fill(projDamage_.begin(), projDamage_.end(), 0.0f);
    std::fill(projHit_.begin(), projHit_.end(), kInvalidUnit);
    std::fill(projTeam_.begin(), projTeam_.end(), 0u);
    std::fill(machineX_.begin(), machineX_.end(), 0.0f);
    std::fill(machineZ_.begin(), machineZ_.end(), 0.0f);
    std::fill(machineRange_.begin(), machineRange_.end(), 0.0f);
    std::fill(machineInterval_.begin(), machineInterval_.end(), 0.0f);
    std::fill(machineDamage_.begin(), machineDamage_.end(), 0.0f);
    std::fill(machineCooldown_.begin(), machineCooldown_.end(), 0.0f);
    std::fill(machineTeam_.begin(), machineTeam_.end(), 0u);
    unitCount_ = 0u;
    aliveUnits_ = 0u;
    projectileCount_ = 0u;
    machineCount_ = 0u;
    orderCount_ = 0u;
    stats_ = SimStats{};
    rebuildHash();
}

u32 SimWorld::addUnit(u8 team, f32 x, f32 z) noexcept
{
    if (!initialized_ || unitCount_ >= config_.maxUnits) {
        return kInvalidUnit;
    }
    const u32 index = unitCount_++;
    if (x < config_.minX) x = config_.minX;
    if (x > config_.maxX) x = config_.maxX;
    if (z < config_.minZ) z = config_.minZ;
    if (z > config_.maxZ) z = config_.maxZ;
    posX_[index] = x;
    posZ_[index] = z;
    homeX_[index] = x;
    homeZ_[index] = z;
    velX_[index] = 0.0f;
    velZ_[index] = 0.0f;
    pushX_[index] = 0.0f;
    pushZ_[index] = 0.0f;
    hp_[index] = config_.unitHp;
    orderX_[index] = 0.0f;
    orderZ_[index] = 0.0f;
    cooldown_[index] = 0.0f;
    fireIntervalPerUnit_[index] =
        config_.fireInterval * (0.85f + 0.30f * hash01(index, config_.seed));
    retargetTimer_[index] = 0.0f;
    respawnTimer_[index] = 0.0f;
    target_[index] = kInvalidUnit;
    fireTarget_[index] = kInvalidUnit;
    orderTarget_[index] = kInvalidUnit;
    team_[index] = team;
    alive_[index] = 1u;
    orderType_[index] = static_cast<u8>(SimOrderType::Auto);
    ++aliveUnits_;
    stats_.aliveUnits = aliveUnits_;
    return index;
}

u32 SimWorld::addMachine(u8 team, f32 x, f32 z, f32 range, f32 fireInterval,
                         f32 damage) noexcept
{
    if (!initialized_ || machineCount_ >= config_.maxMachines) {
        return kInvalidUnit;
    }
    const u32 index = machineCount_++;
    machineX_[index] = x;
    machineZ_[index] = z;
    machineRange_[index] = range;
    machineInterval_[index] = fireInterval;
    machineDamage_[index] = damage;
    machineCooldown_[index] = 0.0f;
    machineTeam_[index] = team;
    stats_.activeMachines = machineCount_;
    return index;
}

void SimWorld::setupBattle(u32 unitCount) noexcept
{
    if (!initialized_) {
        return;
    }
    reset();
    u32 wanted = unitCount;
    if (wanted > config_.maxUnits) {
        wanted = config_.maxUnits;
    }
    const u32 team0Count = wanted / 2u;
    const u32 team1Count = wanted - team0Count;
    for (u32 teamIndex = 0u; teamIndex < 2u; ++teamIndex) {
        const u32 count = teamIndex == 0u ? team0Count : team1Count;
        for (u32 k = 0u; k < count; ++k) {
            const u32 zone = k % kBattleZoneCount;
            const u32 zoneSlot = k / kBattleZoneCount;
            const u32 zx = zone % kBattleZoneGrid;
            const u32 zz = zone / kBattleZoneGrid;
            const f32 centerX = (static_cast<f32>(zx) + 0.5f) * kBattleZonePitch;
            const f32 centerZ = (static_cast<f32>(zz) + 0.5f) * kBattleZonePitch;
            const u32 gx = zoneSlot % kSquadColumns;
            const u32 gz = zoneSlot / kSquadColumns;
            const f32 side = teamIndex == 0u ? -1.0f : 1.0f;
            const f32 x = centerX + side * (kSquadFrontOffset +
                                            static_cast<f32>(gx) * kSquadSpacing);
            const f32 z = centerZ + (static_cast<f32>(gz) - 2.0f) * kSquadSpacing;
            (void)addUnit(static_cast<u8>(teamIndex), x, z);
        }
    }
    const u32 wantedMachines = config_.maxMachines < 64u ? config_.maxMachines : 64u;
    for (u32 m = 0u; m < wantedMachines; ++m) {
        const u32 zone = (m * 10u) % kBattleZoneCount;
        const f32 centerX =
            (static_cast<f32>(zone % kBattleZoneGrid) + 0.5f) * kBattleZonePitch;
        const f32 centerZ =
            (static_cast<f32>(zone / kBattleZoneGrid) + 0.5f) * kBattleZonePitch;
        (void)addMachine(static_cast<u8>(m & 1u), centerX, centerZ, 16.0f, 0.9f, 8.0f);
    }
    rebuildHash();
}

bool SimWorld::enqueueOrder(const SimOrder &order) noexcept
{
    if (!initialized_ || orderCount_ >= config_.maxOrders || order.unit >= unitCount_ ||
        !alive_[order.unit]) {
        return false;
    }
    const u8 type = static_cast<u8>(order.type);
    if (type > static_cast<u8>(SimOrderType::Hold)) {
        return false;
    }
    orders_[orderCount_++] = order;
    return true;
}

void SimWorld::rebuildHash() noexcept
{
    const u32 cells = gridWidth_ * gridHeight_;
    std::memset(cellCounts_.data(), 0, static_cast<std::size_t>(cells) * sizeof(u32));
    for (u32 i = 0u; i < unitCount_; ++i) {
        if (alive_[i] == 0u) {
            cellOf_[i] = 0u;
            continue;
        }
        const u32 cell = cellFromPosition(posX_[i], posZ_[i]);
        cellOf_[i] = cell;
        ++cellCounts_[cell];
    }
    u32 sum = 0u;
    for (u32 c = 0u; c < cells; ++c) {
        cellStart_[c] = sum;
        sum += cellCounts_[c];
    }
    cellStart_[cells] = sum;
    std::memcpy(cellCounts_.data(), cellStart_.data(),
                static_cast<std::size_t>(cells) * sizeof(u32));
    for (u32 i = 0u; i < unitCount_; ++i) {
        if (alive_[i] == 0u) {
            continue;
        }
        const u32 cell = cellOf_[i];
        cellItems_[cellCounts_[cell]++] = i;
    }
}

u32 SimWorld::cellFromPosition(f32 x, f32 z) const noexcept
{
    i32 cx = static_cast<i32>(std::floor((x - config_.minX) * invCellSize_));
    i32 cz = static_cast<i32>(std::floor((z - config_.minZ) * invCellSize_));
    if (cx < 0) cx = 0;
    if (cx >= static_cast<i32>(gridWidth_)) cx = static_cast<i32>(gridWidth_) - 1;
    if (cz < 0) cz = 0;
    if (cz >= static_cast<i32>(gridHeight_)) cz = static_cast<i32>(gridHeight_) - 1;
    return static_cast<u32>(cz) * gridWidth_ + static_cast<u32>(cx);
}

u32 SimWorld::findNearestEnemy(u8 team, f32 x, f32 z, f32 radius) const noexcept
{
    if (radius <= 0.0f || unitCount_ == 0u) {
        return kInvalidUnit;
    }
    const f32 radius2 = radius * radius;
    i32 minCx = static_cast<i32>(std::floor((x - radius - config_.minX) * invCellSize_));
    i32 maxCx = static_cast<i32>(std::floor((x + radius - config_.minX) * invCellSize_));
    i32 minCz = static_cast<i32>(std::floor((z - radius - config_.minZ) * invCellSize_));
    i32 maxCz = static_cast<i32>(std::floor((z + radius - config_.minZ) * invCellSize_));
    if (minCx < 0) minCx = 0;
    if (minCz < 0) minCz = 0;
    if (maxCx >= static_cast<i32>(gridWidth_)) maxCx = static_cast<i32>(gridWidth_) - 1;
    if (maxCz >= static_cast<i32>(gridHeight_)) maxCz = static_cast<i32>(gridHeight_) - 1;
    if (minCx > maxCx || minCz > maxCz) {
        return kInvalidUnit;
    }
    u32 best = kInvalidUnit;
    f32 bestDist2 = 0.0f;
    for (i32 cz = minCz; cz <= maxCz; ++cz) {
        const u32 row = static_cast<u32>(cz) * gridWidth_;
        for (i32 cx = minCx; cx <= maxCx; ++cx) {
            const u32 cell = row + static_cast<u32>(cx);
            const u32 start = cellStart_[cell];
            const u32 end = cellStart_[cell + 1u];
            for (u32 k = start; k < end; ++k) {
                const u32 j = cellItems_[k];
                if (alive_[j] == 0u || team_[j] == team) {
                    continue;
                }
                const f32 dx = posX_[j] - x;
                const f32 dz = posZ_[j] - z;
                const f32 d2 = dx * dx + dz * dz;
                if (d2 > radius2) {
                    continue;
                }
                if (best == kInvalidUnit || d2 < bestDist2 ||
                    (d2 == bestDist2 && j < best)) {
                    best = j;
                    bestDist2 = d2;
                }
            }
        }
    }
    return best;
}

void SimWorld::applyOrders() noexcept
{
    for (u32 q = 0u; q < orderCount_; ++q) {
        const SimOrder &order = orders_[q];
        if (order.unit >= unitCount_ || alive_[order.unit] == 0u) {
            continue;
        }
        const u8 type = static_cast<u8>(order.type);
        if (type > static_cast<u8>(SimOrderType::Hold)) {
            continue;
        }
        const u32 unit = order.unit;
        orderType_[unit] = type;
        if (order.type == SimOrderType::Move) {
            orderX_[unit] = order.x;
            orderZ_[unit] = order.z;
            target_[unit] = kInvalidUnit;
        } else if (order.type == SimOrderType::Attack) {
            orderTarget_[unit] = order.target;
            target_[unit] = kInvalidUnit;
            retargetTimer_[unit] = 0.0f;
        } else {
            target_[unit] = kInvalidUnit;
            retargetTimer_[unit] = 0.0f;
        }
        ++stats_.ordersApplied;
    }
    orderCount_ = 0u;
}

bool SimWorld::spawnProjectile(u8 team, f32 x, f32 z, u32 target, f32 damage,
                               f32 range) noexcept
{
    if (projectileCount_ >= config_.maxProjectiles || target >= unitCount_ ||
        alive_[target] == 0u || team_[target] == team) {
        return false;
    }
    const f32 dx = posX_[target] - x;
    const f32 dz = posZ_[target] - z;
    const f32 len = std::sqrt(dx * dx + dz * dz);
    if (len < 1.0e-4f) {
        return false;
    }
    const f32 dirX = dx / len;
    const f32 dirZ = dz / len;
    const u32 p = projectileCount_++;
    projX_[p] = x + dirX * 0.5f;
    projZ_[p] = z + dirZ * 0.5f;
    projVx_[p] = dirX * config_.projectileSpeed;
    projVz_[p] = dirZ * config_.projectileSpeed;
    projLife_[p] = range / config_.projectileSpeed + kCoverageSlack;
    projDamage_[p] = damage;
    projHit_[p] = kInvalidUnit;
    projTeam_[p] = team;
    return true;
}

void SimWorld::parallelTick(u32 workerId) noexcept
{
    if (workerId >= threadCount_) {
        return;
    }
    const f32 dt = kFixedTimestep;
    const f32 lose2 = config_.loseRange * config_.loseRange;
    const f32 fire2 = config_.fireRange * config_.fireRange;
    const f32 stop2 = config_.stopRange * config_.stopRange;
    const f32 leash2 = config_.leashRadius * config_.leashRadius;
    const f32 sep = config_.separationRadius;
    const f32 sep2 = sep * sep;

    // Phase A: unit decisions. Read-only snapshot of positions/teams/hash;
    // every unit writes only its own arrays.
    const u32 uBegin = static_cast<u32>((static_cast<u64>(workerId) * unitCount_) /
                                        threadCount_);
    const u32 uEnd = static_cast<u32>((static_cast<u64>(workerId + 1u) * unitCount_) /
                                      threadCount_);
    for (u32 i = uBegin; i < uEnd; ++i) {
        if (alive_[i] == 0u) {
            continue;
        }
        fireTarget_[i] = kInvalidUnit;
        if (cooldown_[i] > 0.0f) {
            cooldown_[i] -= dt;
            if (cooldown_[i] < 0.0f) {
                cooldown_[i] = 0.0f;
            }
        }
        if (retargetTimer_[i] > 0.0f) {
            retargetTimer_[i] -= dt;
            if (retargetTimer_[i] < 0.0f) {
                retargetTimer_[i] = 0.0f;
            }
        }
        const f32 x = posX_[i];
        const f32 z = posZ_[i];
        const u8 team = team_[i];
        SimOrderType orderType = static_cast<SimOrderType>(orderType_[i]);
        if (orderType == SimOrderType::Attack) {
            const u32 orderT = orderTarget_[i];
            if (orderT >= unitCount_ || alive_[orderT] == 0u || team_[orderT] == team) {
                orderType = SimOrderType::Auto;
                orderType_[i] = static_cast<u8>(orderType);
            }
        }
        u32 target = target_[i];
        bool targetValid = target < unitCount_ && alive_[target] != 0u &&
                           team_[target] != team;
        if (targetValid) {
            const f32 dx = posX_[target] - x;
            const f32 dz = posZ_[target] - z;
            if (dx * dx + dz * dz > lose2) {
                targetValid = false;
            }
        }
        if (orderType == SimOrderType::Attack) {
            const u32 orderT = orderTarget_[i];
            target = orderT;
            targetValid = orderT < unitCount_ && alive_[orderT] != 0u &&
                          team_[orderT] != team;
        } else if (orderType == SimOrderType::Move) {
            target = kInvalidUnit;
            targetValid = false;
        } else if (orderType == SimOrderType::Auto || orderType == SimOrderType::Hold) {
            if (!targetValid || retargetTimer_[i] <= 0.0f) {
                const u32 found = findNearestEnemy(team, x, z, config_.acquireRange);
                if (found != kInvalidUnit) {
                    target = found;
                    targetValid = true;
                    retargetTimer_[i] =
                        config_.retargetInterval * (0.75f + 0.5f * hash01(i ^ 0x55AA55u,
                                                                           config_.seed));
                } else {
                    target = kInvalidUnit;
                    targetValid = false;
                    retargetTimer_[i] = 0.2f;
                }
            }
        }
        target_[i] = targetValid ? target : kInvalidUnit;

        f32 vx = 0.0f;
        f32 vz = 0.0f;
        if (orderType == SimOrderType::Move) {
            const f32 dx = orderX_[i] - x;
            const f32 dz = orderZ_[i] - z;
            const f32 d2 = dx * dx + dz * dz;
            if (d2 <= 0.25f) {
                orderType_[i] = static_cast<u8>(SimOrderType::Auto);
                retargetTimer_[i] = 0.0f;
            } else {
                const f32 inv = 1.0f / std::sqrt(d2);
                vx = dx * inv * config_.unitSpeed;
                vz = dz * inv * config_.unitSpeed;
            }
        } else if (orderType == SimOrderType::Hold) {
            vx = 0.0f;
            vz = 0.0f;
        } else if (orderType == SimOrderType::Attack) {
            if (targetValid) {
                const f32 dx = posX_[target] - x;
                const f32 dz = posZ_[target] - z;
                const f32 d2 = dx * dx + dz * dz;
                if (d2 > stop2) {
                    const f32 inv = 1.0f / std::sqrt(d2);
                    vx = dx * inv * config_.unitSpeed;
                    vz = dz * inv * config_.unitSpeed;
                }
            }
        } else {
            const f32 hdx = homeX_[i] - x;
            const f32 hdz = homeZ_[i] - z;
            const f32 home2 = hdx * hdx + hdz * hdz;
            if (home2 > leash2) {
                const f32 inv = 1.0f / std::sqrt(home2);
                vx = hdx * inv * config_.unitSpeed;
                vz = hdz * inv * config_.unitSpeed;
            } else if (targetValid) {
                const f32 dx = posX_[target] - x;
                const f32 dz = posZ_[target] - z;
                const f32 d2 = dx * dx + dz * dz;
                if (d2 > stop2) {
                    const f32 inv = 1.0f / std::sqrt(d2);
                    vx = dx * inv * config_.unitSpeed;
                    vz = dz * inv * config_.unitSpeed;
                }
            } else if (home2 > 1.0f) {
                const f32 inv = 1.0f / std::sqrt(home2);
                vx = hdx * inv * config_.unitSpeed;
                vz = hdz * inv * config_.unitSpeed;
            }
        }

        if (targetValid && cooldown_[i] <= 0.0f) {
            const f32 dx = posX_[target] - x;
            const f32 dz = posZ_[target] - z;
            if (dx * dx + dz * dz <= fire2) {
                fireTarget_[i] = target;
                cooldown_[i] = fireIntervalPerUnit_[i];
            }
        }

        // Simple separation collision: push away from neighbours within
        // separationRadius. The sum order is fixed by cell then unit index.
        f32 px = 0.0f;
        f32 pz = 0.0f;
        if (sep2 > 0.0f) {
            i32 minCx =
                static_cast<i32>(std::floor((x - sep - config_.minX) * invCellSize_));
            i32 maxCx =
                static_cast<i32>(std::floor((x + sep - config_.minX) * invCellSize_));
            i32 minCz =
                static_cast<i32>(std::floor((z - sep - config_.minZ) * invCellSize_));
            i32 maxCz =
                static_cast<i32>(std::floor((z + sep - config_.minZ) * invCellSize_));
            if (minCx < 0) minCx = 0;
            if (minCz < 0) minCz = 0;
            if (maxCx >= static_cast<i32>(gridWidth_)) maxCx = static_cast<i32>(gridWidth_) - 1;
            if (maxCz >= static_cast<i32>(gridHeight_)) maxCz = static_cast<i32>(gridHeight_) - 1;
            for (i32 cz = minCz; cz <= maxCz; ++cz) {
                const u32 row = static_cast<u32>(cz) * gridWidth_;
                for (i32 cx = minCx; cx <= maxCx; ++cx) {
                    const u32 cell = row + static_cast<u32>(cx);
                    const u32 start = cellStart_[cell];
                    const u32 end = cellStart_[cell + 1u];
                    for (u32 k = start; k < end; ++k) {
                        const u32 j = cellItems_[k];
                        if (j == i || alive_[j] == 0u) {
                            continue;
                        }
                        const f32 dx = x - posX_[j];
                        const f32 dz = z - posZ_[j];
                        const f32 d2 = dx * dx + dz * dz;
                        if (d2 <= 0.0f) {
                            if (j < i) {
                                px += sep * 0.25f;
                            } else {
                                px -= sep * 0.25f;
                            }
                        } else if (d2 < sep2) {
                            const f32 d = std::sqrt(d2);
                            const f32 overlap = sep - d;
                            px += (dx / d) * overlap;
                            pz += (dz / d) * overlap;
                        }
                    }
                }
            }
        }
        velX_[i] = vx;
        velZ_[i] = vz;
        pushX_[i] = px;
        pushZ_[i] = pz;
    }

    // Phase B: projectile integration and hit lookup on the same snapshot.
    const u32 pBegin = static_cast<u32>((static_cast<u64>(workerId) * projectileCount_) /
                                        threadCount_);
    const u32 pEnd = static_cast<u32>((static_cast<u64>(workerId + 1u) * projectileCount_) /
                                      threadCount_);
    const f32 hitRadius = config_.projectileHitRadius;
    const f32 hit2 = hitRadius * hitRadius;
    for (u32 p = pBegin; p < pEnd; ++p) {
        projHit_[p] = kInvalidUnit;
        const f32 nx = projX_[p] + projVx_[p] * dt;
        const f32 nz = projZ_[p] + projVz_[p] * dt;
        projX_[p] = nx;
        projZ_[p] = nz;
        projLife_[p] -= dt;
        if (projLife_[p] <= 0.0f) {
            continue;
        }
        const u8 team = projTeam_[p];
        i32 minCx = static_cast<i32>(std::floor((nx - hitRadius - config_.minX) * invCellSize_));
        i32 maxCx = static_cast<i32>(std::floor((nx + hitRadius - config_.minX) * invCellSize_));
        i32 minCz = static_cast<i32>(std::floor((nz - hitRadius - config_.minZ) * invCellSize_));
        i32 maxCz = static_cast<i32>(std::floor((nz + hitRadius - config_.minZ) * invCellSize_));
        if (minCx < 0) minCx = 0;
        if (minCz < 0) minCz = 0;
        if (maxCx >= static_cast<i32>(gridWidth_)) maxCx = static_cast<i32>(gridWidth_) - 1;
        if (maxCz >= static_cast<i32>(gridHeight_)) maxCz = static_cast<i32>(gridHeight_) - 1;
        u32 best = kInvalidUnit;
        for (i32 cz = minCz; cz <= maxCz; ++cz) {
            const u32 row = static_cast<u32>(cz) * gridWidth_;
            for (i32 cx = minCx; cx <= maxCx; ++cx) {
                const u32 cell = row + static_cast<u32>(cx);
                const u32 start = cellStart_[cell];
                const u32 end = cellStart_[cell + 1u];
                for (u32 k = start; k < end; ++k) {
                    const u32 j = cellItems_[k];
                    if (alive_[j] == 0u || team_[j] == team) {
                        continue;
                    }
                    const f32 dx = posX_[j] - nx;
                    const f32 dz = posZ_[j] - nz;
                    if (dx * dx + dz * dz <= hit2 && (best == kInvalidUnit || j < best)) {
                        best = j;
                    }
                }
            }
        }
        projHit_[p] = best;
    }
}

void SimWorld::dispatchParallel() noexcept
{
    if (workerCount_ == 0u) {
        parallelTick(0u);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        doneCount_ = 0u;
        ++generation_;
    }
    cvStart_.notify_all();
    parallelTick(0u);
    std::unique_lock<std::mutex> lock(mutex_);
    cvDone_.wait(lock, [this] { return doneCount_ >= workerCount_; });
}

void SimWorld::serialAfterParallel(u32 oldProjectileCount) noexcept
{
    const f32 dt = kFixedTimestep;

    // Apply projectile damage in stable projectile order and compact survivors.
    u32 write = 0u;
    for (u32 p = 0u; p < oldProjectileCount; ++p) {
        const u32 hit = projHit_[p];
        bool removed = false;
        if (hit != kInvalidUnit) {
            if (hit < unitCount_ && alive_[hit] != 0u) {
                hp_[hit] -= projDamage_[p];
                ++stats_.hits;
                if (hp_[hit] <= 0.0f) {
                    hp_[hit] = 0.0f;
                    alive_[hit] = 0u;
                    respawnTimer_[hit] = config_.respawnDelay;
                    ++stats_.deaths;
                    --aliveUnits_;
                }
            }
            removed = true;
        } else if (projLife_[p] <= 0.0f) {
            removed = true;
        }
        if (!removed) {
            if (write != p) {
                projX_[write] = projX_[p];
                projZ_[write] = projZ_[p];
                projVx_[write] = projVx_[p];
                projVz_[write] = projVz_[p];
                projLife_[write] = projLife_[p];
                projDamage_[write] = projDamage_[p];
                projTeam_[write] = projTeam_[p];
                projHit_[write] = kInvalidUnit;
            }
            ++write;
        }
    }
    projectileCount_ = write;

    // Integrate living units, advance respawn timers and respawn dead units.
    for (u32 i = 0u; i < unitCount_; ++i) {
        if (alive_[i] == 0u) {
            respawnTimer_[i] -= dt;
            if (respawnTimer_[i] <= 0.0f) {
                alive_[i] = 1u;
                hp_[i] = config_.unitHp;
                posX_[i] = homeX_[i];
                posZ_[i] = homeZ_[i];
                velX_[i] = 0.0f;
                velZ_[i] = 0.0f;
                pushX_[i] = 0.0f;
                pushZ_[i] = 0.0f;
                target_[i] = kInvalidUnit;
                fireTarget_[i] = kInvalidUnit;
                orderTarget_[i] = kInvalidUnit;
                orderType_[i] = static_cast<u8>(SimOrderType::Auto);
                respawnTimer_[i] = 0.0f;
                retargetTimer_[i] = 0.0f;
                cooldown_[i] = fireIntervalPerUnit_[i] * 0.5f;
                ++aliveUnits_;
                ++stats_.respawns;
            }
            continue;
        }
        f32 nx = posX_[i] + velX_[i] * dt + pushX_[i] * 0.5f;
        f32 nz = posZ_[i] + velZ_[i] * dt + pushZ_[i] * 0.5f;
        if (nx < config_.minX) nx = config_.minX;
        if (nx > config_.maxX) nx = config_.maxX;
        if (nz < config_.minZ) nz = config_.minZ;
        if (nz > config_.maxZ) nz = config_.maxZ;
        posX_[i] = nx;
        posZ_[i] = nz;
    }

    // Spawn shots from unit fire requests in ascending unit order.
    for (u32 i = 0u; i < unitCount_; ++i) {
        const u32 target = fireTarget_[i];
        fireTarget_[i] = kInvalidUnit;
        if (target == kInvalidUnit || alive_[i] == 0u) {
            continue;
        }
        if (spawnProjectile(team_[i], posX_[i], posZ_[i], target, config_.unitDamage,
                            config_.fireRange)) {
            ++stats_.shotsFired;
        }
    }

    // Machines fire at the nearest enemy in range (fixed machine order).
    for (u32 m = 0u; m < machineCount_; ++m) {
        if (machineCooldown_[m] > 0.0f) {
            machineCooldown_[m] -= dt;
            if (machineCooldown_[m] < 0.0f) {
                machineCooldown_[m] = 0.0f;
            }
        }
        if (machineCooldown_[m] <= 0.0f) {
            const u32 target = findNearestEnemy(machineTeam_[m], machineX_[m], machineZ_[m],
                                                machineRange_[m]);
            if (target != kInvalidUnit &&
                spawnProjectile(machineTeam_[m], machineX_[m], machineZ_[m], target,
                                machineDamage_[m], machineRange_[m])) {
                machineCooldown_[m] = machineInterval_[m];
                ++stats_.shotsFired;
            }
        }
    }

    stats_.aliveUnits = aliveUnits_;
    stats_.activeProjectiles = projectileCount_;
    stats_.activeMachines = machineCount_;
}

void SimWorld::step() noexcept
{
    if (!initialized_) {
        return;
    }
    applyOrders();
    rebuildHash();
    const u32 oldProjectileCount = projectileCount_;
    dispatchParallel();
    serialAfterParallel(oldProjectileCount);
    ++stats_.tick;
}

void SimWorld::startWorkers() noexcept
{
    const u32 wanted = threadCount_ > 1u ? threadCount_ - 1u : 0u;
    if (wanted == 0u || wanted > kMaxSimThreads - 1u) {
        workerCount_ = 0u;
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_ = false;
        generation_ = 0u;
        doneCount_ = 0u;
        workerCount_ = wanted;
    }
    for (u32 i = 0u; i < wanted; ++i) {
        workers_[i] = std::thread(&SimWorld::workerMain, this, i + 1u);
    }
}

void SimWorld::stopWorkers() noexcept
{
    if (workerCount_ == 0u) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_ = true;
        ++generation_;
    }
    cvStart_.notify_all();
    for (u32 i = 0u; i < workerCount_; ++i) {
        if (workers_[i].joinable()) {
            workers_[i].join();
        }
        workers_[i] = std::thread();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_ = false;
        workerCount_ = 0u;
        doneCount_ = 0u;
        generation_ = 0u;
    }
}

void SimWorld::workerMain(u32 workerId) noexcept
{
    u32 seen = 0u;
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cvStart_.wait(lock, [this, seen] { return quit_ || generation_ != seen; });
            if (quit_) {
                return;
            }
            seen = generation_;
        }
        parallelTick(workerId);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++doneCount_;
            if (doneCount_ >= workerCount_) {
                cvDone_.notify_one();
            }
        }
    }
}

void SimWorld::setThreadCount(u32 count) noexcept
{
    if (count < 1u) {
        count = 1u;
    }
    if (count > kMaxSimThreads) {
        count = kMaxSimThreads;
    }
    if (!initialized_) {
        threadCount_ = count;
        return;
    }
    if (count == threadCount_) {
        return;
    }
    stopWorkers();
    threadCount_ = count;
    if (threadCount_ > 1u) {
        startWorkers();
    }
}

u32 SimWorld::queryUnitsInRadius(f32 x, f32 z, f32 radius, u32 *outIndices,
                                 u32 capacity) const noexcept
{
    if (!initialized_ || radius < 0.0f || outIndices == nullptr || capacity == 0u ||
        unitCount_ == 0u) {
        return 0u;
    }
    const f32 radius2 = radius * radius;
    i32 minCx = static_cast<i32>(std::floor((x - radius - config_.minX) * invCellSize_));
    i32 maxCx = static_cast<i32>(std::floor((x + radius - config_.minX) * invCellSize_));
    i32 minCz = static_cast<i32>(std::floor((z - radius - config_.minZ) * invCellSize_));
    i32 maxCz = static_cast<i32>(std::floor((z + radius - config_.minZ) * invCellSize_));
    if (minCx < 0) minCx = 0;
    if (minCz < 0) minCz = 0;
    if (maxCx >= static_cast<i32>(gridWidth_)) maxCx = static_cast<i32>(gridWidth_) - 1;
    if (maxCz >= static_cast<i32>(gridHeight_)) maxCz = static_cast<i32>(gridHeight_) - 1;
    if (minCx > maxCx || minCz > maxCz) {
        return 0u;
    }
    u32 count = 0u;
    for (i32 cz = minCz; cz <= maxCz && count < capacity; ++cz) {
        const u32 row = static_cast<u32>(cz) * gridWidth_;
        for (i32 cx = minCx; cx <= maxCx && count < capacity; ++cx) {
            const u32 cell = row + static_cast<u32>(cx);
            const u32 start = cellStart_[cell];
            const u32 end = cellStart_[cell + 1u];
            for (u32 k = start; k < end && count < capacity; ++k) {
                const u32 j = cellItems_[k];
                if (alive_[j] == 0u) {
                    continue;
                }
                const f32 dx = posX_[j] - x;
                const f32 dz = posZ_[j] - z;
                if (dx * dx + dz * dz <= radius2) {
                    outIndices[count++] = j;
                }
            }
        }
    }
    return count;
}

f32 SimWorld::unitX(u32 unit) const noexcept
{
    return unit < unitCount_ ? posX_[unit] : 0.0f;
}

f32 SimWorld::unitZ(u32 unit) const noexcept
{
    return unit < unitCount_ ? posZ_[unit] : 0.0f;
}

f32 SimWorld::unitHp(u32 unit) const noexcept
{
    return unit < unitCount_ ? hp_[unit] : 0.0f;
}

u8 SimWorld::unitTeam(u32 unit) const noexcept
{
    return unit < unitCount_ ? team_[unit] : 0u;
}

bool SimWorld::unitAlive(u32 unit) const noexcept
{
    return unit < unitCount_ && alive_[unit] != 0u;
}

SimOrderType SimWorld::unitOrderType(u32 unit) const noexcept
{
    if (unit >= unitCount_) {
        return SimOrderType::Auto;
    }
    return static_cast<SimOrderType>(orderType_[unit]);
}

f32 SimWorld::projectileX(u32 projectile) const noexcept
{
    return projectile < projectileCount_ ? projX_[projectile] : 0.0f;
}

f32 SimWorld::projectileZ(u32 projectile) const noexcept
{
    return projectile < projectileCount_ ? projZ_[projectile] : 0.0f;
}

namespace {

bool sameBytes(const void *a, const void *b, usize bytes) noexcept
{
    return bytes == 0u || std::memcmp(a, b, bytes) == 0;
}

u64 fnvBytes(u64 h, const void *data, usize bytes) noexcept
{
    const u8 *p = static_cast<const u8 *>(data);
    for (usize i = 0u; i < bytes; ++i) {
        h ^= static_cast<u64>(p[i]);
        h *= 1099511628211ull;
    }
    return h;
}

template <typename T>
u64 fnvRange(u64 h, const std::vector<T> &v, u32 count) noexcept
{
    return fnvBytes(h, v.data(), static_cast<usize>(count) * sizeof(T));
}

template <typename T>
bool sameRange(const std::vector<T> &a, const std::vector<T> &b, u32 count) noexcept
{
    if (a.size() < count || b.size() < count) {
        return false;
    }
    return sameBytes(a.data(), b.data(), static_cast<usize>(count) * sizeof(T));
}

u64 fnvScalar(u64 h, const void *value, usize bytes) noexcept
{
    return fnvBytes(h, value, bytes);
}

} // namespace

bool SimWorld::bitIdentical(const SimWorld &other) const noexcept
{
    if (initialized_ != other.initialized_ || unitCount_ != other.unitCount_ ||
        aliveUnits_ != other.aliveUnits_ || projectileCount_ != other.projectileCount_ ||
        machineCount_ != other.machineCount_ || orderCount_ != other.orderCount_ ||
        gridWidth_ != other.gridWidth_ || gridHeight_ != other.gridHeight_) {
        return false;
    }
    if (!initialized_) {
        return true;
    }
    const u32 u = unitCount_;
    if (!sameRange(posX_, other.posX_, u) || !sameRange(posZ_, other.posZ_, u) ||
        !sameRange(velX_, other.velX_, u) || !sameRange(velZ_, other.velZ_, u) ||
        !sameRange(pushX_, other.pushX_, u) || !sameRange(pushZ_, other.pushZ_, u) ||
        !sameRange(hp_, other.hp_, u) || !sameRange(homeX_, other.homeX_, u) ||
        !sameRange(homeZ_, other.homeZ_, u) || !sameRange(orderX_, other.orderX_, u) ||
        !sameRange(orderZ_, other.orderZ_, u) || !sameRange(cooldown_, other.cooldown_, u) ||
        !sameRange(fireIntervalPerUnit_, other.fireIntervalPerUnit_, u) ||
        !sameRange(retargetTimer_, other.retargetTimer_, u) ||
        !sameRange(respawnTimer_, other.respawnTimer_, u) ||
        !sameRange(target_, other.target_, u) || !sameRange(fireTarget_, other.fireTarget_, u) ||
        !sameRange(orderTarget_, other.orderTarget_, u) || !sameRange(team_, other.team_, u) ||
        !sameRange(alive_, other.alive_, u) || !sameRange(orderType_, other.orderType_, u)) {
        return false;
    }
    const u32 p = projectileCount_;
    if (!sameRange(projX_, other.projX_, p) || !sameRange(projZ_, other.projZ_, p) ||
        !sameRange(projVx_, other.projVx_, p) || !sameRange(projVz_, other.projVz_, p) ||
        !sameRange(projLife_, other.projLife_, p) ||
        !sameRange(projDamage_, other.projDamage_, p) ||
        !sameRange(projHit_, other.projHit_, p) || !sameRange(projTeam_, other.projTeam_, p)) {
        return false;
    }
    const u32 m = machineCount_;
    if (!sameRange(machineX_, other.machineX_, m) ||
        !sameRange(machineZ_, other.machineZ_, m) ||
        !sameRange(machineRange_, other.machineRange_, m) ||
        !sameRange(machineInterval_, other.machineInterval_, m) ||
        !sameRange(machineDamage_, other.machineDamage_, m) ||
        !sameRange(machineCooldown_, other.machineCooldown_, m) ||
        !sameRange(machineTeam_, other.machineTeam_, m)) {
        return false;
    }
    if (orderCount_ > 0u &&
        !sameBytes(orders_.data(), other.orders_.data(),
                   static_cast<usize>(orderCount_) * sizeof(SimOrder))) {
        return false;
    }
    return std::memcmp(&stats_, &other.stats_, sizeof(SimStats)) == 0;
}

u64 SimWorld::stateHash() const noexcept
{
    u64 h = 1469598103934665603ull;
    if (!initialized_) {
        return h;
    }
    const u32 u = unitCount_;
    h = fnvScalar(h, &u, sizeof(u));
    h = fnvScalar(h, &aliveUnits_, sizeof(aliveUnits_));
    h = fnvScalar(h, &projectileCount_, sizeof(projectileCount_));
    h = fnvScalar(h, &machineCount_, sizeof(machineCount_));
    h = fnvScalar(h, &orderCount_, sizeof(orderCount_));
    h = fnvScalar(h, &stats_, sizeof(stats_));
    h = fnvRange(h, posX_, u);
    h = fnvRange(h, posZ_, u);
    h = fnvRange(h, velX_, u);
    h = fnvRange(h, velZ_, u);
    h = fnvRange(h, pushX_, u);
    h = fnvRange(h, pushZ_, u);
    h = fnvRange(h, hp_, u);
    h = fnvRange(h, homeX_, u);
    h = fnvRange(h, homeZ_, u);
    h = fnvRange(h, orderX_, u);
    h = fnvRange(h, orderZ_, u);
    h = fnvRange(h, cooldown_, u);
    h = fnvRange(h, fireIntervalPerUnit_, u);
    h = fnvRange(h, retargetTimer_, u);
    h = fnvRange(h, respawnTimer_, u);
    h = fnvRange(h, target_, u);
    h = fnvRange(h, fireTarget_, u);
    h = fnvRange(h, orderTarget_, u);
    h = fnvRange(h, team_, u);
    h = fnvRange(h, alive_, u);
    h = fnvRange(h, orderType_, u);
    const u32 p = projectileCount_;
    h = fnvRange(h, projX_, p);
    h = fnvRange(h, projZ_, p);
    h = fnvRange(h, projVx_, p);
    h = fnvRange(h, projVz_, p);
    h = fnvRange(h, projLife_, p);
    h = fnvRange(h, projDamage_, p);
    h = fnvRange(h, projHit_, p);
    h = fnvRange(h, projTeam_, p);
    const u32 m = machineCount_;
    h = fnvRange(h, machineX_, m);
    h = fnvRange(h, machineZ_, m);
    h = fnvRange(h, machineRange_, m);
    h = fnvRange(h, machineInterval_, m);
    h = fnvRange(h, machineDamage_, m);
    h = fnvRange(h, machineCooldown_, m);
    h = fnvRange(h, machineTeam_, m);
    if (orderCount_ > 0u) {
        h = fnvBytes(h, orders_.data(), static_cast<usize>(orderCount_) * sizeof(SimOrder));
    }
    return h;
}

usize SimWorld::memoryBytes() const noexcept
{
    usize total = sizeof(*this);
    auto add = [&total](const auto &v) {
        total += static_cast<usize>(v.capacity()) * sizeof(v[0]);
    };
    add(posX_);
    add(posZ_);
    add(velX_);
    add(velZ_);
    add(pushX_);
    add(pushZ_);
    add(hp_);
    add(homeX_);
    add(homeZ_);
    add(orderX_);
    add(orderZ_);
    add(cooldown_);
    add(fireIntervalPerUnit_);
    add(retargetTimer_);
    add(respawnTimer_);
    add(target_);
    add(fireTarget_);
    add(orderTarget_);
    add(team_);
    add(alive_);
    add(orderType_);
    add(projX_);
    add(projZ_);
    add(projVx_);
    add(projVz_);
    add(projLife_);
    add(projDamage_);
    add(projHit_);
    add(projTeam_);
    add(machineX_);
    add(machineZ_);
    add(machineRange_);
    add(machineInterval_);
    add(machineDamage_);
    add(machineCooldown_);
    add(machineTeam_);
    add(cellCounts_);
    add(cellStart_);
    add(cellItems_);
    add(cellOf_);
    add(orders_);
    return total;
}

} // namespace apex::sim
