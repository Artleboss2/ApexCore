#include "renderer/patch.h"

#include <cmath>

#include "core/arena.h"

namespace apex::renderer {

namespace {

constexpr u32 kMinSegments = 2;

u32 clampSegments(u32 value) noexcept
{
    if (value < kMinSegments) {
        return kMinSegments;
    }
    if (value > kPatchMaxSegments) {
        return kPatchMaxSegments;
    }
    return value;
}

// Subdivision by camera distance. The edges are the switch distances, and the
// hysteresis around them keeps a patch from rebuilding when the camera drifts
// by a few centimetres.
constexpr f32 kLodEdges[3] = {9.0f, 18.0f, 34.0f};
constexpr u32 kLodSegments[4] = {16u, 8u, 4u, 2u};
constexpr f32 kLodHysteresis = 2.0f;

i32 bucketOf(f32 distance, i32 current) noexcept
{
    i32 bucket = 0;
    while (bucket < 3 && distance >= kLodEdges[bucket]) {
        ++bucket;
    }
    if (current >= 0 && current != bucket) {
        if (bucket > current && distance < kLodEdges[current] + kLodHysteresis) {
            bucket = current;
        } else if (bucket < current && distance > kLodEdges[bucket] - kLodHysteresis) {
            bucket = current;
        }
    }
    return bucket;
}

} // namespace

void updateBounds(BezierPatch &patch) noexcept
{
    Bounds3 bounds;
    bounds.min = patch.control[0];
    bounds.max = patch.control[0];
    for (u32 i = 1; i < 16; ++i) {
        const Vec3 &p = patch.control[i];
        bounds.min.x = std::fmin(bounds.min.x, p.x);
        bounds.min.y = std::fmin(bounds.min.y, p.y);
        bounds.min.z = std::fmin(bounds.min.z, p.z);
        bounds.max.x = std::fmax(bounds.max.x, p.x);
        bounds.max.y = std::fmax(bounds.max.y, p.y);
        bounds.max.z = std::fmax(bounds.max.z, p.z);
    }
    patch.bounds = bounds;
}

void bernstein3(f32 t, f32 out[4]) noexcept
{
    const f32 u = 1.0f - t;
    out[0] = u * u * u;
    out[1] = 3.0f * t * u * u;
    out[2] = 3.0f * t * t * u;
    out[3] = t * t * t;
}

void bernsteinDerivative3(f32 t, f32 out[3]) noexcept
{
    // d/dt of the cubic basis is 3 times the quadratic basis.
    const f32 u = 1.0f - t;
    out[0] = 3.0f * u * u;
    out[1] = 6.0f * t * u;
    out[2] = 3.0f * t * t;
}

u32 tessellate(const BezierPatch &patch, u32 uSegments, u32 vSegments, Vertex *out,
               u32 capacity) noexcept
{
    uSegments = clampSegments(uSegments);
    vSegments = clampSegments(vSegments);
    const u32 total = (uSegments + 1u) * (vSegments + 1u);
    if (out == nullptr || total > capacity) {
        return 0;
    }

    // Basis tables, built once per patch instead of once per vertex: the inner
    // loop is then only weighted sums.
    f32 bu[kPatchMaxSegments + 1u][4];
    f32 bv[kPatchMaxSegments + 1u][4];
    f32 du[kPatchMaxSegments + 1u][3];
    f32 dv[kPatchMaxSegments + 1u][3];
    for (u32 i = 0; i <= uSegments; ++i) {
        const f32 t = static_cast<f32>(i) / static_cast<f32>(uSegments);
        bernstein3(t, bu[i]);
        bernsteinDerivative3(t, du[i]);
    }
    for (u32 j = 0; j <= vSegments; ++j) {
        const f32 t = static_cast<f32>(j) / static_cast<f32>(vSegments);
        bernstein3(t, bv[j]);
        bernsteinDerivative3(t, dv[j]);
    }

    const Vec3 fallback(0.0f, 1.0f, 0.0f);
    u32 at = 0;
    for (u32 i = 0; i <= uSegments; ++i) {
        for (u32 j = 0; j <= vSegments; ++j) {
            Vec3 position;
            Vec3 tangentU;
            Vec3 tangentV;
            for (u32 a = 0; a < 4; ++a) {
                for (u32 b = 0; b < 4; ++b) {
                    position += patch.control[a * 4u + b] * (bu[i][a] * bv[j][b]);
                }
            }
            for (u32 a = 0; a < 3; ++a) {
                for (u32 b = 0; b < 4; ++b) {
                    const Vec3 delta =
                        patch.control[(a + 1u) * 4u + b] - patch.control[a * 4u + b];
                    tangentU += delta * (du[i][a] * bv[j][b]);
                }
            }
            for (u32 a = 0; a < 4; ++a) {
                for (u32 b = 0; b < 3; ++b) {
                    const Vec3 delta =
                        patch.control[a * 4u + b + 1u] - patch.control[a * 4u + b];
                    tangentV += delta * (bu[i][a] * dv[j][b]);
                }
            }
            // The factor 3 of both derivatives cancels in the normalisation.
            Vec3 normal = cross(tangentU, tangentV);
            const f32 len = length(normal);
            normal = len > 1e-8f ? normal / len : fallback;

            const f32 u = static_cast<f32>(i) / static_cast<f32>(uSegments);
            const f32 v = static_cast<f32>(j) / static_cast<f32>(vSegments);
            Vec3 tangent = tangentU;
            const f32 tangentLen = length(tangent);
            tangent = tangentLen > 1e-8f ? tangent / tangentLen : Vec3(1.0f, 0.0f, 0.0f);
            tangent = normalize(tangent - normal * dot(normal, tangent));
            const f32 tangentSign = dot(cross(normal, tangent), tangentV) < 0.0f ? -1.0f : 1.0f;
            out[at++] = Vertex{position, normal,
                               Vec2(patch.uvOffset.x + u * patch.uvScale.x,
                                    patch.uvOffset.y + v * patch.uvScale.y),
                               tangent, tangentSign};
        }
    }
    return at;
}

void frustumPlanes(const Mat4 &viewProjection, Vec4 out[6]) noexcept
{
    // Column-major matrix: row r is m[r], m[4 + r], m[8 + r], m[12 + r].
    const auto row = [&](u32 r, Vec4 &v) noexcept {
        v = Vec4(viewProjection.m[r], viewProjection.m[4u + r], viewProjection.m[8u + r],
                 viewProjection.m[12u + r]);
    };
    Vec4 r0;
    Vec4 r1;
    Vec4 r2;
    Vec4 r3;
    row(0, r0);
    row(1, r1);
    row(2, r2);
    row(3, r3);

    out[0] = Vec4(r3.x + r0.x, r3.y + r0.y, r3.z + r0.z, r3.w + r0.w); // left
    out[1] = Vec4(r3.x - r0.x, r3.y - r0.y, r3.z - r0.z, r3.w - r0.w); // right
    out[2] = Vec4(r3.x + r1.x, r3.y + r1.y, r3.z + r1.z, r3.w + r1.w); // bottom
    out[3] = Vec4(r3.x - r1.x, r3.y - r1.y, r3.z - r1.z, r3.w - r1.w); // top
    out[4] = Vec4(r3.x + r2.x, r3.y + r2.y, r3.z + r2.z, r3.w + r2.w); // near
    out[5] = Vec4(r3.x - r2.x, r3.y - r2.y, r3.z - r2.z, r3.w - r2.w); // far
}

bool boundsInFrustum(const Vec4 planes[6], const Bounds3 &bounds) noexcept
{
    for (u32 i = 0; i < 6; ++i) {
        const Vec4 &plane = planes[i];
        // The corner that leans furthest along the plane normal: if even that
        // one is behind the plane, the whole box is outside.
        const f32 x = plane.x >= 0.0f ? bounds.max.x : bounds.min.x;
        const f32 y = plane.y >= 0.0f ? bounds.max.y : bounds.min.y;
        const f32 z = plane.z >= 0.0f ? bounds.max.z : bounds.min.z;
        if (plane.x * x + plane.y * y + plane.z * z + plane.w < 0.0f) {
            return false;
        }
    }
    return true;
}

bool PatchScene::init(memory::ArenaAllocator &arena, Geometry &geometry) noexcept
{
    (void)arena;
    if (geometry.vertices == nullptr || geometry.indices == nullptr) {
        return false;
    }
    vertices_ = geometry.vertices;
    vertexBase_ = geometry.vertexCount;
    vertexCount_ = geometry.vertexCount;
    vertexCapacity_ = geometry.patchVertexCapacity != 0u ? geometry.patchVertexCapacity
                                                        : geometry.vertexCapacity;
    indices_ = geometry.indices;
    indexBase_ = geometry.indexCount;
    indexCount_ = geometry.indexCount;
    indexCapacity_ = geometry.patchIndexCapacity != 0u ? geometry.patchIndexCapacity
                                                      : geometry.indexCapacity;
    count_ = 0;
    rangeCount_ = 0;
    stats_ = PatchStats{};
    return true;
}

void PatchScene::clear() noexcept
{
    count_ = 0;
    // The shared index lists stay: they are keyed by resolution and reused by
    // the next scene. Only the per-patch slots go back.
    vertexCount_ = vertexBase_;
    stats_ = PatchStats{};
    (void)indexBase_;
}

u32 PatchScene::add(const BezierPatch &source) noexcept
{
    if (count_ >= kPatchMaxInstances) {
        return kInvalidPatch;
    }
    // Every patch owns the largest grid up front: a level of detail change then
    // writes in place, with no allocation and no reallocation.
    if (vertexCount_ + kPatchGrid > vertexCapacity_) {
        return kInvalidPatch;
    }

    Entry &entry = entries_[count_];
    entry = Entry{};
    entry.patch = source;
    entry.patch.uSegments = clampSegments(source.uSegments);
    entry.patch.vSegments = clampSegments(source.vSegments);
    updateBounds(entry.patch);
    entry.firstVertex = vertexCount_;
    vertexCount_ += kPatchGrid;
    return count_++;
}

IndexRange *PatchScene::indexRange(u32 uSegments, u32 vSegments) noexcept
{
    const u32 key = (uSegments << 16u) | vSegments;
    for (u32 i = 0; i < rangeCount_; ++i) {
        if (ranges_[i].key == key) {
            return &ranges_[i];
        }
    }
    if (rangeCount_ >= 16u) {
        return nullptr;
    }
    const u32 needed = uSegments * vSegments * 6u;
    if (indexCount_ + needed > indexCapacity_) {
        return nullptr;
    }

    IndexRange &range = ranges_[rangeCount_];
    range.key = key;
    range.firstIndex = indexCount_;
    range.indexCount = needed;

    u32 *out = indices_ + indexCount_;
    const u32 stride = uSegments + 1u;
    u32 at = 0;
    for (u32 i = 0; i < uSegments; ++i) {
        for (u32 j = 0; j < vSegments; ++j) {
            const u32 a = i * stride + j;
            const u32 b = a + stride;
            out[at++] = a;
            out[at++] = b;
            out[at++] = b + 1u;
            out[at++] = a;
            out[at++] = b + 1u;
            out[at++] = a + 1u;
        }
    }

    indexCount_ += needed;
    ++rangeCount_;
    return &range;
}

void PatchScene::submit(Renderer &renderer, const Mat4 &viewProjection, Vec3 eye) noexcept
{
    stats_ = PatchStats{};
    stats_.patches = count_;
    if (count_ == 0) {
        return;
    }

    Vec4 planes[6];
    frustumPlanes(viewProjection, planes);
    const Mat4 model = Mat4::identity();

    for (u32 i = 0; i < count_; ++i) {
        Entry &entry = entries_[i];
        BezierPatch &patch = entry.patch;

        if (!boundsInFrustum(planes, patch.bounds)) {
            ++stats_.culled;
            continue;
        }

        const Vec3 centre = (patch.bounds.min + patch.bounds.max) * 0.5f;
        const f32 distance = length(centre - eye);
        const i32 current = entry.ready ? static_cast<i32>(entry.bucket) : -1;
        const u32 bucket = static_cast<u32>(bucketOf(distance, current));

        u32 uSegments = kLodSegments[bucket];
        u32 vSegments = kLodSegments[bucket];
        if (uSegments > patch.uSegments) {
            uSegments = patch.uSegments;
        }
        if (vSegments > patch.vSegments) {
            vSegments = patch.vSegments;
        }

        if (!entry.ready || patch.dirty || patch.generation != entry.cachedGeneration ||
            uSegments != entry.uSegments || vSegments != entry.vSegments) {
            const u32 count = tessellate(patch, uSegments, vSegments, vertices_ + entry.firstVertex,
                                         kPatchGrid);
            if (count == 0) {
                continue;
            }
            IndexRange *range = indexRange(uSegments, vSegments);
            if (range == nullptr) {
                continue;
            }
            entry.uSegments = uSegments;
            entry.vSegments = vSegments;
            entry.bucket = bucket;
            entry.indexKey = range->key;
            entry.firstIndex = range->firstIndex;
            entry.indexCount = range->indexCount;
            entry.cachedGeneration = patch.generation;
            entry.ready = true;
            patch.dirty = false;
            ++stats_.tessellated;
        } else {
            entry.bucket = bucket;
            ++stats_.cached;
        }

        stats_.triangles += entry.indexCount / 3u;
        renderer.drawRange(entry.firstVertex, entry.firstIndex, entry.indexCount, patch.texture,
                           patch.color, model, viewProjection,
                           Vec2(patch.uvScale.x, patch.uvScale.y));
    }
}

} // namespace apex::renderer
