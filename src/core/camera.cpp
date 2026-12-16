#include "core/camera.h"

#include <cmath>

namespace apex {

Camera::Camera() noexcept
{
    rebuild();
}

void Camera::lookFrom(Vec3 position, Vec3 target) noexcept
{
    position_ = position;
    target_ = target;
    rebuild();
}

void Camera::setAspect(f32 aspect) noexcept
{
    if (aspect <= 0.0f || aspect == aspect_) {
        return;
    }
    aspect_ = aspect;
    rebuild();
}

void Camera::setPerspective(f32 fovYDegrees) noexcept
{
    orthographic_ = false;
    fovY_ = (fovYDegrees > 1.0f ? fovYDegrees : 50.0f) * (kPi / 180.0f);
    rebuild();
}

void Camera::setOrthographic(f32 halfHeight) noexcept
{
    orthographic_ = true;
    orthoHalfHeight_ = halfHeight > 0.01f ? halfHeight : 9.0f;
    rebuild();
}

void Camera::setClipPlanes(f32 nearPlane, f32 farPlane) noexcept
{
    if (nearPlane <= 0.0f || farPlane <= nearPlane) {
        return;
    }
    if (nearPlane == nearPlane_ && farPlane == farPlane_) {
        return;
    }
    nearPlane_ = nearPlane;
    farPlane_ = farPlane;
    rebuild();
}

void Camera::rebuild() noexcept
{
    const Mat4 view = lookAt(position_, target_, Vec3(0.0f, 1.0f, 0.0f));
    const Mat4 projection = orthographic_
                                ? orthographic(orthoHalfHeight_, aspect_, nearPlane_, farPlane_)
                                : perspective(fovY_, aspect_, nearPlane_, farPlane_);
    viewProjection_ = projection * view;
}

} // namespace apex
