#pragma once

// Small deterministic maths helpers for the physics module: 3x3 matrices,
// quaternion rotation and integration. No allocation, no randomness.

#include "core/math.h"
#include "core/types.h"

namespace apex::physics {

struct Mat3 {
    f32 m[9]{}; // row-major: m[row * 3 + col]

    [[nodiscard]] static Mat3 identity() noexcept
    {
        Mat3 r;
        r.m[0] = 1.0f;
        r.m[4] = 1.0f;
        r.m[8] = 1.0f;
        return r;
    }
};

inline Mat3 diagonal(Vec3 d) noexcept
{
    Mat3 r;
    r.m[0] = d.x;
    r.m[4] = d.y;
    r.m[8] = d.z;
    return r;
}

inline Vec3 mul(const Mat3 &a, Vec3 v) noexcept
{
    return Vec3(a.m[0] * v.x + a.m[1] * v.y + a.m[2] * v.z,
                a.m[3] * v.x + a.m[4] * v.y + a.m[5] * v.z,
                a.m[6] * v.x + a.m[7] * v.y + a.m[8] * v.z);
}

inline Mat3 mul(const Mat3 &a, const Mat3 &b) noexcept
{
    Mat3 r;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            r.m[row * 3 + col] = a.m[row * 3 + 0] * b.m[0 * 3 + col] +
                                 a.m[row * 3 + 1] * b.m[1 * 3 + col] +
                                 a.m[row * 3 + 2] * b.m[2 * 3 + col];
        }
    }
    return r;
}

inline Mat3 transpose(const Mat3 &a) noexcept
{
    Mat3 r;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            r.m[row * 3 + col] = a.m[col * 3 + row];
        }
    }
    return r;
}

inline Vec3 rotate(Quat q, Vec3 v) noexcept
{
    const Vec3 u(q.x, q.y, q.z);
    const f32 s = q.w;
    return u * (2.0f * dot(u, v)) + v * (s * s - dot(u, u)) + cross(u, v) * (2.0f * s);
}

inline Vec3 rotateInverse(Quat q, Vec3 v) noexcept
{
    return rotate(Quat(-q.x, -q.y, -q.z, q.w), v);
}

inline Mat3 fromQuat(Quat q) noexcept
{
    const Vec3 c0 = rotate(q, Vec3(1.0f, 0.0f, 0.0f));
    const Vec3 c1 = rotate(q, Vec3(0.0f, 1.0f, 0.0f));
    const Vec3 c2 = rotate(q, Vec3(0.0f, 0.0f, 1.0f));
    Mat3 r;
    r.m[0] = c0.x; r.m[1] = c1.x; r.m[2] = c2.x;
    r.m[3] = c0.y; r.m[4] = c1.y; r.m[5] = c2.y;
    r.m[6] = c0.z; r.m[7] = c1.z; r.m[8] = c2.z;
    return r;
}

inline Quat integrateQuat(Quat q, Vec3 angularVelocity, f32 dt) noexcept
{
    const Quat omega(angularVelocity.x, angularVelocity.y, angularVelocity.z, 0.0f);
    const Quat dq = quatMultiply(omega, q);
    q.x += 0.5f * dq.x * dt;
    q.y += 0.5f * dq.y * dt;
    q.z += 0.5f * dq.z * dt;
    q.w += 0.5f * dq.w * dt;
    return quatNormalize(q);
}

inline Vec3 absVec(Vec3 v) noexcept
{
    return Vec3(std::fabs(v.x), std::fabs(v.y), std::fabs(v.z));
}

inline f32 maxAbs(Vec3 v) noexcept
{
    return std::fmax(std::fabs(v.x), std::fmax(std::fabs(v.y), std::fabs(v.z)));
}

} // namespace apex::physics
