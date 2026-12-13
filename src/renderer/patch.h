#pragma once

// Bicubic Bezier patches.
//
// A patch is a 4x4 grid of control points. It is tessellated into the very same
// vertex and index arrays the triangle meshes already live in, so the
// rasterizer needs no new pixel code: a patch becomes a normal indexed draw
// with a base vertex.
//
// The cache is the point of the file. A patch is tessellated only when its
// control points, its generation or its subdivision level change. Moving the
// camera over static geometry therefore costs zero tessellation: the vertex
// buffer from the previous frame is reused as is.
//
// Numbers (16x16 subdivision, 96 patches, 2..16 segments) are sized for the
// frame budget of the target laptop: one dirty 16x16 patch is 289 vertices and
// 1536 indices, well under a millisecond.

#include "core/math.h"
#include "core/types.h"
#include "renderer/mesh.h"
#include "renderer/renderer.h"

namespace apex::memory {
class ArenaAllocator;
}

namespace apex::renderer {

inline constexpr u32 kPatchMaxSegments = 16;
inline constexpr u32 kPatchGrid = (kPatchMaxSegments + 1u) * (kPatchMaxSegments + 1u);
inline constexpr u32 kPatchMaxInstances = 96;
inline constexpr u32 kInvalidPatch = 0xFFFFFFFFu;

struct Bounds3 {
    Vec3 min{};
    Vec3 max{};
};

// Row-major: control[i * 4 + j], i along u, j along v.
struct BezierPatch {
    Vec3 control[16]{};
    // Authored maximum subdivision per direction: the camera level of detail
    // only ever goes below it.
    u32 uSegments = 8;
    u32 vSegments = 8;
    // Bumped by setControl(): the cache compares it with its own copy.
    u32 generation = 1;
    bool dirty = true;
    // Cached box around the 16 control points. A Bezier surface stays inside
    // the convex hull of its control points, so this box is a valid bounds.
    Bounds3 bounds{};
    TextureId texture = TextureId::White;
    u32 color = 0xFFFFFFu;
    Vec3 uvScale{1.0f, 1.0f, 1.0f};
    Vec3 uvOffset{0.0f, 0.0f, 0.0f};
};

struct PatchStats {
    u32 patches = 0;
    u32 tessellated = 0; // patches rebuilt this frame
    u32 cached = 0;      // patches drawn from the cache this frame
    u32 culled = 0;      // patches outside the view volume this frame
    u32 triangles = 0;   // triangles submitted this frame
};

// Recomputes patch.bounds from the control points.
void updateBounds(BezierPatch &patch) noexcept;

// Cubic Bernstein weights and their derivatives at t, on the stack. Evaluating
// every step once and reusing the weights turns the surface into multiply-adds:
// no polynomial is evaluated per vertex.
void bernstein3(f32 t, f32 out[4]) noexcept;
void bernsteinDerivative3(f32 t, f32 out[3]) noexcept;

// Evaluates the surface and its analytical normal into out. capacity must hold
// (uSegments + 1) * (vSegments + 1) vertices. Returns the vertex count, or 0.
u32 tessellate(const BezierPatch &patch, u32 uSegments, u32 vSegments, Vertex *out,
               u32 capacity) noexcept;

// One index list per (u, v) resolution, shared by every patch that uses that
// resolution. The indices are relative to the first vertex of the patch: the
// draw call carries the base vertex, like a GPU base-vertex draw.
struct IndexRange {
    u32 key = 0;
    u32 firstIndex = 0;
    u32 indexCount = 0;
};

class PatchScene {
public:
    [[nodiscard]] bool init(memory::ArenaAllocator &arena, Geometry &geometry) noexcept;

    void clear() noexcept;

    [[nodiscard]] u32 count() const noexcept { return count_; }
    [[nodiscard]] BezierPatch &patch(u32 index) noexcept { return entries_[index].patch; }

    // The returned index is valid until clear(). kInvalidPatch when the vertex
    // budget is exhausted.
    [[nodiscard]] u32 add(const BezierPatch &patch) noexcept;

    // Culls, syncs the cache and submits one draw per visible patch.
    void submit(Renderer &renderer, const Mat4 &viewProjection, Vec3 eye) noexcept;

    [[nodiscard]] const PatchStats &stats() const noexcept { return stats_; }

private:
    struct Entry {
        BezierPatch patch;
        u32 firstVertex = 0;
        u32 bucket = 0;
        u32 uSegments = 0;
        u32 vSegments = 0;
        u32 indexKey = 0;
        u32 firstIndex = 0;
        u32 indexCount = 0;
        u32 cachedGeneration = 0;
        bool ready = false;
    };

    [[nodiscard]] IndexRange *indexRange(u32 uSegments, u32 vSegments) noexcept;

    Entry entries_[kPatchMaxInstances]{};
    u32 count_ = 0;

    Vertex *vertices_ = nullptr; // patch region of the shared vertex array
    u32 vertexBase_ = 0;         // first vertex the patches may use
    u32 vertexCount_ = 0;        // next free vertex, absolute
    u32 vertexCapacity_ = 0;
    u32 *indices_ = nullptr;     // patch region of the shared index array
    u32 indexBase_ = 0;          // first index the patches may use
    u32 indexCount_ = 0;         // next free index, absolute
    u32 indexCapacity_ = 0;

    IndexRange ranges_[16]{};
    u32 rangeCount_ = 0;
    PatchStats stats_{};
};

// Splits the view-projection matrix into six planes, for the patch bounds test.
void frustumPlanes(const Mat4 &viewProjection, Vec4 out[6]) noexcept;
[[nodiscard]] bool boundsInFrustum(const Vec4 planes[6], const Bounds3 &bounds) noexcept;

} // namespace apex::renderer
