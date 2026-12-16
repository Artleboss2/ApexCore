#pragma once

#include "core/math.h"

namespace apex {

// Camera state consumed by the shadow pass: position, orthonormal basis, field
// of view and clip planes. Plain data, cheap to copy per frame.
struct ViewInfo {
    Vec3 position{0.0f, 12.0f, 20.0f};
    Vec3 forward{0.0f, -0.5f, -1.0f};
    Vec3 right{1.0f, 0.0f, 0.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    f32 fovY = 0.8726646f;
    f32 aspect = 16.0f / 9.0f;
    f32 orthoHalfHeight = 9.0f;
    f32 nearPlane = 0.1f;
    f32 farPlane = 1200.0f;
    bool orthographic = false;
};

// One camera, perspective or orthographic. The view-projection matrix is cached
// and only rebuilt when a parameter changes.
class Camera {
public:
    Camera() noexcept;

    void lookFrom(Vec3 position, Vec3 target) noexcept;
    void setAspect(f32 aspect) noexcept;
    void setPerspective(f32 fovYDegrees = 50.0f) noexcept;
    void setOrthographic(f32 halfHeight) noexcept;
    // Near and far clip distances. The rasterizer reads them for its depth
    // range, so no fixed far distance lives in the backend.
    void setClipPlanes(f32 nearPlane, f32 farPlane) noexcept;

    [[nodiscard]] const Mat4 &viewProjection() const noexcept { return viewProjection_; }
    [[nodiscard]] Vec3 position() const noexcept { return position_; }
    [[nodiscard]] Vec3 forward() const noexcept { return normalize(target_ - position_); }
    [[nodiscard]] bool isOrthographic() const noexcept { return orthographic_; }
    [[nodiscard]] f32 nearPlane() const noexcept { return nearPlane_; }
    [[nodiscard]] f32 farPlane() const noexcept { return farPlane_; }

    // Basis and parameters for the shadow cascade builder. The basis matches
    // lookAt(): right = cross(forward, worldUp), up = cross(right, forward).
    [[nodiscard]] ViewInfo viewInfo() const noexcept
    {
        ViewInfo info;
        info.position = position_;
        Vec3 f = normalize(target_ - position_);
        if (dot(f, f) < 1e-12f) {
            f = Vec3(0.0f, 0.0f, -1.0f);
        }
        Vec3 r = normalize(cross(f, Vec3(0.0f, 1.0f, 0.0f)));
        if (dot(r, r) < 1e-12f) {
            r = Vec3(1.0f, 0.0f, 0.0f);
        }
        info.forward = f;
        info.right = r;
        info.up = cross(r, f);
        info.fovY = fovY_;
        info.aspect = aspect_;
        info.orthoHalfHeight = orthoHalfHeight_;
        info.nearPlane = nearPlane_;
        info.farPlane = farPlane_;
        info.orthographic = orthographic_;
        return info;
    }

private:
    void rebuild() noexcept;

    Vec3 position_{0.0f, 12.0f, 20.0f};
    Vec3 target_{0.0f, 2.0f, 0.0f};
    Mat4 viewProjection_ = Mat4::identity();
    f32 fovY_ = 0.8726646f; // 50 degrees
    f32 orthoHalfHeight_ = 9.0f;
    f32 nearPlane_ = 0.1f;
    f32 farPlane_ = 1200.0f;
    f32 aspect_ = 16.0f / 9.0f;
    bool orthographic_ = false;
};

} // namespace apex
