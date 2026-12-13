#include "core/math.h"

namespace apex {

Mat4 Mat4::identity() noexcept
{
    Mat4 r;
    r.m[0] = 1.0f;
    r.m[5] = 1.0f;
    r.m[10] = 1.0f;
    r.m[15] = 1.0f;
    return r;
}

Mat4 Mat4::translation(Vec3 t) noexcept
{
    Mat4 r = identity();
    r.m[12] = t.x;
    r.m[13] = t.y;
    r.m[14] = t.z;
    return r;
}

Mat4 Mat4::scaling(Vec3 s) noexcept
{
    Mat4 r;
    r.m[0] = s.x;
    r.m[5] = s.y;
    r.m[10] = s.z;
    r.m[15] = 1.0f;
    return r;
}

Mat4 Mat4::rotationX(f32 radians) noexcept
{
    const f32 c = std::cos(radians);
    const f32 s = std::sin(radians);
    Mat4 r = identity();
    r.m[5] = c;
    r.m[6] = s;
    r.m[9] = -s;
    r.m[10] = c;
    return r;
}

Mat4 Mat4::rotationZ(f32 radians) noexcept
{
    const f32 c = std::cos(radians);
    const f32 s = std::sin(radians);
    Mat4 r = identity();
    r.m[0] = c;
    r.m[1] = s;
    r.m[4] = -s;
    r.m[5] = c;
    return r;
}

Mat4 Mat4::rotationY(f32 radians) noexcept
{
    const f32 c = std::cos(radians);
    const f32 s = std::sin(radians);
    Mat4 r = identity();
    r.m[0] = c;
    r.m[2] = -s;
    r.m[8] = s;
    r.m[10] = c;
    return r;
}

Mat4 operator*(const Mat4 &a, const Mat4 &b) noexcept
{
    Mat4 r;
    for (u32 col = 0; col < 4; ++col) {
        for (u32 row = 0; row < 4; ++row) {
            f32 sum = 0.0f;
            for (u32 k = 0; k < 4; ++k) {
                sum += a.m[k * 4 + row] * b.m[col * 4 + k];
            }
            r.m[col * 4 + row] = sum;
        }
    }
    return r;
}

Vec4 transform(const Mat4 &m, Vec4 v) noexcept
{
    return Vec4(m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z + m.m[12] * v.w,
                m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z + m.m[13] * v.w,
                m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z + m.m[14] * v.w,
                m.m[3] * v.x + m.m[7] * v.y + m.m[11] * v.z + m.m[15] * v.w);
}

Vec3 transformPoint(const Mat4 &m, Vec3 p) noexcept
{
    const Vec4 r = transform(m, Vec4(p.x, p.y, p.z, 1.0f));
    const f32 w = r.w != 0.0f ? r.w : 1.0f;
    return Vec3(r.x / w, r.y / w, r.z / w);
}

Vec3 transformVector(const Mat4 &m, Vec3 v) noexcept
{
    return Vec3(m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z,
                m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z,
                m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z);
}

Mat4 perspective(f32 fovYRadians, f32 aspect, f32 nearPlane, f32 farPlane) noexcept
{
    const f32 f = 1.0f / std::tan(fovYRadians * 0.5f);
    Mat4 r;
    r.m[0] = f / aspect;
    r.m[5] = f;
    r.m[10] = (farPlane + nearPlane) / (nearPlane - farPlane);
    r.m[11] = -1.0f;
    r.m[14] = (2.0f * farPlane * nearPlane) / (nearPlane - farPlane);
    return r;
}

Mat4 orthographic(f32 halfHeight, f32 aspect, f32 nearPlane, f32 farPlane) noexcept
{
    const f32 halfWidth = halfHeight * aspect;
    Mat4 r = Mat4::identity();
    r.m[0] = 1.0f / halfWidth;
    r.m[5] = 1.0f / halfHeight;
    r.m[10] = -2.0f / (farPlane - nearPlane);
    r.m[14] = -(farPlane + nearPlane) / (farPlane - nearPlane);
    return r;
}

Mat4 lookAt(Vec3 eye, Vec3 target, Vec3 up) noexcept
{
    const Vec3 f = normalize(target - eye);
    Vec3 s = normalize(cross(f, up));
    if (length(s) < 1e-6f) {
        s = Vec3(1.0f, 0.0f, 0.0f);
    }
    const Vec3 u = cross(s, f);

    Mat4 r = Mat4::identity();
    r.m[0] = s.x;
    r.m[4] = s.y;
    r.m[8] = s.z;
    r.m[1] = u.x;
    r.m[5] = u.y;
    r.m[9] = u.z;
    r.m[2] = -f.x;
    r.m[6] = -f.y;
    r.m[10] = -f.z;
    r.m[12] = -dot(s, eye);
    r.m[13] = -dot(u, eye);
    r.m[14] = dot(f, eye);
    return r;
}

} // namespace apex
