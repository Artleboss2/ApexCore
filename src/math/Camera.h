#pragma once

// Only the GLM headers the camera really needs: mat4, vec3, perspective,
// ortho, lookAt. GLM stays a compile-time dependency, nothing is paged in at
// run time.
#include <glm/gtc/matrix_transform.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include "core/Types.h"

namespace apex::math {

// One camera. No scene graph, no node hierarchy: a position, a target and a
// cached view-projection matrix that is only rebuilt when it changes.
//
// Two projections: perspective for 3D scenes, orthographic for 2D side views
// (setOrthographic gives the half height of the visible band).
class Camera {
public:
    Camera() noexcept;

    void lookFrom(const glm::vec3 &position, const glm::vec3 &target) noexcept;
    void setAspect(f32 aspect) noexcept;
    void setPerspective(f32 fovYDegrees = 50.0f) noexcept;
    void setOrthographic(f32 halfHeight) noexcept;

    [[nodiscard]] const glm::mat4 &viewProjection() const noexcept { return viewProjection_; }
    [[nodiscard]] const glm::vec3 &position() const noexcept { return position_; }
    [[nodiscard]] bool isOrthographic() const noexcept { return orthographic_; }

private:
    void rebuild() noexcept;

    glm::vec3 position_{0.0f, 14.0f, 26.0f};
    glm::vec3 target_{0.0f, 2.0f, 0.0f};
    glm::mat4 viewProjection_{1.0f};
    f32 fovY_ = 0.0f;
    f32 orthoHalfHeight_ = 9.0f;
    f32 nearPlane_ = 0.1f;
    f32 farPlane_ = 250.0f;
    f32 aspect_ = 16.0f / 9.0f;
    bool orthographic_ = false;
};

} // namespace apex::math
