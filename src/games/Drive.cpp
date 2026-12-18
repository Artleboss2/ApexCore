// ApexDrive: 3D driving simulator written with the public API.
//
// Physics: kinematic bicycle model. Engine force fights a quadratic drag, the
// steering lock shrinks with speed, and the heading turns by
// speed / wheelbase * tan(steer). Off the asphalt the car loses speed fast.
//
// The car is an assembly of textured boxes and cylinders: chassis, cabin, hood,
// trunk, four wheels, headlights and tail lights.
//
// W/Up to accelerate, S/Down to brake and reverse, A/D to steer, Ctrl+Maj+R
// to restart.

#include <cmath>
#include <cstdio>
#include <vector>

#include "apex/Renderbud.h"
#include "games/game_logic.h"
#include "platform/auto_update.h"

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

// Static collider mesh of the oval asphalt ribbon, at the road height.
void buildTrackTriangles(std::vector<apex::physics::Triangle> &triangles) noexcept
{
    const apex::u32 count = kRoadTiles;
    for (apex::u32 i = 0; i < count; ++i) {
        const apex::f32 t0 = (2.0f * apex::kPi * static_cast<apex::f32>(i)) /
                             static_cast<apex::f32>(count);
        const apex::f32 t1 = (2.0f * apex::kPi * static_cast<apex::f32>(i + 1u)) /
                             static_cast<apex::f32>(count);
        auto point = [](apex::f32 t, apex::f32 offset) {
            const apex::f32 px = std::cos(t) * kRadiusX;
            const apex::f32 pz = std::sin(t) * kRadiusZ;
            const apex::f32 nx = px / (kRadiusX * kRadiusX);
            const apex::f32 nz = pz / (kRadiusZ * kRadiusZ);
            const apex::f32 inv = 1.0f / std::sqrt(nx * nx + nz * nz);
            return apex::Vec3(px + nx * inv * offset, kTrackHeight, pz + nz * inv * offset);
        };
        const apex::Vec3 inner0 = point(t0, -kRoadWidth * 0.5f);
        const apex::Vec3 outer0 = point(t0, kRoadWidth * 0.5f);
        const apex::Vec3 inner1 = point(t1, -kRoadWidth * 0.5f);
        const apex::Vec3 outer1 = point(t1, kRoadWidth * 0.5f);
        triangles.push_back(apex::physics::Triangle{inner0, outer0, outer1});
        triangles.push_back(apex::physics::Triangle{inner0, outer1, inner1});
    }
}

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
    void onFrame(apex::Engine &engine, apex::f32 frameSeconds, apex::f32 alpha) noexcept override;

private:
    void restart() noexcept;
    void updateCarVisuals(apex::Engine &engine, apex::f32 steerAngle) noexcept;
    void updateStatus(apex::Engine &engine) noexcept;

    apex::f32 x_ = kRadiusX;
    apex::f32 z_ = 0.0f;
    apex::f32 prevX_ = kRadiusX;
    apex::f32 prevZ_ = 0.0f;
    apex::f32 prevHeading_ = 0.0f;
    apex::f32 heading_ = 0.0f;
    apex::f32 speed_ = 0.0f;
    apex::f32 distance_ = 0.0f;
    apex::f32 wheelSpin_ = 0.0f;
    // A lap counts at the start line, going up, after 100 m of track.
    gamelogic::LapTracker laps_{kRadiusX, 0.0f, 3.0f, 100.0f};
    apex::f32 cameraX_ = 0.0f;
    apex::f32 cameraY_ = 5.0f;
    apex::f32 cameraZ_ = 0.0f;
    apex::f32 surfaceY_ = kTrackHeight;
    bool offRoad_ = false;
    bool restartWasDown_ = false;
    apex::physics::PhysicsWorld physics_;
    apex::physics::BodyId carBody_ = apex::physics::kInvalidBody;
    apex::physics::BodyId trackBody_ = apex::physics::kInvalidBody;

    apex::scene::PrefabLibrary prefabs_;
    apex::Entity carRoot_;
    apex::Entity body_;
    apex::Entity canopy_;
    apex::Entity spoiler_;
    apex::Entity headlight_[2]{};
    apex::Entity taillight_[2]{};
    apex::Entity wheel_[4]{};
    apex::Entity rim_[4]{};
    char status_[112]{};
};

void Drive::restart() noexcept
{
    x_ = kRadiusX;
    z_ = 0.0f;
    heading_ = 0.0f;
    prevX_ = x_;
    prevZ_ = z_;
    prevHeading_ = heading_;
    speed_ = 0.0f;
    distance_ = 0.0f;
    wheelSpin_ = 0.0f;
    offRoad_ = false;
    surfaceY_ = kTrackHeight;
    laps_.reset();
    cameraX_ = x_ - std::sin(heading_) * 9.0f;
    cameraY_ = 3.8f;
    cameraZ_ = z_ - std::cos(heading_) * 9.0f;
    if (carBody_ != apex::physics::kInvalidBody) {
        (void)physics_.setBodyTransform(
            carBody_, apex::Vec3(x_, surfaceY_ + 0.5f, z_),
            apex::quatFromAxisAngle(apex::Vec3(0.0f, 1.0f, 0.0f), heading_));
    }
}

void buildDrivePrefabs(apex::scene::PrefabLibrary &lib) noexcept
{
    using namespace apex;
    using namespace apex::scene;

    auto node = [](PrefabNode &n, const char *name, i32 parent) {
        std::snprintf(n.name, sizeof(n.name), "%s", name);
        n.parent = parent;
        n.hasRender = true;
        n.hasCollider = false;
        n.transform = TransformComponent{};
        n.render = RenderComponent{};
        n.render.roughness = renderer::materialRoughness(renderer::TextureId::White);
        n.render.metallic = renderer::materialMetallic(renderer::TextureId::White);
    };
    auto material = [](PrefabNode &n, Texture texture, Vec3 color) {
        n.render.texture = texture;
        n.render.color = packColor(color);
        n.render.roughness = renderer::materialRoughness(texture);
        n.render.metallic = renderer::materialMetallic(texture);
    };

    Prefab car{};
    std::snprintf(car.name, sizeof(car.name), "%s", "car");
    car.nodeCount = 16;
    node(car.nodes[0], "car", -1);
    car.nodes[0].hasRender = false;

    node(car.nodes[1], "body", 0);
    car.nodes[1].render.mesh = Mesh::CarBody;
    material(car.nodes[1], Texture::Metal, Vec3(0.82f, 0.10f, 0.07f));
    node(car.nodes[2], "canopy", 0);
    car.nodes[2].render.mesh = Mesh::CarCanopy;
    material(car.nodes[2], Texture::White, Vec3(0.20f, 0.24f, 0.30f));
    node(car.nodes[3], "spoiler", 0);
    car.nodes[3].render.mesh = Mesh::Box;
    material(car.nodes[3], Texture::Metal, Vec3(0.14f, 0.14f, 0.16f));
    car.nodes[3].transform.position = Vec3(0.0f, 0.86f, -1.98f);
    car.nodes[3].transform.scale = Vec3(1.44f, 0.05f, 0.26f);

    for (int i = 0; i < 2; ++i) {
        const f32 side = i == 0 ? -0.42f : 0.42f;
        node(car.nodes[4 + i], i == 0 ? "headlightL" : "headlightR", 0);
        car.nodes[4 + i].render.mesh = Mesh::Box;
        material(car.nodes[4 + i], Texture::White, Vec3(1.0f, 0.97f, 0.82f));
        car.nodes[4 + i].transform.position = Vec3(side, 0.58f, 2.04f);
        car.nodes[4 + i].transform.scale = Vec3(0.30f, 0.09f, 0.05f);
        node(car.nodes[6 + i], i == 0 ? "taillightL" : "taillightR", 0);
        car.nodes[6 + i].render.mesh = Mesh::Box;
        material(car.nodes[6 + i], Texture::White, Vec3(0.85f, 0.12f, 0.10f));
        car.nodes[6 + i].transform.position = Vec3(side, 0.62f, -2.07f);
        car.nodes[6 + i].transform.scale = Vec3(0.28f, 0.08f, 0.04f);
    }

    const f32 wheelSide[4] = {-0.94f, 0.94f, -0.94f, 0.94f};
    const f32 wheelForward[4] = {1.36f, 1.36f, -1.36f, -1.36f};
    for (u32 i = 0; i < 4; ++i) {
        node(car.nodes[8 + i], "wheel", 0);
        car.nodes[8 + i].render.mesh = Mesh::Cylinder;
        material(car.nodes[8 + i], Texture::White, Vec3(0.11f, 0.11f, 0.12f));
        car.nodes[8 + i].transform.position = Vec3(wheelSide[i], 0.36f, wheelForward[i]);
        car.nodes[8 + i].transform.scale = Vec3(0.72f, 0.26f, 0.72f);
        car.nodes[8 + i].transform.rotation.z = kPi * 0.5f;
        node(car.nodes[12 + i], "rim", 0);
        car.nodes[12 + i].render.mesh = Mesh::Cylinder;
        material(car.nodes[12 + i], Texture::Metal, Vec3(0.80f, 0.82f, 0.85f));
        car.nodes[12 + i].transform.position = Vec3(wheelSide[i], 0.36f, wheelForward[i]);
        car.nodes[12 + i].transform.scale = Vec3(0.44f, 0.28f, 0.44f);
        car.nodes[12 + i].transform.rotation.z = kPi * 0.5f;
    }
    (void)lib.add(car);
}

void Drive::onStart(apex::Engine &engine) noexcept
{
    engine.setClearColor(apex::Vec3(0.50f, 0.66f, 0.85f));
    engine.camera().setPerspective(55.0f);

    apex::World &world = engine.world();
    prefabs_.clear();
    buildDrivePrefabs(prefabs_);

    // Physics: static ground, static track mesh, kerbs and crates, plus a
    // kinematic car body. The bicycle model and LapTracker stay unchanged.
    apex::physics::PhysicsConfig physicsConfig;
    physicsConfig.gravity = apex::Vec3(0.0f, 0.0f, 0.0f);
    (void)physics_.init(physicsConfig);
    // Static obstacles (kerbs, crates, boundary walls) sit on layer 2: the car
    // box queries that layer with PhysicsWorld::overlapBox. The ground and the
    // track mesh stay on layer 1 for the ground raycast.
    auto addStaticBox = [&](apex::Vec3 halfExtents, apex::Vec3 position, apex::f32 yaw,
                            apex::u32 layer = 1u) {
        apex::physics::BodyDesc desc;
        desc.type = apex::physics::BodyType::Static;
        desc.shape = apex::physics::Shape::box(halfExtents);
        desc.position = position;
        desc.rotation = apex::quatFromAxisAngle(apex::Vec3(0.0f, 1.0f, 0.0f), yaw);
        desc.friction = 0.9f;
        desc.layer = layer;
        (void)physics_.addBody(desc);
    };
    addStaticBox(apex::Vec3(200.0f, 0.5f, 200.0f), apex::Vec3(0.0f, -0.5f, 0.0f), 0.0f);
    // Boundary walls replace the old +/-60 position clamp.
    addStaticBox(apex::Vec3(0.5f, 2.0f, 70.0f), apex::Vec3(61.0f, 2.0f, 0.0f), 0.0f, 2u);
    addStaticBox(apex::Vec3(0.5f, 2.0f, 70.0f), apex::Vec3(-61.0f, 2.0f, 0.0f), 0.0f, 2u);
    addStaticBox(apex::Vec3(70.0f, 2.0f, 0.5f), apex::Vec3(0.0f, 2.0f, 61.0f), 0.0f, 2u);
    addStaticBox(apex::Vec3(70.0f, 2.0f, 0.5f), apex::Vec3(0.0f, 2.0f, -61.0f), 0.0f, 2u);
    {
        std::vector<apex::physics::Triangle> trackTriangles;
        buildTrackTriangles(trackTriangles);
        apex::physics::BodyDesc trackDesc;
        trackDesc.type = apex::physics::BodyType::Static;
        trackDesc.shape = apex::physics::Shape::mesh(trackTriangles);
        trackDesc.friction = 0.9f;
        trackBody_ = physics_.addBody(trackDesc);
    }

    auto part = [&](apex::Mesh mesh, apex::Vec3 position, apex::Vec3 size,
                    apex::Vec3 color, apex::Texture texture) -> apex::Entity {
        const apex::Entity entity = world.spawnEntity(mesh, position, size);
        world.setColor(entity, color);
        world.setTexture(entity, texture);
        return entity;
    };

    // Grass ground.
    const apex::Entity ground = part(apex::Mesh::Quad, apex::Vec3(0.0f, 0.0f, 0.0f),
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
            const apex::Entity kerb = part(
                apex::Mesh::Box, apex::Vec3(kx, 0.10f, kz),
                apex::Vec3(kerbLength, 0.18f, 0.45f),
                edge == 0 ? apex::Vec3(0.90f, 0.25f, 0.22f) : apex::Vec3(0.95f, 0.95f, 0.95f),
                apex::Texture::White);
            world.setRotationY(kerb, yaw);
            addStaticBox(apex::Vec3(kerbLength * 0.5f, 0.09f, 0.225f),
                         apex::Vec3(kx, 0.10f, kz), yaw, 2u);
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
        const apex::Vec3 cratePosition(kRadiusX - 2.4f + step * 1.7f, 0.6f + step * 0.02f,
                                       kRoadWidth * 0.5f + 3.2f + step * 1.1f);
        part(apex::Mesh::Prop, cratePosition, apex::Vec3(1.2f),
             apex::Vec3(0.66f, 0.45f, 0.26f), apex::Texture::Wood);
        addStaticBox(apex::Vec3(0.6f, 0.6f, 0.6f), cratePosition, 0.0f, 2u);
    }

    // Car: one prefab root with body, glasshouse, lights, wheels and rims as
    // children. The root carries position and heading; the wheels keep their
    // local offsets and animate steering and spin locally.
    {
        apex::Entity nodes[16]{};
        carRoot_ = prefabs_.instantiate(world, "car", apex::Entity::invalid(), nullptr, 0u,
                                        nodes, 16u);
        body_ = nodes[1];
        canopy_ = nodes[2];
        spoiler_ = nodes[3];
        headlight_[0] = nodes[4];
        headlight_[1] = nodes[5];
        taillight_[0] = nodes[6];
        taillight_[1] = nodes[7];
        for (apex::u32 i = 0; i < 4; ++i) {
            wheel_[i] = nodes[8 + i];
            rim_[i] = nodes[12 + i];
        }
        world.setPosition(carRoot_, apex::Vec3(x_, kTrackHeight, z_));
        world.setRotationY(carRoot_, heading_);
        apex::physics::BodyDesc carDesc;
        carDesc.type = apex::physics::BodyType::Kinematic;
        carDesc.shape = apex::physics::Shape::box(apex::Vec3(0.9f, 0.5f, 2.0f));
        carDesc.position = apex::Vec3(x_, kTrackHeight + 0.5f, z_);
        carDesc.rotation = apex::quatFromAxisAngle(apex::Vec3(0.0f, 1.0f, 0.0f), heading_);
        carBody_ = physics_.addBody(carDesc);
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

    world.setPosition(carRoot_, apex::Vec3(x_, surfaceY_, z_));
    world.setRotationY(carRoot_, heading_);

    // Just outside the shell: a wheel flush with the flank disappears into it.
    const apex::f32 wheelSide[4] = {-0.94f, 0.94f, -0.94f, 0.94f};
    const apex::f32 wheelForward[4] = {1.36f, 1.36f, -1.36f, -1.36f};
    for (apex::u32 i = 0; i < 4; ++i) {
        const apex::f32 wheelYaw = i < 2 ? steerAngle : 0.0f;
        const apex::Entity parts[2] = {wheel_[i], rim_[i]};
        for (int p = 0; p < 2; ++p) {
            world.setPosition(parts[p], apex::Vec3(wheelSide[i], 0.36f, wheelForward[i]));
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

void Drive::onFrame(apex::Engine &engine, apex::f32 frameSeconds, apex::f32 alpha) noexcept
{
    // Interpolate the car between fixed states and smooth the chase camera at
    // the render rate, so the view is fluid at any frame rate.
    const apex::f32 rx = prevX_ + (x_ - prevX_) * alpha;
    const apex::f32 rz = prevZ_ + (z_ - prevZ_) * alpha;
    const apex::f32 rh = prevHeading_ + (heading_ - prevHeading_) * alpha;
    const apex::f32 fx = std::sin(rh);
    const apex::f32 fz = std::cos(rh);
    const apex::f32 dt = frameSeconds > 0.0f ? frameSeconds : (1.0f / 60.0f);
    const apex::f32 follow = 1.0f - std::exp(-9.0f * dt);
    cameraX_ += ((rx - fx * 8.5f) - cameraX_) * follow;
    cameraZ_ += ((rz - fz * 8.5f) - cameraZ_) * follow;
    cameraY_ += (3.8f - cameraY_) * follow;
    engine.camera().lookFrom(apex::Vec3(cameraX_, cameraY_, cameraZ_),
                             apex::Vec3(rx + fx * 4.0f, 1.2f, rz + fz * 4.0f));
}

void Drive::onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept
{
    const bool restartDown = engine.isKeyDown(apex::Key::Control) &&
                             engine.isKeyDown(apex::Key::Shift) &&
                             engine.isKeyDown(apex::Key::R);
    if (restartDown && !restartWasDown_) {
        restart();
    }
    restartWasDown_ = restartDown;
    prevX_ = x_;
    prevZ_ = z_;
    prevHeading_ = heading_;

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

    // Car box against kerbs, crates and boundary walls: slide on the free axis,
    // lose speed on contact, no tunnelling and no position clamp.
    const gamelogic::CarMoveResult moved = gamelogic::moveCarWithCollisions(
        physics_, x_, surfaceY_ + 0.5f, z_, heading_, speed_, dt, 0x2u);
    const apex::f32 movedX = moved.x - x_;
    const apex::f32 movedZ = moved.z - z_;
    x_ = moved.x;
    z_ = moved.z;
    speed_ = moved.speed;
    distance_ += std::sqrt(movedX * movedX + movedZ * movedZ);
    wheelSpin_ += speed_ * dt * 2.0f;

    // Ground raycast: the car rides on the track mesh or on the grass.
    apex::physics::RaycastHit groundHit;
    if (physics_.raycast(apex::Vec3(x_, 2.0f, z_), apex::Vec3(0.0f, -1.0f, 0.0f), 5.0f,
                         groundHit, 0xFFFFFFFFu, carBody_)) {
        surfaceY_ = groundHit.point.y;
    } else {
        surfaceY_ = kTrackHeight;
    }
    if (carBody_ != apex::physics::kInvalidBody) {
        (void)physics_.setBodyTransform(
            carBody_, apex::Vec3(x_, surfaceY_ + 0.5f, z_),
            apex::quatFromAxisAngle(apex::Vec3(0.0f, 1.0f, 0.0f), heading_));
    }

    (void)laps_.update(x_, z_, distance_, dt);

    updateCarVisuals(engine, steerAngle);

    updateStatus(engine);
}

} // namespace

int main()
{
    if (apex::update::checkAndRelaunch()) {
        return 0;
    }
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
