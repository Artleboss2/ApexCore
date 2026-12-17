#include "nav/navigation.h"

#include <algorithm>
#include <cmath>

#include "physics/physics_world.h"

namespace apex::nav {

namespace {

constexpr u32 kInvalidComponent = 0xFFFFFFFFu;
constexpr i32 kNeighborDirs[8][2] = {
    {1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1},
};

f32 octileHeuristic(u32 a, u32 b, u32 width) noexcept
{
    const f32 ax = static_cast<f32>(a % width);
    const f32 az = static_cast<f32>(a / width);
    const f32 bx = static_cast<f32>(b % width);
    const f32 bz = static_cast<f32>(b / width);
    const f32 dx = std::fabs(ax - bx);
    const f32 dz = std::fabs(az - bz);
    const f32 mn = std::fmin(dx, dz);
    return (dx + dz) + (1.41421356f - 2.0f) * mn;
}

} // namespace

void NavGrid::clear() noexcept
{
    cells_.clear();
    mesh_.clear();
    blockedCount_ = 0;
    slopeCount_ = 0;
    walkableCount_ = 0;
    maxClimb_ = 0.05f;
    built_ = false;
}

bool NavGrid::build(const physics::PhysicsWorld &world, const NavGridConfig &config) noexcept
{
    clear();
    config_ = config;
    if (config_.width == 0u || config_.depth == 0u || !(config_.cellSize > 0.0f) ||
        !std::isfinite(config_.cellSize) || !std::isfinite(config_.origin.x) ||
        !std::isfinite(config_.origin.y) || !std::isfinite(config_.origin.z) ||
        !std::isfinite(config_.topY) || !std::isfinite(config_.maxSurfaceY) ||
        !(config_.agentRadius > 0.0f) || !(config_.agentHeight > 0.0f) ||
        !(config_.stepHeight >= 0.0f) || config_.agentHeight <= config_.stepHeight ||
        !(config_.maxSlopeDegrees >= 0.0f) || config_.maxSlopeDegrees >= 89.9f) {
        return false;
    }
    if (config_.topY <= config_.origin.y || config_.maxSurfaceY < config_.origin.y) {
        return false;
    }
    const f32 heightSpan = config_.agentHeight - config_.stepHeight;
    if (heightSpan < 2.0f * config_.agentRadius) {
        return false;
    }
    const f32 slopeRadians = config_.maxSlopeDegrees * 3.14159265358979323846f / 180.0f;
    const f32 slopeCos = std::cos(slopeRadians);
    maxClimb_ = std::fmax(config_.stepHeight,
                          config_.cellSize * std::tan(slopeRadians) + 0.05f);

    const usize total = static_cast<usize>(config_.width) * config_.depth;
    cells_.assign(total, NavCell{});
    const f32 halfSpan = heightSpan * 0.5f;
    const f32 capsuleHalf = std::fmax(0.0f, halfSpan - config_.agentRadius);
    const physics::Shape clearance = physics::Shape::capsule(config_.agentRadius, capsuleHalf);
    const Quat identity(0.0f, 0.0f, 0.0f, 1.0f);

    for (u32 z = 0u; z < config_.depth; ++z) {
        for (u32 x = 0u; x < config_.width; ++x) {
            const u32 index = cellIndex(x, z);
            const f32 cx = config_.origin.x + (static_cast<f32>(x) + 0.5f) * config_.cellSize;
            const f32 cz = config_.origin.z + (static_cast<f32>(z) + 0.5f) * config_.cellSize;
            physics::RaycastHit hit;
            bool blocked = true;
            if (world.raycastStatic(Vec3(cx, config_.topY, cz), Vec3(0.0f, -1.0f, 0.0f),
                                    config_.topY - config_.origin.y, hit, config_.layerMask)) {
                if (hit.point.y <= config_.maxSurfaceY && hit.normal.y + 1.0e-5f >= slopeCos) {
                    const Vec3 probeCenter(cx, hit.point.y + config_.stepHeight + halfSpan, cz);
                    if (!world.overlapStatic(clearance, probeCenter, identity, config_.layerMask)) {
                        blocked = false;
                        const bool slope = hit.normal.y < 0.9995f;
                        NavCell &cell = cells_[index];
                        cell.type = slope ? NavCellType::Slope : NavCellType::Walkable;
                        cell.component = kInvalidComponent;
                        cell.height = hit.point.y;
                        cell.normal = hit.normal;
                        ++walkableCount_;
                        if (slope) {
                            ++slopeCount_;
                        }
                    }
                }
            }
            if (blocked) {
                cells_[index].type = NavCellType::Blocked;
                ++blockedCount_;
            }
        }
    }

    buildComponents();
    built_ = true;
    return true;
}

void NavGrid::buildComponents() noexcept
{
    mesh_.clear();
    const usize total = cells_.size();
    std::vector<u32> queue;
    queue.resize(total);
    std::vector<NavMesh::Component> components;
    components.reserve(total);

    const f32 half = config_.cellSize * 0.5f;
    for (u32 index = 0u; index < static_cast<u32>(total); ++index) {
        NavCell &startCell = cells_[index];
        if (startCell.type == NavCellType::Blocked ||
            startCell.component != kInvalidComponent) {
            continue;
        }
        const u32 componentId = static_cast<u32>(components.size());
        u32 head = 0u;
        u32 tail = 0u;
        queue[tail++] = index;
        startCell.component = componentId;
        NavMesh::Component component;
        component.id = componentId;
        bool first = true;
        while (head < tail) {
            const u32 current = queue[head++];
            ++component.cellCount;
            const Vec3 center = cellCenter(current);
            const physics::Aabb cellBox{Vec3(center.x - half, center.y, center.z - half),
                                        Vec3(center.x + half, center.y, center.z + half)};
            if (first) {
                component.bounds = cellBox;
                first = false;
            } else {
                component.bounds.expand(cellBox.min);
                component.bounds.expand(cellBox.max);
            }
            for (const auto &dir : kNeighborDirs) {
                u32 next = 0u;
                if (!neighbor(current, dir[0], dir[1], next)) {
                    continue;
                }
                if (cells_[next].component == kInvalidComponent) {
                    cells_[next].component = componentId;
                    queue[tail++] = next;
                }
            }
        }
        component.firstCell = 0u;
        components.push_back(component);
    }

    std::vector<u32> grouped;
    grouped.reserve(walkableCount_);
    for (NavMesh::Component &component : components) {
        component.firstCell = static_cast<u32>(grouped.size());
        for (u32 index = 0u; index < static_cast<u32>(total); ++index) {
            if (cells_[index].component == component.id) {
                grouped.push_back(index);
            }
        }
    }
    mesh_.components_.swap(components);
    mesh_.cells_.swap(grouped);
}

bool NavGrid::worldToCell(Vec3 position, u32 &index) const noexcept
{
    if (config_.cellSize <= 0.0f) {
        return false;
    }
    const f32 fx = (position.x - config_.origin.x) / config_.cellSize;
    const f32 fz = (position.z - config_.origin.z) / config_.cellSize;
    if (!std::isfinite(fx) || !std::isfinite(fz) || fx < 0.0f || fz < 0.0f) {
        return false;
    }
    const f32 fxFloor = std::floor(fx);
    const f32 fzFloor = std::floor(fz);
    if (fxFloor >= static_cast<f32>(config_.width) ||
        fzFloor >= static_cast<f32>(config_.depth)) {
        return false;
    }
    const u32 x = static_cast<u32>(fxFloor);
    const u32 z = static_cast<u32>(fzFloor);
    index = cellIndex(x, z);
    return true;
}

bool NavGrid::cellIsWalkable(u32 index) const noexcept
{
    return index < cells_.size() && cells_[index].type != NavCellType::Blocked;
}

bool NavGrid::isWalkableAt(Vec3 position) const noexcept
{
    u32 index = 0u;
    if (!worldToCell(position, index)) {
        return false;
    }
    return cells_[index].type != NavCellType::Blocked;
}

Vec3 NavGrid::cellCenter(u32 index) const noexcept
{
    if (index >= cells_.size()) {
        return Vec3(0.0f, 0.0f, 0.0f);
    }
    const u32 x = index % config_.width;
    const u32 z = index / config_.width;
    return Vec3(config_.origin.x + (static_cast<f32>(x) + 0.5f) * config_.cellSize,
                cells_[index].height,
                config_.origin.z + (static_cast<f32>(z) + 0.5f) * config_.cellSize);
}

bool NavGrid::neighbor(u32 from, i32 dx, i32 dz, u32 &out) const noexcept
{
    if (from >= cells_.size() || (dx == 0 && dz == 0)) {
        return false;
    }
    if (cells_[from].type == NavCellType::Blocked) {
        return false;
    }
    const i32 fromX = static_cast<i32>(from % config_.width);
    const i32 fromZ = static_cast<i32>(from / config_.width);
    const i32 x = fromX + dx;
    const i32 z = fromZ + dz;
    if (x < 0 || z < 0 || x >= static_cast<i32>(config_.width) ||
        z >= static_cast<i32>(config_.depth)) {
        return false;
    }
    const u32 to = cellIndex(static_cast<u32>(x), static_cast<u32>(z));
    if (cells_[to].type == NavCellType::Blocked) {
        return false;
    }
    if (dx != 0 && dz != 0) {
        const u32 sideX = cellIndex(static_cast<u32>(x), static_cast<u32>(fromZ));
        const u32 sideZ = cellIndex(static_cast<u32>(fromX), static_cast<u32>(z));
        if (cells_[sideX].type == NavCellType::Blocked ||
            cells_[sideZ].type == NavCellType::Blocked) {
            return false;
        }
    }
    if (std::fabs(cells_[to].height - cells_[from].height) > maxClimb_) {
        return false;
    }
    out = to;
    return true;
}

bool NavGrid::lineOfSight(Vec3 a, Vec3 b) const noexcept
{
    u32 startIndex = 0u;
    u32 endIndex = 0u;
    if (!worldToCell(a, startIndex) || !worldToCell(b, endIndex)) {
        return false;
    }
    if (cells_[startIndex].type == NavCellType::Blocked ||
        cells_[endIndex].type == NavCellType::Blocked) {
        return false;
    }
    if (startIndex == endIndex) {
        return true;
    }
    const f32 gx0 = (a.x - config_.origin.x) / config_.cellSize;
    const f32 gz0 = (a.z - config_.origin.z) / config_.cellSize;
    const f32 gx1 = (b.x - config_.origin.x) / config_.cellSize;
    const f32 gz1 = (b.z - config_.origin.z) / config_.cellSize;
    i32 cx = static_cast<i32>(std::floor(gx0));
    i32 cz = static_cast<i32>(std::floor(gz0));
    const i32 tx = static_cast<i32>(std::floor(gx1));
    const i32 tz = static_cast<i32>(std::floor(gz1));
    const i32 stepX = gx1 > gx0 ? 1 : (gx1 < gx0 ? -1 : 0);
    const i32 stepZ = gz1 > gz0 ? 1 : (gz1 < gz0 ? -1 : 0);
    const f32 dx = std::fabs(gx1 - gx0);
    const f32 dz = std::fabs(gz1 - gz0);
    const f32 inf = 1.0e30f;
    const f32 tDeltaX = stepX != 0 ? 1.0f / dx : inf;
    const f32 tDeltaZ = stepZ != 0 ? 1.0f / dz : inf;
    f32 tMaxX = inf;
    if (stepX > 0) {
        tMaxX = (static_cast<f32>(cx + 1) - gx0) / dx;
    } else if (stepX < 0) {
        tMaxX = (gx0 - static_cast<f32>(cx)) / dx;
    }
    f32 tMaxZ = inf;
    if (stepZ > 0) {
        tMaxZ = (static_cast<f32>(cz + 1) - gz0) / dz;
    } else if (stepZ < 0) {
        tMaxZ = (gz0 - static_cast<f32>(cz)) / dz;
    }

    const auto walkableCoord = [&](i32 x, i32 z) noexcept {
        if (x < 0 || z < 0 || x >= static_cast<i32>(config_.width) ||
            z >= static_cast<i32>(config_.depth)) {
            return false;
        }
        return cells_[cellIndex(static_cast<u32>(x), static_cast<u32>(z))].type !=
               NavCellType::Blocked;
    };

    f32 previousHeight = cells_[cellIndex(static_cast<u32>(cx), static_cast<u32>(cz))].height;
    const u32 guard = config_.width + config_.depth + 8u;
    u32 iterations = 0u;
    while ((cx != tx || cz != tz) && iterations < guard) {
        ++iterations;
        if (tMaxX < tMaxZ) {
            if (tMaxX >= 1.0f - 1.0e-5f) {
                return true;
            }
            cx += stepX;
            tMaxX += tDeltaX;
        } else if (tMaxZ < tMaxX) {
            if (tMaxZ >= 1.0f - 1.0e-5f) {
                return true;
            }
            cz += stepZ;
            tMaxZ += tDeltaZ;
        } else {
            if (stepX == 0 || stepZ == 0) {
                if (stepX != 0) {
                    if (tMaxX >= 1.0f - 1.0e-5f) {
                        return true;
                    }
                    cx += stepX;
                    tMaxX += tDeltaX;
                } else if (stepZ != 0) {
                    if (tMaxZ >= 1.0f - 1.0e-5f) {
                        return true;
                    }
                    cz += stepZ;
                    tMaxZ += tDeltaZ;
                } else {
                    break;
                }
            } else {
                const i32 sideX = cx + stepX;
                const i32 sideZ = cz + stepZ;
                if (!walkableCoord(sideX, cz) || !walkableCoord(cx, sideZ)) {
                    return false;
                }
                if (tMaxX >= 1.0f - 1.0e-5f) {
                    return true;
                }
                cx = sideX;
                cz = sideZ;
                tMaxX += tDeltaX;
                tMaxZ += tDeltaZ;
            }
        }
        if (cx < 0 || cz < 0 || cx >= static_cast<i32>(config_.width) ||
            cz >= static_cast<i32>(config_.depth)) {
            return false;
        }
        const u32 currentIndex = cellIndex(static_cast<u32>(cx), static_cast<u32>(cz));
        if (cells_[currentIndex].type == NavCellType::Blocked) {
            return false;
        }
        const f32 currentHeight = cells_[currentIndex].height;
        if (std::fabs(currentHeight - previousHeight) > maxClimb_) {
            return false;
        }
        previousHeight = currentHeight;
    }
    return cx == tx && cz == tz;
}

void NavWorld::clear() noexcept
{
    grid_.clear();
    agents_.clear();
    pathBuffer_.clear();
    preferredVelocity_.clear();
    separationVelocity_.clear();
    previousPositions_.clear();
    pendingForAgent_.clear();
    requests_.clear();
    requestScratch_.clear();
    gScore_.clear();
    fScore_.clear();
    cameFrom_.clear();
    rawPath_.clear();
    nodeState_.clear();
    heapPos_.clear();
    heap_.clear();
    requestHead_ = 0u;
    requestCount_ = 0u;
    agentCount_ = 0u;
    heapSize_ = 0u;
    built_ = false;
}

bool NavWorld::build(const physics::PhysicsWorld &world, const NavConfig &config) noexcept
{
    clear();
    config_ = config;
    if (config_.maxAgents == 0u || config_.maxPathPoints == 0u ||
        config_.maxPendingRequests == 0u || config_.maxRequestsPerStep == 0u ||
        config_.separationIterations == 0u || !(config_.separationWeight >= 0.0f) ||
        !(config_.neighborMargin >= 0.0f) || !(config_.waypointTolerance >= 0.0f) ||
        !(config_.slopeCostMultiplier >= 1.0f)) {
        return false;
    }
    if (!grid_.build(world, config_.grid)) {
        return false;
    }
    const usize maxAgents = config_.maxAgents;
    const usize maxPathPoints = config_.maxPathPoints;
    agents_.resize(maxAgents);
    pathBuffer_.resize(maxAgents * maxPathPoints);
    preferredVelocity_.resize(maxAgents);
    separationVelocity_.resize(maxAgents);
    previousPositions_.resize(maxAgents);
    pendingForAgent_.assign(maxAgents, 0u);
    requests_.resize(config_.maxPendingRequests);
    requestScratch_.resize(config_.maxPendingRequests);
    const usize cellCount = grid_.cellCount();
    gScore_.resize(cellCount);
    fScore_.resize(cellCount);
    cameFrom_.resize(cellCount);
    rawPath_.resize(cellCount);
    nodeState_.resize(cellCount);
    heapPos_.resize(cellCount);
    heap_.resize(cellCount);
    requestHead_ = 0u;
    requestCount_ = 0u;
    agentCount_ = 0u;
    heapSize_ = 0u;
    built_ = true;
    return true;
}

NavAgentId NavWorld::addAgent(const NavAgentDesc &desc) noexcept
{
    if (!built_ || !(desc.radius > 0.0f) || !(desc.maxSpeed >= 0.0f) ||
        !std::isfinite(desc.radius) || !std::isfinite(desc.maxSpeed) ||
        !std::isfinite(desc.position.x) || !std::isfinite(desc.position.y) ||
        !std::isfinite(desc.position.z)) {
        return kInvalidNavAgent;
    }
    u32 slot = kInvalidNavAgent;
    for (u32 i = 0u; i < static_cast<u32>(agents_.size()); ++i) {
        if (!agents_[i].alive) {
            slot = i;
            break;
        }
    }
    if (slot == kInvalidNavAgent) {
        return kInvalidNavAgent;
    }
    NavAgent agent;
    agent.id = slot;
    agent.alive = true;
    agent.position = desc.position;
    agent.radius = desc.radius;
    agent.maxSpeed = desc.maxSpeed;
    u32 index = 0u;
    if (grid_.worldToCell(agent.position, index) && grid_.cellIsWalkable(index)) {
        agent.position.y = grid_.cells()[index].height;
    }
    agents_[slot] = agent;
    pendingForAgent_[slot] = 0u;
    ++agentCount_;
    return slot;
}

bool NavWorld::removeAgent(NavAgentId id) noexcept
{
    if (id >= agents_.size() || !agents_[id].alive) {
        return false;
    }
    agents_[id].alive = false;
    agents_[id].pathCount = 0u;
    agents_[id].pathIndex = 0u;
    agents_[id].requestPending = false;
    pendingForAgent_[id] = 0u;
    --agentCount_;
    // Remove queued requests for the removed agent without allocating; copy the
    // kept entries through the preallocated scratch ring, then reset the head.
    if (requestCount_ > 0u && !requests_.empty()) {
        const u32 capacity = static_cast<u32>(requests_.size());
        u32 write = 0u;
        for (u32 read = 0u; read < requestCount_; ++read) {
            const u32 index = (requestHead_ + read) % capacity;
            if (requests_[index].agent == id) {
                continue;
            }
            requestScratch_[write++] = requests_[index];
        }
        for (u32 i = 0u; i < write; ++i) {
            requests_[i] = requestScratch_[i];
        }
        requestCount_ = write;
        requestHead_ = 0u;
    }
    return true;
}

const NavAgent *NavWorld::agent(NavAgentId id) const noexcept
{
    if (id >= agents_.size() || !agents_[id].alive) {
        return nullptr;
    }
    return &agents_[id];
}

NavPathView NavWorld::path(NavAgentId id) const noexcept
{
    NavPathView view;
    if (id >= agents_.size() || !agents_[id].alive || config_.maxPathPoints == 0u) {
        return view;
    }
    view.points = pathBuffer_.data() + static_cast<usize>(id) * config_.maxPathPoints;
    view.count = agents_[id].pathCount;
    return view;
}

bool NavWorld::requestPath(NavAgentId id, Vec3 target) noexcept
{
    if (!built_ || id >= agents_.size() || !agents_[id].alive ||
        requests_.size() == 0u || requestCount_ >= requests_.size() ||
        !std::isfinite(target.x) || !std::isfinite(target.y) ||
        !std::isfinite(target.z)) {
        return false;
    }
    const u32 capacity = static_cast<u32>(requests_.size());
    const u32 index = (requestHead_ + requestCount_) % capacity;
    requests_[index].agent = id;
    requests_[index].target = target;
    ++requestCount_;
    ++pendingForAgent_[id];
    agents_[id].requestPending = true;
    return true;
}

bool NavWorld::tryMove(Vec3 &position, Vec3 delta) const noexcept
{
    auto attempt = [&](Vec3 d) noexcept {
        Vec3 candidate = position + d;
        u32 index = 0u;
        if (!grid_.worldToCell(candidate, index)) {
            return false;
        }
        if (grid_.cells()[index].type == NavCellType::Blocked) {
            return false;
        }
        candidate.y = grid_.cells()[index].height;
        position = candidate;
        return true;
    };
    if (attempt(delta)) {
        return true;
    }
    if (attempt(Vec3(delta.x, 0.0f, 0.0f))) {
        return true;
    }
    if (attempt(Vec3(0.0f, 0.0f, delta.z))) {
        return true;
    }
    return false;
}

bool NavWorld::heapLess(const HeapEntry &a, const HeapEntry &b) const noexcept
{
    if (a.f != b.f) {
        return a.f < b.f;
    }
    return a.node < b.node;
}

void NavWorld::siftUp(i32 index) noexcept
{
    while (index > 0) {
        const i32 parent = (index - 1) / 2;
        const HeapEntry &child = heap_[static_cast<usize>(index)];
        const HeapEntry &par = heap_[static_cast<usize>(parent)];
        if (!heapLess(child, par)) {
            break;
        }
        const HeapEntry temp = heap_[static_cast<usize>(index)];
        heap_[static_cast<usize>(index)] = heap_[static_cast<usize>(parent)];
        heap_[static_cast<usize>(parent)] = temp;
        heapPos_[heap_[static_cast<usize>(index)].node] = index;
        heapPos_[heap_[static_cast<usize>(parent)].node] = parent;
        index = parent;
    }
}

void NavWorld::siftDown(i32 index) noexcept
{
    const i32 size = static_cast<i32>(heapSize_);
    while (true) {
        const i32 left = index * 2 + 1;
        if (left >= size) {
            break;
        }
        const i32 right = left + 1;
        i32 smallest = left;
        if (right < size && heapLess(heap_[static_cast<usize>(right)],
                                     heap_[static_cast<usize>(left)])) {
            smallest = right;
        }
        if (!heapLess(heap_[static_cast<usize>(smallest)],
                      heap_[static_cast<usize>(index)])) {
            break;
        }
        const HeapEntry temp = heap_[static_cast<usize>(index)];
        heap_[static_cast<usize>(index)] = heap_[static_cast<usize>(smallest)];
        heap_[static_cast<usize>(smallest)] = temp;
        heapPos_[heap_[static_cast<usize>(index)].node] = index;
        heapPos_[heap_[static_cast<usize>(smallest)].node] = smallest;
        index = smallest;
    }
}

void NavWorld::heapPushOrDecrease(u32 node, f32 f) noexcept
{
    const i32 position = heapPos_[node];
    if (position < 0) {
        const i32 index = static_cast<i32>(heapSize_);
        ++heapSize_;
        heap_[static_cast<usize>(index)] = HeapEntry{node, f};
        heapPos_[node] = index;
        siftUp(index);
    } else if (f < heap_[static_cast<usize>(position)].f) {
        heap_[static_cast<usize>(position)].f = f;
        siftUp(position);
    }
}

u32 NavWorld::heapPop() noexcept
{
    const HeapEntry root = heap_[0];
    --heapSize_;
    heapPos_[root.node] = -1;
    if (heapSize_ > 0u) {
        heap_[0] = heap_[static_cast<usize>(heapSize_)];
        heapPos_[heap_[0].node] = 0;
        siftDown(0);
    }
    return root.node;
}

bool NavWorld::computePath(Vec3 start, Vec3 goal, Vec3 *outPoints, u32 maxPoints,
                           u32 &outCount) noexcept
{
    outCount = 0u;
    if (!built_ || outPoints == nullptr || maxPoints == 0u) {
        return false;
    }
    u32 startCell = 0u;
    u32 goalCell = 0u;
    if (!grid_.worldToCell(start, startCell) || !grid_.worldToCell(goal, goalCell)) {
        return false;
    }
    if (grid_.cells()[startCell].type == NavCellType::Blocked ||
        grid_.cells()[goalCell].type == NavCellType::Blocked) {
        return false;
    }
    if (grid_.cells()[startCell].component == kInvalidComponent ||
        grid_.cells()[startCell].component != grid_.cells()[goalCell].component) {
        return false;
    }

    const Vec3 goalPoint(goal.x, grid_.cells()[goalCell].height, goal.z);
    if (startCell == goalCell) {
        outPoints[0] = goalPoint;
        outCount = 1u;
        return true;
    }

    std::fill(nodeState_.begin(), nodeState_.end(), static_cast<u8>(0u));
    std::fill(heapPos_.begin(), heapPos_.end(), static_cast<i32>(-1));
    heapSize_ = 0u;
    gScore_[startCell] = 0.0f;
    fScore_[startCell] = octileHeuristic(startCell, goalCell, grid_.width());
    cameFrom_[startCell] = kInvalidComponent;
    nodeState_[startCell] = 1u;
    heapPushOrDecrease(startCell, fScore_[startCell]);

    bool found = false;
    while (heapSize_ > 0u) {
        const u32 current = heapPop();
        if (nodeState_[current] == 2u) {
            continue;
        }
        nodeState_[current] = 2u;
        if (current == goalCell) {
            found = true;
            break;
        }
        for (const auto &dir : kNeighborDirs) {
            u32 next = 0u;
            if (!grid_.neighbor(current, dir[0], dir[1], next)) {
                continue;
            }
            if (nodeState_[next] == 2u) {
                continue;
            }
            f32 moveCost = (dir[0] != 0 && dir[1] != 0) ? 1.41421356f : 1.0f;
            if (grid_.cells()[next].type == NavCellType::Slope) {
                moveCost *= config_.slopeCostMultiplier;
            }
            const f32 tentative = gScore_[current] + moveCost;
            if (nodeState_[next] == 0u || tentative < gScore_[next]) {
                cameFrom_[next] = current;
                gScore_[next] = tentative;
                fScore_[next] = tentative + octileHeuristic(next, goalCell, grid_.width());
                nodeState_[next] = 1u;
                heapPushOrDecrease(next, fScore_[next]);
            }
        }
    }
    if (!found) {
        return false;
    }

    u32 rawCount = 0u;
    u32 node = goalCell;
    while (rawCount < static_cast<u32>(rawPath_.size())) {
        rawPath_[rawCount++] = node;
        if (node == startCell) {
            break;
        }
        if (cameFrom_[node] == kInvalidComponent) {
            rawCount = 0u;
            break;
        }
        node = cameFrom_[node];
    }
    if (rawCount == 0u || rawPath_[rawCount - 1u] != startCell) {
        return false;
    }
    std::reverse(rawPath_.data(), rawPath_.data() + rawCount);

    Vec3 currentPoint = start;
    u32 currentIndex = 0u;
    u32 count = 0u;
    while (currentIndex + 1u < rawCount) {
        u32 bestIndex = currentIndex + 1u;
        Vec3 bestPoint = grid_.cellCenter(rawPath_[bestIndex]);
        for (u32 candidateIndex = rawCount; candidateIndex-- > currentIndex + 1u;) {
            const Vec3 candidate =
                candidateIndex == rawCount - 1u ? goalPoint
                                                : grid_.cellCenter(rawPath_[candidateIndex]);
            if (grid_.lineOfSight(currentPoint, candidate)) {
                bestIndex = candidateIndex;
                bestPoint = candidate;
                break;
            }
        }
        if (count >= maxPoints) {
            outCount = 0u;
            return false;
        }
        outPoints[count++] = bestPoint;
        currentPoint = bestPoint;
        currentIndex = bestIndex;
    }
    if (count == 0u) {
        outPoints[0] = goalPoint;
        count = 1u;
    }
    outCount = count;
    return true;
}

bool NavWorld::findPath(Vec3 start, Vec3 goal, Vec3 *outPoints, u32 maxPoints,
                        u32 &outCount) noexcept
{
    return computePath(start, goal, outPoints, maxPoints, outCount);
}

void NavWorld::processRequests() noexcept
{
    u32 processed = 0u;
    while (processed < config_.maxRequestsPerStep && requestCount_ > 0u &&
           !requests_.empty()) {
        ++processed;
        const u32 capacity = static_cast<u32>(requests_.size());
        const PathRequest request = requests_[requestHead_];
        requestHead_ = (requestHead_ + 1u) % capacity;
        --requestCount_;
        if (request.agent >= agents_.size()) {
            continue;
        }
        if (pendingForAgent_[request.agent] > 0u) {
            --pendingForAgent_[request.agent];
        }
        NavAgent &agent = agents_[request.agent];
        if (!agent.alive) {
            continue;
        }
        agent.requestPending = pendingForAgent_[request.agent] > 0u;
        const u32 slot = request.agent;
        Vec3 *outPoints =
            pathBuffer_.data() + static_cast<usize>(slot) * config_.maxPathPoints;
        u32 pathCount = 0u;
        const bool ok = computePath(agent.position, request.target, outPoints,
                                    config_.maxPathPoints, pathCount);
        agent.goal = request.target;
        agent.hasGoal = true;
        agent.lastRequestSucceeded = ok;
        if (ok) {
            agent.pathCount = pathCount;
            agent.pathIndex = 0u;
        } else {
            agent.pathCount = 0u;
            agent.pathIndex = 0u;
        }
    }
}

void NavWorld::step(f32 dt) noexcept
{
    if (!built_ || !(dt > 0.0f) || !std::isfinite(dt)) {
        return;
    }
    processRequests();

    const usize count = agents_.size();
    for (usize i = 0; i < count; ++i) {
        preferredVelocity_[i] = Vec3(0.0f, 0.0f, 0.0f);
        separationVelocity_[i] = Vec3(0.0f, 0.0f, 0.0f);
        previousPositions_[i] = Vec3(0.0f, 0.0f, 0.0f);
    }

    for (usize i = 0; i < count; ++i) {
        NavAgent &agent = agents_[i];
        if (!agent.alive || agent.pathCount == 0u || agent.pathIndex >= agent.pathCount) {
            continue;
        }
        const usize base = i * config_.maxPathPoints;
        while (agent.pathIndex < agent.pathCount) {
            const Vec3 &target = pathBuffer_[base + agent.pathIndex];
            const f32 dx = target.x - agent.position.x;
            const f32 dz = target.z - agent.position.z;
            const f32 dist = std::sqrt(dx * dx + dz * dz);
            if (dist <= config_.waypointTolerance) {
                ++agent.pathIndex;
                continue;
            }
            if (agent.maxSpeed > 0.0f) {
                const f32 inv = 1.0f / dist;
                preferredVelocity_[i] =
                    Vec3(dx * inv * agent.maxSpeed, 0.0f, dz * inv * agent.maxSpeed);
            }
            break;
        }
    }

    for (usize i = 0; i < count; ++i) {
        const NavAgent &a = agents_[i];
        if (!a.alive) {
            continue;
        }
        for (usize j = i + 1; j < count; ++j) {
            const NavAgent &b = agents_[j];
            if (!b.alive) {
                continue;
            }
            f32 dx = a.position.x - b.position.x;
            f32 dz = a.position.z - b.position.z;
            const f32 avoid = a.radius + b.radius + config_.neighborMargin;
            const f32 distSq = dx * dx + dz * dz;
            if (distSq >= avoid * avoid) {
                continue;
            }
            f32 dist = std::sqrt(distSq);
            if (dist > 1.0e-6f) {
                dx /= dist;
                dz /= dist;
            } else {
                dx = 1.0f;
                dz = 0.0f;
                dist = 0.0f;
            }
            const f32 push = avoid - dist;
            separationVelocity_[i] = separationVelocity_[i] + Vec3(dx * push, 0.0f, dz * push);
            separationVelocity_[j] = separationVelocity_[j] - Vec3(dx * push, 0.0f, dz * push);
        }
    }

    for (usize i = 0; i < count; ++i) {
        NavAgent &agent = agents_[i];
        if (!agent.alive) {
            continue;
        }
        Vec3 steer = preferredVelocity_[i] +
                     separationVelocity_[i] * config_.separationWeight;
        const f32 maxSteer = agent.maxSpeed > 0.0f ? agent.maxSpeed * 1.5f : 0.0f;
        const f32 speed = std::sqrt(steer.x * steer.x + steer.z * steer.z);
        if (speed > maxSteer && speed > 1.0e-8f) {
            const f32 scale = maxSteer / speed;
            steer.x *= scale;
            steer.z *= scale;
        }
        agent.velocity = Vec3(steer.x, 0.0f, steer.z);
        previousPositions_[i] = agent.position;
        const Vec3 delta(steer.x * dt, 0.0f, steer.z * dt);
        if (!tryMove(agent.position, delta)) {
            agent.velocity = Vec3(0.0f, 0.0f, 0.0f);
        }
    }

    for (u32 iteration = 0u; iteration < config_.separationIterations; ++iteration) {
        bool any = false;
        for (usize i = 0; i < count; ++i) {
            NavAgent &a = agents_[i];
            if (!a.alive) {
                continue;
            }
            for (usize j = i + 1; j < count; ++j) {
                NavAgent &b = agents_[j];
                if (!b.alive) {
                    continue;
                }
                f32 dx = a.position.x - b.position.x;
                f32 dz = a.position.z - b.position.z;
                const f32 minDist = a.radius + b.radius;
                const f32 distSq = dx * dx + dz * dz;
                if (distSq >= minDist * minDist) {
                    continue;
                }
                f32 dist = std::sqrt(distSq);
                if (dist > 1.0e-6f) {
                    dx /= dist;
                    dz /= dist;
                } else {
                    dx = 1.0f;
                    dz = 0.0f;
                    dist = 0.0f;
                }
                const f32 overlap = minDist - dist;
                if (overlap <= 0.0f) {
                    continue;
                }
                const Vec3 push(dx * overlap * 0.5f, 0.0f, dz * overlap * 0.5f);
                const bool movedA = tryMove(a.position, push);
                const bool movedB = tryMove(b.position, Vec3(-push.x, 0.0f, -push.z));
                if (movedA || movedB) {
                    any = true;
                }
            }
        }
        if (!any) {
            break;
        }
    }

    const f32 invDt = 1.0f / dt;
    for (usize i = 0; i < count; ++i) {
        NavAgent &agent = agents_[i];
        if (!agent.alive) {
            continue;
        }
        const Vec3 moved = agent.position - previousPositions_[i];
        Vec3 velocity(moved.x * invDt, 0.0f, moved.z * invDt);
        const f32 maxSteer = agent.maxSpeed > 0.0f ? agent.maxSpeed * 1.5f : 0.0f;
        const f32 speed = std::sqrt(velocity.x * velocity.x + velocity.z * velocity.z);
        if (speed > maxSteer && speed > 1.0e-8f) {
            const f32 scale = maxSteer / speed;
            velocity.x *= scale;
            velocity.z *= scale;
        }
        agent.velocity = velocity;
    }
}

} // namespace apex::nav
