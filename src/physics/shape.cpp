#include "physics/shape.h"

#include <algorithm>
#include <cmath>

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
    case ShapeType::Mesh: {
        if (triangles.empty()) {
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
        return 0.05f;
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
        break;
    }
}

} // namespace apex::physics
