#include "math/Camera.h"

namespace apex::math {

Camera::Camera() noexcept
    : fovY_(glm::radians(50.0f))
{
    rebuild();
}

void Camera::lookFrom(const glm::vec3 &position, const glm::vec3 &target) noexcept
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
    fovY_ = glm::radians(fovYDegrees > 1.0f ? fovYDegrees : 50.0f);
    rebuild();
}

void Camera::setOrthographic(f32 halfHeight) noexcept
{
    orthographic_ = true;
    orthoHalfHeight_ = halfHeight > 0.01f ? halfHeight : 9.0f;
    rebuild();
}

void Camera::rebuild() noexcept
{
    const glm::mat4 view =
        glm::lookAt(position_, target_, glm::vec3(0.0f, 1.0f, 0.0f));

    glm::mat4 projection;
    if (orthographic_) {
        const f32 halfWidth = orthoHalfHeight_ * aspect_;
        projection = glm::ortho(-halfWidth, halfWidth, -orthoHalfHeight_, orthoHalfHeight_,
                                nearPlane_, farPlane_);
    } else {
        projection = glm::perspective(fovY_, aspect_, nearPlane_, farPlane_);
    }

    viewProjection_ = projection * view;
}

} // namespace apex::math
