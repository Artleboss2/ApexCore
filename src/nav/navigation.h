#pragma once

// Deterministic navigation module: a single-level walkable grid built from the
// static colliders of apex::physics::PhysicsWorld, a simple region navmesh from
// connected grid components, deterministic A* on a binary heap with
// line-of-sight smoothing, and fixed-capacity agents with local separation and
// grid obstacle avoidance. All request/path/agent buffers are allocated once in
// NavWorld::build, so path requests, path queries and fixed steps do not
// allocate.

#include <vector>

#include "core/math.h"
#include "core/types.h"
#include "physics/shape.h"

namespace apex::physics {
class PhysicsWorld;
}

namespace apex::nav {

enum class NavCellType : u8 {
    Blocked = 0,
    Walkable = 1,
    Slope = 2,
};

struct NavCell {
    NavCellType type = NavCellType::Blocked;
    u32 component = 0xFFFFFFFFu;
    f32 height = 0.0f;
    Vec3 normal{0.0f, 1.0f, 0.0f};
};

struct NavGridConfig {
    Vec3 origin{-8.0f, -2.0f, -8.0f}; // x/z min corner, y = bottom of probe column
    f32 topY = 6.0f;                  // downward probe starts here
    f32 maxSurfaceY = 2.0f;           // surfaces above are treated as blocked (single-level)
    u32 width = 32;
    u32 depth = 32;
    f32 cellSize = 0.5f;
    f32 agentRadius = 0.35f; // horizontal clearance probed around each cell centre
    f32 agentHeight = 1.8f;
    f32 stepHeight = 0.25f;
    f32 maxSlopeDegrees = 45.0f;
    u32 layerMask = 0xFFFFFFFFu;
};

// Simple region navmesh: each connected walkable component owns its cell list
// and bounds. No polygon/portal decomposition is built (see docs/nav.md).
class NavMesh {
public:
    struct Component {
        u32 id = 0;
        u32 cellCount = 0;
        physics::Aabb bounds{};
        u32 firstCell = 0;
    };

    [[nodiscard]] u32 componentCount() const noexcept
    {
        return static_cast<u32>(components_.size());
    }
    [[nodiscard]] const Component *component(u32 id) const noexcept
    {
        return id < components_.size() ? &components_[id] : nullptr;
    }
    [[nodiscard]] const std::vector<u32> &cells() const noexcept { return cells_; }
    [[nodiscard]] bool empty() const noexcept { return components_.empty(); }

private:
    friend class NavGrid;
    void clear() noexcept
    {
        components_.clear();
        cells_.clear();
    }

    std::vector<Component> components_;
    std::vector<u32> cells_;
};

class NavGrid {
public:
    NavGrid() = default;

    bool build(const physics::PhysicsWorld &world, const NavGridConfig &config) noexcept;
    void clear() noexcept;

    [[nodiscard]] bool built() const noexcept { return built_; }
    [[nodiscard]] const NavGridConfig &config() const noexcept { return config_; }
    [[nodiscard]] u32 width() const noexcept { return config_.width; }
    [[nodiscard]] u32 depth() const noexcept { return config_.depth; }
    [[nodiscard]] u32 cellCount() const noexcept
    {
        return static_cast<u32>(cells_.size());
    }
    [[nodiscard]] u32 blockedCellCount() const noexcept { return blockedCount_; }
    [[nodiscard]] u32 slopeCellCount() const noexcept { return slopeCount_; }
    [[nodiscard]] u32 walkableCellCount() const noexcept { return walkableCount_; }
    [[nodiscard]] const std::vector<NavCell> &cells() const noexcept { return cells_; }
    [[nodiscard]] const NavMesh &navMesh() const noexcept { return mesh_; }
    [[nodiscard]] u32 componentCount() const noexcept { return mesh_.componentCount(); }

    [[nodiscard]] u32 cellIndex(u32 x, u32 z) const noexcept { return z * config_.width + x; }
    [[nodiscard]] bool worldToCell(Vec3 position, u32 &index) const noexcept;
    [[nodiscard]] bool cellIsWalkable(u32 index) const noexcept;
    [[nodiscard]] bool isWalkableAt(Vec3 position) const noexcept;
    [[nodiscard]] Vec3 cellCenter(u32 index) const noexcept;
    [[nodiscard]] bool neighbor(u32 from, i32 dx, i32 dz, u32 &out) const noexcept;
    [[nodiscard]] bool lineOfSight(Vec3 a, Vec3 b) const noexcept;

private:
    void buildComponents() noexcept;

    NavGridConfig config_{};
    std::vector<NavCell> cells_;
    NavMesh mesh_;
    f32 maxClimb_ = 0.05f;
    u32 blockedCount_ = 0;
    u32 slopeCount_ = 0;
    u32 walkableCount_ = 0;
    bool built_ = false;
};

using NavAgentId = u32;
inline constexpr NavAgentId kInvalidNavAgent = 0xFFFFFFFFu;

struct NavConfig {
    NavGridConfig grid;
    u32 maxAgents = 256;
    u32 maxPathPoints = 64;
    u32 maxPendingRequests = 64;
    u32 maxRequestsPerStep = 8;
    u32 separationIterations = 3;
    f32 separationWeight = 2.0f;
    f32 neighborMargin = 0.1f;
    f32 waypointTolerance = 0.15f;
    f32 slopeCostMultiplier = 1.25f;
};

struct NavAgentDesc {
    Vec3 position{0.0f, 0.0f, 0.0f};
    f32 radius = 0.25f;
    f32 maxSpeed = 3.0f;
};

struct NavAgent {
    NavAgentId id = kInvalidNavAgent;
    bool alive = false;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    f32 radius = 0.25f;
    f32 maxSpeed = 3.0f;
    Vec3 goal{0.0f, 0.0f, 0.0f};
    bool hasGoal = false;
    bool requestPending = false;
    bool lastRequestSucceeded = false;
    u32 pathCount = 0;
    u32 pathIndex = 0;
};

struct NavPathView {
    const Vec3 *points = nullptr;
    u32 count = 0;
};

class NavWorld {
public:
    NavWorld() = default;

    bool build(const physics::PhysicsWorld &world, const NavConfig &config) noexcept;
    void clear() noexcept;

    [[nodiscard]] const NavGrid &grid() const noexcept { return grid_; }
    [[nodiscard]] const NavMesh &navMesh() const noexcept { return grid_.navMesh(); }
    [[nodiscard]] const NavConfig &config() const noexcept { return config_; }
    [[nodiscard]] bool built() const noexcept { return built_; }

    // Direct A* + line-of-sight smoothing query. Uses preallocated scratch
    // buffers (not reentrant) and never allocates. Returns false and count 0
    // when start/target is blocked, out of grid, in another component or the
    // smoothed path exceeds maxPoints.
    bool findPath(Vec3 start, Vec3 goal, Vec3 *outPoints, u32 maxPoints, u32 &outCount) noexcept;

    NavAgentId addAgent(const NavAgentDesc &desc) noexcept;
    bool removeAgent(NavAgentId id) noexcept;
    [[nodiscard]] const NavAgent *agent(NavAgentId id) const noexcept;
    [[nodiscard]] u32 agentCount() const noexcept { return agentCount_; }
    [[nodiscard]] NavPathView path(NavAgentId id) const noexcept;

    // Enqueues a path request in the fixed-capacity FIFO queue. The request is
    // processed by step() (up to maxRequestsPerStep requests per step). Returns
    // false when the queue is full or the agent is invalid.
    bool requestPath(NavAgentId id, Vec3 target) noexcept;
    [[nodiscard]] u32 pendingRequestCount() const noexcept { return requestCount_; }
    [[nodiscard]] u32 maxAgents() const noexcept { return static_cast<u32>(agents_.size()); }
    [[nodiscard]] u32 maxPendingRequests() const noexcept
    {
        return static_cast<u32>(requests_.size());
    }

    // Processes pending path requests, advances agents along their paths,
    // applies local separation (velocity + positional correction) and grid
    // obstacle avoidance. Allocation-free in steady state.
    void step(f32 dt) noexcept;

private:
    struct PathRequest {
        NavAgentId agent = kInvalidNavAgent;
        Vec3 target{0.0f, 0.0f, 0.0f};
    };
    struct HeapEntry {
        u32 node = 0;
        f32 f = 0.0f;
    };

    void processRequests() noexcept;
    bool computePath(Vec3 start, Vec3 goal, Vec3 *outPoints, u32 maxPoints,
                     u32 &outCount) noexcept;
    bool tryMove(Vec3 &position, Vec3 delta) const noexcept;
    [[nodiscard]] bool heapLess(const HeapEntry &a, const HeapEntry &b) const noexcept;
    void heapPushOrDecrease(u32 node, f32 f) noexcept;
    u32 heapPop() noexcept;
    void siftUp(i32 index) noexcept;
    void siftDown(i32 index) noexcept;

    NavGrid grid_;
    NavConfig config_{};
    bool built_ = false;

    std::vector<NavAgent> agents_;
    std::vector<Vec3> pathBuffer_;
    std::vector<Vec3> preferredVelocity_;
    std::vector<Vec3> separationVelocity_;
    std::vector<Vec3> previousPositions_;
    std::vector<u32> pendingForAgent_;
    std::vector<PathRequest> requests_;
    std::vector<PathRequest> requestScratch_;
    u32 requestHead_ = 0;
    u32 requestCount_ = 0;
    u32 agentCount_ = 0;

    std::vector<f32> gScore_;
    std::vector<f32> fScore_;
    std::vector<u32> cameFrom_;
    std::vector<u32> rawPath_;
    std::vector<u8> nodeState_;
    std::vector<i32> heapPos_;
    std::vector<HeapEntry> heap_;
    u32 heapSize_ = 0;
};

} // namespace apex::nav
