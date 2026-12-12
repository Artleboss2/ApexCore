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

void Camera::rebuild() noexcept
{
    const glm::mat4 projection =
        glm::perspective(fovY_, aspect_, nearPlane_, farPlane_);
    const glm::mat4 view =
        glm::lookAt(position_, target_, glm::vec3(0.0f, 1.0f, 0.0f));
    viewProjection_ = projection * view;
}

} // namespace apex::math
