#pragma once

// Deterministic broadphase: uniform grid or bounding volume hierarchy.
// Both modes return the same sorted list of overlapping proxy pairs.

#include <vector>

#include "physics/shape.h"

namespace apex::physics {

enum class BroadphaseMode : u32 {
    Grid = 0,
    BVH = 1,
};

struct BroadphaseProxy {
    u32 id = 0;
    Aabb aabb{};
};

struct BroadphasePair {
    u32 a = 0;
    u32 b = 0;
};

class Broadphase {
public:
    Broadphase() = default;

    void setMode(BroadphaseMode mode) noexcept { mode_ = mode; }
    [[nodiscard]] BroadphaseMode mode() const noexcept { return mode_; }
    void setCellSize(f32 cellSize) noexcept;
    [[nodiscard]] f32 cellSize() const noexcept { return cellSize_; }

    // Reserves the internal arrays once so steady-state builds stay allocation-free.
    void reserve(u32 proxyCapacity) noexcept;
    void build(const std::vector<BroadphaseProxy> &proxies) noexcept;
    void pairs(std::vector<BroadphasePair> &out) const noexcept;
    void query(const Aabb &box, std::vector<u32> &out) const noexcept;

    [[nodiscard]] u32 nodeCount() const noexcept { return static_cast<u32>(nodes_.size()); }
    [[nodiscard]] u32 cellCount() const noexcept { return static_cast<u32>(cells_.size()); }

    struct CellEntry {
        i64 x = 0;
        i64 y = 0;
        i64 z = 0;
        u32 proxy = 0;
    };

private:
    struct BvhNode {
        Aabb aabb{};
        u32 left = 0;
        u32 right = 0;
        u32 start = 0;
        u32 count = 0;
        bool leaf = false;
    };

    u32 buildNode(u32 start, u32 count) noexcept;
    void queryNode(u32 node, const Aabb &box, std::vector<u32> &out) const noexcept;

    BroadphaseMode mode_ = BroadphaseMode::BVH;
    f32 cellSize_ = 2.0f;
    std::vector<BroadphaseProxy> proxies_;
    std::vector<CellEntry> cells_;
    std::vector<u32> large_;
    std::vector<BvhNode> nodes_;
    std::vector<u32> order_;
    mutable std::vector<u32> hitsScratch_;
};

} // namespace apex::physics
