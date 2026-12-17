// ApexNavCheck: headless deterministic navigation check and benchmark.
//
// Checks:
// - grid from static colliders: blocked cells, walkable cells, slope cells
// - simple navmesh components from connected regions (two islands unreachable)
// - deterministic A* with binary heap and line-of-sight smoothing
// - agent path following around an obstacle, unreachable target, pending queue,
//   maximum agent count and zero allocations in the fixed step
// - 256 agents around an obstacle without overlap, bit-identical determinism
// - grid build time, path query time and step time

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <vector>

#include "nav/navigation.h"
#include "physics/physics_world.h"

#pragma GCC diagnostic ignored "-Wmismatched-new-delete"

namespace {

std::atomic<bool> g_countAllocations{false};
std::atomic<unsigned long long> g_allocations{0};

struct AllocHeader {
    void *raw = nullptr;
};

void *navAlloc(std::size_t size, std::size_t alignment)
{
    if (g_countAllocations.load(std::memory_order_relaxed)) {
        g_allocations.fetch_add(1u, std::memory_order_relaxed);
    }
    if (size == 0u) {
        size = 1u;
    }
    if (alignment < alignof(AllocHeader)) {
        alignment = alignof(AllocHeader);
    }
    void *raw = std::malloc(size + alignment + sizeof(AllocHeader));
    if (raw == nullptr) {
        std::abort();
    }
    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(raw) + sizeof(AllocHeader);
    const std::uintptr_t aligned = (base + alignment - 1u) & ~(alignment - 1u);
    auto *header = reinterpret_cast<AllocHeader *>(aligned - sizeof(AllocHeader));
    header->raw = raw;
    return reinterpret_cast<void *>(aligned);
}

void navFree(void *p) noexcept
{
    if (p == nullptr) {
        return;
    }
    auto *header = reinterpret_cast<AllocHeader *>(reinterpret_cast<std::uintptr_t>(p) -
                                                   sizeof(AllocHeader));
    std::free(header->raw);
}

} // namespace

void *operator new(std::size_t size) { return navAlloc(size, alignof(std::max_align_t)); }
void *operator new[](std::size_t size) { return navAlloc(size, alignof(std::max_align_t)); }
void *operator new(std::size_t size, std::align_val_t alignment)
{
    return navAlloc(size, static_cast<std::size_t>(alignment));
}
void *operator new[](std::size_t size, std::align_val_t alignment)
{
    return navAlloc(size, static_cast<std::size_t>(alignment));
}
void operator delete(void *p) noexcept { navFree(p); }
void operator delete[](void *p) noexcept { navFree(p); }
void operator delete(void *p, std::size_t) noexcept { navFree(p); }
void operator delete[](void *p, std::size_t) noexcept { navFree(p); }
void operator delete(void *p, std::align_val_t) noexcept { navFree(p); }
void operator delete[](void *p, std::align_val_t) noexcept { navFree(p); }
void operator delete(void *p, std::size_t, std::align_val_t) noexcept { navFree(p); }
void operator delete[](void *p, std::size_t, std::align_val_t) noexcept { navFree(p); }

namespace {

using namespace apex;
using namespace apex::nav;
using namespace apex::physics;

u32 gChecks = 0u;
u32 gFailures = 0u;

void check(bool condition, const char *name) noexcept
{
    ++gChecks;
    if (!condition) {
        ++gFailures;
        std::printf("FAIL: %s\n", name);
    }
}

bool near(f32 a, f32 b, f32 eps) noexcept
{
    return std::fabs(a - b) <= eps;
}

bool sameVec(Vec3 a, Vec3 b) noexcept
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

BodyId addStatic(PhysicsWorld &world, const Shape &shape, Vec3 position,
                 Quat rotation = Quat(0.0f, 0.0f, 0.0f, 1.0f)) noexcept
{
    BodyDesc desc;
    desc.type = BodyType::Static;
    desc.shape = shape;
    desc.position = position;
    desc.rotation = rotation;
    desc.friction = 0.8f;
    return world.addBody(desc);
}

NavConfig corridorConfig() noexcept
{
    NavConfig config;
    config.grid.origin = Vec3(-6.0f, -2.0f, -6.0f);
    config.grid.topY = 6.0f;
    config.grid.maxSurfaceY = 2.0f;
    config.grid.width = 24u;
    config.grid.depth = 24u;
    config.grid.cellSize = 0.5f;
    config.grid.agentRadius = 0.35f;
    config.grid.agentHeight = 1.8f;
    config.grid.stepHeight = 0.25f;
    config.grid.maxSlopeDegrees = 45.0f;
    config.maxAgents = 32u;
    config.maxPathPoints = 64u;
    config.maxPendingRequests = 8u;
    config.maxRequestsPerStep = 2u;
    config.separationIterations = 3u;
    config.separationWeight = 2.0f;
    config.neighborMargin = 0.1f;
    config.waypointTolerance = 0.15f;
    config.slopeCostMultiplier = 1.25f;
    return config;
}

void setupCorridorWorld(PhysicsWorld &world) noexcept
{
    PhysicsConfig physicsConfig;
    physicsConfig.gravity = Vec3(0.0f, 0.0f, 0.0f);
    (void)world.init(physicsConfig);
    world.reserve(32u);
    (void)addStatic(world, Shape::box(Vec3(8.0f, 0.5f, 8.0f)), Vec3(0.0f, -0.5f, 0.0f));
    (void)addStatic(world, Shape::box(Vec3(5.0f, 1.5f, 0.25f)), Vec3(0.0f, 1.5f, -3.25f));
    (void)addStatic(world, Shape::box(Vec3(5.0f, 1.5f, 0.25f)), Vec3(0.0f, 1.5f, 3.25f));
    (void)addStatic(world, Shape::box(Vec3(1.0f, 1.5f, 1.0f)), Vec3(0.0f, 1.5f, 0.0f));
}

bool outsideObstacle(Vec3 p, f32 radius, f32 halfX, f32 halfZ) noexcept
{
    const f32 cx = clampf(p.x, -halfX, halfX);
    const f32 cz = clampf(p.z, -halfZ, halfZ);
    const f32 dx = p.x - cx;
    const f32 dz = p.z - cz;
    const f32 minDist = std::fmax(0.0f, radius - 0.01f);
    return dx * dx + dz * dz >= minDist * minDist;
}

void testGridNavMeshAndSlopes() noexcept
{
    PhysicsWorld world;
    setupCorridorWorld(world);
    NavConfig config = corridorConfig();
    NavWorld nav;
    check(nav.build(world, config), "grid build from physics world");
    const NavGrid &grid = nav.grid();
    check(grid.width() == 24u && grid.depth() == 24u && grid.cellCount() == 24u * 24u,
          "grid dimensions");
    check(grid.blockedCellCount() > 0u && grid.walkableCellCount() > 0u,
          "grid has blocked and walkable cells");
    check(grid.blockedCellCount() + grid.walkableCellCount() == grid.cellCount(),
          "grid cell counts sum");
    check(grid.slopeCellCount() == 0u, "flat corridor has no slope cells");

    u32 obstacleCell = 0u;
    check(grid.worldToCell(Vec3(0.0f, 0.0f, 0.0f), obstacleCell),
          "obstacle cell is inside grid");
    check(grid.cells()[obstacleCell].type == NavCellType::Blocked,
          "obstacle footprint is blocked");
    u32 openCell = 0u;
    check(grid.worldToCell(Vec3(-4.0f, 0.0f, 0.0f), openCell) &&
              grid.cells()[openCell].type == NavCellType::Walkable,
          "corridor start cell is walkable");
    check(!grid.isWalkableAt(Vec3(0.0f, 0.0f, 0.0f)), "obstacle centre not walkable");
    check(!grid.isWalkableAt(Vec3(100.0f, 0.0f, 0.0f)), "outside grid not walkable");

    const NavMesh &mesh = nav.navMesh();
    check(mesh.componentCount() == 1u, "corridor navmesh has one component");
    check(static_cast<u32>(mesh.cells().size()) == grid.walkableCellCount(),
          "navmesh lists all walkable cells");
    check(mesh.component(0u) != nullptr && mesh.component(0u)->cellCount == grid.walkableCellCount(),
          "navmesh component cell count");
    bool componentsValid = true;
    for (const NavCell &cell : grid.cells()) {
        if (cell.type != NavCellType::Blocked &&
            (cell.component >= mesh.componentCount() || cell.component == 0xFFFFFFFFu)) {
            componentsValid = false;
        }
    }
    check(componentsValid, "walkable cells map to navmesh component");

    Vec3 pathA[64];
    Vec3 pathB[64];
    u32 countA = 0u;
    u32 countB = 0u;
    const Vec3 start(-4.0f, 0.0f, 0.0f);
    const Vec3 goal(4.0f, 0.0f, 0.0f);
    const bool foundA = nav.findPath(start, goal, pathA, 64u, countA);
    check(foundA && countA >= 2u && countA <= 6u, "corridor A* finds smoothed bypass");
    check(foundA && near(pathA[countA - 1u].x, goal.x, 0.01f) &&
              near(pathA[countA - 1u].z, goal.z, 0.01f),
          "smoothed path ends at goal");
    bool pathValid = true;
    bool pathAvoidsObstacle = true;
    bool pathTurnsAround = false;
    if (foundA && countA > 0u) {
        Vec3 previous = start;
        for (u32 i = 0u; i < countA; ++i) {
            if (!grid.isWalkableAt(pathA[i]) || !grid.lineOfSight(previous, pathA[i])) {
                pathValid = false;
            }
            if (!outsideObstacle(pathA[i], 0.3f, 1.0f, 1.0f)) {
                pathAvoidsObstacle = false;
            }
            if (std::fabs(pathA[i].z) > 1.0f) {
                pathTurnsAround = true;
            }
            previous = pathA[i];
        }
    }
    check(pathValid, "smoothed path segments have line of sight");
    check(pathAvoidsObstacle, "smoothed path avoids obstacle");
    check(pathTurnsAround, "bypass goes around obstacle side");

    const bool foundB = nav.findPath(start, goal, pathB, 64u, countB);
    bool deterministicPath = foundB && countA == countB;
    if (deterministicPath) {
        for (u32 i = 0u; i < countA; ++i) {
            if (!sameVec(pathA[i], pathB[i])) {
                deterministicPath = false;
                break;
            }
        }
    }
    check(deterministicPath, "A* and smoothing are deterministic");

    Vec3 blockedPath[8];
    u32 blockedCount = 0u;
    check(!nav.findPath(start, Vec3(0.0f, 0.0f, 0.0f), blockedPath, 8u, blockedCount) &&
              blockedCount == 0u,
          "blocked target is unreachable");
    check(!nav.findPath(start, Vec3(20.0f, 0.0f, 0.0f), blockedPath, 8u, blockedCount),
          "out-of-grid target is unreachable");

    // Two separate floors form two navmesh components with no path between them.
    PhysicsWorld islands;
    PhysicsConfig physicsConfig;
    physicsConfig.gravity = Vec3(0.0f, 0.0f, 0.0f);
    (void)islands.init(physicsConfig);
    (void)addStatic(islands, Shape::box(Vec3(2.0f, 0.5f, 2.0f)), Vec3(-4.0f, -0.5f, 0.0f));
    (void)addStatic(islands, Shape::box(Vec3(2.0f, 0.5f, 2.0f)), Vec3(4.0f, -0.5f, 0.0f));
    NavConfig islandConfig = config;
    islandConfig.grid.origin = Vec3(-8.0f, -2.0f, -8.0f);
    islandConfig.grid.width = 32u;
    islandConfig.grid.depth = 32u;
    islandConfig.maxAgents = 4u;
    islandConfig.maxPathPoints = 16u;
    islandConfig.maxPendingRequests = 4u;
    islandConfig.maxRequestsPerStep = 1u;
    NavWorld islandNav;
    check(islandNav.build(islands, islandConfig), "island nav grid build");
    check(islandNav.navMesh().componentCount() == 2u, "navmesh has two connected components");
    check(static_cast<u32>(islandNav.navMesh().cells().size()) ==
              islandNav.grid().walkableCellCount(),
          "island navmesh cell list matches grid");
    Vec3 islandPath[16];
    u32 islandCount = 0u;
    check(!islandNav.findPath(Vec3(-4.0f, 0.0f, 0.0f), Vec3(4.0f, 0.0f, 0.0f), islandPath, 16u,
                              islandCount) &&
              islandCount == 0u,
          "different components are unreachable");
    check(islandNav.findPath(Vec3(-4.0f, 0.0f, 0.0f), Vec3(-3.0f, 0.0f, 0.0f), islandPath, 16u,
                             islandCount) &&
              islandCount >= 1u,
          "same component path succeeds");

    // Gentle slope is walkable and flagged as slope.
    PhysicsWorld gentle;
    (void)gentle.init(physicsConfig);
    (void)addStatic(gentle, Shape::box(Vec3(10.0f, 0.5f, 10.0f)), Vec3(0.0f, -0.5f, 0.0f));
    (void)addStatic(gentle, Shape::box(Vec3(2.0f, 0.2f, 1.5f)), Vec3(0.0f, 1.0f, 0.0f),
                    quatFromAxisAngle(Vec3(0.0f, 0.0f, 1.0f), 0.35f));
    NavConfig slopeConfig = config;
    slopeConfig.grid.origin = Vec3(-4.0f, -2.0f, -4.0f);
    slopeConfig.grid.width = 16u;
    slopeConfig.grid.depth = 16u;
    slopeConfig.grid.maxSurfaceY = 3.0f;
    slopeConfig.maxAgents = 4u;
    slopeConfig.maxPathPoints = 16u;
    slopeConfig.maxPendingRequests = 4u;
    slopeConfig.maxRequestsPerStep = 1u;
    NavWorld slopeNav;
    check(slopeNav.build(gentle, slopeConfig), "gentle slope grid build");
    check(slopeNav.grid().slopeCellCount() > 0u, "gentle slope cells flagged as slope");
    check(slopeNav.grid().walkableCellCount() > 0u, "gentle slope has walkable cells");
    check(slopeNav.findPath(Vec3(-3.0f, 0.0f, 0.0f), Vec3(3.0f, 0.0f, 0.0f), islandPath, 16u,
                            islandCount),
          "gentle slope is traversable");
    check(slopeNav.navMesh().componentCount() >= 1u, "slope navmesh components");
    const u32 gentleSlopeCells = slopeNav.grid().slopeCellCount();
    const u32 gentleWalkable = slopeNav.grid().walkableCellCount();

    // Steep slope is blocked.
    PhysicsWorld steep;
    (void)steep.init(physicsConfig);
    (void)addStatic(steep, Shape::box(Vec3(10.0f, 0.5f, 10.0f)), Vec3(0.0f, -0.5f, 0.0f));
    (void)addStatic(steep, Shape::box(Vec3(1.0f, 0.2f, 1.0f)), Vec3(0.0f, 1.0f, 0.0f),
                    quatFromAxisAngle(Vec3(0.0f, 0.0f, 1.0f), 1.0f));
    NavConfig steepConfig = slopeConfig;
    steepConfig.grid.origin = Vec3(-3.0f, -2.0f, -3.0f);
    steepConfig.grid.width = 12u;
    steepConfig.grid.depth = 12u;
    slopeNav.clear();
    check(slopeNav.build(steep, steepConfig), "steep slope grid build");
    u32 steepCell = 0u;
    check(slopeNav.grid().worldToCell(Vec3(0.0f, 0.0f, 0.0f), steepCell) &&
              slopeNav.grid().cells()[steepCell].type == NavCellType::Blocked,
          "steep slope cells are blocked");
    check(slopeNav.grid().blockedCellCount() > 0u && slopeNav.grid().walkableCellCount() > 0u,
          "steep slope still has walkable ground around");
    const u32 steepBlockedCells = slopeNav.grid().blockedCellCount();

    std::printf("[nav check] grid: cells=%u blocked=%u slope=%u components=%u\n",
                static_cast<unsigned>(grid.cellCount()),
                static_cast<unsigned>(grid.blockedCellCount()),
                static_cast<unsigned>(grid.slopeCellCount()),
                static_cast<unsigned>(mesh.componentCount()));
    std::printf("[nav check] slopes: gentleSlope=%u gentleWalkable=%u steepBlocked=%u\n",
                static_cast<unsigned>(gentleSlopeCells),
                static_cast<unsigned>(gentleWalkable),
                static_cast<unsigned>(steepBlockedCells));
}

void testRequestsAndAgentFollowing() noexcept
{
    PhysicsWorld world;
    setupCorridorWorld(world);

    // Queue capacity, maximum agents, FIFO processing and removal compaction.
    NavConfig config = corridorConfig();
    config.maxAgents = 2u;
    config.maxPathPoints = 32u;
    config.maxPendingRequests = 3u;
    config.maxRequestsPerStep = 2u;
    NavWorld queueNav;
    check(queueNav.build(world, config), "queue nav build");
    NavAgentDesc desc;
    desc.position = Vec3(-4.0f, 0.0f, -0.8f);
    desc.radius = 0.25f;
    desc.maxSpeed = 3.0f;
    const NavAgentId a0 = queueNav.addAgent(desc);
    desc.position = Vec3(-4.0f, 0.0f, 0.8f);
    const NavAgentId a1 = queueNav.addAgent(desc);
    desc.position = Vec3(-4.0f, 0.0f, 0.0f);
    const NavAgentId rejected = queueNav.addAgent(desc);
    check(a0 != kInvalidNavAgent && a1 != kInvalidNavAgent && rejected == kInvalidNavAgent,
          "maximum agent count enforced");
    check(queueNav.agentCount() == 2u && queueNav.maxAgents() == 2u, "agent count and capacity");
    check(queueNav.agent(a0) != nullptr && queueNav.agent(a1) != nullptr &&
              queueNav.agent(rejected) == nullptr,
          "agent lookup");
    check(queueNav.requestPath(a0, Vec3(4.0f, 0.0f, 0.0f)), "request first agent");
    check(queueNav.requestPath(a1, Vec3(4.0f, 0.0f, 0.8f)), "request second agent");
    check(queueNav.requestPath(a0, Vec3(4.0f, 0.0f, -0.8f)), "queue second request for agent");
    check(queueNav.pendingRequestCount() == 3u, "pending request count");
    check(!queueNav.requestPath(a1, Vec3(4.0f, 0.0f, 0.0f)), "pending queue full rejected");
    queueNav.step(1.0f / 60.0f);
    check(queueNav.pendingRequestCount() == 1u, "requests processed in bounded batch");
    check(queueNav.agent(a0) != nullptr && queueNav.agent(a0)->requestPending,
          "agent with queued request marked pending");
    check(queueNav.agent(a1) != nullptr && !queueNav.agent(a1)->requestPending &&
              queueNav.agent(a1)->lastRequestSucceeded,
          "agent request processed and succeeded");
    queueNav.step(1.0f / 60.0f);
    check(queueNav.pendingRequestCount() == 0u, "pending queue drained");
    check(queueNav.agent(a0) != nullptr && !queueNav.agent(a0)->requestPending &&
              queueNav.agent(a0)->lastRequestSucceeded && queueNav.agent(a0)->pathCount > 0u,
          "second FIFO request applied");

    check(queueNav.requestPath(a1, Vec3(4.0f, 0.0f, 0.0f)), "queue request before remove");
    check(queueNav.removeAgent(a1), "remove agent");
    check(queueNav.pendingRequestCount() == 0u, "remove cancels pending requests");
    check(queueNav.agent(a1) == nullptr && queueNav.agentCount() == 1u, "removed agent gone");
    desc.position = Vec3(-4.0f, 0.0f, 0.8f);
    const NavAgentId replacement = queueNav.addAgent(desc);
    check(replacement == a1, "agent slot reused deterministically");
    queueNav.step(1.0f / 60.0f);
    check(queueNav.agent(replacement) != nullptr &&
              queueNav.agent(replacement)->pathCount == 0u,
          "cancelled request does not apply to reused slot");

    // Single agent follows the smoothed path around the obstacle to the goal.
    NavConfig followConfig = corridorConfig();
    followConfig.maxAgents = 1u;
    followConfig.maxPendingRequests = 2u;
    NavWorld followNav;
    check(followNav.build(world, followConfig), "follow nav build");
    NavAgentDesc follower;
    follower.position = Vec3(-4.0f, 0.0f, 0.0f);
    follower.radius = 0.25f;
    follower.maxSpeed = 3.0f;
    const NavAgentId agentId = followNav.addAgent(follower);
    check(agentId != kInvalidNavAgent, "follower added");
    const Vec3 followGoal(4.0f, 0.0f, 0.0f);
    check(followNav.requestPath(agentId, followGoal), "follower path requested");
    followNav.step(1.0f / 60.0f);
    const NavAgent *followerAgent = followNav.agent(agentId);
    check(followerAgent != nullptr && followerAgent->lastRequestSucceeded &&
              !followerAgent->requestPending && followerAgent->pathCount >= 2u,
          "follower gets smoothed path");
    NavPathView followPath = followNav.path(agentId);
    check(followPath.points != nullptr && followPath.count >= 2u,
          "path view exposes points");
    bool followerPathValid = true;
    if (followPath.points != nullptr && followPath.count > 0u) {
        Vec3 previous = follower.position;
        for (u32 i = 0u; i < followPath.count; ++i) {
            if (!followNav.grid().isWalkableAt(followPath.points[i]) ||
                !followNav.grid().lineOfSight(previous, followPath.points[i])) {
                followerPathValid = false;
            }
            previous = followPath.points[i];
        }
        check(near(followPath.points[followPath.count - 1u].x, followGoal.x, 0.01f) &&
                  near(followPath.points[followPath.count - 1u].z, followGoal.z, 0.01f),
              "follower path ends at goal");
    }
    check(followerPathValid, "follower path is line-of-sight valid");

    bool followerStayedWalkable = true;
    bool followerAvoidedObstacle = true;
    for (int i = 0; i < 600; ++i) {
        followNav.step(1.0f / 60.0f);
        const NavAgent *current = followNav.agent(agentId);
        if (current == nullptr) {
            followerStayedWalkable = false;
            break;
        }
        if (!followNav.grid().isWalkableAt(current->position)) {
            followerStayedWalkable = false;
        }
        if (!outsideObstacle(current->position, current->radius, 1.0f, 1.0f)) {
            followerAvoidedObstacle = false;
        }
        const f32 dx = current->position.x - followGoal.x;
        const f32 dz = current->position.z - followGoal.z;
        if (dx * dx + dz * dz <= followConfig.waypointTolerance *
                                         followConfig.waypointTolerance) {
            break;
        }
    }
    followNav.step(1.0f / 60.0f);
    const NavAgent *arrived = followNav.agent(agentId);
    check(arrived != nullptr, "follower alive");
    if (arrived != nullptr) {
        const f32 dx = arrived->position.x - followGoal.x;
        const f32 dz = arrived->position.z - followGoal.z;
        check(dx * dx + dz * dz <= 0.09f, "follower reaches goal");
        check(arrived->pathIndex >= arrived->pathCount, "follower finishes path");
        check(std::isfinite(arrived->position.x) && std::isfinite(arrived->position.z) &&
                  std::isfinite(arrived->velocity.x) && std::isfinite(arrived->velocity.z),
              "follower state finite");
    }
    check(followerStayedWalkable, "follower stays in walkable cells");
    check(followerAvoidedObstacle, "follower avoids obstacle locally");

    check(followNav.requestPath(agentId, Vec3(0.0f, 0.0f, 0.0f)), "unreachable request queued");
    followNav.step(1.0f / 60.0f);
    const NavAgent *unreachable = followNav.agent(agentId);
    check(unreachable != nullptr && !unreachable->lastRequestSucceeded &&
              unreachable->pathCount == 0u && followNav.path(agentId).count == 0u,
          "unreachable target clears path and reports failure");
    check(followNav.requestPath(agentId, Vec3(0.0f, 0.0f, 0.0f)),
          "unreachable request queued again");
    followNav.step(1.0f / 60.0f);
    check(followNav.agent(agentId) != nullptr && followNav.agent(agentId)->pathCount == 0u,
          "unreachable agent stays idle");

    // Zero allocations across requests and fixed steps with several agents.
    NavConfig allocConfig = corridorConfig();
    allocConfig.maxAgents = 4u;
    allocConfig.maxPathPoints = 32u;
    allocConfig.maxPendingRequests = 4u;
    allocConfig.maxRequestsPerStep = 4u;
    NavWorld allocNav;
    check(allocNav.build(world, allocConfig), "allocation nav build");
    NavAgentId allocIds[4];
    bool addedAll = true;
    for (u32 i = 0u; i < 4u; ++i) {
        NavAgentDesc agentDesc;
        agentDesc.position = Vec3(-4.0f, 0.0f, -1.5f + 1.0f * static_cast<f32>(i));
        agentDesc.radius = 0.2f;
        agentDesc.maxSpeed = 2.0f;
        allocIds[i] = allocNav.addAgent(agentDesc);
        if (allocIds[i] == kInvalidNavAgent) {
            addedAll = false;
        }
    }
    check(addedAll, "allocation agents added");
    const unsigned long long beforeAllocs = g_allocations.load(std::memory_order_relaxed);
    g_countAllocations.store(true, std::memory_order_relaxed);
    bool queuedAll = true;
    for (u32 i = 0u; i < 4u; ++i) {
        if (!allocNav.requestPath(allocIds[i],
                                 Vec3(4.0f, 0.0f, -1.5f + 1.0f * static_cast<f32>(i)))) {
            queuedAll = false;
        }
    }
    for (int i = 0; i < 120; ++i) {
        allocNav.step(1.0f / 60.0f);
    }
    g_countAllocations.store(false, std::memory_order_relaxed);
    const unsigned long long afterAllocs = g_allocations.load(std::memory_order_relaxed);
    check(queuedAll, "allocation requests queued");
    check(afterAllocs == beforeAllocs, "requestPath and step allocate zero");
    check(allocNav.pendingRequestCount() == 0u, "allocation scenario requests processed");
    for (u32 i = 0u; i < 4u; ++i) {
        const NavAgent *agent = allocNav.agent(allocIds[i]);
        check(agent != nullptr && agent->lastRequestSucceeded && agent->pathCount > 0u,
              "allocation scenario path valid");
    }
}

struct CrowdResult {
    std::vector<Vec3> positions;
    std::vector<Vec3> velocities;
    std::vector<u32> pathCounts;
    u32 agentCount = 0u;
    u32 overlaps = 0u;
    u32 obstacleOverlaps = 0u;
    u32 blockedAgents = 0u;
    u32 succeeded = 0u;
    u32 failed = 0u;
    u32 pending = 0u;
    u32 pathCount = 0u;
    f32 minPairDistance = 1.0e9f;
    f32 averageMovement = 0.0f;
    unsigned long long stepAllocations = 0u;
    double buildMs = 0.0;
    double stepAvgMs = 0.0;
    double queryAvgMs = 0.0;
    double queryMedianMs = 0.0;
    double queryWorstMs = 0.0;
    u32 queryCount = 0u;
    u32 gridCells = 0u;
    u32 gridBlocked = 0u;
    u32 gridComponents = 0u;
};

CrowdResult runCrowd(u32 steps, bool measure) noexcept
{
    CrowdResult result;
    PhysicsWorld world;
    PhysicsConfig physicsConfig;
    physicsConfig.gravity = Vec3(0.0f, 0.0f, 0.0f);
    (void)world.init(physicsConfig);
    world.reserve(32u);
    (void)addStatic(world, Shape::box(Vec3(15.0f, 0.5f, 15.0f)), Vec3(0.0f, -0.5f, 0.0f));
    (void)addStatic(world, Shape::box(Vec3(1.5f, 2.0f, 1.5f)), Vec3(0.0f, 2.0f, 0.0f));

    NavConfig config;
    config.grid.origin = Vec3(-10.0f, -2.0f, -10.0f);
    config.grid.topY = 6.0f;
    config.grid.maxSurfaceY = 2.0f;
    config.grid.width = 40u;
    config.grid.depth = 40u;
    config.grid.cellSize = 0.5f;
    config.grid.agentRadius = 0.55f;
    config.grid.agentHeight = 1.8f;
    config.grid.stepHeight = 0.25f;
    config.grid.maxSlopeDegrees = 45.0f;
    config.maxAgents = 256u;
    config.maxPathPoints = 64u;
    config.maxPendingRequests = 256u;
    config.maxRequestsPerStep = 256u;
    config.separationIterations = 64u;
    config.separationWeight = 2.5f;
    config.neighborMargin = 0.12f;
    config.waypointTolerance = 0.15f;
    config.slopeCostMultiplier = 1.25f;

    NavWorld nav;
    const auto buildStart = std::chrono::steady_clock::now();
    const bool built = nav.build(world, config);
    const auto buildEnd = std::chrono::steady_clock::now();
    if (measure) {
        result.buildMs = std::chrono::duration<double, std::milli>(buildEnd - buildStart).count();
        result.gridCells = nav.grid().cellCount();
        result.gridBlocked = nav.grid().blockedCellCount();
        result.gridComponents = nav.grid().componentCount();
    }
    if (!built) {
        return result;
    }

    constexpr f32 kTwoPi = 6.28318530717958647692f;
    constexpr f32 kAgentRadius = 0.25f;
    NavAgentId ids[256]{};
    Vec3 goals[256]{};
    Vec3 initialPositions[256]{};
    u32 spawn = 0u;
    for (u32 ring = 0u; ring < 6u && spawn < 256u; ++ring) {
        const u32 ringCount = ring < 4u ? 43u : 42u;
        const f32 radius = 4.0f + 0.8f * static_cast<f32>(ring);
        for (u32 k = 0u; k < ringCount && spawn < 256u; ++k) {
            const f32 angle = kTwoPi * (static_cast<f32>(k) + 0.5f * static_cast<f32>(ring & 1u)) /
                              static_cast<f32>(ringCount);
            const Vec3 position(radius * std::cos(angle), 0.0f, radius * std::sin(angle));
            NavAgentDesc desc;
            desc.position = position;
            desc.radius = kAgentRadius;
            desc.maxSpeed = 2.5f;
            ids[spawn] = nav.addAgent(desc);
            initialPositions[spawn] = position;
            goals[spawn] = Vec3(-position.x, 0.0f, -position.z);
            ++spawn;
        }
    }
    result.agentCount = nav.agentCount();

    bool acceptedAll = true;
    for (u32 i = 0u; i < spawn; ++i) {
        if (ids[i] == kInvalidNavAgent || !nav.requestPath(ids[i], goals[i])) {
            acceptedAll = false;
        }
    }
    if (!acceptedAll) {
        result.failed = spawn;
        return result;
    }

    if (measure) {
        Vec3 queryPath[64];
        std::vector<double> samples;
        samples.reserve(256u);
        bool allFound = true;
        for (u32 i = 0u; i < spawn; ++i) {
            const auto queryStart = std::chrono::steady_clock::now();
            u32 pathCount = 0u;
            const bool found = nav.findPath(initialPositions[i], goals[i], queryPath, 64u,
                                            pathCount);
            const auto queryEnd = std::chrono::steady_clock::now();
            if (!found || pathCount == 0u) {
                allFound = false;
            }
            samples.push_back(
                std::chrono::duration<double, std::milli>(queryEnd - queryStart).count());
        }
        std::sort(samples.begin(), samples.end());
        result.queryCount = allFound ? static_cast<u32>(samples.size()) : 0u;
        if (!samples.empty()) {
            double sum = 0.0;
            for (double value : samples) {
                sum += value;
            }
            result.queryAvgMs = sum / static_cast<double>(samples.size());
            result.queryMedianMs = samples[samples.size() / 2u];
            result.queryWorstMs = samples.back();
        }
    }

    const auto stepStart = std::chrono::steady_clock::now();
    if (measure) {
        g_countAllocations.store(true, std::memory_order_relaxed);
    }
    for (u32 i = 0u; i < steps; ++i) {
        nav.step(1.0f / 60.0f);
    }
    if (measure) {
        g_countAllocations.store(false, std::memory_order_relaxed);
        result.stepAllocations = g_allocations.load(std::memory_order_relaxed);
    }
    const auto stepEnd = std::chrono::steady_clock::now();
    if (measure && steps > 0u) {
        result.stepAvgMs = std::chrono::duration<double, std::milli>(stepEnd - stepStart).count() /
                           static_cast<double>(steps);
    }

    result.succeeded = 0u;
    result.failed = 0u;
    f32 movementSum = 0.0f;
    result.positions.reserve(spawn);
    result.velocities.reserve(spawn);
    result.pathCounts.reserve(spawn);
    for (u32 i = 0u; i < spawn; ++i) {
        const NavAgent *agent = nav.agent(ids[i]);
        if (agent == nullptr) {
            result.failed += 1u;
            result.positions.push_back(Vec3(0.0f, -1000.0f, 0.0f));
            result.velocities.push_back(Vec3(0.0f, 0.0f, 0.0f));
            result.pathCounts.push_back(0u);
            continue;
        }
        if (agent->lastRequestSucceeded) {
            ++result.succeeded;
        } else {
            ++result.failed;
        }
        if (!nav.grid().isWalkableAt(agent->position)) {
            ++result.blockedAgents;
        }
        if (!outsideObstacle(agent->position, agent->radius, 1.5f, 1.5f)) {
            ++result.obstacleOverlaps;
        }
        const f32 dx = agent->position.x - initialPositions[i].x;
        const f32 dz = agent->position.z - initialPositions[i].z;
        movementSum += std::sqrt(dx * dx + dz * dz);
        result.pathCount += nav.path(ids[i]).count;
        result.positions.push_back(agent->position);
        result.velocities.push_back(agent->velocity);
        result.pathCounts.push_back(agent->pathCount);
    }
    if (spawn > 0u) {
        result.averageMovement = movementSum / static_cast<f32>(spawn);
    }
    for (u32 i = 0u; i < spawn; ++i) {
        const NavAgent *a = nav.agent(ids[i]);
        if (a == nullptr) {
            continue;
        }
        for (u32 j = i + 1u; j < spawn; ++j) {
            const NavAgent *b = nav.agent(ids[j]);
            if (b == nullptr) {
                continue;
            }
            const f32 dx = a->position.x - b->position.x;
            const f32 dz = a->position.z - b->position.z;
            const f32 distance = std::sqrt(dx * dx + dz * dz);
            result.minPairDistance = std::fmin(result.minPairDistance, distance);
            if (distance < (a->radius + b->radius) - 0.01f) {
                ++result.overlaps;
            }
        }
    }
    result.pending = nav.pendingRequestCount();
    return result;
}

void testCrowd256AndDeterminism() noexcept
{
    const CrowdResult one = runCrowd(180u, true);
    const CrowdResult two = runCrowd(180u, false);
    check(one.agentCount == 256u, "crowd accepts 256 agents");
    check(one.succeeded == 256u && one.failed == 0u, "all crowd path requests succeed");
    check(one.pending == 0u, "crowd pending requests drained");
    check(one.pathCount >= 256u, "crowd agents own paths");
    check(one.blockedAgents == 0u, "crowd agents stay in walkable cells");
    check(one.obstacleOverlaps == 0u, "crowd agents avoid obstacle");
    check(one.overlaps == 0u, "256 agents around obstacle do not overlap");
    check(one.minPairDistance >= 0.49f, "crowd minimum pair distance");
    check(one.averageMovement > 0.1f, "crowd agents move around obstacle");
    check(one.stepAllocations == 0u, "crowd fixed steps allocate zero");
    check(one.queryCount == 256u, "crowd query benchmark all succeed");
    check(one.buildMs > 0.0 && one.stepAvgMs > 0.0 && one.queryAvgMs > 0.0,
          "crowd timing measured");

    bool deterministic = one.positions.size() == two.positions.size() &&
                         one.velocities.size() == two.velocities.size() &&
                         one.pathCounts.size() == two.pathCounts.size() &&
                         one.agentCount == two.agentCount && one.overlaps == two.overlaps &&
                         one.minPairDistance == two.minPairDistance &&
                         one.succeeded == two.succeeded && one.blockedAgents == two.blockedAgents;
    if (deterministic) {
        for (usize i = 0; i < one.positions.size(); ++i) {
            if (!sameVec(one.positions[i], two.positions[i]) ||
                !sameVec(one.velocities[i], two.velocities[i]) ||
                one.pathCounts[i] != two.pathCounts[i]) {
                deterministic = false;
                break;
            }
        }
    }
    check(deterministic, "crowd simulation is bit-identical across runs");

    std::printf("[nav check] crowd build=%.3f ms grid cells=%u blocked=%u components=%u\n",
                one.buildMs, static_cast<unsigned>(one.gridCells),
                static_cast<unsigned>(one.gridBlocked),
                static_cast<unsigned>(one.gridComponents));
    std::printf("[nav check] crowd queries: count=%u avg=%.4f ms median=%.4f ms worst=%.4f ms\n",
                static_cast<unsigned>(one.queryCount), one.queryAvgMs, one.queryMedianMs,
                one.queryWorstMs);
    std::printf("[nav check] crowd steps: steps=180 avg=%.4f ms minPair=%.4f overlaps=%u "
                "obstacle=%u blocked=%u avgMove=%.3f allocations=%llu\n",
                one.stepAvgMs, static_cast<double>(one.minPairDistance),
                static_cast<unsigned>(one.overlaps),
                static_cast<unsigned>(one.obstacleOverlaps),
                static_cast<unsigned>(one.blockedAgents),
                static_cast<double>(one.averageMovement), one.stepAllocations);
}

} // namespace

int main()
{
    testGridNavMeshAndSlopes();
    testRequestsAndAgentFollowing();
    testCrowd256AndDeterminism();
    if (gFailures == 0u) {
        std::printf("[nav check] OK: %u checks passed\n", static_cast<unsigned>(gChecks));
        return 0;
    }
    std::printf("[nav check] FAILED: %u/%u checks\n", static_cast<unsigned>(gFailures),
                static_cast<unsigned>(gChecks));
    return 1;
}
