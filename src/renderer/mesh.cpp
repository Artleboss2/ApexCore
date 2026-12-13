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
constexpr u32 kMaxVertices = 16384;
constexpr u32 kMaxIndices = 49152;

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

    // Six faces, four vertices each: every face keeps its own normal and its
    // own 0..1 texture coordinates.
    const Vec3 normals[6] = {Vec3(1, 0, 0),  Vec3(-1, 0, 0), Vec3(0, 1, 0),
                             Vec3(0, -1, 0), Vec3(0, 0, 1),  Vec3(0, 0, -1)};
    // Two tangent axes per face, so a quad can be generated from the normal.
    for (u32 face = 0; face < 6; ++face) {
        const Vec3 n = normals[face];
        const Vec3 uAxis = (face < 2) ? Vec3(0, 0, 1) : Vec3(1, 0, 0);
        const Vec3 vAxis = (face < 4) ? Vec3(0, 1, 0) : Vec3(0, 0, 1);
        const Vec3 center = n * 0.5f;
        const u32 base = b.vertexCount;
        b.addVertex(center - uAxis * 0.5f - vAxis * 0.5f, n, 0.0f, 0.0f);
        b.addVertex(center + uAxis * 0.5f - vAxis * 0.5f, n, 1.0f, 0.0f);
        b.addVertex(center + uAxis * 0.5f + vAxis * 0.5f, n, 1.0f, 1.0f);
        b.addVertex(center - uAxis * 0.5f + vAxis * 0.5f, n, 0.0f, 1.0f);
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

    constexpr u32 kSegments = 20;
    constexpr u32 kRings = 12;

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
    for (u32 side = 0; side < kSides; ++side) {
        const u32 a = range.firstVertex + side * 2;
        b.addTriangle(a, a + 2, a + 1);
        b.addTriangle(a + 1, a + 2, a + 3);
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
            if (cap == 0) {
                b.addTriangle(center, c, a);
            } else {
                b.addTriangle(center, a, c);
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
    for (u32 i = 0; i < stationCount; ++i) {
        const LoftStation &station = stations[i];
        const f32 centerY = (station.bottom + station.top) * 0.5f;
        const u32 iPrev = i > 0 ? i - 1u : i;
        const u32 iNext = i + 1u < stationCount ? i + 1u : i;
        for (u32 j = 0; j <= ringPoints; ++j) {
            const u32 jPrev = j > 0 ? j - 1u : j;
            const u32 jNext = j < ringPoints ? j + 1u : j;
            Vertex &vertex = b.vertices[range.firstVertex + i * stride + j];
            const Vec3 along = b.vertices[range.firstVertex + iNext * stride + j].position -
                               b.vertices[range.firstVertex + iPrev * stride + j].position;
            const Vec3 around = b.vertices[range.firstVertex + i * stride + jNext].position -
                                b.vertices[range.firstVertex + i * stride + jPrev].position;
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
    buildLoft(b, range, stations,
              static_cast<u32>(sizeof(stations) / sizeof(stations[0])), 28u, 0.62f);
}

void buildCarCanopy(Builder &b, MeshRange &range) noexcept
{
    // Glasshouse: a dome that starts at the belt line and ends on the bonnet.
    const LoftStation stations[] = {
        {-1.30f, 0.50f, 0.95f, 0.99f}, {-1.05f, 0.68f, 0.96f, 1.16f},
        {-0.65f, 0.76f, 0.97f, 1.28f}, {-0.10f, 0.78f, 0.98f, 1.32f},
        {0.35f, 0.74f, 0.97f, 1.26f},  {0.62f, 0.62f, 0.96f, 1.10f},
        {0.85f, 0.44f, 0.95f, 0.99f},
    };
    buildLoft(b, range, stations,
              static_cast<u32>(sizeof(stations) / sizeof(stations[0])), 24u, 0.60f);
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
        const f32 blade = hash01(static_cast<u32>(fx * 0.8f), static_cast<u32>(fy * 0.8f)) * 0.22f;
        const f32 clump = hash01(static_cast<u32>(fx * 0.18f), static_cast<u32>(fy * 0.18f)) * 0.18f;
        return pack(0.24f + blade + clump * 0.6f, 0.50f + blade + clump, 0.22f + blade * 0.5f);
    }
    case TextureId::Asphalt: {
        const f32 noise = hash01(static_cast<u32>(fx * 1.3f), static_cast<u32>(fy * 1.3f)) * 0.16f;
        return pack(0.34f + noise, 0.35f + noise, 0.38f + noise);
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

bool buildGeometry(memory::ArenaAllocator &arena, Geometry &geometry) noexcept
{
    geometry.vertices = arena.allocateArray<Vertex>(kMaxVertices);
    geometry.indices = arena.allocateArray<u32>(kMaxIndices);
    if (geometry.vertices == nullptr || geometry.indices == nullptr) {
        return false;
    }

    geometry.vertexCapacity = kMaxVertices;
    geometry.indexCapacity = kMaxIndices;

    Builder b{geometry.vertices, geometry.indices};
    buildBox(b, geometry.meshes[static_cast<u32>(MeshId::Box)]);
    buildSphere(b, geometry.meshes[static_cast<u32>(MeshId::Sphere)]);
    buildCylinder(b, geometry.meshes[static_cast<u32>(MeshId::Cylinder)]);
    buildQuad(b, geometry.meshes[static_cast<u32>(MeshId::Quad)]);
    buildCarBody(b, geometry.meshes[static_cast<u32>(MeshId::CarBody)]);
    buildCarCanopy(b, geometry.meshes[static_cast<u32>(MeshId::CarCanopy)]);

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
