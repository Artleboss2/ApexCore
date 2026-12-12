#pragma once

#include "core/math.h"

namespace apex {

// One camera, perspective or orthographic. The view-projection matrix is cached
// and only rebuilt when a parameter changes.
class Camera {
public:
    Camera() noexcept;

    void lookFrom(Vec3 position, Vec3 target) noexcept;
    void setAspect(f32 aspect) noexcept;
    void setPerspective(f32 fovYDegrees = 50.0f) noexcept;
    void setOrthographic(f32 halfHeight) noexcept;

    [[nodiscard]] const Mat4 &viewProjection() const noexcept { return viewProjection_; }
    [[nodiscard]] Vec3 position() const noexcept { return position_; }
    [[nodiscard]] Vec3 forward() const noexcept { return normalize(target_ - position_); }
    [[nodiscard]] bool isOrthographic() const noexcept { return orthographic_; }
    [[nodiscard]] f32 nearPlane() const noexcept { return nearPlane_; }

private:
    void rebuild() noexcept;

    Vec3 position_{0.0f, 12.0f, 20.0f};
    Vec3 target_{0.0f, 2.0f, 0.0f};
    Mat4 viewProjection_ = Mat4::identity();
    f32 fovY_ = 0.8726646f; // 50 degrees
    f32 orthoHalfHeight_ = 9.0f;
    f32 nearPlane_ = 0.1f;
    f32 farPlane_ = 250.0f;
    f32 aspect_ = 16.0f / 9.0f;
    bool orthographic_ = false;
};

} // namespace apex
