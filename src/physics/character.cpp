#include "physics/character.h"

#include <cmath>

#include "physics/physics_world.h"

namespace apex::physics {

void CharacterController::move(PhysicsWorld &world, Vec3 displacement) noexcept
{
    world.moveCharacter(*this, displacement);
}

void CharacterController::step(PhysicsWorld &world, Vec3 desiredHorizontalVelocity, bool jump,
                               f32 dt) noexcept
{
    if (dt <= 0.0f) {
        return;
    }
    velocity.x = desiredHorizontalVelocity.x;
    velocity.z = desiredHorizontalVelocity.z;
    if (jump && onGround) {
        velocity.y = jumpSpeed;
        onGround = false;
    }
    velocity.y -= gravity * dt;
    move(world, velocity * dt);
    if (onGround && velocity.y < 0.0f) {
        velocity.y = 0.0f;
    }
}

} // namespace apex::physics
