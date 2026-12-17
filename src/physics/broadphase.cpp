#include "physics/broadphase.h"

#include <algorithm>
#include <cmath>

namespace apex::physics {

namespace {

bool cellLess(const Broadphase::CellEntry &a, const Broadphase::CellEntry &b) noexcept
{
    if (a.x != b.x) return a.x < b.x;
    if (a.y != b.y) return a.y < b.y;
    if (a.z != b.z) return a.z < b.z;
    return a.proxy < b.proxy;
}

bool pairLess(const BroadphasePair &a, const BroadphasePair &b) noexcept
{
    if (a.a != b.a) return a.a < b.a;
    return a.b < b.b;
}

bool samePair(const BroadphasePair &a, const BroadphasePair &b) noexcept
{
    return a.a == b.a && a.b == b.b;
}

} // namespace

void Broadphase::setCellSize(f32 cellSize) noexcept
{
    cellSize_ = cellSize > 0.01f ? cellSize : 0.01f;
}

void Broadphase::reserve(u32 proxyCapacity) noexcept
{
    proxies_.reserve(proxyCapacity);
    cells_.reserve(static_cast<usize>(proxyCapacity) * 8u);
    large_.reserve(proxyCapacity);
    nodes_.reserve(static_cast<usize>(proxyCapacity) * 2u + 1u);
    order_.reserve(proxyCapacity);
    hitsScratch_.reserve(proxyCapacity);
}

void Broadphase::build(const std::vector<BroadphaseProxy> &proxies) noexcept
{
    proxies_ = proxies;
    std::sort(proxies_.begin(), proxies_.end(),
              [](const BroadphaseProxy &a, const BroadphaseProxy &b) { return a.id < b.id; });
    cells_.clear();
    large_.clear();
    nodes_.clear();
    order_.clear();

    if (mode_ == BroadphaseMode::Grid) {
        const f32 inv = 1.0f / cellSize_;
        for (u32 i = 0; i < static_cast<u32>(proxies_.size()); ++i) {
            const Aabb &box = proxies_[i].aabb;
            const i64 minX = static_cast<i64>(std::floor(box.min.x * inv));
            const i64 minY = static_cast<i64>(std::floor(box.min.y * inv));
            const i64 minZ = static_cast<i64>(std::floor(box.min.z * inv));
            const i64 maxX = static_cast<i64>(std::floor(box.max.x * inv));
            const i64 maxY = static_cast<i64>(std::floor(box.max.y * inv));
            const i64 maxZ = static_cast<i64>(std::floor(box.max.z * inv));
            const i64 spanX = maxX - minX + 1;
            const i64 spanY = maxY - minY + 1;
            const i64 spanZ = maxZ - minZ + 1;
            if (spanX <= 0 || spanY <= 0 || spanZ <= 0 ||
                spanX * spanY * spanZ > 4096) {
                large_.push_back(i);
                continue;
            }
            for (i64 x = minX; x <= maxX; ++x) {
                for (i64 y = minY; y <= maxY; ++y) {
                    for (i64 z = minZ; z <= maxZ; ++z) {
                        cells_.push_back(CellEntry{x, y, z, i});
                    }
                }
            }
        }
        std::sort(cells_.begin(), cells_.end(), cellLess);
    } else {
        order_.resize(proxies_.size());
        for (u32 i = 0; i < static_cast<u32>(order_.size()); ++i) {
            order_[i] = i;
        }
        nodes_.reserve(proxies_.size() * 2u);
        if (!proxies_.empty()) {
            (void)buildNode(0, static_cast<u32>(proxies_.size()));
        }
    }
}

u32 Broadphase::buildNode(u32 start, u32 count) noexcept
{
    BvhNode node;
    node.aabb = proxies_[order_[start]].aabb;
    for (u32 i = 1; i < count; ++i) {
        const Aabb &box = proxies_[order_[start + i]].aabb;
        node.aabb.expand(box.min);
        node.aabb.expand(box.max);
    }
    const u32 index = static_cast<u32>(nodes_.size());
    nodes_.push_back(node);
    if (count <= 4u) {
        nodes_[index].leaf = true;
        nodes_[index].start = start;
        nodes_[index].count = count;
        return index;
    }
    const Vec3 extents = node.aabb.extents();
    int axis = 0;
    if (extents.y > extents.x && extents.y >= extents.z) {
        axis = 1;
    } else if (extents.z > extents.x && extents.z > extents.y) {
        axis = 2;
    }
    const auto centroid = [this](u32 proxyIndex) noexcept {
        return proxies_[proxyIndex].aabb.center();
    };
    std::sort(order_.begin() + start, order_.begin() + start + count,
              [this, axis, &centroid](u32 a, u32 b) {
                  const Vec3 ca = centroid(a);
                  const Vec3 cb = centroid(b);
                  const f32 va = axis == 0 ? ca.x : (axis == 1 ? ca.y : ca.z);
                  const f32 vb = axis == 0 ? cb.x : (axis == 1 ? cb.y : cb.z);
                  if (va != vb) return va < vb;
                  return proxies_[a].id < proxies_[b].id;
              });
    const u32 mid = count / 2u;
    const u32 left = buildNode(start, mid);
    const u32 right = buildNode(start + mid, count - mid);
    nodes_[index].left = left;
    nodes_[index].right = right;
    nodes_[index].leaf = false;
    return index;
}

void Broadphase::queryNode(u32 nodeIndex, const Aabb &box, std::vector<u32> &out) const noexcept
{
    if (nodeIndex >= nodes_.size()) {
        return;
    }
    const BvhNode &node = nodes_[nodeIndex];
    if (!node.aabb.overlaps(box)) {
        return;
    }
    if (node.leaf) {
        for (u32 i = 0; i < node.count; ++i) {
            const u32 proxyIndex = order_[node.start + i];
            if (proxies_[proxyIndex].aabb.overlaps(box)) {
                out.push_back(proxies_[proxyIndex].id);
            }
        }
        return;
    }
    queryNode(node.left, box, out);
    queryNode(node.right, box, out);
}

void Broadphase::pairs(std::vector<BroadphasePair> &out) const noexcept
{
    out.clear();
    if (proxies_.size() < 2u) {
        return;
    }
    if (mode_ == BroadphaseMode::Grid) {
        usize at = 0;
        while (at < cells_.size()) {
            usize end = at + 1u;
            while (end < cells_.size() && cells_[end].x == cells_[at].x &&
                   cells_[end].y == cells_[at].y && cells_[end].z == cells_[at].z) {
                ++end;
            }
            for (usize i = at; i < end; ++i) {
                for (usize j = i + 1u; j < end; ++j) {
                    const u32 a = cells_[i].proxy;
                    const u32 b = cells_[j].proxy;
                    if (a == b) {
                        continue;
                    }
                    if (!proxies_[a].aabb.overlaps(proxies_[b].aabb)) {
                        continue;
                    }
                    const u32 lo = std::min(proxies_[a].id, proxies_[b].id);
                    const u32 hi = std::max(proxies_[a].id, proxies_[b].id);
                    out.push_back(BroadphasePair{lo, hi});
                }
            }
            at = end;
        }
        for (u32 largeIndex : large_) {
            for (u32 other = 0; other < static_cast<u32>(proxies_.size()); ++other) {
                if (other == largeIndex) {
                    continue;
                }
                if (!proxies_[largeIndex].aabb.overlaps(proxies_[other].aabb)) {
                    continue;
                }
                const u32 lo = std::min(proxies_[largeIndex].id, proxies_[other].id);
                const u32 hi = std::max(proxies_[largeIndex].id, proxies_[other].id);
                out.push_back(BroadphasePair{lo, hi});
            }
        }
    } else {
        for (u32 i = 0; i < static_cast<u32>(proxies_.size()); ++i) {
            hitsScratch_.clear();
            queryNode(0, proxies_[i].aabb, hitsScratch_);
            for (u32 id : hitsScratch_) {
                if (id > proxies_[i].id) {
                    out.push_back(BroadphasePair{proxies_[i].id, id});
                }
            }
        }
    }
    std::sort(out.begin(), out.end(), pairLess);
    out.erase(std::unique(out.begin(), out.end(), samePair), out.end());
}

void Broadphase::query(const Aabb &box, std::vector<u32> &out) const noexcept
{
    out.clear();
    if (mode_ == BroadphaseMode::Grid) {
        const f32 inv = 1.0f / cellSize_;
        const i64 minX = static_cast<i64>(std::floor(box.min.x * inv));
        const i64 minY = static_cast<i64>(std::floor(box.min.y * inv));
        const i64 minZ = static_cast<i64>(std::floor(box.min.z * inv));
        const i64 maxX = static_cast<i64>(std::floor(box.max.x * inv));
        const i64 maxY = static_cast<i64>(std::floor(box.max.y * inv));
        const i64 maxZ = static_cast<i64>(std::floor(box.max.z * inv));
        for (const CellEntry &entry : cells_) {
            if (entry.x < minX || entry.x > maxX || entry.y < minY || entry.y > maxY ||
                entry.z < minZ || entry.z > maxZ) {
                continue;
            }
            if (proxies_[entry.proxy].aabb.overlaps(box)) {
                out.push_back(proxies_[entry.proxy].id);
            }
        }
        for (u32 largeIndex : large_) {
            if (proxies_[largeIndex].aabb.overlaps(box)) {
                out.push_back(proxies_[largeIndex].id);
            }
        }
    } else if (!nodes_.empty()) {
        queryNode(0, box, out);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

} // namespace apex::physics
