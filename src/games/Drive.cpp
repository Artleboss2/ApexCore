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

#include "apex/Renderbud.h"
#include "games/game_logic.h"

namespace {

constexpr apex::u32 kEntityCapacity = 256;
// Segments of the oval: used by the baked track mesh and by the kerbs.
constexpr apex::u32 kRoadTiles = 96;
constexpr apex::f32 kRadiusX = 46.0f;
constexpr apex::f32 kRadiusZ = 31.0f;
constexpr apex::f32 kRoadWidth = 8.0f;
constexpr apex::f32 kMaxSpeed = 55.0f;
constexpr apex::f32 kMaxReverse = 8.0f;
constexpr apex::f32 kWheelbase = 2.7f;
// The asphalt sits 6 cm above the grass: the car rides on the road, not on the
// ground, so every part is lifted by this height.
constexpr apex::f32 kTrackHeight = 0.06f;

// One bicubic Bezier patch shaped as a smooth mound: sixteen control points on
// a 4x4 grid, the middle ones raised, and the normals come from the analytic
// tangents, so the highlight runs over the hill without a facet.
void addMound(apex::Engine &engine, apex::Vec3 centre, apex::f32 width, apex::f32 depth,
              apex::f32 height, apex::u32 salt) noexcept
{
    apex::renderer::BezierPatch patch;
    const apex::f32 shape[4] = {0.0f, 0.78f, 0.78f, 0.0f};
    for (apex::u32 a = 0; a < 4; ++a) {
        for (apex::u32 b = 0; b < 4; ++b) {
            const apex::f32 across = static_cast<apex::f32>(b) / 3.0f - 0.5f;
            const apex::f32 along = static_cast<apex::f32>(a) / 3.0f - 0.5f;
            const apex::f32 wobble = 0.85f + apex::hash01(a * 4u + b, salt) * 0.30f;
            // The border of the patch sits 3 cm above the ground: two surfaces
            // at exactly the same height would fight for the same pixels and
            // flicker as the camera moves.
            patch.control[a * 4u + b] =
                apex::Vec3(centre.x + across * width,
                           centre.y + 0.03f + height * shape[a] * shape[b] * wobble,
                           centre.z + along * depth);
        }
    }
    patch.uSegments = 12;
    patch.vSegments = 12;
    patch.texture = apex::Texture::Grass;
    patch.color = apex::packColor(apex::Vec3(0.38f, 0.56f, 0.32f));
    patch.uvScale = apex::Vec3(4.0f, 4.0f, 4.0f);
    (void)engine.patches().add(patch);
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
    apex::f32 wheelSpin_ = 0.0f;
    // A lap counts at the start line, going up, after 100 m of track.
    gamelogic::LapTracker laps_{kRadiusX, 0.0f, 3.0f, 100.0f};
    apex::f32 cameraX_ = 0.0f;
    apex::f32 cameraY_ = 5.0f;
    apex::f32 cameraZ_ = 0.0f;
    bool offRoad_ = false;

    apex::u32 body_ = apex::World::kInvalidEntity;
    apex::u32 canopy_ = apex::World::kInvalidEntity;
    apex::u32 spoiler_ = apex::World::kInvalidEntity;
    apex::u32 headlight_[2]{};
    apex::u32 taillight_[2]{};
    apex::u32 wheel_[4]{};
    apex::u32 rim_[4]{};
    char status_[112]{};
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
    laps_.reset();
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

    // Oval asphalt track: one ribbon mesh, baked at these radii (see
    // renderer/mesh.cpp). The surface is continuous, so there is no joint and no
    // dark seam, and the road costs one layer of pixels instead of two.
    part(apex::Mesh::Track, apex::Vec3(0.0f), apex::Vec3(1.0f),
         apex::Vec3(0.95f, 0.95f, 0.95f), apex::Texture::Asphalt);

    // Kerbs: red and white blocks on both edges, one every fourth segment. Each
    // is shorter than the gap to the next, so no two of them fight in depth.
    const apex::f32 segmentLength = (2.0f * apex::kPi * 0.5f * (kRadiusX + kRadiusZ)) /
                                    static_cast<apex::f32>(kRoadTiles);
    const apex::f32 kerbLength = segmentLength * 4.0f * 0.9f;
    for (apex::u32 i = 0; i < kRoadTiles; i += 4u) {
        const apex::f32 t = (2.0f * apex::kPi * static_cast<apex::f32>(i)) /
                            static_cast<apex::f32>(kRoadTiles);
        const apex::f32 px = std::cos(t) * kRadiusX;
        const apex::f32 pz = std::sin(t) * kRadiusZ;
        const apex::f32 tx = -kRadiusX * std::sin(t);
        const apex::f32 tz = kRadiusZ * std::cos(t);
        const apex::f32 yaw = std::atan2(-tz, tx);
        const apex::f32 nx = px / (kRadiusX * kRadiusX);
        const apex::f32 nz = pz / (kRadiusZ * kRadiusZ);
        const apex::f32 invNormal = 1.0f / std::sqrt(nx * nx + nz * nz);
        // Half the track plus half a kerb: the kerb sits on the asphalt edge.
        const apex::f32 offset = 4.5f;
        for (int edge = 0; edge < 2; ++edge) {
            const apex::f32 sign = edge == 0 ? 1.0f : -1.0f;
            const apex::f32 kx = px + nx * invNormal * offset * sign;
            const apex::f32 kz = pz + nz * invNormal * offset * sign;
            const apex::u32 kerb = part(
                apex::Mesh::Box, apex::Vec3(kx, 0.10f, kz),
                apex::Vec3(kerbLength, 0.18f, 0.45f),
                edge == 0 ? apex::Vec3(0.90f, 0.25f, 0.22f) : apex::Vec3(0.95f, 0.95f, 0.95f),
                apex::Texture::White);
            world.setRotationY(kerb, yaw);
        }
    }
    (void)ground;

    // Start line: across the track, not along it. At the right end of the oval
    // the road runs on Z, so the stripe is 8 m on X and 1.1 m on Z.
    part(apex::Mesh::Box, apex::Vec3(kRadiusX, 0.062f, 0.0f),
         apex::Vec3(kRoadWidth, 0.02f, 1.1f), apex::Vec3(0.86f, 0.86f, 0.82f),
         apex::Texture::White);

    // Crates beside the start line, on the inside of the track: the model baked
    // from models/crate.stl, exported from Forgent3D. Nothing is drawn when no
    // model was baked, so the game runs either way.
    for (int i = 0; i < 3; ++i) {
        const apex::f32 step = static_cast<apex::f32>(i);
        part(apex::Mesh::Prop,
             apex::Vec3(kRadiusX - 2.4f + step * 1.7f, 0.6f + step * 0.02f,
                        kRoadWidth * 0.5f + 3.2f + step * 1.1f),
             apex::Vec3(1.2f), apex::Vec3(0.66f, 0.45f, 0.26f), apex::Texture::Wood);
    }

    // Car: a lofted shell, not a stack of boxes. The body and its glasshouse
    // are curved surfaces with smooth normals, so the highlight runs along the
    // flank the way it does on a real car.
    // 4.2 m long, 1.9 m wide, 1.3 m high, wheels at the four corners.
    body_ = part(apex::Mesh::CarBody, apex::Vec3(x_, kTrackHeight, z_), apex::Vec3(1.0f),
                 apex::Vec3(0.82f, 0.10f, 0.07f), apex::Texture::Metal);
    canopy_ = part(apex::Mesh::CarCanopy, apex::Vec3(x_, kTrackHeight, z_), apex::Vec3(1.0f),
                   apex::Vec3(0.20f, 0.24f, 0.30f), apex::Texture::White);
    spoiler_ = part(apex::Mesh::Box, apex::Vec3(x_, 0.86f + kTrackHeight, z_ - 1.98f),
                    apex::Vec3(1.44f, 0.05f, 0.26f), apex::Vec3(0.14f, 0.14f, 0.16f),
                    apex::Texture::Metal);

    for (int i = 0; i < 2; ++i) {
        const apex::f32 side = i == 0 ? -0.42f : 0.42f;
        headlight_[i] = part(apex::Mesh::Box,
                             apex::Vec3(x_ + side, 0.58f + kTrackHeight, z_ + 2.04f),
                             apex::Vec3(0.30f, 0.09f, 0.05f), apex::Vec3(1.0f, 0.97f, 0.82f),
                             apex::Texture::White);
        taillight_[i] = part(apex::Mesh::Box,
                             apex::Vec3(x_ + side, 0.62f + kTrackHeight, z_ - 2.07f),
                             apex::Vec3(0.28f, 0.08f, 0.04f), apex::Vec3(0.85f, 0.12f, 0.10f),
                             apex::Texture::White);
    }

    // Wheels: a black tyre plus a smaller metal hub, both cylinders turned so
    // their axis becomes the axle (rotationZ = 90 degrees, set every frame).
    for (apex::u32 i = 0; i < 4; ++i) {
        wheel_[i] = part(apex::Mesh::Cylinder, apex::Vec3(x_, 0.36f + kTrackHeight, z_),
                         apex::Vec3(0.72f, 0.26f, 0.72f), apex::Vec3(0.11f, 0.11f, 0.12f),
                         apex::Texture::White);
        rim_[i] = part(apex::Mesh::Cylinder, apex::Vec3(x_, 0.36f + kTrackHeight, z_),
                       apex::Vec3(0.44f, 0.28f, 0.44f), apex::Vec3(0.80f, 0.82f, 0.85f),
                       apex::Texture::Metal);
    }

    // Smooth forms: the dunes inside the oval are Bezier patches, tessellated
    // once and then drawn from the cache while the camera moves.
    // Kept well inside the oval: a dune that reaches the rim puts its skirt on
    // the road, and two nearly coplanar surfaces then fight pixel by pixel.
    addMound(engine, apex::Vec3(26.0f, 0.0f, 11.0f), 12.0f, 10.0f, 4.2f, 7u);
    addMound(engine, apex::Vec3(6.0f, 0.0f, 14.0f), 16.0f, 12.0f, 3.0f, 13u);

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

    place(body_, 0.0f, 0.0f, kTrackHeight);
    place(canopy_, 0.0f, 0.0f, kTrackHeight);
    place(spoiler_, 0.0f, -1.98f, 0.86f + kTrackHeight);
    place(headlight_[0], -0.42f, 2.04f, 0.58f + kTrackHeight);
    place(headlight_[1], 0.42f, 2.04f, 0.58f + kTrackHeight);
    place(taillight_[0], -0.42f, -2.07f, 0.62f + kTrackHeight);
    place(taillight_[1], 0.42f, -2.07f, 0.62f + kTrackHeight);

    // Just outside the shell: a wheel flush with the flank disappears into it.
    const apex::f32 wheelSide[4] = {-0.94f, 0.94f, -0.94f, 0.94f};
    const apex::f32 wheelForward[4] = {1.36f, 1.36f, -1.36f, -1.36f};
    for (apex::u32 i = 0; i < 4; ++i) {
        const apex::f32 px = x_ + rx * wheelSide[i] + fx * wheelForward[i];
        const apex::f32 pz = z_ + rz * wheelSide[i] + fz * wheelForward[i];
        const apex::f32 wheelYaw = heading_ + (i < 2 ? steerAngle : 0.0f);
        const apex::u32 parts[2] = {wheel_[i], rim_[i]};
        for (int p = 0; p < 2; ++p) {
            world.setPosition(parts[p], apex::Vec3(px, 0.36f + kTrackHeight, pz));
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
    std::snprintf(status_, sizeof(status_),
                  "Vitesse: %u km/h | Tour: %u | %.1f s | Meilleur: %.1f s | %s",
                  static_cast<unsigned>(kmh), static_cast<unsigned>(laps_.lap),
                  static_cast<double>(laps_.lastLap), static_cast<double>(laps_.bestLap),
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

    (void)laps_.update(x_, z_, distance_, dt);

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
    config.title = "Renderbud | Drive";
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
