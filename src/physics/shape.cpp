#include "physics/shape.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "physics/physics_math.h"

namespace apex::physics {

Shape Shape::box(Vec3 halfExtents) noexcept
{
    Shape s;
    s.type = ShapeType::Box;
    s.boxHalfExtents = halfExtents;
    s.updateAabb();
    return s;
}

Shape Shape::sphere(f32 radius) noexcept
{
    Shape s;
    s.type = ShapeType::Sphere;
    s.sphereRadius = radius;
    s.updateAabb();
    return s;
}

Shape Shape::capsule(f32 radius, f32 halfHeight) noexcept
{
    Shape s;
    s.type = ShapeType::Capsule;
    s.capsuleRadius = radius;
    s.capsuleHalfHeight = halfHeight;
    s.updateAabb();
    return s;
}

Shape Shape::mesh(const std::vector<Triangle> &triangles) noexcept
{
    Shape s;
    s.type = ShapeType::Mesh;
    s.triangles = triangles;
    s.updateAabb();
    return s;
}

Shape Shape::compound(std::vector<CompoundPart> parts) noexcept
{
    Shape s;
    s.type = ShapeType::Compound;
    s.parts = std::move(parts);
    s.updateAabb();
    return s;
}

Shape Shape::heightfield(u32 resolution, f32 size, const std::vector<f32> &heights) noexcept
{
    Shape s;
    s.type = ShapeType::Heightfield;
    s.heightResolution = resolution;
    s.heightSize = size;
    s.heights = heights;
    s.updateAabb();
    return s;
}

f32 Shape::heightAtLocal(f32 x, f32 z) const noexcept
{
    if (type != ShapeType::Heightfield || heightResolution < 2u ||
        heights.size() != static_cast<usize>(heightResolution) * heightResolution ||
        !(heightSize > 0.0f)) {
        return 0.0f;
    }
    const f32 cells = static_cast<f32>(heightResolution - 1u);
    f32 gx = (x / heightSize + 0.5f) * cells;
    f32 gz = (z / heightSize + 0.5f) * cells;
    gx = clampf(gx, 0.0f, cells);
    gz = clampf(gz, 0.0f, cells);
    const u32 x0 = static_cast<u32>(gx);
    const u32 z0 = static_cast<u32>(gz);
    const u32 x1 = x0 + 1u < heightResolution ? x0 + 1u : x0;
    const u32 z1 = z0 + 1u < heightResolution ? z0 + 1u : z0;
    const f32 tx = gx - static_cast<f32>(x0);
    const f32 tz = gz - static_cast<f32>(z0);
    const f32 h00 = heights[static_cast<usize>(z0) * heightResolution + x0];
    const f32 h10 = heights[static_cast<usize>(z0) * heightResolution + x1];
    const f32 h01 = heights[static_cast<usize>(z1) * heightResolution + x0];
    const f32 h11 = heights[static_cast<usize>(z1) * heightResolution + x1];
    const f32 h0 = h00 + (h10 - h00) * tx;
    const f32 h1 = h01 + (h11 - h01) * tx;
    return h0 + (h1 - h0) * tz;
}

Vec3 Shape::heightNormalLocal(f32 x, f32 z) const noexcept
{
    if (type != ShapeType::Heightfield || heightResolution < 2u || !(heightSize > 0.0f)) {
        return Vec3(0.0f, 1.0f, 0.0f);
    }
    const f32 eps = heightSize / static_cast<f32>(heightResolution - 1u) * 0.5f;
    const f32 dx = (heightAtLocal(x + eps, z) - heightAtLocal(x - eps, z)) / (2.0f * eps);
    const f32 dz = (heightAtLocal(x, z + eps) - heightAtLocal(x, z - eps)) / (2.0f * eps);
    return normalize(Vec3(-dx, 1.0f, -dz));
}

Shape shapeFromPart(const CompoundPart &part) noexcept
{
    switch (part.type) {
    case ShapeType::Box:
        return Shape::box(part.boxHalfExtents);
    case ShapeType::Sphere:
        return Shape::sphere(part.sphereRadius);
    case ShapeType::Capsule:
        return Shape::capsule(part.capsuleRadius, part.capsuleHalfHeight);
    case ShapeType::Mesh:
    case ShapeType::Compound:
    case ShapeType::Heightfield:
        break;
    }
    return Shape::box(part.boxHalfExtents);
}

void Shape::updateAabb() noexcept
{
    switch (type) {
    case ShapeType::Box:
        localAabb.min = -boxHalfExtents;
        localAabb.max = boxHalfExtents;
        break;
    case ShapeType::Sphere:
        localAabb.min = Vec3(-sphereRadius, -sphereRadius, -sphereRadius);
        localAabb.max = Vec3(sphereRadius, sphereRadius, sphereRadius);
        break;
    case ShapeType::Capsule:
        localAabb.min = Vec3(-capsuleRadius, -capsuleHalfHeight - capsuleRadius, -capsuleRadius);
        localAabb.max = Vec3(capsuleRadius, capsuleHalfHeight + capsuleRadius, capsuleRadius);
        break;
    case ShapeType::Mesh: {
        if (triangles.empty()) {
            localAabb.min = Vec3(0.0f, 0.0f, 0.0f);
            localAabb.max = Vec3(0.0f, 0.0f, 0.0f);
            break;
        }
        localAabb.min = triangles[0].a;
        localAabb.max = triangles[0].a;
        for (const Triangle &t : triangles) {
            localAabb.expand(t.a);
            localAabb.expand(t.b);
            localAabb.expand(t.c);
        }
        break;
    }
    case ShapeType::Heightfield: {
        if (heightResolution < 2u || heights.empty() || !(heightSize > 0.0f)) {
            localAabb.min = Vec3(0.0f, 0.0f, 0.0f);
            localAabb.max = Vec3(0.0f, 0.0f, 0.0f);
            break;
        }
        f32 minH = heights[0];
        f32 maxH = heights[0];
        for (f32 h : heights) {
            minH = std::fmin(minH, h);
            maxH = std::fmax(maxH, h);
        }
        const f32 half = heightSize * 0.5f;
        localAabb.min = Vec3(-half, minH, -half);
        localAabb.max = Vec3(half, maxH, half);
        break;
    }
    case ShapeType::Compound: {
        if (parts.empty()) {
            localAabb.min = Vec3(0.0f, 0.0f, 0.0f);
            localAabb.max = Vec3(0.0f, 0.0f, 0.0f);
            break;
        }
        bool first = true;
        for (const CompoundPart &part : parts) {
            const Shape child = shapeFromPart(part);
            const Aabb box = child.worldAabb(part.localPosition, part.localRotation);
            if (first) {
                localAabb = box;
                first = false;
            } else {
                localAabb.expand(box.min);
                localAabb.expand(box.max);
            }
        }
        break;
    }
    }
}

Aabb Shape::worldAabb(Vec3 position, Quat rotation) const noexcept
{
    Aabb out;
    switch (type) {
    case ShapeType::Box: {
        const Vec3 ex = absVec(rotate(rotation, Vec3(boxHalfExtents.x, 0.0f, 0.0f))) +
                        absVec(rotate(rotation, Vec3(0.0f, boxHalfExtents.y, 0.0f))) +
                        absVec(rotate(rotation, Vec3(0.0f, 0.0f, boxHalfExtents.z)));
        out.min = position - ex;
        out.max = position + ex;
        break;
    }
    case ShapeType::Sphere:
        out.min = position - Vec3(sphereRadius, sphereRadius, sphereRadius);
        out.max = position + Vec3(sphereRadius, sphereRadius, sphereRadius);
        break;
    case ShapeType::Capsule: {
        const Vec3 axis = rotate(rotation, Vec3(0.0f, 1.0f, 0.0f)) * capsuleHalfHeight;
        const Vec3 a = position - axis;
        const Vec3 b = position + axis;
        const Vec3 r(capsuleRadius, capsuleRadius, capsuleRadius);
        out.min = Vec3(std::fmin(a.x, b.x), std::fmin(a.y, b.y), std::fmin(a.z, b.z)) - r;
        out.max = Vec3(std::fmax(a.x, b.x), std::fmax(a.y, b.y), std::fmax(a.z, b.z)) + r;
        break;
    }
    case ShapeType::Mesh:
    case ShapeType::Heightfield: {
        if (type == ShapeType::Mesh && triangles.empty()) {
            out.min = position;
            out.max = position;
            break;
        }
        if (type == ShapeType::Heightfield && heights.empty()) {
            out.min = position;
            out.max = position;
            break;
        }
        const Vec3 corners[8] = {
            Vec3(localAabb.min.x, localAabb.min.y, localAabb.min.z),
            Vec3(localAabb.max.x, localAabb.min.y, localAabb.min.z),
            Vec3(localAabb.min.x, localAabb.max.y, localAabb.min.z),
            Vec3(localAabb.max.x, localAabb.max.y, localAabb.min.z),
            Vec3(localAabb.min.x, localAabb.min.y, localAabb.max.z),
            Vec3(localAabb.max.x, localAabb.min.y, localAabb.max.z),
            Vec3(localAabb.min.x, localAabb.max.y, localAabb.max.z),
            Vec3(localAabb.max.x, localAabb.max.y, localAabb.max.z),
        };
        out.min = position + rotate(rotation, corners[0]);
        out.max = out.min;
        for (int i = 1; i < 8; ++i) {
            out.expand(position + rotate(rotation, corners[i]));
        }
        break;
    }
    case ShapeType::Compound: {
        if (parts.empty()) {
            out.min = position;
            out.max = position;
            break;
        }
        bool first = true;
        for (const CompoundPart &part : parts) {
            const Shape child = shapeFromPart(part);
            const Vec3 childPos = position + rotate(rotation, part.localPosition);
            const Quat childRot = quatMultiply(rotation, part.localRotation);
            const Aabb box = child.worldAabb(childPos, childRot);
            if (first) {
                out = box;
                first = false;
            } else {
                out.expand(box.min);
                out.expand(box.max);
            }
        }
        break;
    }
    }
    return out;
}

Vec3 Shape::support(Vec3 position, Quat rotation, Vec3 direction) const noexcept
{
    switch (type) {
    case ShapeType::Box: {
        const Vec3 localDir = rotateInverse(rotation, direction);
        const Vec3 local(localDir.x >= 0.0f ? boxHalfExtents.x : -boxHalfExtents.x,
                         localDir.y >= 0.0f ? boxHalfExtents.y : -boxHalfExtents.y,
                         localDir.z >= 0.0f ? boxHalfExtents.z : -boxHalfExtents.z);
        return position + rotate(rotation, local);
    }
    case ShapeType::Sphere: {
        const f32 len = length(direction);
        if (len > 1e-8f) {
            return position + direction * (sphereRadius / len);
        }
        return position + Vec3(sphereRadius, 0.0f, 0.0f);
    }
    case ShapeType::Capsule: {
        const Vec3 axis = rotate(rotation, Vec3(0.0f, 1.0f, 0.0f));
        const Vec3 endpoint = position + axis * (dot(direction, axis) >= 0.0f
                                                      ? capsuleHalfHeight
                                                      : -capsuleHalfHeight);
        const f32 len = length(direction);
        if (len > 1e-8f) {
            return endpoint + direction * (capsuleRadius / len);
        }
        return endpoint + Vec3(capsuleRadius, 0.0f, 0.0f);
    }
    case ShapeType::Mesh: {
        if (triangles.empty()) {
            return position;
        }
        Vec3 best = position + rotate(rotation, triangles[0].a);
        f32 bestDot = dot(best, direction);
        for (const Triangle &t : triangles) {
            const Vec3 points[3] = {t.a, t.b, t.c};
            for (const Vec3 &p : points) {
                const Vec3 world = position + rotate(rotation, p);
                const f32 d = dot(world, direction);
                if (d > bestDot) {
                    bestDot = d;
                    best = world;
                }
            }
        }
        return best;
    }
    case ShapeType::Heightfield: {
        return position + Vec3(0.0f, localAabb.max.y, 0.0f);
    }
    case ShapeType::Compound: {
        if (parts.empty()) {
            return position;
        }
        bool first = true;
        Vec3 best = position;
        f32 bestDot = 0.0f;
        for (const CompoundPart &part : parts) {
            const Shape child = shapeFromPart(part);
            const Vec3 childPos = position + rotate(rotation, part.localPosition);
            const Quat childRot = quatMultiply(rotation, part.localRotation);
            const Vec3 point = child.support(childPos, childRot, direction);
            const f32 d = dot(point, direction);
            if (first || d > bestDot) {
                best = point;
                bestDot = d;
                first = false;
            }
        }
        return best;
    }
    }
    return position;
}

f32 Shape::minExtent() const noexcept
{
    switch (type) {
    case ShapeType::Box:
        return std::fmax(0.01f, std::fmin(boxHalfExtents.x,
                                          std::fmin(boxHalfExtents.y, boxHalfExtents.z)));
    case ShapeType::Sphere:
        return std::fmax(0.01f, sphereRadius);
    case ShapeType::Capsule:
        return std::fmax(0.01f, std::fmin(capsuleRadius, capsuleHalfHeight));
    case ShapeType::Mesh:
    case ShapeType::Heightfield:
        return 0.05f;
    case ShapeType::Compound: {
        if (parts.empty()) {
            return 0.05f;
        }
        f32 result = 1.0e9f;
        for (const CompoundPart &part : parts) {
            const Shape child = shapeFromPart(part);
            result = std::fmin(result, child.minExtent());
        }
        return std::fmax(0.01f, result);
    }
    }
    return 0.05f;
}

void Shape::massProperties(f32 density, f32 &mass, Vec3 &inertia) const noexcept
{
    mass = 0.0f;
    inertia = Vec3(0.0f, 0.0f, 0.0f);
    if (density <= 0.0f) {
        return;
    }
    switch (type) {
    case ShapeType::Box: {
        const Vec3 h = boxHalfExtents;
        mass = density * 8.0f * h.x * h.y * h.z;
        inertia = Vec3(mass * (h.y * h.y + h.z * h.z) / 3.0f,
                       mass * (h.x * h.x + h.z * h.z) / 3.0f,
                       mass * (h.x * h.x + h.y * h.y) / 3.0f);
        break;
    }
    case ShapeType::Sphere: {
        const f32 r = sphereRadius;
        mass = density * (4.0f / 3.0f) * kPi * r * r * r;
        const f32 i = 0.4f * mass * r * r;
        inertia = Vec3(i, i, i);
        break;
    }
    case ShapeType::Capsule: {
        const f32 r = capsuleRadius;
        const f32 h = capsuleHalfHeight;
        const f32 cylVolume = kPi * r * r * (2.0f * h);
        const f32 sphereVolume = (4.0f / 3.0f) * kPi * r * r * r;
        const f32 cylMass = density * cylVolume;
        const f32 sphereMass = density * sphereVolume;
        mass = cylMass + sphereMass;
        const f32 iy = 0.5f * cylMass * r * r + 0.4f * sphereMass * r * r;
        const f32 ix = cylMass * (3.0f * r * r + 4.0f * h * h) / 12.0f +
                       sphereMass * (0.4f * r * r + h * h);
        inertia = Vec3(ix, iy, ix);
        break;
    }
    case ShapeType::Mesh:
    case ShapeType::Heightfield:
        break;
    case ShapeType::Compound: {
        f32 totalMass = 0.0f;
        Vec3 totalInertia(0.0f, 0.0f, 0.0f);
        for (const CompoundPart &part : parts) {
            const Shape child = shapeFromPart(part);
            f32 childMass = 0.0f;
            Vec3 childInertia(0.0f, 0.0f, 0.0f);
            child.massProperties(density, childMass, childInertia);
            if (childMass <= 0.0f) {
                continue;
            }
            const Vec3 c0 = rotate(part.localRotation, Vec3(1.0f, 0.0f, 0.0f));
            const Vec3 c1 = rotate(part.localRotation, Vec3(0.0f, 1.0f, 0.0f));
            const Vec3 c2 = rotate(part.localRotation, Vec3(0.0f, 0.0f, 1.0f));
            const f32 rxx = childInertia.x * c0.x * c0.x + childInertia.y * c1.x * c1.x +
                            childInertia.z * c2.x * c2.x;
            const f32 ryy = childInertia.x * c0.y * c0.y + childInertia.y * c1.y * c1.y +
                            childInertia.z * c2.y * c2.y;
            const f32 rzz = childInertia.x * c0.z * c0.z + childInertia.y * c1.z * c1.z +
                            childInertia.z * c2.z * c2.z;
            const Vec3 d = part.localPosition;
            totalInertia.x += rxx + childMass * (d.y * d.y + d.z * d.z);
            totalInertia.y += ryy + childMass * (d.x * d.x + d.z * d.z);
            totalInertia.z += rzz + childMass * (d.x * d.x + d.y * d.y);
            totalMass += childMass;
        }
        mass = totalMass;
        inertia = totalInertia;
        break;
    }
    }
}

FractureTemplate cookFractureBox(Vec3 halfExtents, u32 divisionsX, u32 divisionsY,
                                 u32 divisionsZ, f32 density) noexcept
{
    FractureTemplate result;
    if (halfExtents.x <= 0.0f || halfExtents.y <= 0.0f || halfExtents.z <= 0.0f ||
        divisionsX == 0u || divisionsY == 0u || divisionsZ == 0u || density <= 0.0f) {
        return result;
    }
    const Vec3 pieceHalf(halfExtents.x / static_cast<f32>(divisionsX),
                         halfExtents.y / static_cast<f32>(divisionsY),
                         halfExtents.z / static_cast<f32>(divisionsZ));
    const Shape pieceShape = Shape::box(pieceHalf);
    const u32 total = divisionsX * divisionsY * divisionsZ;
    result.pieces.reserve(total);
    for (u32 z = 0u; z < divisionsZ; ++z) {
        for (u32 y = 0u; y < divisionsY; ++y) {
            for (u32 x = 0u; x < divisionsX; ++x) {
                FracturePieceDesc piece;
                piece.shape = pieceShape;
                piece.localPosition =
                    Vec3(-halfExtents.x + pieceHalf.x * (2.0f * static_cast<f32>(x) + 1.0f),
                         -halfExtents.y + pieceHalf.y * (2.0f * static_cast<f32>(y) + 1.0f),
                         -halfExtents.z + pieceHalf.z * (2.0f * static_cast<f32>(z) + 1.0f));
                piece.localRotation = Quat(0.0f, 0.0f, 0.0f, 1.0f);
                piece.density = density;
                result.pieces.push_back(piece);
            }
        }
    }
    return result;
}

} // namespace apex::physics
