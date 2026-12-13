// ApexDrive: 3D driving simulator written with the public API.
//
// Physics: kinematic bicycle model. Engine force fights a quadratic drag, the
// steering lock shrinks with speed, and the heading turns by
// speed / wheelbase * tan(steer). Off the asphalt the car loses speed fast.
//
// The car is an assembly of textured boxes and cylinders: chassis, cabin, hood,
// trunk, four wheels, headlights and tail lights.
//
// W/Up to accelerate, S/Down to brake and reverse, A/D to steer, R to restart.

#include <cmath>
#include <cstdio>

#include "apex/ApexCore.h"

namespace {

constexpr apex::u32 kEntityCapacity = 256;
constexpr apex::u32 kRoadTiles = 72;
constexpr apex::f32 kRadiusX = 46.0f;
constexpr apex::f32 kRadiusZ = 31.0f;
constexpr apex::f32 kRoadWidth = 8.0f;
constexpr apex::f32 kMaxSpeed = 55.0f;
constexpr apex::f32 kMaxReverse = 8.0f;
constexpr apex::f32 kWheelbase = 2.7f;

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
    apex::f32 wheelSpin_ = 0.0f;
    apex::f32 cameraX_ = 0.0f;
    apex::f32 cameraY_ = 5.0f;
    apex::f32 cameraZ_ = 0.0f;
    bool offRoad_ = false;

    apex::u32 chassis_ = apex::World::kInvalidEntity;
    apex::u32 cabin_ = apex::World::kInvalidEntity;
    apex::u32 hood_ = apex::World::kInvalidEntity;
    apex::    u32 trunk_ = apex::World::kInvalidEntity;
    apex::u32 roof_ = apex::World::kInvalidEntity;
    apex::u32 windshield_ = apex::World::kInvalidEntity;
    apex::u32 rearWindow_ = apex::World::kInvalidEntity;
    apex::u32 headlight_[2]{};
    apex::u32 taillight_[2]{};
    apex::u32 wheel_[4]{};
    apex::u32 rim_[4]{};
    char status_[80]{};
};

void Drive::restart() noexcept
{
    x_ = kRadiusX;
    z_ = 0.0f;
    heading_ = 0.0f;
    speed_ = 0.0f;
    distance_ = 0.0f;
    wheelSpin_ = 0.0f;
    offRoad_ = false;
    cameraX_ = x_ - std::sin(heading_) * 9.0f;
    cameraY_ = 3.8f;
    cameraZ_ = z_ - std::cos(heading_) * 9.0f;
}

void Drive::onStart(apex::Engine &engine) noexcept
{
    engine.setClearColor(apex::Vec3(0.50f, 0.66f, 0.85f));
    engine.camera().setPerspective(55.0f);

    apex::World &world = engine.world();

    auto part = [&](apex::Mesh mesh, apex::Vec3 position, apex::Vec3 size,
                    apex::Vec3 color, apex::Texture texture) -> apex::u32 {
        const apex::u32 index = world.spawn(mesh, position, size);
        world.setColor(index, color);
        world.setTexture(index, texture);
        return index;
    };

    // Grass ground.
    const apex::u32 ground = part(apex::Mesh::Quad, apex::Vec3(0.0f, 0.0f, 0.0f),
                                  apex::Vec3(400.0f, 1.0f, 400.0f),
                                  apex::Vec3(0.80f, 0.88f, 0.78f), apex::Texture::Grass);

    // Oval asphalt track, each tile rotated to its tangent.
    const apex::f32 tileLength = (2.0f * apex::kPi * 0.5f * (kRadiusX + kRadiusZ) /
                                  static_cast<apex::f32>(kRoadTiles)) * 1.20f;
    for (apex::u32 i = 0; i < kRoadTiles; ++i) {
        const apex::f32 t = (2.0f * apex::kPi * static_cast<apex::f32>(i)) /
                            static_cast<apex::f32>(kRoadTiles);
        const apex::f32 px = std::cos(t) * kRadiusX;
        const apex::f32 pz = std::sin(t) * kRadiusZ;
        const apex::f32 tx = -kRadiusX * std::sin(t);
        const apex::f32 tz = kRadiusZ * std::cos(t);
        const apex::f32 yaw = std::atan2(-tz, tx);

        const apex::u32 tile = part(apex::Mesh::Box, apex::Vec3(px, 0.02f, pz),
                                    apex::Vec3(tileLength, 0.08f, kRoadWidth),
                                    apex::Vec3(0.95f, 0.95f, 0.95f), apex::Texture::Asphalt);
        world.setRotationY(tile, yaw);

        // Kerbs: red and white blocks on both edges, every fourth tile. They sit
        // on the ellipse normal, so they follow the curve instead of scaling.
        if ((i % 4u) == 0u) {
            const apex::f32 nx = px / (kRadiusX * kRadiusX);
            const apex::f32 nz = pz / (kRadiusZ * kRadiusZ);
            const apex::f32 invNormal = 1.0f / std::sqrt(nx * nx + nz * nz);
            const apex::f32 offset = kRoadWidth * 0.5f + 0.45f;
            for (int edge = 0; edge < 2; ++edge) {
                const apex::f32 sign = edge == 0 ? 1.0f : -1.0f;
                const apex::f32 kx = px + nx * invNormal * offset * sign;
                const apex::f32 kz = pz + nz * invNormal * offset * sign;
                const apex::u32 kerb = part(
                    apex::Mesh::Box, apex::Vec3(kx, 0.10f, kz),
                    apex::Vec3(tileLength * 1.1f, 0.18f, 0.45f),
                    edge == 0 ? apex::Vec3(0.90f, 0.25f, 0.22f) : apex::Vec3(0.95f, 0.95f, 0.95f),
                    apex::Texture::White);
                world.setRotationY(kerb, yaw);
            }
        }
    }
    (void)ground;

    // Start line.
    part(apex::Mesh::Box, apex::Vec3(kRadiusX, 0.09f, 0.0f),
         apex::Vec3(1.1f, 0.10f, kRoadWidth), apex::Vec3(0.96f, 0.96f, 0.90f),
         apex::Texture::White);

    // Car.
    // Proportions of a small hatchback: 4.2 m long, 1.8 m wide, 1.45 m high,
    // wheels at the four corners, headlights and tail lights on the bumpers.
    chassis_ = part(apex::Mesh::Box, apex::Vec3(x_, 0.66f, z_), apex::Vec3(4.2f, 0.58f, 1.80f),
                    apex::Vec3(0.78f, 0.10f, 0.08f), apex::Texture::Metal);
    cabin_ = part(apex::Mesh::Box, apex::Vec3(x_, 1.16f, z_ - 0.10f), apex::Vec3(1.95f, 0.56f, 1.66f),
                  apex::Vec3(0.14f, 0.16f, 0.20f), apex::Texture::White);
    hood_ = part(apex::Mesh::Box, apex::Vec3(x_, 0.84f, z_ + 1.45f), apex::Vec3(1.25f, 0.20f, 1.78f),
                 apex::Vec3(0.78f, 0.10f, 0.08f), apex::Texture::Metal);
    trunk_ = part(apex::Mesh::Box, apex::Vec3(x_, 0.88f, z_ - 1.62f), apex::Vec3(0.95f, 0.24f, 1.78f),
                  apex::Vec3(0.78f, 0.10f, 0.08f), apex::Texture::Metal);

    // Glass and roof break the box silhouette: a raked windshield, a sloped
    // rear window and a thin painted roof read as a car, not as a crate.
    roof_ = part(apex::Mesh::Box, apex::Vec3(x_, 1.47f, z_ - 0.16f),
                 apex::Vec3(1.62f, 0.10f, 1.28f), apex::Vec3(0.78f, 0.10f, 0.08f),
                 apex::Texture::Metal);
    windshield_ = part(apex::Mesh::Box, apex::Vec3(x_, 1.24f, z_ + 0.62f),
                       apex::Vec3(1.58f, 0.62f, 0.06f), apex::Vec3(0.10f, 0.13f, 0.16f),
                       apex::Texture::Metal);
    rearWindow_ = part(apex::Mesh::Box, apex::Vec3(x_, 1.26f, z_ - 0.92f),
                       apex::Vec3(1.52f, 0.56f, 0.06f), apex::Vec3(0.10f, 0.13f, 0.16f),
                       apex::Texture::Metal);

    for (int i = 0; i < 2; ++i) {
        const apex::f32 side = i == 0 ? -0.58f : 0.58f;
        headlight_[i] = part(apex::Mesh::Box, apex::Vec3(x_ + side, 0.74f, z_ + 2.08f),
                             apex::Vec3(0.46f, 0.20f, 0.09f), apex::Vec3(1.0f, 0.97f, 0.82f),
                             apex::Texture::White);
        taillight_[i] = part(apex::Mesh::Box, apex::Vec3(x_ + side, 0.78f, z_ - 2.08f),
                             apex::Vec3(0.44f, 0.18f, 0.09f), apex::Vec3(0.85f, 0.12f, 0.10f),
                             apex::Texture::White);
    }

    // Wheels: a black tyre plus a smaller metal hub, both cylinders turned so
    // their axis becomes the axle (rotationZ = 90 degrees, set every frame).
    for (apex::u32 i = 0; i < 4; ++i) {
        wheel_[i] = part(apex::Mesh::Cylinder, apex::Vec3(x_, 0.40f, z_),
                         apex::Vec3(0.80f, 0.26f, 0.80f), apex::Vec3(0.13f, 0.13f, 0.14f),
                         apex::Texture::White);
        rim_[i] = part(apex::Mesh::Cylinder, apex::Vec3(x_, 0.40f, z_),
                       apex::Vec3(0.48f, 0.28f, 0.48f), apex::Vec3(0.82f, 0.84f, 0.87f),
                       apex::Texture::Metal);
    }

    restart();
}

void Drive::updateCarVisuals(apex::Engine &engine, apex::f32 steerAngle) noexcept
{
    apex::World &world = engine.world();

    const apex::f32 fx = std::sin(heading_);
    const apex::f32 fz = std::cos(heading_);
    const apex::f32 rx = std::cos(heading_);
    const apex::f32 rz = -std::sin(heading_);

    auto place = [&](apex::u32 entity, apex::f32 side, apex::f32 forward, apex::f32 y) {
        world.setPosition(entity, apex::Vec3(x_ + rx * side + fx * forward, y,
                                             z_ + rz * side + fz * forward));
        world.setRotationY(entity, heading_);
    };

    place(chassis_, 0.0f, 0.0f, 0.66f);
    place(cabin_, 0.0f, -0.10f, 1.16f);
    place(hood_, 0.0f, 1.45f, 0.84f);
    place(trunk_, 0.0f, -1.62f, 0.88f);
    place(roof_, 0.0f, -0.16f, 1.47f);
    place(windshield_, 0.0f, 0.62f, 1.24f);
    place(rearWindow_, 0.0f, -0.92f, 1.26f);
    // Rake: the top of each window leans back over the cabin.
    world.setRotationX(windshield_, -0.38f);
    world.setRotationX(rearWindow_, 0.34f);
    place(headlight_[0], -0.58f, 2.08f, 0.74f);
    place(headlight_[1], 0.58f, 2.08f, 0.74f);
    place(taillight_[0], -0.58f, -2.08f, 0.78f);
    place(taillight_[1], 0.58f, -2.08f, 0.78f);

    const apex::f32 wheelSide[4] = {-0.96f, 0.96f, -0.96f, 0.96f};
    const apex::f32 wheelForward[4] = {1.42f, 1.42f, -1.42f, -1.42f};
    for (apex::u32 i = 0; i < 4; ++i) {
        const apex::f32 px = x_ + rx * wheelSide[i] + fx * wheelForward[i];
        const apex::f32 pz = z_ + rz * wheelSide[i] + fz * wheelForward[i];
        const apex::f32 wheelYaw = heading_ + (i < 2 ? steerAngle : 0.0f);
        const apex::u32 parts[2] = {wheel_[i], rim_[i]};
        for (int p = 0; p < 2; ++p) {
            world.setPosition(parts[p], apex::Vec3(px, 0.40f, pz));
            world.setRotationY(parts[p], wheelYaw);
            world.setRotationX(parts[p], wheelSpin_);
            // Cylinder axis Y becomes the axle along X.
            world.setRotationZ(parts[p], apex::kPi * 0.5f);
        }
    }

    // Tail lights glow when braking.
    const bool braking = engine.isKeyDown(apex::Key::S) || engine.isKeyDown(apex::Key::Down);
    for (int i = 0; i < 2; ++i) {
        world.setColor(taillight_[i], braking ? apex::Vec3(1.0f, 0.25f, 0.15f)
                                              : apex::Vec3(0.45f, 0.10f, 0.10f));
    }
}

void Drive::updateStatus(apex::Engine &engine) noexcept
{
    const apex::u32 kmh = static_cast<apex::u32>(std::fabs(speed_) * 3.6f + 0.5f);
    std::snprintf(status_, sizeof(status_), "Vitesse: %u km/h | Distance: %u m | %s",
                  static_cast<unsigned>(kmh), static_cast<unsigned>(distance_),
                  offRoad_ ? "HORS PISTE" : "PISTE");
    engine.setStatus(status_);
}

void Drive::onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept
{
    if (engine.isKeyDown(apex::Key::R)) {
        restart();
    }

    apex::f32 steerInput = 0.0f;
    if (engine.isKeyDown(apex::Key::A) || engine.isKeyDown(apex::Key::Left)) {
        steerInput -= 1.0f;
    }
    if (engine.isKeyDown(apex::Key::D) || engine.isKeyDown(apex::Key::Right)) {
        steerInput += 1.0f;
    }
    const bool throttle = engine.isKeyDown(apex::Key::W) || engine.isKeyDown(apex::Key::Up);
    const bool brake = engine.isKeyDown(apex::Key::S) || engine.isKeyDown(apex::Key::Down);

    // Longitudinal forces.
    apex::f32 acceleration = 0.0f;
    if (throttle) {
        acceleration += 16.0f * (1.0f - 0.55f * (speed_ / kMaxSpeed));
    }
    if (brake) {
        acceleration -= (speed_ > 0.5f) ? 24.0f : 9.0f;
    }
    acceleration -= 0.32f * speed_ + 0.012f * speed_ * std::fabs(speed_);
    speed_ += acceleration * dt;
    speed_ = apex::clampf(speed_, -kMaxReverse, kMaxSpeed);

    // Grip: the road is the ellipse band around the centre line.
    const apex::f32 q = std::sqrt((x_ * x_) / (kRadiusX * kRadiusX) +
                                  (z_ * z_) / (kRadiusZ * kRadiusZ));
    const apex::f32 radialOffset = (q - 1.0f) * kRadiusZ;
    offRoad_ = std::fabs(radialOffset) > kRoadWidth * 0.5f;
    if (offRoad_) {
        speed_ *= 1.0f - apex::clampf(1.8f * dt, 0.0f, 1.0f);
    }

    // Steering and the bicycle model.
    const apex::f32 steerAngle = steerInput * 0.55f / (1.0f + std::fabs(speed_) * 0.06f);
    if (std::fabs(speed_) > 0.2f) {
        heading_ += (speed_ / kWheelbase) * std::tan(steerAngle) * dt;
    }

    const apex::f32 fx = std::sin(heading_);
    const apex::f32 fz = std::cos(heading_);
    x_ += fx * speed_ * dt;
    z_ += fz * speed_ * dt;
    distance_ += std::fabs(speed_) * dt;
    wheelSpin_ += speed_ * dt * 2.0f;

    x_ = apex::clampf(x_, -60.0f, 60.0f);
    z_ = apex::clampf(z_, -60.0f, 60.0f);

    updateCarVisuals(engine, steerAngle);

    // Third-person chase camera.
    const apex::f32 follow = 1.0f - std::exp(-9.0f * dt);
    cameraX_ += ((x_ - fx * 8.5f) - cameraX_) * follow;
    cameraZ_ += ((z_ - fz * 8.5f) - cameraZ_) * follow;
    cameraY_ += (3.8f - cameraY_) * follow;

    engine.camera().lookFrom(apex::Vec3(cameraX_, cameraY_, cameraZ_),
                             apex::Vec3(x_ + fx * 4.0f, 1.2f, z_ + fz * 4.0f));

    updateStatus(engine);
}

} // namespace

int main()
{
    apex::Config config;
    config.title = "ApexCore | Drive";
    config.width = 960;
    config.height = 540;
    config.renderWidth = 640;
    config.renderHeight = 360;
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
