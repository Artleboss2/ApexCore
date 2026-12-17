#pragma once

// Renderbud maths: vectors and a 4x4 matrix, written here instead of pulling a
// third-party maths library. Header-only and constexpr-friendly so the compiler
// can fold the small operations the game code writes every step.
//
// Matrices are column-major: m[col * 4 + row], the layout used by both the CPU
// rasterizer and the native GPU backends, so no translation is needed when a
// command buffer moves from one mode to the other.

#include <cmath>

#include "core/types.h"

namespace apex {

inline constexpr f32 kPi = 3.14159265358979323846f;

struct Vec2 {
    f32 x = 0.0f;
    f32 y = 0.0f;

    constexpr Vec2() = default;
    constexpr Vec2(f32 ax, f32 ay) : x(ax), y(ay) {}
};

struct Vec3 {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;

    constexpr Vec3() = default;
    constexpr Vec3(f32 ax, f32 ay, f32 az) : x(ax), y(ay), z(az) {}
    explicit constexpr Vec3(f32 s) : x(s), y(s), z(s) {}
};

constexpr Vec3 operator+(Vec3 a, Vec3 b) noexcept { return Vec3(a.x + b.x, a.y + b.y, a.z + b.z); }
constexpr Vec3 operator-(Vec3 a, Vec3 b) noexcept { return Vec3(a.x - b.x, a.y - b.y, a.z - b.z); }
constexpr Vec3 operator-(Vec3 a) noexcept { return Vec3(-a.x, -a.y, -a.z); }
constexpr Vec3 operator*(Vec3 a, f32 s) noexcept { return Vec3(a.x * s, a.y * s, a.z * s); }
constexpr Vec3 operator*(f32 s, Vec3 a) noexcept { return a * s; }
constexpr Vec3 operator*(Vec3 a, Vec3 b) noexcept { return Vec3(a.x * b.x, a.y * b.y, a.z * b.z); }
constexpr Vec3 operator/(Vec3 a, f32 s) noexcept { return Vec3(a.x / s, a.y / s, a.z / s); }
constexpr Vec3 &operator+=(Vec3 &a, Vec3 b) noexcept { a = a + b; return a; }

constexpr f32 dot(Vec3 a, Vec3 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }

constexpr Vec3 cross(Vec3 a, Vec3 b) noexcept
{
    return Vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

inline f32 length(Vec3 a) noexcept { return std::sqrt(dot(a, a)); }

inline Vec3 normalize(Vec3 a) noexcept
{
    const f32 len = length(a);
    return len > 1e-6f ? a / len : Vec3(0.0f, 0.0f, 0.0f);
}

inline Vec3 lerp(Vec3 a, Vec3 b, f32 t) noexcept { return a + (b - a) * t; }
inline f32 lerp(f32 a, f32 b, f32 t) noexcept { return a + (b - a) * t; }
inline f32 clampf(f32 v, f32 lo, f32 hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

struct Vec4 {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
    f32 w = 0.0f;

    constexpr Vec4() = default;
    constexpr Vec4(f32 ax, f32 ay, f32 az, f32 aw) : x(ax), y(ay), z(az), w(aw) {}
};

struct Quat {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
    f32 w = 1.0f;

    constexpr Quat() = default;
    constexpr Quat(f32 ax, f32 ay, f32 az, f32 aw) : x(ax), y(ay), z(az), w(aw) {}
};

struct Mat4 {
    f32 m[16]{};

    [[nodiscard]] static Mat4 identity() noexcept;
    [[nodiscard]] static Mat4 translation(Vec3 t) noexcept;
    [[nodiscard]] static Mat4 scaling(Vec3 s) noexcept;
    [[nodiscard]] static Mat4 rotationX(f32 radians) noexcept;
    [[nodiscard]] static Mat4 rotationY(f32 radians) noexcept;
    [[nodiscard]] static Mat4 rotationZ(f32 radians) noexcept;
};

[[nodiscard]] Quat quatIdentity() noexcept;
[[nodiscard]] Quat quatFromAxisAngle(Vec3 axis, f32 radians) noexcept;
[[nodiscard]] Quat quatMultiply(Quat a, Quat b) noexcept;
[[nodiscard]] Quat quatNormalize(Quat q) noexcept;
// Matches the engine's local rotation order: rotationY * rotationX * rotationZ.
[[nodiscard]] Quat quatFromEulerYXZ(Vec3 euler) noexcept;
[[nodiscard]] Vec3 eulerYXZFromQuat(Quat q) noexcept;
[[nodiscard]] Mat4 quatToMat4(Quat q) noexcept;

[[nodiscard]] Mat4 operator*(const Mat4 &a, const Mat4 &b) noexcept;
[[nodiscard]] Vec4 transform(const Mat4 &m, Vec4 v) noexcept;
[[nodiscard]] Vec3 transformPoint(const Mat4 &m, Vec3 p) noexcept;
// Direction transform: upper-left 3x3 only, no translation.
[[nodiscard]] Vec3 transformVector(const Mat4 &m, Vec3 v) noexcept;

[[nodiscard]] Mat4 perspective(f32 fovYRadians, f32 aspect, f32 nearPlane, f32 farPlane) noexcept;
[[nodiscard]] Mat4 orthographic(f32 halfHeight, f32 aspect, f32 nearPlane, f32 farPlane) noexcept;
[[nodiscard]] Mat4 lookAt(Vec3 eye, Vec3 target, Vec3 up) noexcept;

// Integer hash, used by the games for deterministic layouts.
[[nodiscard]] inline f32 hash01(u32 index, u32 salt) noexcept
{
    u32 x = index * 747796405u + salt * 2891336453u;
    x ^= x >> 16;
    x *= 2246822519u;
    x ^= x >> 13;
    x *= 3266489917u;
    x ^= x >> 16;
    return static_cast<f32>(x & 0x00FFFFFFu) / static_cast<f32>(0x01000000u);
}

} // namespace apex
