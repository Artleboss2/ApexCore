#pragma once

// Only the GLM headers the camera really needs: mat4, vec3, perspective,
// lookAt. GLM stays a compile-time dependency, nothing is paged in at run time.
#include <glm/gtc/matrix_transform.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include "core/Types.h"

namespace apex::math {

// One fixed camera. No scene graph, no node hierarchy: a position, a target and
// a cached view-projection matrix that is only rebuilt when it changes.
class Camera {
public:
    Camera() noexcept;

    void lookFrom(const glm::vec3 &position, const glm::vec3 &target) noexcept;
    void setAspect(f32 aspect) noexcept;

    [[nodiscard]] const glm::mat4 &viewProjection() const noexcept { return viewProjection_; }
    [[nodiscard]] const glm::vec3 &position() const noexcept { return position_; }

private:
    void rebuild() noexcept;

    glm::vec3 position_{0.0f, 14.0f, 26.0f};
    glm::vec3 target_{0.0f, 2.0f, 0.0f};
    glm::mat4 viewProjection_{1.0f};
    f32 fovY_ = 0.0f;
    f32 nearPlane_ = 0.1f;
    f32 farPlane_ = 250.0f;
    f32 aspect_ = 16.0f / 9.0f;
};

} // namespace apex::math
