// ApexDrive: 3D driving simulator written with the public API.
//
// Physics: a kinematic bicycle model. Engine force fights aerodynamic and
// rolling drag, the steering angle shrinks with speed, and the heading turns by
// speed / wheelbase * tan(steer). Off the road the car loses speed fast.
//
// W/Up to accelerate, S/Down to brake and reverse, A/D to steer, R to restart.

#include <cmath>
#include <cstdio>

#include "apex/ApexCore.h"

namespace {

constexpr apex::u32 kEntityCapacity = 192;
constexpr apex::u32 kRoadTiles = 64;
constexpr apex::f32 kRadiusX = 45.0f;
constexpr apex::f32 kRadiusZ = 30.0f;
constexpr apex::f32 kRoadWidth = 7.0f;
constexpr apex::f32 kMaxSpeed = 55.0f;   // m/s, about 198 km/h
constexpr apex::f32 kMaxReverse = 8.0f;  // m/s
constexpr apex::f32 kWheelbase = 2.6f;
constexpr apex::f32 kPi = 3.14159265358979f;

apex::f32 clampf(apex::f32 v, apex::f32 lo, apex::f32 hi) noexcept
{
    return v < lo ? lo : (v > hi ? hi : v);
}

class Drive final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override;
    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override;

private:
    void restart() noexcept;
    void updateCarVisuals(apex::Engine &engine, apex::f32 steerAngle) noexcept;
    void updateStatus(apex::Engine &engine) noexcept;

    apex::f32 x_ = kRadiusX;
    apex::f32 z_ = 0.0f;
    apex::f32 heading_ = 0.0f;
    apex::f32 speed_ = 0.0f;
    apex::f32 distance_ = 0.0f;
    apex::f32 cameraX_ = 0.0f;
    apex::f32 cameraY_ = 5.0f;
    apex::f32 cameraZ_ = 0.0f;
    bool offRoad_ = false;

    apex::u32 body_ = apex::World::kInvalidEntity;
    apex::u32 roof_ = apex::World::kInvalidEntity;
    apex::u32 wheel_[4]{};
    char status_[80]{};
};

void Drive::restart() noexcept
{
    x_ = kRadiusX;
    z_ = 0.0f;
    heading_ = 0.0f;
    speed_ = 0.0f;
    distance_ = 0.0f;
    offRoad_ = false;
    cameraX_ = x_ - std::sin(heading_) * 9.0f;
    cameraY_ = 5.0f;
    cameraZ_ = z_ - std::cos(heading_) * 9.0f;
}

void Drive::onStart(apex::Engine &engine) noexcept
{
    engine.setGridVisible(true);
    engine.setClearColor(glm::vec3(0.09f, 0.12f, 0.17f));
    engine.camera().setPerspective(55.0f);

    apex::World &world = engine.world();

    // ---- Oval track: 64 flat tiles laid on the ellipse, each rotated to its
    // ---- tangent so the road reads as one continuous surface.
    const apex::f32 tileLength = (2.0f * kPi * 0.5f * (kRadiusX + kRadiusZ) / kRoadTiles) * 1.20f;
    for (apex::u32 i = 0; i < kRoadTiles; ++i) {
        const apex::f32 t = (2.0f * kPi * static_cast<apex::f32>(i)) /
                            static_cast<apex::f32>(kRoadTiles);
        const apex::f32 px = std::cos(t) * kRadiusX;
        const apex::f32 pz = std::sin(t) * kRadiusZ;
        const apex::f32 tx = -kRadiusX * std::sin(t);
        const apex::f32 tz = kRadiusZ * std::cos(t);
        const apex::f32 yaw = std::atan2(-tz, tx);

        const apex::u32 index = world.spawn(glm::vec3(px, 0.02f, pz),
                                            glm::vec3(tileLength, 0.06f, kRoadWidth));
        if (index == apex::World::kInvalidEntity) {
            break;
        }
        world.setRotationY(index, yaw);
        // Alternate two asphalt tones: the stripes give the speed a reference.
        world.setColor(index, (i % 2u) == 0u ? glm::vec3(0.15f, 0.16f, 0.18f)
                                             : glm::vec3(0.19f, 0.20f, 0.22f));

        // Kerb markers every eighth tile, on the outer edge.
        if ((i % 8u) == 0u) {
            const apex::f32 outer = 1.0f + (kRoadWidth * 0.5f + 1.0f) /
                                               std::sqrt((px / kRadiusX) * (px / kRadiusX) +
                                                         (pz / kRadiusZ) * (pz / kRadiusZ));
            const apex::u32 kerb = world.spawn(
                glm::vec3(px * outer, 0.06f, pz * outer), glm::vec3(1.6f, 0.12f, 1.6f));
            world.setColor(kerb, glm::vec3(0.85f, 0.30f, 0.22f));
        }
    }

    // Start line.
    const apex::u32 startLine = world.spawn(glm::vec3(kRadiusX, 0.07f, 0.0f),
                                            glm::vec3(1.0f, 0.08f, kRoadWidth));
    world.setColor(startLine, glm::vec3(0.92f, 0.92f, 0.85f));

    // ---- Car: body, roof and four wheels.
    body_ = world.spawn(glm::vec3(x_, 0.75f, z_), glm::vec3(4.2f, 0.9f, 2.0f));
    world.setColor(body_, glm::vec3(0.85f, 0.16f, 0.12f));

    roof_ = world.spawn(glm::vec3(x_, 1.45f, z_), glm::vec3(2.1f, 0.6f, 1.7f));
    world.setColor(roof_, glm::vec3(0.10f, 0.12f, 0.16f));

    for (apex::u32 i = 0; i < 4; ++i) {
        wheel_[i] = world.spawn(glm::vec3(x_, 0.35f, z_), glm::vec3(0.7f, 0.7f, 1.1f));
        world.setColor(wheel_[i], glm::vec3(0.07f, 0.07f, 0.08f));
    }

    restart();
}

void Drive::updateCarVisuals(apex::Engine &engine, apex::f32 steerAngle) noexcept
{
    apex::World &world = engine.world();

    const apex::f32 fx = std::sin(heading_);
    const apex::f32 fz = std::cos(heading_);
    const apex::f32 rx = std::cos(heading_);  // right vector
    const apex::f32 rz = -std::sin(heading_);

    world.setPosition(body_, glm::vec3(x_, 0.75f, z_));
    world.setRotationY(body_, heading_);

    world.setPosition(roof_, glm::vec3(x_, 1.45f, z_));
    world.setRotationY(roof_, heading_);

    // Front wheels steer visually, rear wheels stay aligned with the body.
    const apex::f32 wheelRight[4] = {0.95f, -0.95f, 0.95f, -0.95f};
    const apex::f32 wheelForward[4] = {1.35f, 1.35f, -1.35f, -1.35f};
    for (apex::u32 i = 0; i < 4; ++i) {
        const apex::f32 px = x_ + rx * wheelRight[i] + fx * wheelForward[i];
        const apex::f32 pz = z_ + rz * wheelRight[i] + fz * wheelForward[i];
        world.setPosition(wheel_[i], glm::vec3(px, 0.35f, pz));
        world.setRotationY(wheel_[i], heading_ + (i < 2 ? steerAngle : 0.0f));
    }
}

void Drive::updateStatus(apex::Engine &engine) noexcept
{
    const apex::u32 kmh = static_cast<apex::u32>(std::fabs(speed_) * 3.6f + 0.5f);
    std::snprintf(status_, sizeof(status_), "Vitesse: %u km/h | Distance: %u m | %s",
                  static_cast<unsigned>(kmh),
                  static_cast<unsigned>(distance_),
                  offRoad_ ? "HORS PISTE" : "PISTE");
    engine.setStatus(status_);
}

void Drive::onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept
{
    if (engine.isKeyDown(apex::Key::R)) {
        restart();
    }

    // ---- Driver input.
    apex::f32 steerInput = 0.0f;
    if (engine.isKeyDown(apex::Key::A) || engine.isKeyDown(apex::Key::Left)) {
        steerInput -= 1.0f;
    }
    if (engine.isKeyDown(apex::Key::D) || engine.isKeyDown(apex::Key::Right)) {
        steerInput += 1.0f;
    }
    const bool throttle = engine.isKeyDown(apex::Key::W) || engine.isKeyDown(apex::Key::Up);
    const bool brake = engine.isKeyDown(apex::Key::S) || engine.isKeyDown(apex::Key::Down);

    // ---- Longitudinal forces: engine, brakes, drag.
    apex::f32 acceleration = 0.0f;
    if (throttle) {
        // Torque falls off near the top speed, like a real gearbox.
        acceleration += 16.0f * (1.0f - 0.55f * (speed_ / kMaxSpeed));
    }
    if (brake) {
        acceleration -= (speed_ > 0.5f) ? 24.0f : 9.0f;
    }
    acceleration -= 0.32f * speed_ + 0.012f * speed_ * std::fabs(speed_);
    speed_ += acceleration * dt;
    speed_ = clampf(speed_, -kMaxReverse, kMaxSpeed);

    // ---- Grip: the road is the ellipse band around the centre line.
    const apex::f32 q = std::sqrt((x_ * x_) / (kRadiusX * kRadiusX) +
                                  (z_ * z_) / (kRadiusZ * kRadiusZ));
    const apex::f32 radialOffset = (q - 1.0f) * kRadiusZ;
    offRoad_ = std::fabs(radialOffset) > kRoadWidth * 0.5f;
    if (offRoad_) {
        // Grass: rolling resistance climbs, the car sinks toward standstill.
        speed_ *= 1.0f - clampf(1.8f * dt, 0.0f, 1.0f);
    }

    // ---- Steering: less lock at speed, then the bicycle model turns the body.
    const apex::f32 steerAngle = steerInput * 0.55f / (1.0f + std::fabs(speed_) * 0.06f);
    if (std::fabs(speed_) > 0.2f) {
        heading_ += (speed_ / kWheelbase) * std::tan(steerAngle) * dt;
        if (heading_ > kPi) {
            heading_ -= 2.0f * kPi;
        } else if (heading_ < -kPi) {
            heading_ += 2.0f * kPi;
        }
    }

    // ---- Integrate the position along the heading.
    const apex::f32 fx = std::sin(heading_);
    const apex::f32 fz = std::cos(heading_);
    x_ += fx * speed_ * dt;
    z_ += fz * speed_ * dt;
    distance_ += std::fabs(speed_) * dt;

    // ---- Keep the car inside the world: the ground quad ends at 60 units.
    x_ = clampf(x_, -58.0f, 58.0f);
    z_ = clampf(z_, -58.0f, 58.0f);

    updateCarVisuals(engine, steerAngle);

    // ---- Third-person camera: smoothed chase, always looking ahead of the car.
    const apex::f32 follow = 1.0f - std::exp(-9.0f * dt);
    cameraX_ += ((x_ - fx * 9.0f) - cameraX_) * follow;
    cameraZ_ += ((z_ - fz * 9.0f) - cameraZ_) * follow;
    cameraY_ += (4.8f - cameraY_) * follow;

    engine.camera().lookFrom(glm::vec3(cameraX_, cameraY_, cameraZ_),
                             glm::vec3(x_ + fx * 4.0f, 1.2f, z_ + fz * 4.0f));

    updateStatus(engine);
}

} // namespace

int main()
{
    apex::Config config;
    config.title = "ApexCore | Drive";
    config.width = 1280;
    config.height = 720;
    config.entityCapacity = kEntityCapacity;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }

    Drive game;
    const bool ran = engine.run(game);
    engine.shutdown();
    return ran ? 0 : 1;
}
