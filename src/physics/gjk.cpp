#include "physics/gjk.h"

#include <algorithm>
#include <cmath>

#include "physics/physics_math.h"

namespace apex::physics {

namespace {

struct SupportPoint {
    Vec3 p{0.0f, 0.0f, 0.0f};
    Vec3 a{0.0f, 0.0f, 0.0f};
    Vec3 b{0.0f, 0.0f, 0.0f};
};

struct Simplex {
    SupportPoint p[4]{};
    int n = 0;
};

Vec3 supportPoint(const SupportShape &s, Vec3 direction) noexcept
{
    if (s.triangle != nullptr) {
        const Vec3 points[3] = {s.triangle->a, s.triangle->b, s.triangle->c};
        Vec3 best = s.position + rotate(s.rotation, points[0]);
        f32 bestDot = dot(best, direction);
        for (int i = 1; i < 3; ++i) {
            const Vec3 world = s.position + rotate(s.rotation, points[i]);
            const f32 d = dot(world, direction);
            if (d > bestDot) {
                bestDot = d;
                best = world;
            }
        }
        return best;
    }
    if (s.shape != nullptr) {
        return s.shape->support(s.position, s.rotation, direction);
    }
    return s.position;
}

SupportPoint minkowskiSupport(const SupportShape &a, const SupportShape &b, Vec3 direction) noexcept
{
    SupportPoint sp;
    sp.a = supportPoint(a, direction);
    sp.b = supportPoint(b, -direction);
    sp.p = sp.a - sp.b;
    return sp;
}

Vec3 perpendicular(Vec3 v) noexcept
{
    const Vec3 axis = std::fabs(v.x) < 0.9f ? Vec3(1.0f, 0.0f, 0.0f) : Vec3(0.0f, 1.0f, 0.0f);
    Vec3 p = cross(v, axis);
    if (dot(p, p) < 1e-12f) {
        p = cross(v, Vec3(0.0f, 0.0f, 1.0f));
    }
    return normalize(p);
}

bool doSimplex(Simplex &s, Vec3 &direction) noexcept
{
    if (s.n == 2) {
        const Vec3 a = s.p[1].p;
        const Vec3 b = s.p[0].p;
        const Vec3 ab = b - a;
        const Vec3 ao = -a;
        if (dot(ab, ao) > 0.0f) {
            direction = cross(cross(ab, ao), ab);
            if (dot(direction, direction) < 1e-12f) {
                direction = perpendicular(ab);
            }
        } else {
            s.p[0] = s.p[1];
            s.n = 1;
            direction = ao;
        }
        return false;
    }
    if (s.n == 3) {
        const SupportPoint pa = s.p[2];
        const SupportPoint pb = s.p[1];
        const SupportPoint pc = s.p[0];
        const Vec3 a = pa.p;
        const Vec3 b = pb.p;
        const Vec3 c = pc.p;
        const Vec3 ab = b - a;
        const Vec3 ac = c - a;
        const Vec3 ao = -a;
        const Vec3 abc = cross(ab, ac);
        if (dot(cross(abc, ac), ao) > 0.0f) {
            if (dot(ac, ao) > 0.0f) {
                s.p[0] = pc;
                s.p[1] = pa;
                s.n = 2;
                direction = cross(cross(ac, ao), ac);
            } else if (dot(ab, ao) > 0.0f) {
                s.p[0] = pb;
                s.p[1] = pa;
                s.n = 2;
                direction = cross(cross(ab, ao), ab);
            } else {
                s.p[0] = pa;
                s.n = 1;
                direction = ao;
            }
            return false;
        }
        if (dot(cross(ab, abc), ao) > 0.0f) {
            if (dot(ab, ao) > 0.0f) {
                s.p[0] = pb;
                s.p[1] = pa;
                s.n = 2;
                direction = cross(cross(ab, ao), ab);
            } else {
                s.p[0] = pa;
                s.n = 1;
                direction = ao;
            }
            return false;
        }
        if (dot(abc, ao) > 0.0f) {
            direction = abc;
        } else {
            s.p[0] = pb;
            s.p[1] = pc;
            s.p[2] = pa;
            direction = -abc;
        }
        return false;
    }
    if (s.n == 4) {
        const SupportPoint pa = s.p[3];
        const SupportPoint pb = s.p[2];
        const SupportPoint pc = s.p[1];
        const SupportPoint pd = s.p[0];
        const Vec3 a = pa.p;
        const Vec3 b = pb.p;
        const Vec3 c = pc.p;
        const Vec3 d = pd.p;
        const Vec3 ab = b - a;
        const Vec3 ac = c - a;
        const Vec3 ad = d - a;
        const Vec3 ao = -a;
        Vec3 abc = cross(ab, ac);
        if (dot(abc, ad) > 0.0f) {
            abc = -abc;
        }
        Vec3 acd = cross(ac, ad);
        if (dot(acd, ab) > 0.0f) {
            acd = -acd;
        }
        Vec3 adb = cross(ad, ab);
        if (dot(adb, ac) > 0.0f) {
            adb = -adb;
        }
        if (dot(abc, ao) > 0.0f) {
            s.p[0] = pc;
            s.p[1] = pb;
            s.p[2] = pa;
            s.n = 3;
            direction = abc;
            return false;
        }
        if (dot(acd, ao) > 0.0f) {
            s.p[0] = pd;
            s.p[1] = pc;
            s.p[2] = pa;
            s.n = 3;
            direction = acd;
            return false;
        }
        if (dot(adb, ao) > 0.0f) {
            s.p[0] = pb;
            s.p[1] = pd;
            s.p[2] = pa;
            s.n = 3;
            direction = adb;
            return false;
        }
        return true;
    }
    return false;
}

bool gjk(const SupportShape &a, const SupportShape &b, Simplex &simplex) noexcept
{
    Vec3 direction = b.position - a.position;
    if (dot(direction, direction) < 1e-12f) {
        direction = Vec3(1.0f, 0.0f, 0.0f);
    }
    simplex.n = 1;
    simplex.p[0] = minkowskiSupport(a, b, direction);
    direction = -simplex.p[0].p;
    for (int iteration = 0; iteration < 64; ++iteration) {
        if (dot(direction, direction) < 1e-12f) {
            return true;
        }
        const SupportPoint next = minkowskiSupport(a, b, direction);
        if (dot(next.p, direction) < 0.0f) {
            return false;
        }
        simplex.p[simplex.n++] = next;
        if (doSimplex(simplex, direction)) {
            return true;
        }
    }
    return false;
}

bool buildTetrahedron(const SupportShape &a, const SupportShape &b, Simplex &s) noexcept
{
    if (s.n == 4) {
        return true;
    }
    if (s.n == 1) {
        const Vec3 dirs[6] = {Vec3(1, 0, 0), Vec3(-1, 0, 0), Vec3(0, 1, 0),
                              Vec3(0, -1, 0), Vec3(0, 0, 1), Vec3(0, 0, -1)};
        for (const Vec3 &dir : dirs) {
            const SupportPoint p = minkowskiSupport(a, b, dir);
            if (dot(p.p - s.p[0].p, p.p - s.p[0].p) > 1e-10f) {
                s.p[1] = p;
                s.n = 2;
                break;
            }
        }
        if (s.n < 2) {
            return false;
        }
    }
    if (s.n == 2) {
        const Vec3 ab = s.p[1].p - s.p[0].p;
        const Vec3 perp = perpendicular(ab);
        const SupportPoint p2 = minkowskiSupport(a, b, perp);
        s.p[2] = p2;
        s.n = 3;
        Vec3 normal = cross(s.p[1].p - s.p[0].p, s.p[2].p - s.p[0].p);
        if (dot(normal, normal) < 1e-12f) {
            const SupportPoint p2b = minkowskiSupport(a, b, -perp);
            s.p[2] = p2b;
            normal = cross(s.p[1].p - s.p[0].p, s.p[2].p - s.p[0].p);
            if (dot(normal, normal) < 1e-12f) {
                return false;
            }
        }
        normal = normalize(normal);
        SupportPoint p3 = minkowskiSupport(a, b, normal);
        if (std::fabs(dot(p3.p - s.p[0].p, normal)) < 1e-6f) {
            p3 = minkowskiSupport(a, b, -normal);
        }
        s.p[3] = p3;
        s.n = 4;
        return true;
    }
    if (s.n == 3) {
        Vec3 normal = cross(s.p[1].p - s.p[0].p, s.p[2].p - s.p[0].p);
        if (dot(normal, normal) < 1e-12f) {
            return false;
        }
        normal = normalize(normal);
        SupportPoint p3 = minkowskiSupport(a, b, normal);
        if (std::fabs(dot(p3.p - s.p[0].p, normal)) < 1e-6f) {
            p3 = minkowskiSupport(a, b, -normal);
        }
        s.p[3] = p3;
        s.n = 4;
        return true;
    }
    return false;
}

struct EpaFace {
    int a = 0;
    int b = 0;
    int c = 0;
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 distance = 0.0f;
};

struct EpaEdge {
    int a = 0;
    int b = 0;
    bool used = false;
};

bool makeFace(const SupportPoint *vertices, int a, int b, int c, EpaFace &face) noexcept
{
    Vec3 normal = cross(vertices[b].p - vertices[a].p, vertices[c].p - vertices[a].p);
    const f32 len = length(normal);
    if (len < 1e-10f) {
        return false;
    }
    normal = normal / len;
    if (dot(normal, vertices[a].p) < 0.0f) {
        const int tmp = b;
        b = c;
        c = tmp;
        normal = -normal;
    }
    face.a = a;
    face.b = b;
    face.c = c;
    face.normal = normal;
    face.distance = dot(normal, vertices[a].p);
    return true;
}

void barycentric(Vec3 p, Vec3 a, Vec3 b, Vec3 c, f32 &u, f32 &v, f32 &w) noexcept
{
    const Vec3 v0 = b - a;
    const Vec3 v1 = c - a;
    const Vec3 v2 = p - a;
    const f32 d00 = dot(v0, v0);
    const f32 d01 = dot(v0, v1);
    const f32 d11 = dot(v1, v1);
    const f32 d20 = dot(v2, v0);
    const f32 d21 = dot(v2, v1);
    const f32 denom = d00 * d11 - d01 * d01;
    if (std::fabs(denom) < 1e-12f) {
        u = 1.0f;
        v = 0.0f;
        w = 0.0f;
        return;
    }
    v = (d11 * d20 - d01 * d21) / denom;
    w = (d00 * d21 - d01 * d20) / denom;
    u = 1.0f - v - w;
}

// EPA with fixed storage: no allocation on the physics step. A convex
// polytope built from the 64-iteration budget stays far below these limits.
bool epa(const SupportShape &a, const SupportShape &b, const Simplex &simplex,
         ContactManifold &out) noexcept
{
    constexpr int kMaxVertices = 80;
    constexpr int kMaxFaces = 256;
    constexpr int kMaxEdges = 512;
    SupportPoint vertices[kMaxVertices];
    EpaFace faces[kMaxFaces];
    EpaFace kept[kMaxFaces];
    EpaEdge edges[kMaxEdges];
    EpaEdge horizon[kMaxEdges];
    int vertexCount = 0;
    for (int i = 0; i < 4; ++i) {
        vertices[vertexCount++] = simplex.p[i];
    }
    int faceCount = 0;
    const int indices[4][3] = {{0, 1, 2}, {0, 3, 1}, {0, 2, 3}, {1, 3, 2}};
    for (const auto &tri : indices) {
        EpaFace face;
        if (makeFace(vertices, tri[0], tri[1], tri[2], face)) {
            faces[faceCount++] = face;
        }
    }
    if (faceCount == 0) {
        return false;
    }

    for (int iteration = 0; iteration < 64; ++iteration) {
        int best = -1;
        f32 bestDistance = 1e30f;
        for (int i = 0; i < faceCount; ++i) {
            if (faces[i].distance < bestDistance) {
                bestDistance = faces[i].distance;
                best = i;
            }
        }
        if (best < 0) {
            return false;
        }
        const EpaFace closest = faces[best];
        const SupportPoint support = minkowskiSupport(a, b, closest.normal);
        const f32 supportDistance = dot(support.p, closest.normal);
        bool converged = supportDistance - closest.distance < 1e-4f;
        if (!converged) {
            for (int i = 0; i < vertexCount; ++i) {
                if (dot(support.p - vertices[i].p, support.p - vertices[i].p) < 1e-10f) {
                    converged = true;
                    break;
                }
            }
        }
        if (converged) {
            const Vec3 closestPoint = closest.normal * closest.distance;
            f32 u = 0.0f;
            f32 v = 0.0f;
            f32 w = 0.0f;
            barycentric(closestPoint, vertices[closest.a].p, vertices[closest.b].p,
                        vertices[closest.c].p, u, v, w);
            const Vec3 contactA = vertices[closest.a].a * u + vertices[closest.b].a * v +
                                  vertices[closest.c].a * w;
            const Vec3 contactB = vertices[closest.a].b * u + vertices[closest.b].b * v +
                                  vertices[closest.c].b * w;
            out.hit = true;
            out.normal = closest.normal;
            out.penetration = std::fmax(0.0f, closest.distance);
            out.pointA = contactA;
            out.pointB = contactB;
            out.point = (contactA + contactB) * 0.5f;
            return true;
        }

        int edgeCount = 0;
        int keptCount = 0;
        for (int i = 0; i < faceCount; ++i) {
            const EpaFace &face = faces[i];
            const f32 side = dot(face.normal, support.p - vertices[face.a].p);
            if (side > 1e-6f) {
                if (edgeCount + 3 > kMaxEdges) {
                    return false;
                }
                edges[edgeCount++] = EpaEdge{face.a, face.b, false};
                edges[edgeCount++] = EpaEdge{face.b, face.c, false};
                edges[edgeCount++] = EpaEdge{face.c, face.a, false};
            } else {
                if (keptCount >= kMaxFaces) {
                    return false;
                }
                kept[keptCount++] = face;
            }
        }
        int horizonCount = 0;
        for (int i = 0; i < edgeCount; ++i) {
            if (edges[i].used) {
                continue;
            }
            bool cancelled = false;
            for (int j = i + 1; j < edgeCount; ++j) {
                if (!edges[j].used && edges[i].a == edges[j].b && edges[i].b == edges[j].a) {
                    edges[i].used = true;
                    edges[j].used = true;
                    cancelled = true;
                    break;
                }
            }
            if (!cancelled) {
                if (horizonCount >= kMaxEdges) {
                    return false;
                }
                horizon[horizonCount++] = edges[i];
            }
        }
        if (horizonCount == 0) {
            out.hit = true;
            out.normal = closest.normal;
            out.penetration = std::fmax(0.0f, closest.distance);
            out.point = (support.a + support.b) * 0.5f;
            out.pointA = support.a;
            out.pointB = support.b;
            return true;
        }
        if (vertexCount >= kMaxVertices) {
            return false;
        }
        const int newIndex = vertexCount;
        vertices[vertexCount++] = support;
        for (int i = 0; i < horizonCount; ++i) {
            const EpaEdge &edge = horizon[i];
            EpaFace face;
            if (makeFace(vertices, edge.a, edge.b, newIndex, face)) {
                if (keptCount >= kMaxFaces) {
                    return false;
                }
                kept[keptCount++] = face;
            }
        }
        if (keptCount == 0) {
            return false;
        }
        for (int i = 0; i < keptCount; ++i) {
            faces[i] = kept[i];
        }
        faceCount = keptCount;
    }
    return false;
}

} // namespace

bool gjkIntersect(const SupportShape &a, const SupportShape &b) noexcept
{
    Simplex simplex;
    return gjk(a, b, simplex);
}

bool gjkEpa(const SupportShape &a, const SupportShape &b, ContactManifold &out) noexcept
{
    out = ContactManifold{};
    Simplex simplex;
    if (!gjk(a, b, simplex)) {
        return false;
    }
    if (!buildTetrahedron(a, b, simplex)) {
        Vec3 normal = b.position - a.position;
        if (dot(normal, normal) < 1e-12f) {
            normal = Vec3(0.0f, 1.0f, 0.0f);
        } else {
            normal = normalize(normal);
        }
        out.hit = true;
        out.normal = normal;
        out.penetration = 0.0f;
        out.point = (a.position + b.position) * 0.5f;
        out.pointA = a.position;
        out.pointB = b.position;
        return true;
    }
    if (!epa(a, b, simplex, out)) {
        return false;
    }
    if (out.penetration < 1e-5f && a.shape != nullptr && b.shape != nullptr) {
        Vec3 fallback = b.position - a.position;
        const f32 len = length(fallback);
        if (len > 1e-6f) {
            out.normal = fallback / len;
        }
    }
    return true;
}

} // namespace apex::physics
