#include "physics/physics_world.h"

#include "physics/deformation.h"

#include <algorithm>
#include <cmath>

#include "physics/character.h"

namespace apex::physics {

namespace {

Quat quatConjugate(Quat q) noexcept
{
    return Quat(-q.x, -q.y, -q.z, q.w);
}

void applyBodyImpulse(Body &body, Vec3 impulse, Vec3 r) noexcept
{
    if (body.invMass <= 0.0f) {
        return;
    }
    body.linearVelocity += impulse * body.invMass;
    body.angularVelocity += mul(body.invInertiaWorld, cross(r, impulse));
}

Vec3 velocityAt(const Body &body, Vec3 point) noexcept
{
    return body.linearVelocity + cross(body.angularVelocity, point - body.position);
}

f32 effectiveMass(const Body &a, const Body &b, Vec3 rA, Vec3 rB, Vec3 axis) noexcept
{
    const Vec3 rnA = cross(rA, axis);
    const Vec3 rnB = cross(rB, axis);
    return a.invMass + b.invMass +
           dot(axis, cross(mul(a.invInertiaWorld, rnA), rA)) +
           dot(axis, cross(mul(b.invInertiaWorld, rnB), rB));
}

void solvePointVelocity(Body &a, Body &b, Vec3 pA, Vec3 pB) noexcept
{
    const Vec3 rA = pA - a.position;
    const Vec3 rB = pB - b.position;
    const Vec3 axes[3] = {Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f),
                          Vec3(0.0f, 0.0f, 1.0f)};
    for (const Vec3 &axis : axes) {
        const Vec3 vRel = velocityAt(b, pB) - velocityAt(a, pA);
        const f32 vn = dot(vRel, axis);
        const f32 mass = effectiveMass(a, b, rA, rB, axis);
        if (mass <= 1e-12f) {
            continue;
        }
        const f32 j = -vn / mass;
        const Vec3 impulse = axis * j;
        applyBodyImpulse(a, -impulse, rA);
        applyBodyImpulse(b, impulse, rB);
    }
}

void solvePointPosition(Body &a, Body &b, Vec3 pA, Vec3 pB, f32 factor) noexcept
{
    const f32 invSum = a.invMass + b.invMass;
    if (invSum <= 1e-12f) {
        return;
    }
    const Vec3 error = pB - pA;
    a.position = a.position + error * (a.invMass / invSum * factor);
    b.position = b.position - error * (b.invMass / invSum * factor);
}

void solveAxisAlignmentVelocity(Body &a, Body &b, Vec3 axisA, Vec3 axisB) noexcept
{
    const Vec3 error = cross(axisA, axisB);
    const f32 len = length(error);
    if (len < 1e-6f) {
        return;
    }
    const Vec3 axis = error / len;
    const f32 wRel = dot(b.angularVelocity - a.angularVelocity, axis);
    const f32 invMass = dot(axis, mul(a.invInertiaWorld, axis)) +
                        dot(axis, mul(b.invInertiaWorld, axis));
    if (invMass <= 1e-12f) {
        return;
    }
    const f32 j = -wRel / invMass;
    a.angularVelocity = a.angularVelocity - mul(a.invInertiaWorld, axis) * j;
    b.angularVelocity = b.angularVelocity + mul(b.invInertiaWorld, axis) * j;
}

void solveAxisAlignmentPosition(Body &a, Body &b, Vec3 axisA, Vec3 axisB) noexcept
{
    const Vec3 error = cross(axisA, axisB);
    const f32 len = length(error);
    if (len < 1e-6f) {
        return;
    }
    const Vec3 axis = error / len;
    const f32 angle = std::asin(clampf(len, 0.0f, 1.0f));
    const Quat qA = quatFromAxisAngle(axis, angle * 0.5f);
    const Quat qB = quatFromAxisAngle(axis, -angle * 0.5f);
    a.rotation = quatNormalize(quatMultiply(qA, a.rotation));
    b.rotation = quatNormalize(quatMultiply(qB, b.rotation));
}

void solveConstraintVelocity(Constraint &constraint, Body &a, Body &b) noexcept
{
    const ConstraintDesc &d = constraint.desc;
    const Vec3 pA = a.position + rotate(a.rotation, d.localAnchorA);
    const Vec3 pB = b.position + rotate(b.rotation, d.localAnchorB);
    switch (d.type) {
    case ConstraintType::Distance: {
        if (d.restLength <= 0.0f) {
            solvePointVelocity(a, b, pA, pB);
            return;
        }
        const Vec3 delta = pB - pA;
        const f32 len = length(delta);
        const Vec3 axis = len > 1e-6f ? delta / len : Vec3(0.0f, 1.0f, 0.0f);
        const Vec3 rA = pA - a.position;
        const Vec3 rB = pB - b.position;
        const Vec3 vRel = velocityAt(b, pB) - velocityAt(a, pA);
        const f32 vn = dot(vRel, axis);
        const f32 mass = effectiveMass(a, b, rA, rB, axis);
        if (mass <= 1e-12f) {
            return;
        }
        const f32 j = -vn / mass;
        const Vec3 impulse = axis * j;
        applyBodyImpulse(a, -impulse, rA);
        applyBodyImpulse(b, impulse, rB);
        break;
    }
    case ConstraintType::Hinge: {
        solvePointVelocity(a, b, pA, pB);
        const Vec3 axisA = normalize(rotate(a.rotation, d.localAxisA));
        const Vec3 axisB = normalize(rotate(b.rotation, d.localAxisB));
        solveAxisAlignmentVelocity(a, b, axisA, axisB);
        break;
    }
    case ConstraintType::Slider: {
        const Vec3 axis = normalize(rotate(a.rotation, d.localAxisA));
        const Vec3 perpA = normalize(cross(axis, std::fabs(axis.y) < 0.9f
                                                     ? Vec3(0.0f, 1.0f, 0.0f)
                                                     : Vec3(1.0f, 0.0f, 0.0f)));
        const Vec3 perpB = cross(axis, perpA);
        const Vec3 rA = pA - a.position;
        const Vec3 rB = pB - b.position;
        const Vec3 axes[2] = {perpA, perpB};
        for (const Vec3 &perp : axes) {
            const Vec3 vRel = velocityAt(b, pB) - velocityAt(a, pA);
            const f32 vn = dot(vRel, perp);
            const f32 mass = effectiveMass(a, b, rA, rB, perp);
            if (mass <= 1e-12f) {
                continue;
            }
            const f32 j = -vn / mass;
            const Vec3 impulse = perp * j;
            applyBodyImpulse(a, -impulse, rA);
            applyBodyImpulse(b, impulse, rB);
        }
        const Vec3 axisB = normalize(rotate(b.rotation, d.localAxisB));
        solveAxisAlignmentVelocity(a, b, axis, axisB);
        break;
    }
    case ConstraintType::Fixed: {
        solvePointVelocity(a, b, pA, pB);
        const Quat target = quatMultiply(a.rotation, constraint.restRelativeRotation);
        Quat error = quatMultiply(target, quatConjugate(b.rotation));
        error = quatNormalize(error);
        if (error.w < 0.0f) {
            error = Quat(-error.x, -error.y, -error.z, -error.w);
        }
        const f32 angle = 2.0f * std::acos(clampf(error.w, -1.0f, 1.0f));
        if (angle > 1e-5f) {
            Vec3 axis(error.x, error.y, error.z);
            const f32 len = length(axis);
            if (len > 1e-6f) {
                axis = axis / len;
                const f32 wRel = dot(b.angularVelocity - a.angularVelocity, axis);
                const f32 invMass = dot(axis, mul(a.invInertiaWorld, axis)) +
                                    dot(axis, mul(b.invInertiaWorld, axis));
                if (invMass > 1e-12f) {
                    const f32 j = -wRel / invMass;
                    a.angularVelocity = a.angularVelocity - mul(a.invInertiaWorld, axis) * j;
                    b.angularVelocity = b.angularVelocity + mul(b.invInertiaWorld, axis) * j;
                }
            }
        }
        break;
    }
    }
}

void solveConstraintPosition(Constraint &constraint, Body &a, Body &b) noexcept
{
    const ConstraintDesc &d = constraint.desc;
    const Vec3 pA = a.position + rotate(a.rotation, d.localAnchorA);
    const Vec3 pB = b.position + rotate(b.rotation, d.localAnchorB);
    switch (d.type) {
    case ConstraintType::Distance: {
        if (d.restLength <= 0.0f) {
            solvePointPosition(a, b, pA, pB, 0.5f);
            return;
        }
        const Vec3 delta = pB - pA;
        const f32 len = length(delta);
        const Vec3 axis = len > 1e-6f ? delta / len : Vec3(0.0f, 1.0f, 0.0f);
        const f32 error = len - d.restLength;
        const f32 invSum = a.invMass + b.invMass;
        if (invSum <= 1e-12f) {
            return;
        }
        const Vec3 correction = axis * (error * 0.5f);
        a.position = a.position + correction * (a.invMass / invSum);
        b.position = b.position - correction * (b.invMass / invSum);
        break;
    }
    case ConstraintType::Hinge: {
        solvePointPosition(a, b, pA, pB, 0.5f);
        const Vec3 axisA = normalize(rotate(a.rotation, d.localAxisA));
        const Vec3 axisB = normalize(rotate(b.rotation, d.localAxisB));
        solveAxisAlignmentPosition(a, b, axisA, axisB);
        break;
    }
    case ConstraintType::Slider: {
        const Vec3 axis = normalize(rotate(a.rotation, d.localAxisA));
        const Vec3 delta = pB - pA;
        const f32 along = dot(delta, axis);
        const Vec3 perp = delta - axis * along;
        const f32 invSum = a.invMass + b.invMass;
        if (invSum > 1e-12f) {
            a.position = a.position + perp * (a.invMass / invSum * 0.5f);
            b.position = b.position - perp * (b.invMass / invSum * 0.5f);
            f32 limitError = 0.0f;
            if (along < d.minLimit) {
                limitError = along - d.minLimit;
            } else if (along > d.maxLimit) {
                limitError = along - d.maxLimit;
            }
            if (limitError != 0.0f) {
                const Vec3 correction = axis * (limitError * 0.5f);
                a.position = a.position + correction * (a.invMass / invSum);
                b.position = b.position - correction * (b.invMass / invSum);
            }
        }
        const Vec3 axisB = normalize(rotate(b.rotation, d.localAxisB));
        solveAxisAlignmentPosition(a, b, axis, axisB);
        break;
    }
    case ConstraintType::Fixed: {
        solvePointPosition(a, b, pA, pB, 0.5f);
        const Quat target = quatMultiply(a.rotation, constraint.restRelativeRotation);
        Quat error = quatMultiply(target, quatConjugate(b.rotation));
        error = quatNormalize(error);
        if (error.w < 0.0f) {
            error = Quat(-error.x, -error.y, -error.z, -error.w);
        }
        const f32 angle = 2.0f * std::acos(clampf(error.w, -1.0f, 1.0f));
        if (angle > 1e-5f) {
            Vec3 axis(error.x, error.y, error.z);
            const f32 len = length(axis);
            if (len > 1e-6f) {
                axis = axis / len;
                const Quat qB = quatFromAxisAngle(axis, angle * 0.5f);
                const Quat qA = quatFromAxisAngle(axis, -angle * 0.5f);
                a.rotation = quatNormalize(quatMultiply(qA, a.rotation));
                b.rotation = quatNormalize(quatMultiply(qB, b.rotation));
            }
        }
        break;
    }
    }
}

bool raySphere(Vec3 origin, Vec3 direction, Vec3 center, f32 radius, f32 maxDistance,
               f32 &t, Vec3 &normal) noexcept
{
    const Vec3 oc = origin - center;
    const f32 c = dot(oc, oc) - radius * radius;
    if (c <= 0.0f) {
        t = 0.0f;
        normal = -direction;
        return true;
    }
    const f32 b = dot(oc, direction);
    const f32 disc = b * b - c;
    if (disc < 0.0f) {
        return false;
    }
    const f32 root = std::sqrt(disc);
    f32 hit = -b - root;
    if (hit < 0.0f) {
        hit = -b + root;
    }
    if (hit < 0.0f || hit > maxDistance) {
        return false;
    }
    t = hit;
    const Vec3 point = origin + direction * hit;
    const Vec3 n = point - center;
    const f32 len = length(n);
    normal = len > 1e-6f ? n / len : -direction;
    return true;
}

bool rayBox(Vec3 origin, Vec3 direction, Vec3 center, Quat rotation, Vec3 halfExtents,
            f32 maxDistance, f32 &t, Vec3 &normal) noexcept
{
    const Vec3 localOrigin = rotateInverse(rotation, origin - center);
    const Vec3 localDir = rotateInverse(rotation, direction);
    const f32 o[3] = {localOrigin.x, localOrigin.y, localOrigin.z};
    const f32 d[3] = {localDir.x, localDir.y, localDir.z};
    const f32 h[3] = {halfExtents.x, halfExtents.y, halfExtents.z};
    f32 tMin = 0.0f;
    f32 tMax = maxDistance;
    int hitAxis = -1;
    f32 hitSign = 0.0f;
    for (int axis = 0; axis < 3; ++axis) {
        if (std::fabs(d[axis]) < 1e-8f) {
            if (o[axis] < -h[axis] || o[axis] > h[axis]) {
                return false;
            }
            continue;
        }
        f32 t1 = (-h[axis] - o[axis]) / d[axis];
        f32 t2 = (h[axis] - o[axis]) / d[axis];
        f32 sign = -1.0f;
        if (t1 > t2) {
            const f32 tmp = t1;
            t1 = t2;
            t2 = tmp;
            sign = 1.0f;
        }
        if (t1 > tMin) {
            tMin = t1;
            hitAxis = axis;
            hitSign = sign;
        }
        if (tMin > tMax) {
            return false;
        }
    }
    if (hitAxis < 0) {
        t = 0.0f;
        normal = -direction;
        return true;
    }
    if (tMin < 0.0f || tMin > maxDistance) {
        return false;
    }
    t = tMin;
    Vec3 localNormal(0.0f, 0.0f, 0.0f);
    if (hitAxis == 0) localNormal.x = hitSign;
    if (hitAxis == 1) localNormal.y = hitSign;
    if (hitAxis == 2) localNormal.z = hitSign;
    normal = normalize(rotate(rotation, localNormal));
    return true;
}

bool rayCapsule(Vec3 origin, Vec3 direction, Vec3 center, Quat rotation, f32 radius,
                f32 halfHeight, f32 maxDistance, f32 &t, Vec3 &normal) noexcept
{
    const Vec3 axis = normalize(rotate(rotation, Vec3(0.0f, 1.0f, 0.0f)));
    const Vec3 a = center - axis * halfHeight;
    const Vec3 b = center + axis * halfHeight;
    f32 best = maxDistance + 1.0f;
    Vec3 bestNormal(0.0f, 1.0f, 0.0f);
    bool found = false;
    f32 sphereT = 0.0f;
    Vec3 sphereNormal;
    if (raySphere(origin, direction, a, radius, maxDistance, sphereT, sphereNormal) &&
        sphereT < best) {
        best = sphereT;
        bestNormal = sphereNormal;
        found = true;
    }
    if (raySphere(origin, direction, b, radius, maxDistance, sphereT, sphereNormal) &&
        sphereT < best) {
        best = sphereT;
        bestNormal = sphereNormal;
        found = true;
    }
    const Vec3 oc = origin - a;
    const f32 oAxis = dot(oc, axis);
    const Vec3 oPerp = oc - axis * oAxis;
    const f32 dAxis = dot(direction, axis);
    const Vec3 dPerp = direction - axis * dAxis;
    const f32 qa = dot(dPerp, dPerp);
    const f32 qb = 2.0f * dot(oPerp, dPerp);
    const f32 qc = dot(oPerp, oPerp) - radius * radius;
    if (qa > 1e-8f) {
        const f32 disc = qb * qb - 4.0f * qa * qc;
        if (disc >= 0.0f) {
            const f32 root = std::sqrt(disc);
            const f32 candidates[2] = {(-qb - root) / (2.0f * qa),
                                       (-qb + root) / (2.0f * qa)};
            for (f32 candidate : candidates) {
                if (candidate < 0.0f || candidate > maxDistance || candidate >= best) {
                    continue;
                }
                const f32 s = oAxis + candidate * dAxis;
                if (s < 0.0f || s > 2.0f * halfHeight) {
                    continue;
                }
                const Vec3 point = origin + direction * candidate;
                const Vec3 closest = a + axis * s;
                Vec3 n = point - closest;
                const f32 len = length(n);
                if (len < 1e-6f) {
                    n = -direction;
                } else {
                    n = n / len;
                }
                best = candidate;
                bestNormal = n;
                found = true;
            }
        }
    }
    if (!found) {
        return false;
    }
    t = best;
    normal = bestNormal;
    return true;
}

bool rayMesh(const Shape &shape, Vec3 position, Quat rotation, Vec3 origin, Vec3 direction,
             f32 maxDistance, f32 &t, Vec3 &normal) noexcept
{
    f32 best = maxDistance;
    bool found = false;
    Vec3 bestNormal(0.0f, 1.0f, 0.0f);
    for (const Triangle &tri : shape.triangles) {
        const Vec3 a = position + rotate(rotation, tri.a);
        const Vec3 b = position + rotate(rotation, tri.b);
        const Vec3 c = position + rotate(rotation, tri.c);
        const Vec3 e1 = b - a;
        const Vec3 e2 = c - a;
        const Vec3 pvec = cross(direction, e2);
        const f32 det = dot(e1, pvec);
        if (std::fabs(det) < 1e-8f) {
            continue;
        }
        const f32 inv = 1.0f / det;
        const Vec3 tvec = origin - a;
        const f32 u = dot(tvec, pvec) * inv;
        if (u < 0.0f || u > 1.0f) {
            continue;
        }
        const Vec3 qvec = cross(tvec, e1);
        const f32 v = dot(direction, qvec) * inv;
        if (v < 0.0f || u + v > 1.0f) {
            continue;
        }
        const f32 hit = dot(e2, qvec) * inv;
        if (hit < 0.0f || hit > best) {
            continue;
        }
        Vec3 n = normalize(cross(e1, e2));
        if (dot(n, direction) > 0.0f) {
            n = -n;
        }
        best = hit;
        bestNormal = n;
        found = true;
    }
    if (!found) {
        return false;
    }
    t = best;
    normal = bestNormal;
    return true;
}

bool rayHeightfield(const Shape &shape, Vec3 origin, Vec3 direction, f32 maxDistance, f32 &t,
                    Vec3 &normal) noexcept
{
    if (shape.heightResolution < 2u || !(shape.heightSize > 0.0f) || shape.heights.empty()) {
        return false;
    }
    const f32 half = shape.heightSize * 0.5f;
    const f32 cellSize = shape.heightSize / static_cast<f32>(shape.heightResolution - 1u);
    const f32 step = std::fmax(0.05f, std::fmin(cellSize * 0.5f, 0.5f));
    auto inside = [&](Vec3 p) noexcept {
        return p.x >= -half && p.x <= half && p.z >= -half && p.z <= half;
    };
    auto diffAt = [&](f32 distance) noexcept {
        const Vec3 p = origin + direction * distance;
        return p.y - shape.heightAtLocal(p.x, p.z);
    };
    f32 prevT = 0.0f;
    f32 prevDiff = diffAt(0.0f);
    if (inside(origin) && prevDiff <= 0.0f) {
        t = 0.0f;
        normal = shape.heightNormalLocal(origin.x, origin.z);
        return true;
    }
    const u32 maxSteps = 8192u;
    for (u32 i = 1u; i <= maxSteps; ++i) {
        const f32 distance = static_cast<f32>(i) * step;
        if (distance > maxDistance) {
            break;
        }
        const Vec3 p = origin + direction * distance;
        if (!inside(p)) {
            prevT = distance;
            prevDiff = p.y - shape.heightAtLocal(clampf(p.x, -half, half), clampf(p.z, -half, half));
            continue;
        }
        const f32 diff = p.y - shape.heightAtLocal(p.x, p.z);
        if (diff <= 0.0f && prevDiff > 0.0f) {
            f32 lo = prevT;
            f32 hi = distance;
            for (u32 k = 0; k < 20u; ++k) {
                const f32 mid = (lo + hi) * 0.5f;
                if (diffAt(mid) > 0.0f) {
                    lo = mid;
                } else {
                    hi = mid;
                }
            }
            t = (lo + hi) * 0.5f;
            const Vec3 hitPoint = origin + direction * t;
            normal = shape.heightNormalLocal(hitPoint.x, hitPoint.z);
            return true;
        }
        prevT = distance;
        prevDiff = diff;
    }
    return false;
}

bool raycastShape(const Shape &shape, Vec3 position, Quat rotation, Vec3 origin, Vec3 direction,
                  f32 maxDistance, f32 &t, Vec3 &normal) noexcept
{
    switch (shape.type) {
    case ShapeType::Sphere:
        return raySphere(origin, direction, position, shape.sphereRadius, maxDistance, t, normal);
    case ShapeType::Box:
        return rayBox(origin, direction, position, rotation, shape.boxHalfExtents, maxDistance,
                      t, normal);
    case ShapeType::Capsule:
        return rayCapsule(origin, direction, position, rotation, shape.capsuleRadius,
                          shape.capsuleHalfHeight, maxDistance, t, normal);
    case ShapeType::Mesh:
        return rayMesh(shape, position, rotation, origin, direction, maxDistance, t, normal);
    case ShapeType::Heightfield: {
        const Vec3 localOrigin = rotateInverse(rotation, origin - position);
        const Vec3 localDir = rotateInverse(rotation, direction);
        f32 hitT = 0.0f;
        Vec3 localNormal(0.0f, 1.0f, 0.0f);
        if (!rayHeightfield(shape, localOrigin, localDir, maxDistance, hitT, localNormal)) {
            return false;
        }
        t = hitT;
        normal = rotate(rotation, localNormal);
        return true;
    }
    case ShapeType::Compound: {
        bool found = false;
        f32 best = maxDistance;
        Vec3 bestNormal(0.0f, 1.0f, 0.0f);
        for (const CompoundPart &part : shape.parts) {
            const Shape child = shapeFromPart(part);
            const Vec3 childPos = position + rotate(rotation, part.localPosition);
            const Quat childRot = quatMultiply(rotation, part.localRotation);
            f32 hitT = 0.0f;
            Vec3 hitNormal(0.0f, 1.0f, 0.0f);
            if (!raycastShape(child, childPos, childRot, origin, direction, maxDistance, hitT,
                             hitNormal)) {
                continue;
            }
            if (!found || hitT < best) {
                found = true;
                best = hitT;
                bestNormal = hitNormal;
            }
        }
        if (!found) {
            return false;
        }
        t = best;
        normal = bestNormal;
        return true;
    }
    }
    return false;
}

bool overlapShapesAt(const Shape &shapeA, Vec3 posA, Quat rotA, const Shape &shapeB,
                     Vec3 posB, Quat rotB) noexcept
{
    if (shapeA.type == ShapeType::Compound) {
        for (const CompoundPart &part : shapeA.parts) {
            const Shape child = shapeFromPart(part);
            const Vec3 childPos = posA + rotate(rotA, part.localPosition);
            const Quat childRot = quatMultiply(rotA, part.localRotation);
            if (overlapShapesAt(child, childPos, childRot, shapeB, posB, rotB)) {
                return true;
            }
        }
        return false;
    }
    if (shapeB.type == ShapeType::Compound) {
        for (const CompoundPart &part : shapeB.parts) {
            const Shape child = shapeFromPart(part);
            const Vec3 childPos = posB + rotate(rotB, part.localPosition);
            const Quat childRot = quatMultiply(rotB, part.localRotation);
            if (overlapShapesAt(shapeA, posA, rotA, child, childPos, childRot)) {
                return true;
            }
        }
        return false;
    }
    if (shapeA.type == ShapeType::Mesh || shapeB.type == ShapeType::Mesh ||
        shapeA.type == ShapeType::Heightfield || shapeB.type == ShapeType::Heightfield) {
        return shapeA.worldAabb(posA, rotA).overlaps(shapeB.worldAabb(posB, rotB));
    }
    SupportShape sa;
    sa.shape = &shapeA;
    sa.position = posA;
    sa.rotation = rotA;
    SupportShape sb;
    sb.shape = &shapeB;
    sb.position = posB;
    sb.rotation = rotB;
    return gjkIntersect(sa, sb);
}

Body makePartBody(const Body &base, const Shape &shape, Vec3 position, Quat rotation) noexcept
{
    Body body;
    body.id = base.id;
    body.shape = shape;
    body.position = position;
    body.rotation = rotation;
    body.friction = base.friction;
    body.restitution = base.restitution;
    body.alive = true;
    body.aabb = shape.worldAabb(position, rotation);
    return body;
}

bool convexOverlap(const Body &a, const Body &b) noexcept
{
    if (a.shape.type == ShapeType::Mesh || b.shape.type == ShapeType::Mesh ||
        a.shape.type == ShapeType::Heightfield || b.shape.type == ShapeType::Heightfield) {
        return a.aabb.overlaps(b.aabb);
    }
    return overlapShapesAt(a.shape, a.position, a.rotation, b.shape, b.position, b.rotation);
}

bool contactWithHeightfield(const Body &hf, const Body &other, bool hfIsA,
                            std::vector<Contact> &out) noexcept
{
    if (hf.shape.type != ShapeType::Heightfield || other.shape.type == ShapeType::Heightfield) {
        return false;
    }
    const f32 half = hf.shape.heightSize * 0.5f;
    const Vec3 local = rotateInverse(hf.rotation, other.position - hf.position);
    if (local.x < -half || local.x > half || local.z < -half || local.z > half) {
        return false;
    }
    f32 extent = 0.0f;
    if (other.shape.type == ShapeType::Sphere) {
        extent = other.shape.sphereRadius;
    } else if (other.shape.type == ShapeType::Capsule) {
        extent = other.shape.capsuleRadius + other.shape.capsuleHalfHeight;
    } else if (other.shape.type == ShapeType::Box) {
        extent = other.shape.boxHalfExtents.y;
    } else {
        return false;
    }
    const f32 surfaceY = hf.position.y + hf.shape.heightAtLocal(local.x, local.z);
    const f32 bottom = other.position.y - extent;
    if (bottom >= surfaceY) {
        return false;
    }
    const f32 penetration = surfaceY - bottom;
    Vec3 normal = normalize(rotate(hf.rotation, hf.shape.heightNormalLocal(local.x, local.z)));
    Contact contact;
    contact.a = hfIsA ? hf.id : other.id;
    contact.b = hfIsA ? other.id : hf.id;
    contact.point = Vec3(other.position.x, surfaceY, other.position.z);
    contact.normal = hfIsA ? normal : -normal;
    contact.penetration = penetration;
    contact.friction = std::sqrt(std::fmax(0.0f, hf.friction * other.friction));
    contact.restitution = std::fmax(hf.restitution, other.restitution);
    contact.normalImpulse = 0.0f;
    contact.tangentImpulse = 0.0f;
    out.push_back(contact);
    return true;
}

} // namespace

bool PhysicsWorld::init(const PhysicsConfig &config) noexcept
{
    config_ = config;
    if (config_.solverIterations == 0) config_.solverIterations = 1;
    if (config_.positionIterations == 0) config_.positionIterations = 1;
    if (config_.threadCount == 0) config_.threadCount = 1;
    broadphase_.setMode(config_.broadphase);
    broadphase_.setCellSize(config_.cellSize);
    clear();
    return true;
}

void PhysicsWorld::clear() noexcept
{
    bodies_.clear();
    freeIds_.clear();
    constraints_.clear();
    freeConstraintIds_.clear();
    contacts_.clear();
    triggerEvents_.clear();
    activeTriggers_.clear();
    proxiesScratch_.clear();
    pairsScratch_.clear();
    triggerScratch_.clear();
    meshFoundScratch_.clear();
    fractureTemplates_.clear();
    breakables_.clear();
    broadphaseValid_ = false;
    aliveCount_ = 0;
}

void PhysicsWorld::reserve(u32 bodyCapacity) noexcept
{
    if (bodyCapacity == 0u) {
        return;
    }
    bodies_.reserve(bodyCapacity);
    freeIds_.reserve(bodyCapacity);
    constraints_.reserve(bodyCapacity);
    freeConstraintIds_.reserve(bodyCapacity);
    contacts_.reserve(static_cast<usize>(bodyCapacity) * 8u);
    triggerEvents_.reserve(static_cast<usize>(bodyCapacity) * 4u);
    activeTriggers_.reserve(static_cast<usize>(bodyCapacity) * 4u);
    proxiesScratch_.reserve(bodyCapacity);
    pairsScratch_.reserve(static_cast<usize>(bodyCapacity) * 8u);
    triggerScratch_.reserve(static_cast<usize>(bodyCapacity) * 4u);
    meshFoundScratch_.reserve(64u);
    broadphase_.reserve(bodyCapacity);
}

void PhysicsWorld::setConfig(const PhysicsConfig &config) noexcept
{
    config_ = config;
    if (config_.solverIterations == 0) config_.solverIterations = 1;
    if (config_.positionIterations == 0) config_.positionIterations = 1;
    if (config_.threadCount == 0) config_.threadCount = 1;
    broadphase_.setMode(config_.broadphase);
    broadphase_.setCellSize(config_.cellSize);
    broadphaseValid_ = false;
}

void PhysicsWorld::setThreadCount(u32 count) noexcept
{
    config_.threadCount = count > 0 ? count : 1;
}

void PhysicsWorld::setBroadphaseMode(BroadphaseMode mode) noexcept
{
    config_.broadphase = mode;
    broadphase_.setMode(mode);
    broadphaseValid_ = false;
}

void PhysicsWorld::updateBodyDerived(Body &body) noexcept
{
    body.aabb = body.shape.worldAabb(body.position, body.rotation);
    if (body.type == BodyType::Dynamic && body.invMass > 0.0f) {
        const Mat3 r = fromQuat(body.rotation);
        body.invInertiaWorld = mul(mul(r, diagonal(body.invInertiaLocal)), transpose(r));
    } else {
        body.invInertiaWorld = Mat3{};
    }
}

BodyId PhysicsWorld::addBody(const BodyDesc &desc) noexcept
{
    if (desc.shape.type == ShapeType::Box &&
        (desc.shape.boxHalfExtents.x <= 0.0f || desc.shape.boxHalfExtents.y <= 0.0f ||
         desc.shape.boxHalfExtents.z <= 0.0f)) {
        return kInvalidBody;
    }
    if (desc.shape.type == ShapeType::Sphere && desc.shape.sphereRadius <= 0.0f) {
        return kInvalidBody;
    }
    if (desc.shape.type == ShapeType::Capsule &&
        (desc.shape.capsuleRadius <= 0.0f || !(desc.shape.capsuleHalfHeight >= 0.0f))) {
        return kInvalidBody;
    }
    if (desc.shape.type == ShapeType::Compound) {
        if (desc.shape.parts.empty()) {
            return kInvalidBody;
        }
        for (const CompoundPart &part : desc.shape.parts) {
            if (part.type == ShapeType::Box) {
                if (!(part.boxHalfExtents.x > 0.0f) || !(part.boxHalfExtents.y > 0.0f) ||
                    !(part.boxHalfExtents.z > 0.0f)) {
                    return kInvalidBody;
                }
            } else if (part.type == ShapeType::Sphere) {
                if (!(part.sphereRadius > 0.0f)) {
                    return kInvalidBody;
                }
            } else if (part.type == ShapeType::Capsule) {
                if (!(part.capsuleRadius > 0.0f) || !(part.capsuleHalfHeight >= 0.0f)) {
                    return kInvalidBody;
                }
            } else {
                return kInvalidBody;
            }
            if (!std::isfinite(part.localPosition.x) || !std::isfinite(part.localPosition.y) ||
                !std::isfinite(part.localPosition.z) || !std::isfinite(part.localRotation.x) ||
                !std::isfinite(part.localRotation.y) || !std::isfinite(part.localRotation.z) ||
                !std::isfinite(part.localRotation.w)) {
                return kInvalidBody;
            }
        }
    }
    if (desc.shape.type == ShapeType::Heightfield) {
        const u32 res = desc.shape.heightResolution;
        if (res < 2u || res > 65u || !(desc.shape.heightSize > 0.0f) ||
            !std::isfinite(desc.shape.heightSize) ||
            desc.shape.heights.size() != static_cast<usize>(res) * res) {
            return kInvalidBody;
        }
        for (f32 h : desc.shape.heights) {
            if (!std::isfinite(h)) {
                return kInvalidBody;
            }
        }
    }
    Body body;
    body.id = kInvalidBody;
    body.type = desc.type;
    body.shape = desc.shape;
    body.shape.updateAabb();
    body.position = desc.position;
    body.rotation = quatNormalize(desc.rotation);
    body.linearVelocity = desc.linearVelocity;
    body.angularVelocity = desc.angularVelocity;
    body.friction = std::fmax(0.0f, desc.friction);
    body.restitution = clampf(desc.restitution, 0.0f, 1.0f);
    body.linearDamping = std::fmax(0.0f, desc.linearDamping);
    body.angularDamping = std::fmax(0.0f, desc.angularDamping);
    body.gravityScale = desc.gravityScale;
    body.layer = desc.layer;
    body.mask = desc.mask;
    body.hardness = std::fmax(0.05f, desc.hardness);
    body.trigger = desc.trigger;
    body.alive = true;
    body.force = Vec3(0.0f, 0.0f, 0.0f);
    if (body.type == BodyType::Dynamic) {
        f32 mass = 0.0f;
        Vec3 inertia(0.0f, 0.0f, 0.0f);
        if (desc.mass > 0.0f) {
            f32 unitMass = 0.0f;
            Vec3 unitInertia(0.0f, 0.0f, 0.0f);
            body.shape.massProperties(1.0f, unitMass, unitInertia);
            mass = desc.mass;
            if (unitMass > 1e-8f) {
                inertia = unitInertia * (desc.mass / unitMass);
            } else {
                inertia = Vec3(mass * 0.4f, mass * 0.4f, mass * 0.4f);
            }
        } else {
            body.shape.massProperties(desc.density > 0.0f ? desc.density : 1.0f, mass, inertia);
        }
        if (mass > 1e-8f) {
            body.invMass = 1.0f / mass;
            body.invInertiaLocal = Vec3(inertia.x > 1e-8f ? 1.0f / inertia.x : 0.0f,
                                        inertia.y > 1e-8f ? 1.0f / inertia.y : 0.0f,
                                        inertia.z > 1e-8f ? 1.0f / inertia.z : 0.0f);
        }
    }
    u32 id = 0;
    if (!freeIds_.empty()) {
        id = freeIds_.back();
        freeIds_.pop_back();
        body.id = id;
        bodies_[id] = body;
    } else {
        id = static_cast<u32>(bodies_.size());
        body.id = id;
        bodies_.push_back(body);
    }
    updateBodyDerived(bodies_[id]);
    for (BreakableState &state : breakables_) {
        if (state.info.broken && state.info.body == id) {
            state.info.body = kInvalidBody;
        }
    }
    ++aliveCount_;
    broadphaseValid_ = false;
    return id;
}

void PhysicsWorld::removeBody(BodyId id) noexcept
{
    Body *b = body(id);
    if (b == nullptr) {
        return;
    }
    if (deformation_ != nullptr) {
        deformation_->removeBody(id);
    }
    b->alive = false;
    b->invMass = 0.0f;
    b->invInertiaLocal = Vec3(0.0f, 0.0f, 0.0f);
    freeIds_.push_back(id);
    --aliveCount_;
    for (Constraint &c : constraints_) {
        if (c.alive && (c.desc.bodyA == id || c.desc.bodyB == id)) {
            c.alive = false;
            freeConstraintIds_.push_back(static_cast<u32>(&c - constraints_.data()));
        }
    }
    broadphaseValid_ = false;
}

f32 PhysicsWorld::bodyMass(BodyId id) const noexcept
{
    const Body *b = body(id);
    return b != nullptr ? b->mass() : 0.0f;
}

bool PhysicsWorld::setBodyMass(BodyId id, f32 massKg) noexcept
{
    Body *b = body(id);
    if (b == nullptr || b->type != BodyType::Dynamic || !(massKg > 0.0f)) {
        return false;
    }
    f32 unitMass = 0.0f;
    Vec3 unitInertia(0.0f, 0.0f, 0.0f);
    b->shape.massProperties(1.0f, unitMass, unitInertia);
    Vec3 inertia(massKg * 0.4f, massKg * 0.4f, massKg * 0.4f);
    if (unitMass > 1.0e-8f) {
        inertia = unitInertia * (massKg / unitMass);
    }
    b->invMass = 1.0f / massKg;
    b->invInertiaLocal = Vec3(inertia.x > 1.0e-8f ? 1.0f / inertia.x : 0.0f,
                              inertia.y > 1.0e-8f ? 1.0f / inertia.y : 0.0f,
                              inertia.z > 1.0e-8f ? 1.0f / inertia.z : 0.0f);
    updateBodyDerived(*b);
    return true;
}

Body *PhysicsWorld::body(BodyId id) noexcept
{
    if (id >= bodies_.size() || !bodies_[id].alive) {
        return nullptr;
    }
    return &bodies_[id];
}

const Body *PhysicsWorld::body(BodyId id) const noexcept
{
    if (id >= bodies_.size() || !bodies_[id].alive) {
        return nullptr;
    }
    return &bodies_[id];
}

bool PhysicsWorld::setBodyPosition(BodyId id, Vec3 position) noexcept
{
    Body *b = body(id);
    if (b == nullptr) {
        return false;
    }
    b->position = position;
    updateBodyDerived(*b);
    broadphaseValid_ = false;
    return true;
}

bool PhysicsWorld::setBodyRotation(BodyId id, Quat rotation) noexcept
{
    Body *b = body(id);
    if (b == nullptr) {
        return false;
    }
    b->rotation = quatNormalize(rotation);
    updateBodyDerived(*b);
    broadphaseValid_ = false;
    return true;
}

bool PhysicsWorld::setBodyTransform(BodyId id, Vec3 position, Quat rotation) noexcept
{
    Body *b = body(id);
    if (b == nullptr) {
        return false;
    }
    b->position = position;
    b->rotation = quatNormalize(rotation);
    updateBodyDerived(*b);
    broadphaseValid_ = false;
    return true;
}

bool PhysicsWorld::setLinearVelocity(BodyId id, Vec3 velocity) noexcept
{
    Body *b = body(id);
    if (b == nullptr) {
        return false;
    }
    b->linearVelocity = velocity;
    return true;
}

bool PhysicsWorld::setAngularVelocity(BodyId id, Vec3 velocity) noexcept
{
    Body *b = body(id);
    if (b == nullptr) {
        return false;
    }
    b->angularVelocity = velocity;
    return true;
}

void PhysicsWorld::applyImpulse(BodyId id, Vec3 impulse, Vec3 worldPoint) noexcept
{
    Body *b = body(id);
    if (b == nullptr || b->type != BodyType::Dynamic) {
        return;
    }
    applyBodyImpulse(*b, impulse, worldPoint - b->position);
}

void PhysicsWorld::applyForce(BodyId id, Vec3 force) noexcept
{
    Body *b = body(id);
    if (b == nullptr || b->type != BodyType::Dynamic) {
        return;
    }
    b->force += force;
}

FractureTemplateId PhysicsWorld::addFractureTemplate(const FractureTemplate &tmpl) noexcept
{
    if (tmpl.pieces.empty()) {
        return kInvalidFractureTemplate;
    }
    const FractureTemplateId id = static_cast<FractureTemplateId>(fractureTemplates_.size());
    fractureTemplates_.push_back(tmpl);
    return id;
}

const FractureTemplate *PhysicsWorld::fractureTemplate(FractureTemplateId id) const noexcept
{
    if (id >= fractureTemplates_.size()) {
        return nullptr;
    }
    return &fractureTemplates_[id];
}

BodyId PhysicsWorld::addBreakable(const BreakableDesc &desc) noexcept
{
    if (desc.fractureTemplate >= fractureTemplates_.size() ||
        fractureTemplates_[desc.fractureTemplate].pieces.empty()) {
        return kInvalidBody;
    }
    if (!(desc.impulseThreshold >= 0.0f) || !std::isfinite(desc.impulseThreshold) ||
        !(desc.scatterScale >= 0.0f) || !(desc.spinScale >= 0.0f) ||
        !(desc.inheritedVelocityScale >= 0.0f)) {
        return kInvalidBody;
    }
    const BodyId bodyId = addBody(desc.body);
    if (bodyId == kInvalidBody) {
        return kInvalidBody;
    }
    BreakableState state;
    state.info.body = bodyId;
    state.info.fractureTemplate = desc.fractureTemplate;
    state.info.impulseThreshold = desc.impulseThreshold;
    state.info.broken = false;
    state.info.pieceCount = 0;
    state.scatterScale = desc.scatterScale;
    state.spinScale = desc.spinScale;
    state.inheritedVelocityScale = desc.inheritedVelocityScale;
    breakables_.push_back(std::move(state));
    return bodyId;
}

bool PhysicsWorld::applyBreakableImpulse(BodyId id, Vec3 impulse, Vec3 worldPoint) noexcept
{
    BreakableState *state = nullptr;
    for (BreakableState &candidate : breakables_) {
        if (candidate.info.body == id && !candidate.info.broken) {
            state = &candidate;
            break;
        }
    }
    if (state == nullptr || body(id) == nullptr) {
        return false;
    }
    const f32 magnitude = length(impulse);
    if (magnitude <= state->info.impulseThreshold) {
        applyImpulse(id, impulse, worldPoint);
        return false;
    }
    return breakBreakable(id, impulse, worldPoint);
}

bool PhysicsWorld::breakBreakable(BodyId id, Vec3 impulse, Vec3 worldPoint) noexcept
{
    (void)worldPoint;
    usize stateIndex = breakables_.size();
    for (usize i = 0; i < breakables_.size(); ++i) {
        if (breakables_[i].info.body == id && !breakables_[i].info.broken) {
            stateIndex = i;
            break;
        }
    }
    if (stateIndex == breakables_.size()) {
        return false;
    }
    const Body *original = body(id);
    if (original == nullptr) {
        return false;
    }
    const BreakableState &state = breakables_[stateIndex];
    const FractureTemplateId templateId = state.info.fractureTemplate;
    if (templateId >= fractureTemplates_.size()) {
        return false;
    }
    const FractureTemplate &tmpl = fractureTemplates_[templateId];
    const Vec3 parentPos = original->position;
    const Quat parentRot = original->rotation;
    const Vec3 parentLinear = original->linearVelocity;
    const Vec3 parentAngular = original->angularVelocity;
    const f32 friction = original->friction;
    const f32 restitution = original->restitution;
    const f32 linearDamping = original->linearDamping;
    const f32 angularDamping = original->angularDamping;
    const f32 gravityScale = original->gravityScale;
    const u32 layer = original->layer;
    const u32 mask = original->mask;
    const f32 scatterScale = state.scatterScale;
    const f32 spinScale = state.spinScale;
    const f32 inheritedScale = state.inheritedVelocityScale;
    const f32 magnitude = length(impulse);
    const Vec3 direction = magnitude > 1e-8f ? impulse / magnitude : Vec3(0.0f, 1.0f, 0.0f);

    std::vector<BodyId> spawned;
    spawned.reserve(tmpl.pieces.size());
    for (usize i = 0; i < tmpl.pieces.size(); ++i) {
        const FracturePieceDesc &piece = tmpl.pieces[i];
        const Vec3 worldPos = parentPos + rotate(parentRot, piece.localPosition);
        const Quat worldRot = quatMultiply(parentRot, piece.localRotation);
        const Vec3 r = worldPos - parentPos;
        const Vec3 inherited = parentLinear + cross(parentAngular, r);
        const f32 h1 = hash01(static_cast<u32>(i), 0x9E3779B9u);
        const f32 h2 = hash01(static_cast<u32>(i), 0x85EBCA6Bu);
        const f32 h3 = hash01(static_cast<u32>(i), 0xC2B2AE35u);
        const Vec3 outward = length(r) > 1e-6f ? normalize(r) : Vec3(0.0f, 1.0f, 0.0f);
        BodyDesc pieceDesc;
        pieceDesc.type = BodyType::Dynamic;
        pieceDesc.shape = piece.shape;
        pieceDesc.position = worldPos;
        pieceDesc.rotation = worldRot;
        pieceDesc.linearVelocity = inherited * inheritedScale +
                                   direction * (magnitude * scatterScale * (0.5f + h1)) +
                                   outward * (magnitude * scatterScale * 0.25f * h2);
        pieceDesc.angularVelocity =
            parentAngular * inheritedScale + cross(outward, direction) * (magnitude * spinScale * h3);
        pieceDesc.density = piece.density > 0.0f ? piece.density : 1.0f;
        pieceDesc.friction = friction;
        pieceDesc.restitution = restitution;
        pieceDesc.linearDamping = linearDamping;
        pieceDesc.angularDamping = angularDamping;
        pieceDesc.gravityScale = gravityScale;
        pieceDesc.layer = layer;
        pieceDesc.mask = mask;
        const BodyId pieceId = addBody(pieceDesc);
        if (pieceId != kInvalidBody) {
            spawned.push_back(pieceId);
        }
    }
    removeBody(id);
    for (BreakableState &candidate : breakables_) {
        if (candidate.info.body == id && !candidate.info.broken) {
            candidate.info.broken = true;
            candidate.info.pieceCount = static_cast<u32>(spawned.size());
            candidate.pieces = std::move(spawned);
            break;
        }
    }
    broadphaseValid_ = false;
    return true;
}

bool PhysicsWorld::isBreakable(BodyId id) const noexcept
{
    for (const BreakableState &state : breakables_) {
        if (state.info.body == id) {
            return true;
        }
    }
    return false;
}

const BreakableInfo *PhysicsWorld::breakableInfo(BodyId id) const noexcept
{
    for (const BreakableState &state : breakables_) {
        if (state.info.body == id) {
            return &state.info;
        }
    }
    return nullptr;
}

u32 PhysicsWorld::brokenPieceCount(BodyId id) const noexcept
{
    for (const BreakableState &state : breakables_) {
        if (state.info.body == id && state.info.broken) {
            return static_cast<u32>(state.pieces.size());
        }
    }
    return 0u;
}

BodyId PhysicsWorld::brokenPieceBody(BodyId id, u32 index) const noexcept
{
    for (const BreakableState &state : breakables_) {
        if (state.info.body == id && state.info.broken) {
            if (index >= state.pieces.size()) {
                return kInvalidBody;
            }
            return state.pieces[index];
        }
    }
    return kInvalidBody;
}

u32 PhysicsWorld::breakableCount() const noexcept
{
    return static_cast<u32>(breakables_.size());
}

ConstraintId PhysicsWorld::addConstraint(const ConstraintDesc &desc) noexcept
{
    Body *a = body(desc.bodyA);
    Body *b = body(desc.bodyB);
    if (a == nullptr || b == nullptr || desc.bodyA == desc.bodyB) {
        return kInvalidConstraint;
    }
    Constraint constraint;
    constraint.desc = desc;
    constraint.restRelativeRotation =
        quatMultiply(quatConjugate(a->rotation), b->rotation);
    constraint.alive = true;
    u32 id = 0;
    if (!freeConstraintIds_.empty()) {
        id = freeConstraintIds_.back();
        freeConstraintIds_.pop_back();
        constraints_[id] = constraint;
    } else {
        id = static_cast<u32>(constraints_.size());
        constraints_.push_back(constraint);
    }
    return id;
}

void PhysicsWorld::removeConstraint(ConstraintId id) noexcept
{
    if (id >= constraints_.size() || !constraints_[id].alive) {
        return;
    }
    constraints_[id].alive = false;
    freeConstraintIds_.push_back(id);
}

const Constraint *PhysicsWorld::constraint(ConstraintId id) const noexcept
{
    if (id >= constraints_.size() || !constraints_[id].alive) {
        return nullptr;
    }
    return &constraints_[id];
}

void PhysicsWorld::rebuildBroadphase() noexcept
{
    proxiesScratch_.clear();
    if (proxiesScratch_.capacity() < aliveCount_) {
        proxiesScratch_.reserve(aliveCount_);
    }
    for (Body &b : bodies_) {
        if (!b.alive) {
            continue;
        }
        updateBodyDerived(b);
        BroadphaseProxy proxy;
        proxy.id = b.id;
        proxy.aabb = b.aabb;
        proxiesScratch_.push_back(proxy);
    }
    broadphase_.setMode(config_.broadphase);
    broadphase_.setCellSize(config_.cellSize);
    broadphase_.build(proxiesScratch_);
    broadphaseValid_ = true;
}

void PhysicsWorld::integrate(f32 dt) noexcept
{
    for (Body &b : bodies_) {
        if (!b.alive) {
            continue;
        }
        if (b.type == BodyType::Dynamic) {
            b.linearVelocity += config_.gravity * (b.gravityScale * dt);
            if (b.linearDamping > 0.0f) {
                b.linearVelocity = b.linearVelocity / (1.0f + b.linearDamping * dt);
            }
            if (b.angularDamping > 0.0f) {
                b.angularVelocity = b.angularVelocity / (1.0f + b.angularDamping * dt);
            }
            b.position += b.linearVelocity * dt;
            b.rotation = integrateQuat(b.rotation, b.angularVelocity, dt);
        } else if (b.type == BodyType::Kinematic) {
            b.position += b.linearVelocity * dt;
            b.rotation = integrateQuat(b.rotation, b.angularVelocity, dt);
        }
        updateBodyDerived(b);
    }
}

bool PhysicsWorld::contactBetween(const Body &a, const Body &b, Contact &out) noexcept
{
    SupportShape sa;
    sa.shape = &a.shape;
    sa.position = a.position;
    sa.rotation = a.rotation;
    SupportShape sb;
    sb.shape = &b.shape;
    sb.position = b.position;
    sb.rotation = b.rotation;
    ContactManifold manifold;
    if (!gjkEpa(sa, sb, manifold)) {
        return false;
    }
    out.a = a.id;
    out.b = b.id;
    out.point = manifold.point;
    if (a.shape.type == ShapeType::Box && b.shape.type == ShapeType::Box) {
        // A single EPA point on a box-box face is a corner and would spin the
        // boxes. The midpoint of the two centres lies on the contact plane for
        // face contacts and keeps stacks stable.
        out.point = (a.position + b.position) * 0.5f;
    }
    out.normal = manifold.normal;
    out.penetration = manifold.penetration;
    out.friction = std::sqrt(std::fmax(0.0f, a.friction * b.friction));
    out.restitution = std::fmax(a.restitution, b.restitution);
    out.normalImpulse = 0.0f;
    out.tangentImpulse = 0.0f;
    return true;
}

bool PhysicsWorld::contactWithMesh(const Body &meshBody, const Body &other, bool meshIsA,
                                   std::vector<Contact> &out) noexcept
{
    std::vector<Contact> &found = meshFoundScratch_;
    found.clear();
    for (const Triangle &tri : meshBody.shape.triangles) {
        const Vec3 a = meshBody.position + rotate(meshBody.rotation, tri.a);
        const Vec3 b = meshBody.position + rotate(meshBody.rotation, tri.b);
        const Vec3 c = meshBody.position + rotate(meshBody.rotation, tri.c);
        Aabb triAabb;
        triAabb.min = a;
        triAabb.max = a;
        triAabb.expand(b);
        triAabb.expand(c);
        if (!triAabb.overlaps(other.aabb)) {
            continue;
        }
        SupportShape sa;
        SupportShape sb;
        if (meshIsA) {
            sa.triangle = &tri;
            sa.position = meshBody.position;
            sa.rotation = meshBody.rotation;
            sb.shape = &other.shape;
            sb.position = other.position;
            sb.rotation = other.rotation;
        } else {
            sa.shape = &other.shape;
            sa.position = other.position;
            sa.rotation = other.rotation;
            sb.triangle = &tri;
            sb.position = meshBody.position;
            sb.rotation = meshBody.rotation;
        }
        ContactManifold manifold;
        if (!gjkEpa(sa, sb, manifold)) {
            continue;
        }
        Contact contact;
        contact.a = meshIsA ? meshBody.id : other.id;
        contact.b = meshIsA ? other.id : meshBody.id;
        contact.point = manifold.point;
        contact.normal = manifold.normal;
        contact.penetration = manifold.penetration;
        contact.friction = std::sqrt(std::fmax(0.0f, meshBody.friction * other.friction));
        contact.restitution = std::fmax(meshBody.restitution, other.restitution);
        found.push_back(contact);
    }
    if (found.empty()) {
        return false;
    }
    std::sort(found.begin(), found.end(), [](const Contact &x, const Contact &y) {
        if (x.penetration != y.penetration) return x.penetration > y.penetration;
        if (x.point.x != y.point.x) return x.point.x < y.point.x;
        if (x.point.y != y.point.y) return x.point.y < y.point.y;
        return x.point.z < y.point.z;
    });
    if (found.size() > 4u) {
        found.resize(4u);
    }
    for (const Contact &contact : found) {
        out.push_back(contact);
    }
    return true;
}

void PhysicsWorld::collectContacts(const Body &a, const Shape &shapeA, Vec3 posA, Quat rotA,
                                   const Body &b, const Shape &shapeB, Vec3 posB, Quat rotB,
                                   std::vector<Contact> &out) noexcept
{
    if (shapeA.type == ShapeType::Compound) {
        for (const CompoundPart &part : shapeA.parts) {
            const Shape child = shapeFromPart(part);
            const Vec3 childPos = posA + rotate(rotA, part.localPosition);
            const Quat childRot = quatMultiply(rotA, part.localRotation);
            collectContacts(a, child, childPos, childRot, b, shapeB, posB, rotB, out);
        }
        return;
    }
    if (shapeB.type == ShapeType::Compound) {
        for (const CompoundPart &part : shapeB.parts) {
            const Shape child = shapeFromPart(part);
            const Vec3 childPos = posB + rotate(rotB, part.localPosition);
            const Quat childRot = quatMultiply(rotB, part.localRotation);
            collectContacts(a, shapeA, posA, rotA, b, child, childPos, childRot, out);
        }
        return;
    }
    if (shapeA.type == ShapeType::Heightfield || shapeB.type == ShapeType::Heightfield) {
        if (shapeA.type == ShapeType::Heightfield && shapeB.type == ShapeType::Heightfield) {
            return;
        }
        Body partA = makePartBody(a, shapeA, posA, rotA);
        Body partB = makePartBody(b, shapeB, posB, rotB);
        if (shapeA.type == ShapeType::Heightfield) {
            (void)contactWithHeightfield(partA, partB, true, out);
        } else {
            (void)contactWithHeightfield(partB, partA, false, out);
        }
        return;
    }
    if (shapeA.type == ShapeType::Mesh || shapeB.type == ShapeType::Mesh) {
        if (shapeA.type == ShapeType::Mesh && shapeB.type == ShapeType::Mesh) {
            return;
        }
        if (shapeA.type == ShapeType::Mesh) {
            Body partB = makePartBody(b, shapeB, posB, rotB);
            (void)contactWithMesh(a, partB, true, out);
        } else {
            Body partA = makePartBody(a, shapeA, posA, rotA);
            (void)contactWithMesh(b, partA, false, out);
        }
        return;
    }
    SupportShape sa;
    sa.shape = &shapeA;
    sa.position = posA;
    sa.rotation = rotA;
    SupportShape sb;
    sb.shape = &shapeB;
    sb.position = posB;
    sb.rotation = rotB;
    ContactManifold manifold;
    if (!gjkEpa(sa, sb, manifold)) {
        return;
    }
    Contact contact;
    contact.a = a.id;
    contact.b = b.id;
    contact.point = manifold.point;
    if (shapeA.type == ShapeType::Box && shapeB.type == ShapeType::Box) {
        contact.point = (posA + posB) * 0.5f;
    }
    contact.normal = manifold.normal;
    contact.penetration = manifold.penetration;
    contact.friction = std::sqrt(std::fmax(0.0f, a.friction * b.friction));
    contact.restitution = std::fmax(a.restitution, b.restitution);
    contact.normalImpulse = 0.0f;
    contact.tangentImpulse = 0.0f;
    out.push_back(contact);
}

void PhysicsWorld::detectContacts() noexcept
{
    rebuildBroadphase();
    broadphase_.pairs(pairsScratch_);
    contacts_.clear();
    for (const BroadphasePair &pair : pairsScratch_) {
        Body *a = body(pair.a);
        Body *b = body(pair.b);
        if (a == nullptr || b == nullptr) {
            continue;
        }
        if (a->trigger || b->trigger) {
            continue;
        }
        if (a->invMass <= 0.0f && b->invMass <= 0.0f) {
            continue;
        }
        if ((a->layer & b->mask) == 0u || (b->layer & a->mask) == 0u) {
            continue;
        }
        if (a->shape.type == ShapeType::Mesh && b->shape.type == ShapeType::Mesh) {
            continue;
        }
        if (a->shape.type == ShapeType::Compound || b->shape.type == ShapeType::Compound) {
            collectContacts(*a, a->shape, a->position, a->rotation, *b, b->shape, b->position,
                            b->rotation, contacts_);
        } else if (a->shape.type == ShapeType::Mesh) {
            (void)contactWithMesh(*a, *b, true, contacts_);
        } else if (b->shape.type == ShapeType::Mesh) {
            (void)contactWithMesh(*b, *a, false, contacts_);
        } else if (a->shape.type == ShapeType::Heightfield) {
            (void)contactWithHeightfield(*a, *b, true, contacts_);
        } else if (b->shape.type == ShapeType::Heightfield) {
            (void)contactWithHeightfield(*b, *a, false, contacts_);
        } else {
            Contact contact;
            if (contactBetween(*a, *b, contact)) {
                contacts_.push_back(contact);
            }
        }
    }
    std::sort(contacts_.begin(), contacts_.end(), [](const Contact &x, const Contact &y) {
        if (x.a != y.a) return x.a < y.a;
        if (x.b != y.b) return x.b < y.b;
        if (x.point.x != y.point.x) return x.point.x < y.point.x;
        if (x.point.y != y.point.y) return x.point.y < y.point.y;
        return x.point.z < y.point.z;
    });
}

void PhysicsWorld::solveContacts() noexcept
{
    for (Contact &c : contacts_) {
        c.normalImpulse = 0.0f;
        c.tangentImpulse = 0.0f;
    }
    for (u32 iteration = 0; iteration < config_.solverIterations; ++iteration) {
        for (Contact &c : contacts_) {
            Body *a = body(c.a);
            Body *b = body(c.b);
            if (a == nullptr || b == nullptr) {
                continue;
            }
            const Vec3 rA = c.point - a->position;
            const Vec3 rB = c.point - b->position;
            Vec3 vRel = velocityAt(*b, c.point) - velocityAt(*a, c.point);
            const f32 vn = dot(vRel, c.normal);
            const f32 invMass = effectiveMass(*a, *b, rA, rB, c.normal);
            if (invMass <= 1e-12f) {
                continue;
            }
            const f32 e = vn < -config_.restitutionThreshold ? c.restitution : 0.0f;
            f32 j = -(1.0f + e) * vn / invMass;
            const f32 oldNormal = c.normalImpulse;
            c.normalImpulse = std::fmax(oldNormal + j, 0.0f);
            j = c.normalImpulse - oldNormal;
            const Vec3 impulse = c.normal * j;
            applyBodyImpulse(*a, -impulse, rA);
            applyBodyImpulse(*b, impulse, rB);

            vRel = velocityAt(*b, c.point) - velocityAt(*a, c.point);
            Vec3 tangent = vRel - c.normal * dot(vRel, c.normal);
            const f32 tangentLength = length(tangent);
            if (tangentLength > 1e-6f) {
                tangent = tangent / tangentLength;
                const f32 vt = dot(vRel, tangent);
                const f32 invMassT = effectiveMass(*a, *b, rA, rB, tangent);
                if (invMassT > 1e-12f) {
                    f32 jt = -vt / invMassT;
                    const f32 maxFriction = c.friction * c.normalImpulse;
                    const f32 oldTangent = c.tangentImpulse;
                    c.tangentImpulse = clampf(oldTangent + jt, -maxFriction, maxFriction);
                    jt = c.tangentImpulse - oldTangent;
                    const Vec3 frictionImpulse = tangent * jt;
                    applyBodyImpulse(*a, -frictionImpulse, rA);
                    applyBodyImpulse(*b, frictionImpulse, rB);
                }
            }
        }
        solveConstraintsVelocity();
    }
    for (u32 iteration = 0; iteration < config_.positionIterations; ++iteration) {
        for (Contact &c : contacts_) {
            Body *a = body(c.a);
            Body *b = body(c.b);
            if (a == nullptr || b == nullptr) {
                continue;
            }
            const f32 invSum = a->invMass + b->invMass;
            if (invSum <= 1e-12f) {
                continue;
            }
            const f32 correction =
                std::fmax(c.penetration - config_.contactSlop, 0.0f) * config_.baumgarte;
            if (correction <= 0.0f) {
                continue;
            }
            const Vec3 move = c.normal * correction;
            a->position = a->position - move * (a->invMass / invSum);
            b->position = b->position + move * (b->invMass / invSum);
            c.penetration = std::fmax(0.0f, c.penetration - correction);
        }
        solveConstraintsPosition();
    }
}

void PhysicsWorld::solveConstraintsVelocity() noexcept
{
    for (Constraint &c : constraints_) {
        if (!c.alive) {
            continue;
        }
        Body *a = body(c.desc.bodyA);
        Body *b = body(c.desc.bodyB);
        if (a == nullptr || b == nullptr) {
            continue;
        }
        if (a->invMass <= 0.0f && b->invMass <= 0.0f) {
            continue;
        }
        solveConstraintVelocity(c, *a, *b);
    }
}

void PhysicsWorld::solveConstraintsPosition() noexcept
{
    for (Constraint &c : constraints_) {
        if (!c.alive) {
            continue;
        }
        Body *a = body(c.desc.bodyA);
        Body *b = body(c.desc.bodyB);
        if (a == nullptr || b == nullptr) {
            continue;
        }
        if (a->invMass <= 0.0f && b->invMass <= 0.0f) {
            continue;
        }
        solveConstraintPosition(c, *a, *b);
    }
}

bool PhysicsWorld::shapeOverlap(const Body &a, const Body &b) noexcept
{
    return convexOverlap(a, b);
}

void PhysicsWorld::updateTriggers() noexcept
{
    triggerEvents_.clear();
    if (!config_.enableTriggers) {
        activeTriggers_.clear();
        return;
    }
    rebuildBroadphase();
    broadphase_.pairs(pairsScratch_);
    std::vector<u64> &current = triggerScratch_;
    current.clear();
    for (const BroadphasePair &pair : pairsScratch_) {
        Body *a = body(pair.a);
        Body *b = body(pair.b);
        if (a == nullptr || b == nullptr) {
            continue;
        }
        if (a->trigger == b->trigger) {
            continue;
        }
        Body *trigger = a->trigger ? a : b;
        Body *other = a->trigger ? b : a;
        if ((trigger->layer & other->mask) == 0u || (other->layer & trigger->mask) == 0u) {
            continue;
        }
        if (!shapeOverlap(*trigger, *other)) {
            continue;
        }
        current.push_back((static_cast<u64>(trigger->id) << 32) |
                          static_cast<u64>(other->id));
    }
    std::sort(current.begin(), current.end());
    current.erase(std::unique(current.begin(), current.end()), current.end());
    for (u64 packed : current) {
        const bool existed = std::binary_search(activeTriggers_.begin(), activeTriggers_.end(),
                                                packed);
        TriggerEvent event;
        event.trigger = static_cast<BodyId>(packed >> 32);
        event.other = static_cast<BodyId>(packed & 0xFFFFFFFFu);
        event.type = existed ? TriggerEvent::Type::Stay : TriggerEvent::Type::Enter;
        triggerEvents_.push_back(event);
    }
    for (u64 packed : activeTriggers_) {
        if (!std::binary_search(current.begin(), current.end(), packed)) {
            TriggerEvent event;
            event.trigger = static_cast<BodyId>(packed >> 32);
            event.other = static_cast<BodyId>(packed & 0xFFFFFFFFu);
            event.type = TriggerEvent::Type::Exit;
            triggerEvents_.push_back(event);
        }
    }
    std::sort(triggerEvents_.begin(), triggerEvents_.end(),
              [](const TriggerEvent &x, const TriggerEvent &y) {
                  if (x.trigger != y.trigger) return x.trigger < y.trigger;
                  if (x.other != y.other) return x.other < y.other;
                  return static_cast<u32>(x.type) < static_cast<u32>(y.type);
              });
    activeTriggers_.assign(current.begin(), current.end());
}

void PhysicsWorld::step(f32 dt) noexcept
{
    if (dt <= 0.0f) {
        return;
    }
    contacts_.clear();
    triggerEvents_.clear();
    for (Body &b : bodies_) {
        if (b.alive && b.type == BodyType::Dynamic && b.invMass > 0.0f) {
            if (dot(b.force, b.force) > 0.0f) {
                b.linearVelocity += b.force * (b.invMass * dt);
                b.force = Vec3(0.0f, 0.0f, 0.0f);
            }
        }
    }
    f32 maxDisplacement = 0.0f;
    f32 minExtent = 1.0e9f;
    for (const Body &b : bodies_) {
        if (!b.alive) {
            continue;
        }
        if (b.type == BodyType::Dynamic) {
            maxDisplacement = std::fmax(maxDisplacement, length(b.linearVelocity) * dt);
            minExtent = std::fmin(minExtent, b.shape.minExtent());
        }
    }
    if (minExtent > 1.0e8f) {
        minExtent = 0.5f;
    }
    const f32 target = std::fmax(0.02f, minExtent * 0.25f);
    u32 substeps = 1;
    if (maxDisplacement > target) {
        const f32 needed = std::ceil(maxDisplacement / target);
        substeps = static_cast<u32>(clampf(needed, 1.0f, 128.0f));
    }
    const f32 h = dt / static_cast<f32>(substeps);
    for (u32 i = 0; i < substeps; ++i) {
        integrate(h);
        detectContacts();
        solveContacts();
        // Process impacts per substep: a hard contact resolved in an early
        // substep is gone from the last substep's contact list.
        if (deformation_ != nullptr) {
            deformation_->processContacts(*this, contacts_);
        }
    }
    updateTriggers();
    rebuildBroadphase();
}

bool PhysicsWorld::raycastBody(const Body &b, Vec3 origin, Vec3 direction, f32 maxDistance,
                               RaycastHit &hit) const noexcept
{
    f32 t = 0.0f;
    Vec3 normal(0.0f, 1.0f, 0.0f);
    if (!raycastShape(b.shape, b.position, b.rotation, origin, direction, maxDistance, t,
                      normal)) {
        return false;
    }
    hit.body = b.id;
    hit.point = origin + direction * t;
    hit.normal = normal;
    hit.distance = t;
    hit.fraction = maxDistance > 0.0f ? t / maxDistance : 0.0f;
    return true;
}

bool PhysicsWorld::raycast(Vec3 origin, Vec3 direction, f32 maxDistance, RaycastHit &hit,
                           u32 layerMask, BodyId ignore, bool includeTriggers) noexcept
{
    hit = RaycastHit{};
    const f32 dirLength = length(direction);
    if (dirLength < 1e-8f || maxDistance <= 0.0f) {
        return false;
    }
    direction = direction / dirLength;
    if (!broadphaseValid_) {
        rebuildBroadphase();
    }
    Aabb segment;
    const Vec3 end = origin + direction * maxDistance;
    segment.min = Vec3(std::fmin(origin.x, end.x), std::fmin(origin.y, end.y),
                       std::fmin(origin.z, end.z));
    segment.max = Vec3(std::fmax(origin.x, end.x), std::fmax(origin.y, end.y),
                       std::fmax(origin.z, end.z));
    segment.min = segment.min - Vec3(0.001f, 0.001f, 0.001f);
    segment.max = segment.max + Vec3(0.001f, 0.001f, 0.001f);
    std::vector<u32> candidates;
    broadphase_.query(segment, candidates);
    bool found = false;
    f32 bestDistance = maxDistance + 1.0f;
    for (u32 id : candidates) {
        const Body *b = body(id);
        if (b == nullptr || id == ignore) {
            continue;
        }
        if ((b->layer & layerMask) == 0u) {
            continue;
        }
        if (b->trigger && !includeTriggers) {
            continue;
        }
        RaycastHit candidate;
        if (!raycastBody(*b, origin, direction, maxDistance, candidate)) {
            continue;
        }
        if (!found || candidate.distance < bestDistance ||
            (candidate.distance == bestDistance && candidate.body < hit.body)) {
            found = true;
            bestDistance = candidate.distance;
            hit = candidate;
        }
    }
    return found;
}

bool PhysicsWorld::raycastStatic(Vec3 origin, Vec3 direction, f32 maxDistance, RaycastHit &hit,
                                 u32 layerMask) const noexcept
{
    hit = RaycastHit{};
    const f32 dirLength = length(direction);
    if (dirLength < 1e-8f || maxDistance <= 0.0f) {
        return false;
    }
    direction = direction / dirLength;
    bool found = false;
    f32 bestDistance = maxDistance + 1.0f;
    for (const Body &b : bodies_) {
        if (!b.alive || b.type != BodyType::Static || b.trigger) {
            continue;
        }
        if ((b.layer & layerMask) == 0u) {
            continue;
        }
        RaycastHit candidate;
        if (!raycastBody(b, origin, direction, maxDistance, candidate)) {
            continue;
        }
        if (!found || candidate.distance < bestDistance ||
            (candidate.distance == bestDistance && candidate.body < hit.body)) {
            found = true;
            bestDistance = candidate.distance;
            hit = candidate;
        }
    }
    return found;
}

bool PhysicsWorld::heightAt(f32 x, f32 z, f32 &height, Vec3 *normal, BodyId *body) const noexcept
{
    bool found = false;
    f32 best = -1.0e30f;
    for (const Body &b : bodies_) {
        if (!b.alive || b.type != BodyType::Static || b.trigger ||
            b.shape.type != ShapeType::Heightfield) {
            continue;
        }
        const Vec3 local = rotateInverse(b.rotation, Vec3(x, b.position.y, z) - b.position);
        const f32 half = b.shape.heightSize * 0.5f;
        if (local.x < -half || local.x > half || local.z < -half || local.z > half) {
            continue;
        }
        const f32 surfaceY = b.position.y + b.shape.heightAtLocal(local.x, local.z);
        if (!found || surfaceY > best) {
            found = true;
            best = surfaceY;
            if (normal != nullptr) {
                *normal = normalize(rotate(b.rotation, b.shape.heightNormalLocal(local.x, local.z)));
            }
            if (body != nullptr) {
                *body = b.id;
            }
        }
    }
    if (found) {
        height = best;
    }
    return found;
}

bool PhysicsWorld::overlapStatic(const Shape &shape, Vec3 position, Quat rotation,
                                 u32 layerMask) const noexcept
{
    const Aabb query = shape.worldAabb(position, rotation);
    for (const Body &b : bodies_) {
        if (!b.alive || b.type != BodyType::Static || b.trigger) {
            continue;
        }
        if ((b.layer & layerMask) == 0u) {
            continue;
        }
        if (!b.aabb.overlaps(query)) {
            continue;
        }
        if (overlapShapesAt(shape, position, rotation, b.shape, b.position, b.rotation)) {
            return true;
        }
    }
    return false;
}

bool PhysicsWorld::overlapSphere(Vec3 center, f32 radius, std::vector<BodyId> &out,
                                 u32 layerMask, bool includeTriggers) noexcept
{
    out.clear();
    if (radius <= 0.0f) {
        return false;
    }
    Shape shape = Shape::sphere(radius);
    const Aabb queryBox = shape.worldAabb(center, Quat(0.0f, 0.0f, 0.0f, 1.0f));
    if (!broadphaseValid_) {
        rebuildBroadphase();
    }
    std::vector<u32> candidates;
    broadphase_.query(queryBox, candidates);
    for (u32 id : candidates) {
        const Body *b = body(id);
        if (b == nullptr || (b->layer & layerMask) == 0u) {
            continue;
        }
        if (b->trigger && !includeTriggers) {
            continue;
        }
        if (b->shape.type == ShapeType::Mesh || b->shape.type == ShapeType::Heightfield) {
            if (b->aabb.overlaps(queryBox)) {
                out.push_back(id);
            }
            continue;
        }
        if (overlapShapesAt(shape, center, Quat(0.0f, 0.0f, 0.0f, 1.0f), b->shape, b->position,
                            b->rotation)) {
            out.push_back(id);
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return !out.empty();
}

bool PhysicsWorld::overlapBox(Vec3 center, Vec3 halfExtents, Quat rotation,
                              std::vector<BodyId> &out, u32 layerMask,
                              bool includeTriggers) noexcept
{
    out.clear();
    if (halfExtents.x <= 0.0f || halfExtents.y <= 0.0f || halfExtents.z <= 0.0f) {
        return false;
    }
    Shape shape = Shape::box(halfExtents);
    const Aabb queryBox = shape.worldAabb(center, rotation);
    if (!broadphaseValid_) {
        rebuildBroadphase();
    }
    std::vector<u32> candidates;
    broadphase_.query(queryBox, candidates);
    for (u32 id : candidates) {
        const Body *b = body(id);
        if (b == nullptr || (b->layer & layerMask) == 0u) {
            continue;
        }
        if (b->trigger && !includeTriggers) {
            continue;
        }
        if (b->shape.type == ShapeType::Mesh || b->shape.type == ShapeType::Heightfield) {
            if (b->aabb.overlaps(queryBox)) {
                out.push_back(id);
            }
            continue;
        }
        if (overlapShapesAt(shape, center, rotation, b->shape, b->position, b->rotation)) {
            out.push_back(id);
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return !out.empty();
}

bool PhysicsWorld::overlapsStatic(const Shape &shape, Vec3 position, Quat rotation,
                                  const Body *ignore) noexcept
{
    if (shape.type == ShapeType::Compound) {
        for (const CompoundPart &part : shape.parts) {
            const Shape child = shapeFromPart(part);
            const Vec3 childPos = position + rotate(rotation, part.localPosition);
            const Quat childRot = quatMultiply(rotation, part.localRotation);
            if (overlapsStatic(child, childPos, childRot, ignore)) {
                return true;
            }
        }
        return false;
    }
    const Aabb box = shape.worldAabb(position, rotation);
    for (const Body &b : bodies_) {
        if (!b.alive || b.trigger || &b == ignore) {
            continue;
        }
        if (!b.aabb.overlaps(box)) {
            continue;
        }
        if (b.shape.type == ShapeType::Heightfield) {
            const Vec3 local = rotateInverse(b.rotation, position - b.position);
            const f32 half = b.shape.heightSize * 0.5f;
            if (local.x >= -half && local.x <= half && local.z >= -half && local.z <= half) {
                const f32 surfaceY = b.position.y + b.shape.heightAtLocal(local.x, local.z);
                if (box.min.y <= surfaceY) {
                    return true;
                }
            }
            continue;
        }
        if (b.shape.type == ShapeType::Mesh) {
            for (const Triangle &tri : b.shape.triangles) {
                SupportShape sa;
                sa.shape = &shape;
                sa.position = position;
                sa.rotation = rotation;
                SupportShape sb;
                sb.triangle = &tri;
                sb.position = b.position;
                sb.rotation = b.rotation;
                if (gjkIntersect(sa, sb)) {
                    return true;
                }
            }
        } else {
            if (overlapShapesAt(shape, position, rotation, b.shape, b.position, b.rotation)) {
                return true;
            }
        }
    }
    return false;
}

bool PhysicsWorld::resolveCharacter(CharacterController &controller, Vec3 displacement) noexcept
{
    controller.onGround = false;
    controller.groundNormal = Vec3(0.0f, 1.0f, 0.0f);
    const Quat identity(0.0f, 0.0f, 0.0f, 1.0f);
    const f32 slopeCos = std::cos(controller.slopeLimitDegrees * kPi / 180.0f);
    const f32 maxStep = std::fmax(0.02f, controller.shape.minExtent() * 0.5f);
    const f32 distance = length(displacement);
    u32 steps = 1;
    if (distance > maxStep) {
        steps = static_cast<u32>(clampf(std::ceil(distance / maxStep), 1.0f, 64.0f));
    }
    Vec3 delta = displacement / static_cast<f32>(steps);

    auto resolveOverlaps = [&](Vec3 &position, bool &grounded, Vec3 &groundNormal,
                               bool &wallHit, Vec3 &wallNormal) {
        for (int iteration = 0; iteration < 8; ++iteration) {
            bool any = false;
            for (Body &b : bodies_) {
                // Dynamic bodies block the character too. A light body (crate,
                // ragdoll piece) is pushed away according to the weight ratio;
                // a body above 4x the character weight (a car) stays put.
                if (!b.alive || b.trigger) {
                    continue;
                }
                if (!b.aabb.overlaps(controller.shape.worldAabb(position, identity))) {
                    continue;
                }
                ContactManifold best;
                bool found = false;
                if (b.shape.type == ShapeType::Heightfield) {
                    const Vec3 local = rotateInverse(b.rotation, position - b.position);
                    const f32 half = b.shape.heightSize * 0.5f;
                    if (local.x >= -half && local.x <= half && local.z >= -half && local.z <= half) {
                        const f32 surfaceY = b.position.y + b.shape.heightAtLocal(local.x, local.z);
                        const f32 bottom = position.y - controller.shape.minExtent() -
                                           (controller.shape.type == ShapeType::Capsule
                                                ? controller.shape.capsuleHalfHeight
                                                : 0.0f);
                        if (bottom < surfaceY) {
                            best.hit = true;
                            best.normal = Vec3(0.0f, -1.0f, 0.0f);
                            best.penetration = surfaceY - bottom;
                            best.point = Vec3(position.x, surfaceY, position.z);
                            found = true;
                        }
                    }
                } else if (b.shape.type == ShapeType::Mesh) {
                    for (const Triangle &tri : b.shape.triangles) {
                        SupportShape sa;
                        sa.shape = &controller.shape;
                        sa.position = position;
                        sa.rotation = identity;
                        SupportShape sb;
                        sb.triangle = &tri;
                        sb.position = b.position;
                        sb.rotation = b.rotation;
                        ContactManifold manifold;
                        if (gjkEpa(sa, sb, manifold) &&
                            (!found || manifold.penetration > best.penetration)) {
                            best = manifold;
                            found = true;
                        }
                    }
                } else {
                    SupportShape sa;
                    sa.shape = &controller.shape;
                    sa.position = position;
                    sa.rotation = identity;
                    SupportShape sb;
                    sb.shape = &b.shape;
                    sb.position = b.position;
                    sb.rotation = b.rotation;
                    found = gjkEpa(sa, sb, best);
                }
                if (!found || !best.hit || best.penetration <= 0.0f) {
                    continue;
                }
                if (b.type == BodyType::Dynamic && b.invMass > 0.0f && controller.mass > 0.0f) {
                    const f32 bodyMass = b.mass();
                    if (bodyMass <= controller.mass * 4.0f) {
                        const f32 bodyShare = controller.mass / (controller.mass + bodyMass);
                        b.position = b.position + best.normal * (best.penetration * bodyShare);
                        const Vec3 horizontal(delta.x, 0.0f, delta.z);
                        const f32 along = dot(horizontal, best.normal);
                        if (along > 0.0f) {
                            const Vec3 targetVelocity = best.normal * (along * 60.0f * bodyShare);
                            if (length(b.linearVelocity) < length(targetVelocity)) {
                                b.linearVelocity = targetVelocity;
                            }
                        }
                        updateBodyDerived(b);
                        position = position -
                                   best.normal * (best.penetration * (1.0f - bodyShare) +
                                                  controller.skinWidth);
                        any = true;
                        continue;
                    }
                }
                position = position - best.normal * (best.penetration + controller.skinWidth);
                any = true;
                if (best.normal.y < -0.5f) {
                    const Vec3 surfaceNormal = -best.normal;
                    if (surfaceNormal.y >= slopeCos) {
                        grounded = true;
                        groundNormal = surfaceNormal;
                    } else {
                        wallHit = true;
                        wallNormal = best.normal;
                    }
                } else if (best.normal.y > -0.5f && best.normal.y < 0.5f) {
                    wallHit = true;
                    wallNormal = best.normal;
                }
            }
            if (!any) {
                break;
            }
        }
    };

    for (u32 step = 0; step < steps; ++step) {
        if (controller.onGround && delta.y <= 0.0f) {
            const f32 intoGround = dot(delta, controller.groundNormal);
            if (intoGround < 0.0f) {
                delta = delta - controller.groundNormal * intoGround;
            }
        }
        const Vec3 before = controller.position;
        controller.position += delta;
        bool grounded = false;
        Vec3 groundNormal(0.0f, 1.0f, 0.0f);
        bool wallHit = false;
        Vec3 wallNormal(0.0f, 0.0f, 0.0f);
        resolveOverlaps(controller.position, grounded, groundNormal, wallHit, wallNormal);
        if (wallHit && controller.stepHeight > 0.0f && (controller.onGround || grounded)) {
            const Vec3 horizontal(delta.x, 0.0f, delta.z);
            const Vec3 candidate = before + Vec3(0.0f, controller.stepHeight + 0.02f, 0.0f) +
                                   horizontal;
            if (!overlapsStatic(controller.shape, candidate, identity)) {
                controller.position = candidate;
                const f32 drop = controller.stepHeight + 0.02f;
                const u32 dropSteps =
                    static_cast<u32>(clampf(std::ceil(drop / maxStep), 1.0f, 16.0f));
                const Vec3 dropDelta(0.0f, -drop / static_cast<f32>(dropSteps), 0.0f);
                for (u32 d = 0; d < dropSteps; ++d) {
                    controller.position += dropDelta;
                    bool dropGrounded = false;
                    Vec3 dropNormal(0.0f, 1.0f, 0.0f);
                    bool dropWall = false;
                    Vec3 dropWallNormal(0.0f, 0.0f, 0.0f);
                    resolveOverlaps(controller.position, dropGrounded, dropNormal, dropWall,
                                    dropWallNormal);
                    if (dropGrounded) {
                        grounded = true;
                        groundNormal = dropNormal;
                        break;
                    }
                }
            }
        }
        if (grounded) {
            controller.onGround = true;
            controller.groundNormal = groundNormal;
        }
    }
    return true;
}

void PhysicsWorld::moveCharacter(CharacterController &controller, Vec3 displacement) noexcept
{
    (void)resolveCharacter(controller, displacement);
}

} // namespace apex::physics
