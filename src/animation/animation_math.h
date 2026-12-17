#pragma once

// Small deterministic helpers shared by the animation module: quaternion
// interpolation, TRS matrices, matrix inverse and quaternion extraction.

#include <cmath>

#include "core/math.h"
#include "core/types.h"

namespace apex::animation {

inline f32 smoothstep(f32 t) noexcept
{
    t = clampf(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline Quat slerpQuat(Quat a, Quat b, f32 t) noexcept
{
    a = quatNormalize(a);
    b = quatNormalize(b);
    f32 cosTheta = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (cosTheta < 0.0f) {
        b = Quat(-b.x, -b.y, -b.z, -b.w);
        cosTheta = -cosTheta;
    }
    if (cosTheta > 0.9995f) {
        return quatNormalize(Quat(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                                   a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t));
    }
    cosTheta = clampf(cosTheta, -1.0f, 1.0f);
    const f32 theta = std::acos(cosTheta);
    const f32 sinTheta = std::sin(theta);
    if (std::fabs(sinTheta) < 1e-6f) {
        return a;
    }
    const f32 wa = std::sin((1.0f - t) * theta) / sinTheta;
    const f32 wb = std::sin(t * theta) / sinTheta;
    return quatNormalize(Quat(a.x * wa + b.x * wb, a.y * wa + b.y * wb,
                              a.z * wa + b.z * wb, a.w * wa + b.w * wb));
}

inline Mat4 mat4FromTRS(Vec3 translation, Quat rotation, Vec3 scale) noexcept
{
    return Mat4::translation(translation) * quatToMat4(rotation) * Mat4::scaling(scale);
}

inline Mat4 mat4Inverse(const Mat4 &m) noexcept
{
    f32 a[4][8]{};
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            a[row][col] = m.m[col * 4 + row];
        }
        a[row][4 + row] = 1.0f;
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        f32 best = std::fabs(a[col][col]);
        for (int row = col + 1; row < 4; ++row) {
            const f32 value = std::fabs(a[row][col]);
            if (value > best) {
                best = value;
                pivot = row;
            }
        }
        if (best < 1e-12f) {
            return Mat4::identity();
        }
        if (pivot != col) {
            for (int k = 0; k < 8; ++k) {
                const f32 tmp = a[col][k];
                a[col][k] = a[pivot][k];
                a[pivot][k] = tmp;
            }
        }
        const f32 invPivot = 1.0f / a[col][col];
        for (int k = 0; k < 8; ++k) {
            a[col][k] *= invPivot;
        }
        for (int row = 0; row < 4; ++row) {
            if (row == col) {
                continue;
            }
            const f32 factor = a[row][col];
            if (factor == 0.0f) {
                continue;
            }
            for (int k = 0; k < 8; ++k) {
                a[row][k] -= factor * a[col][k];
            }
        }
    }
    Mat4 out = Mat4::identity();
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            out.m[col * 4 + row] = a[row][4 + col];
        }
    }
    return out;
}

inline Quat quatFromMat4(const Mat4 &m) noexcept
{
    Vec3 c0(m.m[0], m.m[1], m.m[2]);
    Vec3 c1(m.m[4], m.m[5], m.m[6]);
    Vec3 c2(m.m[8], m.m[9], m.m[10]);
    const f32 l0 = length(c0);
    const f32 l1 = length(c1);
    const f32 l2 = length(c2);
    if (l0 > 1e-8f) c0 = c0 / l0;
    if (l1 > 1e-8f) c1 = c1 / l1;
    if (l2 > 1e-8f) c2 = c2 / l2;
    const f32 r00 = c0.x, r01 = c1.x, r02 = c2.x;
    const f32 r10 = c0.y, r11 = c1.y, r12 = c2.y;
    const f32 r20 = c0.z, r21 = c1.z, r22 = c2.z;
    const f32 trace = r00 + r11 + r22;
    Quat q;
    if (trace > 0.0f) {
        const f32 s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (r21 - r12) / s;
        q.y = (r02 - r20) / s;
        q.z = (r10 - r01) / s;
    } else if (r00 > r11 && r00 > r22) {
        const f32 s = std::sqrt(1.0f + r00 - r11 - r22) * 2.0f;
        q.w = (r21 - r12) / s;
        q.x = 0.25f * s;
        q.y = (r01 + r10) / s;
        q.z = (r02 + r20) / s;
    } else if (r11 > r22) {
        const f32 s = std::sqrt(1.0f + r11 - r00 - r22) * 2.0f;
        q.w = (r02 - r20) / s;
        q.x = (r01 + r10) / s;
        q.y = 0.25f * s;
        q.z = (r12 + r21) / s;
    } else {
        const f32 s = std::sqrt(1.0f + r22 - r00 - r11) * 2.0f;
        q.w = (r10 - r01) / s;
        q.x = (r02 + r20) / s;
        q.y = (r12 + r21) / s;
        q.z = 0.25f * s;
    }
    return quatNormalize(q);
}

} // namespace apex::animation
