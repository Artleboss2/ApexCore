#include "renderer/mesh.h"

#include <cmath>

#include "core/arena.h"

// The baked prop: written by packaging/models/bake_models.sh from an STL
// exported from Forgent3D. Optional on purpose, so a clone with no model still
// builds and runs.
#if __has_include("renderer/prop_mesh.h")
#include "renderer/prop_mesh.h"
#define APEX_HAS_BAKED_PROP 1
#else
#define APEX_HAS_BAKED_PROP 0
#endif

namespace apex::renderer {

namespace {

// Baked meshes take about 1 400 vertices. The rest of the two arrays is the
// patch cache: 14 900 vertices is 51 patches of 16x16, the index side carries
// one shared topology per resolution.
constexpr u32 kMaxPatchVertices = 16384;
constexpr u32 kMaxPatchIndices = 49152;
constexpr u32 kMaxRuntimeVertices = 16384;
constexpr u32 kMaxRuntimeIndices = 49152;
constexpr u32 kMaxTerrainVertices = 12288;
constexpr u32 kMaxTerrainIndices = 49152;
constexpr u32 kMaxSkinnedVertices = 8192;
constexpr u32 kMaxSkinnedIndices = 24576;
constexpr u32 kMaxVertices =
    kMaxPatchVertices + kMaxRuntimeVertices + kMaxTerrainVertices + kMaxSkinnedVertices;
constexpr u32 kMaxIndices =
    kMaxPatchIndices + kMaxRuntimeIndices + kMaxTerrainIndices + kMaxSkinnedIndices;

struct Builder {
    Vertex *vertices;
    u32 *indices;
    u32 vertexCount = 0;
    u32 indexCount = 0;

    u32 addVertex(Vec3 position, Vec3 normal, f32 u, f32 v) noexcept
    {
        vertices[vertexCount] = Vertex{position, normal, Vec2(u, v)};
        return vertexCount++;
    }

    // Generates the tangent frame of every baked vertex from the triangle UV
    // derivatives (load-time bake, as required for normal mapping). The
    // bitangent handedness is stored as a sign so cross(N, T) * sign follows
    // the direction of increasing UV v.
    void generateTangents(memory::ArenaAllocator &arena, Geometry &geometry) noexcept
    {
        Vec3 *tanAcc = arena.allocateArray<Vec3>(geometry.vertexCount);
        Vec3 *bitAcc = arena.allocateArray<Vec3>(geometry.vertexCount);
        if (tanAcc == nullptr || bitAcc == nullptr) {
            return;
        }
        for (u32 i = 0; i < geometry.vertexCount; ++i) {
            tanAcc[i] = Vec3(0.0f, 0.0f, 0.0f);
            bitAcc[i] = Vec3(0.0f, 0.0f, 0.0f);
        }
        for (u32 mesh = 0; mesh < kMeshCount; ++mesh) {
            const MeshRange &range = geometry.meshes[mesh];
            for (u32 i = 0; i + 2 < range.indexCount; i += 3) {
                const u32 i0 = geometry.indices[range.firstIndex + i];
                const u32 i1 = geometry.indices[range.firstIndex + i + 1];
                const u32 i2 = geometry.indices[range.firstIndex + i + 2];
                const Vertex &v0 = geometry.vertices[i0];
                const Vertex &v1 = geometry.vertices[i1];
                const Vertex &v2 = geometry.vertices[i2];
                const Vec3 e1 = v1.position - v0.position;
                const Vec3 e2 = v2.position - v0.position;
                const f32 du1 = v1.uv.x - v0.uv.x;
                const f32 dv1 = v1.uv.y - v0.uv.y;
                const f32 du2 = v2.uv.x - v0.uv.x;
                const f32 dv2 = v2.uv.y - v0.uv.y;
                const f32 det = du1 * dv2 - du2 * dv1;
                if (std::fabs(det) < 1e-12f) {
                    continue;
                }
                const f32 inv = 1.0f / det;
                const Vec3 t = (e1 * dv2 - e2 * dv1) * inv;
                const Vec3 b = (e2 * du1 - e1 * du2) * inv;
                tanAcc[i0] += t;
                tanAcc[i1] += t;
                tanAcc[i2] += t;
                bitAcc[i0] += b;
                bitAcc[i1] += b;
                bitAcc[i2] += b;
            }
        }
        for (u32 i = 0; i < geometry.vertexCount; ++i) {
            Vertex &vertex = geometry.vertices[i];
            const f32 nLen = std::sqrt(vertex.normal.x * vertex.normal.x +
                                       vertex.normal.y * vertex.normal.y +
                                       vertex.normal.z * vertex.normal.z);
            const Vec3 n = nLen > 1e-6f ? vertex.normal / nLen
                                         : Vec3(0.0f, 1.0f, 0.0f);
            Vec3 t = tanAcc[i] - n * dot(n, tanAcc[i]);
            const f32 tLen = std::sqrt(t.x * t.x + t.y * t.y + t.z * t.z);
            if (tLen > 1e-5f) {
                t = t / tLen;
            } else {
                // Degenerate UVs (sphere poles): any tangent perpendicular to N.
                const Vec3 axis = std::fabs(n.y) < 0.9f ? Vec3(0.0f, 1.0f, 0.0f)
                                                         : Vec3(1.0f, 0.0f, 0.0f);
                t = normalize(cross(axis, n));
            }
            vertex.normal = n;
            vertex.tangent = t;
            vertex.tangentSign = dot(cross(n, t), bitAcc[i]) < 0.0f ? -1.0f : 1.0f;
        }
    }

    void addTriangle(u32 a, u32 b, u32 c) noexcept
    {
        indices[indexCount++] = a;
        indices[indexCount++] = b;
        indices[indexCount++] = c;
    }
};

void buildBox(Builder &b, MeshRange &range) noexcept
{
    range.firstVertex = b.vertexCount;
    range.firstIndex = b.indexCount;

    // Six faces, four vertices each. Each face carries two tangents that are
    // perpendicular to its normal AND to each other, with cross(u, v) == normal:
    // that makes the triangles below counter-clockwise seen from outside, so the
    // back face cull keeps the right side and the cube is really a cube.
    // Getting a tangent parallel to the normal (an easy mistake) collapses four
    // faces of six into flat slabs.
    struct Face {
        Vec3 normal;
        Vec3 u;
        Vec3 v;
    };
    const Face faces[6] = {
        {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},  // +X
        {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}}, // -X
        {{0, 1, 0}, {0, 0, 1}, {1, 0, 0}},  // +Y
        {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}, // -Y
        {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},  // +Z
        {{0, 0, -1}, {0, 1, 0}, {1, 0, 0}}, // -Z
    };

    for (u32 face = 0; face < 6; ++face) {
        const Face &f = faces[face];
        const Vec3 center = f.normal * 0.5f;
        const Vec3 u = f.u * 0.5f;
        const Vec3 v = f.v * 0.5f;
        const u32 base = b.vertexCount;
        b.addVertex(center - u - v, f.normal, 0.0f, 1.0f);
        b.addVertex(center + u - v, f.normal, 1.0f, 1.0f);
        b.addVertex(center + u + v, f.normal, 1.0f, 0.0f);
        b.addVertex(center - u + v, f.normal, 0.0f, 0.0f);
        b.addTriangle(base + 0, base + 1, base + 2);
        b.addTriangle(base + 0, base + 2, base + 3);
    }

    range.vertexCount = b.vertexCount - range.firstVertex;
    range.indexCount = b.indexCount - range.firstIndex;
}

void buildSphere(Builder &b, MeshRange &range) noexcept
{
    range.firstVertex = b.vertexCount;
    range.firstIndex = b.indexCount;

    // 24x16: smooth silhouette and interpolated normals close enough to an
    // analytic sphere for the PBR roughness sweep and reference comparison.
    constexpr u32 kSegments = 24;
    constexpr u32 kRings = 16;

    for (u32 ring = 0; ring <= kRings; ++ring) {
        const f32 v = static_cast<f32>(ring) / static_cast<f32>(kRings);
        const f32 phi = v * kPi;
        for (u32 segment = 0; segment <= kSegments; ++segment) {
            const f32 u = static_cast<f32>(segment) / static_cast<f32>(kSegments);
            const f32 theta = u * 2.0f * kPi;
            const Vec3 n(std::sin(phi) * std::cos(theta), std::cos(phi),
                         std::sin(phi) * std::sin(theta));
            b.addVertex(n * 0.5f, n, u, v);
        }
    }

    const u32 stride = kSegments + 1;
    for (u32 ring = 0; ring < kRings; ++ring) {
        for (u32 segment = 0; segment < kSegments; ++segment) {
            const u32 a = range.firstVertex + ring * stride + segment;
            const u32 bb = a + stride;
            b.addTriangle(a, a + 1, bb);
            b.addTriangle(a + 1, bb + 1, bb);
        }
    }

    range.vertexCount = b.vertexCount - range.firstVertex;
    range.indexCount = b.indexCount - range.firstIndex;
}

void buildCylinder(Builder &b, MeshRange &range) noexcept
{
    range.firstVertex = b.vertexCount;
    range.firstIndex = b.indexCount;

    constexpr u32 kSides = 18;

    // Side wall (smooth normals around Y).
    for (u32 side = 0; side <= kSides; ++side) {
        const f32 u = static_cast<f32>(side) / static_cast<f32>(kSides);
        const f32 angle = u * 2.0f * kPi;
        const Vec3 n(std::cos(angle), 0.0f, std::sin(angle));
        b.addVertex(Vec3(n.x * 0.5f, -0.5f, n.z * 0.5f), n, u, 1.0f);
        b.addVertex(Vec3(n.x * 0.5f, 0.5f, n.z * 0.5f), n, u, 0.0f);
    }
    // Counter-clockwise seen from outside: the ring runs one way and Y goes up,
    // so (bottom, top, next bottom) turns the right way.
    for (u32 side = 0; side < kSides; ++side) {
        const u32 a = range.firstVertex + side * 2;
        b.addTriangle(a, a + 1, a + 2);
        b.addTriangle(a + 1, a + 3, a + 2);
    }

    // Caps: a triangle fan per end, each with its own flat normal.
    for (u32 cap = 0; cap < 2; ++cap) {
        const f32 y = cap == 0 ? -0.5f : 0.5f;
        const Vec3 normal(0.0f, cap == 0 ? -1.0f : 1.0f, 0.0f);
        const u32 center = b.addVertex(Vec3(0.0f, y, 0.0f), normal, 0.5f, 0.5f);
        const u32 first = b.vertexCount;
        for (u32 side = 0; side < kSides; ++side) {
            const f32 angle = (static_cast<f32>(side) / static_cast<f32>(kSides)) * 2.0f * kPi;
            const f32 cx = std::cos(angle) * 0.5f;
            const f32 cz = std::sin(angle) * 0.5f;
            b.addVertex(Vec3(cx, y, cz), normal, cx + 0.5f, cz + 0.5f);
        }
        for (u32 side = 0; side < kSides; ++side) {
            const u32 a = first + side;
            const u32 c = first + (side + 1) % kSides;
            // The bottom cap looks down, the top cap looks up: the fan turns
            // the other way on each end.
            if (cap == 0) {
                b.addTriangle(center, a, c);
            } else {
                b.addTriangle(center, c, a);
            }
        }
    }

    range.vertexCount = b.vertexCount - range.firstVertex;
    range.indexCount = b.indexCount - range.firstIndex;
}

// One cross-section of a lofted hull: a rounded rectangle in the XY plane at
// depth z. The superellipse exponent below 1 rounds the corners hard, which is
// what gives a car body its soft flanks instead of flat panels.
struct LoftStation {
    f32 z;
    f32 halfWidth;
    f32 bottom;
    f32 top;
};

f32 signedPow(f32 value, f32 exponent) noexcept
{
    const f32 magnitude = std::pow(std::fabs(value), exponent);
    return value < 0.0f ? -magnitude : magnitude;
}

void buildLoft(Builder &b, MeshRange &range, const LoftStation *stations, u32 stationCount,
               u32 ringPoints, f32 exponent) noexcept
{
    range.firstVertex = b.vertexCount;
    range.firstIndex = b.indexCount;

    const u32 stride = ringPoints + 1u; // the seam vertex is duplicated for UVs
    const f32 uvRepeat = 0.5f;

    for (u32 i = 0; i < stationCount; ++i) {
        const LoftStation &station = stations[i];
        const f32 centerY = (station.bottom + station.top) * 0.5f;
        const f32 halfHeight = (station.top - station.bottom) * 0.5f;
        for (u32 j = 0; j <= ringPoints; ++j) {
            const f32 t = static_cast<f32>(j) / static_cast<f32>(ringPoints);
            const f32 angle = -kPi * 0.5f + t * 2.0f * kPi;
            const f32 x = station.halfWidth * signedPow(std::cos(angle), exponent);
            const f32 y = centerY + halfHeight * signedPow(std::sin(angle), exponent);
            b.addVertex(Vec3(x, y, station.z), Vec3(0.0f, 1.0f, 0.0f),
                        static_cast<f32>(i) * uvRepeat, t);
        }
    }

    // Smooth normals from the grid: central differences along the hull and
    // around the ring, then flipped to point away from the section centre.
    auto positionAt = [&](u32 si, u32 sj) noexcept {
        return b.vertices[range.firstVertex + si * stride + sj].position;
    };

    for (u32 i = 0; i < stationCount; ++i) {
        const LoftStation &station = stations[i];
        const f32 centerY = (station.bottom + station.top) * 0.5f;
        const u32 iPrev = i > 0 ? i - 1u : i;
        const u32 iNext = i + 1u < stationCount ? i + 1u : i;
        for (u32 j = 0; j <= ringPoints; ++j) {
            const u32 jPrev = j > 0 ? j - 1u : j;
            const u32 jNext = j < ringPoints ? j + 1u : j;
            Vertex &vertex = b.vertices[range.firstVertex + i * stride + j];
            Vec3 along = positionAt(iNext, j) - positionAt(iPrev, j);
            if (iPrev == i || iNext == i) {
                // At an end station the central difference is a zero vector, and a
                // zero normal turns the whole ring black. Use a one-sided
                // difference there instead.
                along = i == 0 ? positionAt(1u, j) - positionAt(0u, j)
                               : positionAt(i, j) - positionAt(i - 1u, j);
            }
            const Vec3 around = positionAt(i, jNext) - positionAt(i, jPrev);
            Vec3 normal = normalize(cross(along, around));
            const Vec3 outward = vertex.position - Vec3(0.0f, centerY, station.z);
            if (dot(normal, outward) < 0.0f) {
                normal = Vec3(-normal.x, -normal.y, -normal.z);
            }
            vertex.normal = normal;
        }
    }

    for (u32 i = 0; i + 1u < stationCount; ++i) {
        for (u32 j = 0; j < ringPoints; ++j) {
            const u32 a = range.firstVertex + i * stride + j;
            const u32 c = range.firstVertex + (i + 1u) * stride + j;
            b.addTriangle(a, a + 1u, c);
            b.addTriangle(a + 1u, c + 1u, c);
        }
    }

    // Flat caps close both ends.
    for (u32 end = 0; end < 2; ++end) {
        const u32 index = end == 0 ? 0u : stationCount - 1u;
        const LoftStation &station = stations[index];
        const f32 centerY = (station.bottom + station.top) * 0.5f;
        const Vec3 normal(0.0f, 0.0f, end == 0 ? -1.0f : 1.0f);
        const u32 center = b.addVertex(Vec3(0.0f, centerY, station.z), normal, 0.5f, 0.5f);
        const u32 first = range.firstVertex + index * stride;
        for (u32 j = 0; j < ringPoints; ++j) {
            if (end == 0) {
                b.addTriangle(center, first + j, first + j + 1u);
            } else {
                b.addTriangle(center, first + j + 1u, first + j);
            }
        }
    }

    range.vertexCount = b.vertexCount - range.firstVertex;
    range.indexCount = b.indexCount - range.firstIndex;
}

void buildCarBody(Builder &b, MeshRange &range) noexcept
{
    // A low, wide two-seater: long nose, short tail, rounded flanks.
    const LoftStation stations[] = {
        {-2.10f, 0.58f, 0.42f, 0.72f}, {-1.88f, 0.80f, 0.36f, 0.84f},
        {-1.55f, 0.90f, 0.32f, 0.92f}, {-1.10f, 0.95f, 0.30f, 0.98f},
        {-0.60f, 0.96f, 0.30f, 1.00f}, {0.00f, 0.96f, 0.30f, 1.00f},
        {0.55f, 0.95f, 0.30f, 0.98f},  {1.05f, 0.92f, 0.30f, 0.94f},
        {1.55f, 0.86f, 0.32f, 0.86f},  {1.85f, 0.74f, 0.34f, 0.78f},
        {2.10f, 0.56f, 0.40f, 0.70f},
    };
    // 40 points around the section and a rounder exponent: at 28 points the
    // facets of the shell showed as flat triangles under the highlight.
    buildLoft(b, range, stations,
              static_cast<u32>(sizeof(stations) / sizeof(stations[0])), 40u, 0.72f);
}

void buildCarCanopy(Builder &b, MeshRange &range) noexcept
{
    // Glasshouse: a dome that starts inside the shell and ends on the bonnet.
    // The bottom stations sit 6 cm BELOW the belt line on purpose: the joint
    // between glass and paint is then buried inside the body and reads as one
    // surface, where a base on the belt line left a jagged black seam.
    // The ends stay ABOVE the belt line: a windscreen is a wall, and a dome that
    // sinks back to the bonnet runs almost parallel to the body top, which makes
    // the two surfaces fight for the same pixels along a ragged band.
    // Narrower than the shell on purpose: a glasshouse as wide as the flanks
    // crosses the paint on a near-tangent, and the two polygon shells then make
    // a comb of teeth along the joint. Inside the flanks, the joint runs across
    // the flat top and stays a clean line.
    // Every section starts at the belt line (y = 0.99), not below it. Below the
    // belt line the body narrows fast, and a dome that goes down there is wider
    // than the paint and comes out through the flanks as a comb of dark teeth.
    const LoftStation stations[] = {
        {-1.24f, 0.34f, 0.99f, 1.08f}, {-1.02f, 0.50f, 0.99f, 1.21f},
        {-0.64f, 0.56f, 0.99f, 1.30f}, {-0.10f, 0.58f, 0.99f, 1.33f},
        {0.30f, 0.55f, 0.99f, 1.27f},  {0.58f, 0.45f, 0.99f, 1.13f},
        {0.78f, 0.33f, 0.99f, 1.07f},
    };
    // Exponent above 1 gives a pointed section: the bottom is a keel buried in
    // the body instead of a flat plate lying at the belt line, and the joint
    // with the paint is a line the two shells cross at a good angle.
    buildLoft(b, range, stations,
              static_cast<u32>(sizeof(stations) / sizeof(stations[0])), 32u, 1.35f);
}

void buildTrack(Builder &b, MeshRange &range) noexcept
{
    range.firstVertex = b.vertexCount;
    range.firstIndex = b.indexCount;

    // Radii of the ApexDrive oval, 8.6 m wide, 6 cm above the grass.
    constexpr f32 kTrackX = 46.0f;
    constexpr f32 kTrackZ = 31.0f;
    constexpr f32 kHalfWidth = 4.3f;
    constexpr f32 kHeight = 0.06f;
    constexpr u32 kSegments = 96u;

    // Neighbouring segments share their edge vertices, so the ribbon has no gap
    // and no overlap: overlapping slabs left dark seams where their side faces
    // met, and cost twice the pixels of the road.
    const Vec3 up(0.0f, 1.0f, 0.0f);
    for (u32 i = 0; i <= kSegments; ++i) {
        const f32 t = (2.0f * kPi * static_cast<f32>(i)) / static_cast<f32>(kSegments);
        const f32 px = std::cos(t) * kTrackX;
        const f32 pz = std::sin(t) * kTrackZ;
        // Outward normal of the ellipse, not of a circle: the width then stays
        // constant all the way round.
        const f32 nx = px / (kTrackX * kTrackX);
        const f32 nz = pz / (kTrackZ * kTrackZ);
        const f32 inv = 1.0f / std::sqrt(nx * nx + nz * nz);
        b.addVertex(Vec3(px - nx * inv * kHalfWidth, kHeight, pz - nz * inv * kHalfWidth),
                    up, 0.0f, 0.0f);
        b.addVertex(Vec3(px + nx * inv * kHalfWidth, kHeight, pz + nz * inv * kHalfWidth),
                    up, 1.0f, 1.0f);
    }

    for (u32 i = 0; i < kSegments; ++i) {
        const u32 inner = range.firstVertex + i * 2u;
        const u32 outer = inner + 1u;
        const u32 innerNext = inner + 2u;
        const u32 outerNext = inner + 3u;
        b.addTriangle(inner, innerNext, outer);
        b.addTriangle(outer, innerNext, outerNext);
    }

    range.vertexCount = b.vertexCount - range.firstVertex;
    range.indexCount = b.indexCount - range.firstIndex;
}

void buildQuad(Builder &b, MeshRange &range) noexcept
{
    range.firstVertex = b.vertexCount;
    range.firstIndex = b.indexCount;

    // Ground plane, 1 unit wide, facing up. UVs stay 0..1: the front-end sends
    // the repeat count per draw (uvScale), so the tile size follows the scale.
    const Vec3 normal(0.0f, 1.0f, 0.0f);
    const u32 base = b.vertexCount;
    b.addVertex(Vec3(-0.5f, 0.0f, -0.5f), normal, 0.0f, 0.0f);
    b.addVertex(Vec3(0.5f, 0.0f, -0.5f), normal, 1.0f, 0.0f);
    b.addVertex(Vec3(0.5f, 0.0f, 0.5f), normal, 1.0f, 1.0f);
    b.addVertex(Vec3(-0.5f, 0.0f, 0.5f), normal, 0.0f, 1.0f);
    b.addTriangle(base + 0, base + 2, base + 1);
    b.addTriangle(base + 0, base + 3, base + 2);

    range.vertexCount = b.vertexCount - range.firstVertex;
    range.indexCount = b.indexCount - range.firstIndex;
}

// ---- Procedural texture tiles -------------------------------------------

// Smooth value noise: one hash per lattice point, blended with a smoothstep. A
// raw per-pixel hash gives a regular grid that moires hard as soon as the
// texture is minified; this reads as grass, asphalt or grain instead.
f32 valueNoise(f32 x, f32 y, u32 seed) noexcept
{
    const f32 fx = std::floor(x);
    const f32 fy = std::floor(y);
    const i32 ix = static_cast<i32>(fx);
    const i32 iy = static_cast<i32>(fy);
    const f32 tx = x - fx;
    const f32 ty = y - fy;
    const f32 sx = tx * tx * (3.0f - 2.0f * tx);
    const f32 sy = ty * ty * (3.0f - 2.0f * ty);
    // Each axis is mixed on its own, then combined and mixed again. A single
    // expression such as px * A ^ py * B keeps a preference for some lattice
    // directions and leaves diagonal streaks in the noise.
    auto mix = [](u32 value) noexcept {
        value ^= value >> 16;
        value *= 2246822519u;
        value ^= value >> 13;
        value *= 3266489917u;
        value ^= value >> 16;
        return value;
    };
    auto at = [&mix, seed](i32 px, i32 py) noexcept {
        const u32 hx = mix(static_cast<u32>(px) * 0x9E3779B1u);
        const u32 hy = mix(static_cast<u32>(py) * 0x85EBCA77u + seed);
        const u32 h = mix(hx ^ hy);
        return static_cast<f32>(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
    };
    const f32 a = at(ix, iy);
    const f32 b = at(ix + 1, iy);
    const f32 c = at(ix, iy + 1);
    const f32 d = at(ix + 1, iy + 1);
    return lerp(lerp(a, b, sx), lerp(c, d, sx), sy);
}

u32 tilePixel(TextureId id, u32 x, u32 y) noexcept
{
    const f32 fx = static_cast<f32>(x) + 0.5f;
    const f32 fy = static_cast<f32>(y) + 0.5f;
    const f32 u = fx / static_cast<f32>(kTileSize);
    const f32 v = fy / static_cast<f32>(kTileSize);

    auto pack = [](f32 r, f32 g, f32 b) noexcept -> u32 {
        return (static_cast<u32>(clampf(r, 0.0f, 1.0f) * 255.0f) << 16) |
               (static_cast<u32>(clampf(g, 0.0f, 1.0f) * 255.0f) << 8) |
               static_cast<u32>(clampf(b, 0.0f, 1.0f) * 255.0f);
    };

    switch (id) {
    case TextureId::White:
        return pack(1.0f, 1.0f, 1.0f);
    case TextureId::Checker: {
        const u32 cell = (static_cast<u32>(u * 8.0f) + static_cast<u32>(v * 8.0f)) & 1u;
        const f32 tone = cell != 0 ? 0.86f : 0.62f;
        return pack(tone, tone, tone);
    }
    case TextureId::Brick: {
        const f32 rows = 8.0f;
        const f32 row = v * rows;
        const f32 offset = (static_cast<u32>(row) & 1u) != 0 ? 0.5f : 0.0f;
        const f32 col = (u + offset) * 4.0f;
        const f32 mortarU = std::fabs(col - std::floor(col) - 0.5f);
        const f32 mortarV = std::fabs((row - std::floor(row)) - 0.5f);
        const bool mortar = std::floor(col) != std::floor(col + 0.02f) || mortarU > 0.44f ||
                            mortarV > 0.40f;
        if (mortar) {
            return pack(0.78f, 0.75f, 0.70f);
        }
        const u32 brickRow = static_cast<u32>(row);
        const u32 brickCol = static_cast<u32>(col);
        const f32 noise = hash01(brickRow * 31u + brickCol, 7u) * 0.10f;
        return pack(0.62f + noise, 0.30f + noise * 0.5f, 0.24f + noise * 0.4f);
    }
    case TextureId::Grass: {
        // Two octaves: clumps of a few centimetres, plus larger patches of
        // darker grass. Smooth noise, so a distant lawn fades instead of
        // turning into a grid of dots.
        const f32 fine = valueNoise(u * 16.0f, v * 16.0f, 5u);
        const f32 clump = valueNoise(u * 4.0f, v * 4.0f, 9u);
        const f32 tone = fine * 0.24f + clump * 0.20f;
        return pack(0.18f + tone * 0.60f, 0.34f + tone, 0.16f + tone * 0.45f);
    }
    case TextureId::Asphalt: {
        const f32 grain = valueNoise(u * 26.0f, v * 26.0f, 3u);
        const f32 patch = valueNoise(u * 5.0f, v * 5.0f, 11u);
        const f32 tone = 0.30f + grain * 0.16f + patch * 0.10f;
        return pack(tone, tone * 1.02f, tone * 1.10f);
    }
    case TextureId::Metal: {
        const f32 brushed = hash01(static_cast<u32>(fy * 2.0f), 3u) * 0.10f;
        const f32 highlight = std::sin(v * 24.0f) * 0.03f;
        const f32 tone = 0.55f + brushed + highlight;
        return pack(tone, tone * 1.02f, tone * 1.06f);
    }
    case TextureId::Target: {
        const f32 dx = u - 0.5f;
        const f32 dy = v - 0.5f;
        const f32 radius = std::sqrt(dx * dx + dy * dy) * 2.0f;
        if (radius > 1.0f) {
            return pack(0.10f, 0.10f, 0.12f);
        }
        const u32 band = static_cast<u32>(radius * 4.0f) & 1u;
        return band != 0 ? pack(0.92f, 0.20f, 0.16f) : pack(0.95f, 0.94f, 0.90f);
    }
    case TextureId::Wood: {
        const f32 grain = std::sin((u * 6.0f + hash01(static_cast<u32>(fx * 0.5f), 11u) * 0.6f) * kPi) * 0.5f + 0.5f;
        return pack(0.42f + grain * 0.18f, 0.28f + grain * 0.12f, 0.14f + grain * 0.06f);
    }
    default:
        return pack(1.0f, 1.0f, 1.0f);
    }
}

} // namespace

f32 textureMeters(TextureId texture) noexcept
{
    // One repeat of the tile covers this many world units. Eight rows of brick
    // over two metres is a 25 cm brick; grass over four metres keeps the noise
    // pattern readable instead of turning into static at ten metres.
    switch (texture) {
    case TextureId::Grass:
    case TextureId::Asphalt:
        return 4.0f;
    case TextureId::Brick:
    case TextureId::Checker:
        return 2.0f;
    case TextureId::Wood:
        return 1.5f;
    case TextureId::Metal:
    case TextureId::Target:
    case TextureId::White:
    default:
        return 1.0f;
    }
}

f32 materialMipBias(TextureId texture) noexcept
{
    switch (texture) {
    // Crisp surfaces: brick and checker lines stay readable at 2 m and 40 m.
    case TextureId::Brick:
        return -0.20f;
    case TextureId::Checker:
        return -0.35f;
    case TextureId::Target:
        return -0.25f;
    // Matte noise: a little softer, so a distant lawn or road does not sparkle.
    case TextureId::Grass:
        return 0.30f;
    case TextureId::Asphalt:
        return 0.20f;
    case TextureId::Wood:
    case TextureId::Metal:
    case TextureId::White:
    default:
        return 0.0f;
    }
}

void materialPolygonOffset(TextureId texture, f32 &factor, f32 &units) noexcept
{
    factor = 0.0f;
    units = 0.0f;
    switch (texture) {
    // Road laid on grass, and white markers/kerbs laid on other faces: pulled
    // toward the eye by one depth slope plus one depth step.
    case TextureId::Asphalt:
    case TextureId::White:
        factor = -1.0f;
        units = -1.0f;
        break;
    default:
        break;
    }
}

f32 materialRoughness(TextureId texture) noexcept
{
    switch (texture) {
    case TextureId::Metal:
        return 0.25f;
    case TextureId::White:
        return 0.45f;
    case TextureId::Checker:
        return 0.70f;
    case TextureId::Brick:
        return 0.85f;
    case TextureId::Grass:
        return 0.95f;
    case TextureId::Asphalt:
        return 0.90f;
    case TextureId::Target:
        return 0.60f;
    case TextureId::Wood:
    default:
        return 0.70f;
    }
}

f32 materialMetallic(TextureId texture) noexcept
{
    return texture == TextureId::Metal ? 1.0f : 0.0f;
}

Vec3 materialEmissive(TextureId) noexcept
{
    return Vec3(0.0f, 0.0f, 0.0f);
}

f32 materialNormalStrength(TextureId texture) noexcept
{
    switch (texture) {
    case TextureId::Brick:
        return 1.10f;
    case TextureId::Wood:
        return 0.80f;
    case TextureId::Asphalt:
        return 0.65f;
    case TextureId::Grass:
        return 0.55f;
    case TextureId::Target:
        return 0.35f;
    case TextureId::Metal:
        return 0.30f;
    case TextureId::Checker:
        return 0.18f;
    case TextureId::White:
    default:
        return 0.0f;
    }
}

bool buildGeometry(memory::ArenaAllocator &arena, Geometry &geometry) noexcept
{
    Vertex *vertices = arena.allocateArray<Vertex>(kMaxVertices);
    u32 *indices = arena.allocateArray<u32>(kMaxIndices);
    if (vertices == nullptr || indices == nullptr) {
        return false;
    }

    geometry = Geometry{};
    geometry.vertices = vertices;
    geometry.indices = indices;
    geometry.vertexCapacity = kMaxVertices;
    geometry.indexCapacity = kMaxIndices;
    geometry.patchVertexCapacity = kMaxPatchVertices;
    geometry.patchIndexCapacity = kMaxPatchIndices;
    geometry.runtimeVertexBase = kMaxPatchVertices;
    geometry.runtimeVertexCapacity = kMaxRuntimeVertices;
    geometry.runtimeIndexBase = kMaxPatchIndices;
    geometry.runtimeIndexCapacity = kMaxRuntimeIndices;
    geometry.terrainVertexBase = kMaxPatchVertices + kMaxRuntimeVertices;
    geometry.terrainVertexCapacity = kMaxTerrainVertices;
    geometry.terrainIndexBase = kMaxPatchIndices + kMaxRuntimeIndices;
    geometry.terrainIndexCapacity = kMaxTerrainIndices;
    geometry.skinnedVertexBase = kMaxPatchVertices + kMaxRuntimeVertices + kMaxTerrainVertices;
    geometry.skinnedVertexCapacity = kMaxSkinnedVertices;
    geometry.skinnedIndexBase = kMaxPatchIndices + kMaxRuntimeIndices + kMaxTerrainIndices;
    geometry.skinnedIndexCapacity = kMaxSkinnedIndices;

    Builder b{geometry.vertices, geometry.indices};
    buildBox(b, geometry.meshes[static_cast<u32>(MeshId::Box)]);
    buildSphere(b, geometry.meshes[static_cast<u32>(MeshId::Sphere)]);
    buildCylinder(b, geometry.meshes[static_cast<u32>(MeshId::Cylinder)]);
    buildQuad(b, geometry.meshes[static_cast<u32>(MeshId::Quad)]);
    buildCarBody(b, geometry.meshes[static_cast<u32>(MeshId::CarBody)]);
    buildCarCanopy(b, geometry.meshes[static_cast<u32>(MeshId::CarCanopy)]);
    buildTrack(b, geometry.meshes[static_cast<u32>(MeshId::Track)]);

#if APEX_HAS_BAKED_PROP
    // Last baked mesh, before the patch region. The stored indices are absolute
    // like the other baked meshes, so the rasterizer still needs no base vertex.
    {
        MeshRange &range = geometry.meshes[static_cast<u32>(MeshId::Prop)];
        if (b.vertexCount + kPropVertexCount <= kMaxVertices &&
            b.indexCount + kPropIndexCount <= kMaxIndices) {
            range.firstVertex = b.vertexCount;
            range.firstIndex = b.indexCount;
            for (u32 i = 0; i < kPropVertexCount; ++i) {
                b.vertices[b.vertexCount++] = kPropVertices[i];
            }
            for (u32 i = 0; i < kPropIndexCount; ++i) {
                b.indices[b.indexCount++] = kPropIndices[i] + range.firstVertex;
            }
            range.vertexCount = b.vertexCount - range.firstVertex;
            range.indexCount = b.indexCount - range.firstIndex;
        }
    }
#endif

    geometry.vertexCount = b.vertexCount;
    geometry.indexCount = b.indexCount;

    // Tangent frames are generated once at load from the triangle UVs.
    b.generateTangents(arena, geometry);

    for (u32 mesh = 0; mesh < kMeshCount; ++mesh) {
        const MeshRange &range = geometry.meshes[mesh];
        f32 radius = 0.0f;
        Vec3 mn(0.0f, 0.0f, 0.0f);
        Vec3 mx(0.0f, 0.0f, 0.0f);
        if (range.vertexCount > 0u) {
            mn = geometry.vertices[range.firstVertex].position;
            mx = mn;
        }
        for (u32 i = 0; i < range.vertexCount; ++i) {
            const Vec3 &p = geometry.vertices[range.firstVertex + i].position;
            radius = std::fmax(radius, length(p));
            mn.x = p.x < mn.x ? p.x : mn.x;
            mn.y = p.y < mn.y ? p.y : mn.y;
            mn.z = p.z < mn.z ? p.z : mn.z;
            mx.x = p.x > mx.x ? p.x : mx.x;
            mx.y = p.y > mx.y ? p.y : mx.y;
            mx.z = p.z > mx.z ? p.z : mx.z;
        }
        geometry.meshRadius[mesh] = radius;
        geometry.meshBoundsMin[mesh] = mn;
        geometry.meshBoundsMax[mesh] = mx;
    }

    return geometry.vertexCount < kMaxVertices && geometry.indexCount < kMaxIndices;
}

u32 *buildTextureAtlas(memory::ArenaAllocator &arena) noexcept
{
    u32 *pixels = arena.allocateArray<u32>(kAtlasSize * kAtlasSize);
    if (pixels == nullptr) {
        return nullptr;
    }

    for (u32 id = 0; id < kTextureCount; ++id) {
        const u32 tileX = (id % 4u) * kTileSize;
        const u32 tileY = (id / 4u) * kTileSize;
        for (u32 y = 0; y < kTileSize; ++y) {
            for (u32 x = 0; x < kTileSize; ++x) {
                pixels[(tileY + y) * kAtlasSize + tileX + x] =
                    tilePixel(static_cast<TextureId>(id), x, y);
            }
        }
    }
    return pixels;
}

} // namespace apex::renderer
