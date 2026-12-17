// ApexAimTrainer: first-person aim trainer written with the public API.
//
// The pistol is a small assembly of textured boxes attached to the camera; the
// targets are textured spheres on an asphalt range. Mouse look, click to shoot,
// 60 second session, score and accuracy in the title bar.

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "apex/Renderbud.h"
#include "games/game_logic.h"

namespace {

constexpr apex::u32 kEntityCapacity = 128;
constexpr apex::u32 kTargetCount = 6;
constexpr apex::f32 kSensitivity = 0.0022f;
constexpr apex::f32 kSessionSeconds = 60.0f;
constexpr apex::f32 kFlashSeconds = 0.05f;
// One full slide cycle of a service pistol takes about 40 ms; 70 ms reads better
// on screen and still looks fast.
constexpr apex::f32 kSlideSeconds = 0.07f;
constexpr apex::f32 kSlideTravel = 0.032f;
constexpr apex::Vec3 kEye(0.0f, 1.7f, 0.0f);

struct Basis {
    apex::Vec3 forward;
    apex::Vec3 right;
    apex::Vec3 up;
};

Basis cameraBasis(apex::f32 yaw, apex::f32 pitch) noexcept
{
    const apex::f32 cp = std::cos(pitch);
    const apex::f32 sp = std::sin(pitch);
    const apex::f32 cy = std::cos(yaw);
    const apex::f32 sy = std::sin(yaw);

    Basis basis;
    basis.forward = apex::Vec3(-sy * cp, sp, -cy * cp);
    basis.right = apex::Vec3(cy, 0.0f, -sy);
    basis.up = apex::normalize(apex::cross(basis.right, basis.forward));
    return basis;
}

// A target is a red ball with a white bullseye ball in front: two entities that
// read as a shooting target from the firing line.
struct Target {
    apex::Vec3 position{0.0f};
    apex::f32 radius = 0.5f;
    // Session time at which the target appeared, so the reaction is measured
    // from the target and not from the previous shot.
    apex::f32 appeared = 0.0f;
    apex::Entity root;
    apex::Entity ball;
    apex::Entity bullseye;
};

class AimTrainer final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override;
    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override;
    void onFrame(apex::Engine &engine, apex::f32 frameSeconds, apex::f32 alpha) noexcept override;
    void onOverlay(apex::Engine &engine) noexcept override;

private:
    void placeTarget(apex::Engine &engine, apex::u32 index) noexcept;
    void spawnWeapon(apex::Engine &engine) noexcept;
    void updateWeapon(apex::Engine &engine, const Basis &basis, apex::f32 dt) noexcept;
    void drawCrosshair(apex::Engine &engine) const noexcept;
    void restart(apex::Engine &engine) noexcept;
    void updateStatus(apex::Engine &engine) noexcept;

    gamelogic::Look look_;
    // False after Escape: the pointer is free, a click takes it back.
    bool grabbed_ = true;
    // Click read on the frame, consumed by the next fixed step: a click never
    // spans two steps and is never lost.
    bool clicked_ = false;
    apex::f32 time_ = 0.0f;
    apex::f32 flashTimer_ = 0.0f;
    apex::f32 slideTimer_ = 0.0f;
    apex::u32 score_ = 0;
    apex::u32 hits_ = 0;
    apex::u32 shots_ = 0;
    apex::u32 best_ = 0;
    gamelogic::AimStats aim_;
    apex::u32 spawnCounter_ = 0;

    Target targets_[kTargetCount]{};
    apex::physics::PhysicsWorld physics_;
    apex::physics::BodyId targetBody_[kTargetCount]{};

    // Weapon prefab root and parts.
    apex::scene::PrefabLibrary prefabs_;
    apex::Entity weaponRoot_;
    apex::Entity slide_;
    apex::Entity frame_;
    apex::Entity barrel_;
    apex::Entity grip_;
    apex::Entity guard_;
    apex::Entity magazine_;
    apex::Entity sight_;
    apex::Entity rearSight_;
    apex::Entity flash_;

    char status_[96]{};
};

void buildAimPrefabs(apex::scene::PrefabLibrary &lib) noexcept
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

    Prefab weapon{};
    std::snprintf(weapon.name, sizeof(weapon.name), "%s", "weapon");
    weapon.nodeCount = 10;
    node(weapon.nodes[0], "weapon", -1);
    weapon.nodes[0].hasRender = false;

    node(weapon.nodes[1], "slide", 0);
    weapon.nodes[1].render.mesh = Mesh::Box;
    material(weapon.nodes[1], Texture::Metal, Vec3(0.30f, 0.32f, 0.36f));
    weapon.nodes[1].transform.position = Vec3(0.0f, 0.090f, -0.145f);
    weapon.nodes[1].transform.scale = Vec3(0.032f, 0.040f, 0.20f);

    node(weapon.nodes[2], "frame", 0);
    weapon.nodes[2].render.mesh = Mesh::Box;
    material(weapon.nodes[2], Texture::Metal, Vec3(0.16f, 0.17f, 0.19f));
    weapon.nodes[2].transform.position = Vec3(0.0f, 0.055f, -0.130f);
    weapon.nodes[2].transform.scale = Vec3(0.028f, 0.030f, 0.165f);

    node(weapon.nodes[3], "barrel", 0);
    weapon.nodes[3].render.mesh = Mesh::Box;
    material(weapon.nodes[3], Texture::Metal, Vec3(0.05f, 0.05f, 0.06f));
    weapon.nodes[3].transform.position = Vec3(0.0f, 0.090f, -0.246f);
    weapon.nodes[3].transform.scale = Vec3(0.014f, 0.014f, 0.012f);

    node(weapon.nodes[4], "grip", 0);
    weapon.nodes[4].render.mesh = Mesh::Box;
    material(weapon.nodes[4], Texture::Wood, Vec3(0.26f, 0.17f, 0.11f));
    weapon.nodes[4].transform.position = Vec3(0.0f, -0.005f, -0.055f);
    weapon.nodes[4].transform.scale = Vec3(0.030f, 0.105f, 0.050f);
    weapon.nodes[4].transform.rotation.x = 0.30f;

    node(weapon.nodes[5], "guard", 0);
    weapon.nodes[5].render.mesh = Mesh::Box;
    material(weapon.nodes[5], Texture::Metal, Vec3(0.14f, 0.15f, 0.17f));
    weapon.nodes[5].transform.position = Vec3(0.0f, 0.028f, -0.115f);
    weapon.nodes[5].transform.scale = Vec3(0.024f, 0.008f, 0.050f);

    node(weapon.nodes[6], "magazine", 0);
    weapon.nodes[6].render.mesh = Mesh::Box;
    material(weapon.nodes[6], Texture::Metal, Vec3(0.12f, 0.13f, 0.15f));
    weapon.nodes[6].transform.position = Vec3(0.0f, -0.055f, -0.070f);
    weapon.nodes[6].transform.scale = Vec3(0.032f, 0.010f, 0.052f);
    weapon.nodes[6].transform.rotation.x = 0.30f;

    node(weapon.nodes[7], "sight", 0);
    weapon.nodes[7].render.mesh = Mesh::Box;
    material(weapon.nodes[7], Texture::White, Vec3(0.85f, 0.75f, 0.30f));
    weapon.nodes[7].transform.position = Vec3(0.0f, 0.115f, -0.225f);
    weapon.nodes[7].transform.scale = Vec3(0.008f, 0.010f, 0.010f);

    node(weapon.nodes[8], "rearSight", 0);
    weapon.nodes[8].render.mesh = Mesh::Box;
    material(weapon.nodes[8], Texture::Metal, Vec3(0.20f, 0.21f, 0.24f));
    weapon.nodes[8].transform.position = Vec3(0.0f, 0.115f, -0.055f);
    weapon.nodes[8].transform.scale = Vec3(0.026f, 0.010f, 0.012f);

    node(weapon.nodes[9], "flash", 0);
    weapon.nodes[9].render.mesh = Mesh::Box;
    material(weapon.nodes[9], Texture::White, Vec3(1.0f, 0.85f, 0.35f));
    weapon.nodes[9].transform.position = Vec3(0.0f, 0.090f, -0.30f);
    weapon.nodes[9].transform.scale = Vec3(0.0f);
    (void)lib.add(weapon);

    Prefab target{};
    std::snprintf(target.name, sizeof(target.name), "%s", "target");
    target.nodeCount = 3;
    node(target.nodes[0], "target", -1);
    target.nodes[0].hasRender = false;
    node(target.nodes[1], "ball", 0);
    target.nodes[1].render.mesh = Mesh::Sphere;
    material(target.nodes[1], Texture::White, Vec3(0.88f, 0.16f, 0.13f));
    node(target.nodes[2], "bullseye", 0);
    target.nodes[2].render.mesh = Mesh::Sphere;
    material(target.nodes[2], Texture::White, Vec3(0.96f, 0.95f, 0.90f));
    target.nodes[2].transform.scale = Vec3(0.9f);
    (void)lib.add(target);
}

void AimTrainer::spawnWeapon(apex::Engine &engine) noexcept
{
    apex::World &world = engine.world();

    // Proportions of a service pistol, from photographs: the slide is the outer
    // body and covers the barrel (the muzzle is flush, not 10 cm proud), the
    // frame under it carries the trigger guard, the grip leans back 20 degrees
    // and ends on a magazine floor plate. All parts are children of one prefab
    // root, so the view rotation moves the whole weapon in one place.
    apex::Entity nodes[10]{};
    weaponRoot_ = prefabs_.instantiate(world, "weapon", apex::Entity::invalid(), nullptr, 0u,
                                       nodes, 10u);
    slide_ = nodes[1];
    frame_ = nodes[2];
    barrel_ = nodes[3];
    grip_ = nodes[4];
    guard_ = nodes[5];
    magazine_ = nodes[6];
    sight_ = nodes[7];
    rearSight_ = nodes[8];
    flash_ = nodes[9];
    world.setPosition(weaponRoot_, kEye);
}

void AimTrainer::updateWeapon(apex::Engine &engine, const Basis &basis, apex::f32 dt) noexcept
{
    apex::World &world = engine.world();

    const apex::Vec3 root = kEye + basis.forward * 0.52f + basis.right * 0.19f -
                            basis.up * 0.20f;

    // The slide points along the view axis: rotationY then rotationX match the
    // camera basis used to build `forward`.
    // The slide cycles: back 3.2 cm, then forward, in 70 ms. The frame, the grip
    // and the muzzle stay put, the way they do on a real pistol.
    if (slideTimer_ > 0.0f) {
        slideTimer_ -= dt;
        if (slideTimer_ < 0.0f) {
            slideTimer_ = 0.0f;
        }
    }
    // APEX_SLIDE holds the slide at full travel, so a capture can show it.
    static const bool holdSlide = std::getenv("APEX_SLIDE") != nullptr;
    if (holdSlide) {
        slideTimer_ = kSlideSeconds * 0.5f;
    }
    const apex::f32 phase = slideTimer_ / kSlideSeconds;
    const apex::f32 slideOffset = -kSlideTravel * std::sin(phase * apex::kPi);

    // The root carries the view position and orientation; every part keeps its
    // local offset from the prefab.
    world.setPosition(weaponRoot_, root);
    world.setRotationY(weaponRoot_, look_.yaw);
    world.setRotationX(weaponRoot_, look_.pitch);

    // Slide: 20 cm long, its bottom on the frame, its top 11 cm above the root.
    world.setPosition(slide_, apex::Vec3(0.0f, 0.090f, -(0.145f + slideOffset)));

    // Front and rear sights, both on the slide, so they move with it.
    world.setPosition(sight_, apex::Vec3(0.0f, 0.115f, -(0.225f + slideOffset)));
    world.setPosition(rearSight_, apex::Vec3(0.0f, 0.115f, -(0.055f + slideOffset)));

    // Muzzle flash: the box is scaled up for a few frames after a shot.
    if (flashTimer_ > 0.0f) {
        flashTimer_ -= dt;
        if (flashTimer_ < 0.0f) {
            flashTimer_ = 0.0f;
        }
        world.setPosition(flash_, apex::Vec3(0.0f, 0.090f, -0.30f));
        world.setScale(flash_, apex::Vec3(0.16f));
        world.setRotationY(flash_, flashTimer_ * 40.0f);
    } else {
        world.setScale(flash_, apex::Vec3(0.0f));
    }
}

void AimTrainer::placeTarget(apex::Engine &engine, apex::u32 index) noexcept
{
    Target &target = targets_[index];
    const apex::u32 seed = spawnCounter_++;
    target.appeared = time_;

    target.position = apex::Vec3(-8.0f + 16.0f * apex::hash01(seed, 1u),
                                 0.9f + 4.5f * apex::hash01(seed, 2u),
                                 -8.0f - 10.0f * apex::hash01(seed, 3u));
    // Targets shrink as the score climbs: the range gets harder at the same
    // pace as the aim, down to 55 % of the first size.
    const apex::f32 shrink = apex::clampf(1.0f - static_cast<apex::f32>(score_) * 0.015f,
                                          0.55f, 1.0f);
    target.radius = (0.45f + 0.40f * apex::hash01(seed, 4u)) * shrink;

    // Physics target: a static sphere used by the shot raycast.
    if (targetBody_[index] != apex::physics::kInvalidBody) {
        physics_.removeBody(targetBody_[index]);
        targetBody_[index] = apex::physics::kInvalidBody;
    }
    {
        apex::physics::BodyDesc desc;
        desc.type = apex::physics::BodyType::Static;
        desc.shape = apex::physics::Shape::sphere(target.radius);
        desc.position = target.position;
        desc.friction = 0.5f;
        targetBody_[index] = physics_.addBody(desc);
    }

    const apex::Vec3 bullseyePosition = target.position + apex::Vec3(0.0f, 0.0f,
                                                                     target.radius * 0.72f);

    apex::World &world = engine.world();
    if (!target.root.valid()) {
        apex::scene::PrefabOverride ov;
        ov.node = 0;
        ov.fields = apex::scene::kOverridePosition;
        ov.transform.position = target.position;
        apex::Entity nodes[3]{};
        target.root = prefabs_.instantiate(world, "target", apex::Entity::invalid(), &ov, 1u,
                                           nodes, 3u);
        target.ball = nodes[1];
        target.bullseye = nodes[2];
    } else {
        world.setPosition(target.root, target.position);
    }
    world.setScale(target.ball, apex::Vec3(target.radius * 2.0f));
    world.setPosition(target.bullseye, apex::Vec3(0.0f, 0.0f, target.radius * 0.72f));
    world.setScale(target.bullseye, apex::Vec3(target.radius * 0.9f));
    (void)bullseyePosition;
}

void AimTrainer::restart(apex::Engine &engine) noexcept
{
    time_ = 0.0f;
    score_ = 0;
    hits_ = 0;
    shots_ = 0;
    aim_.resetSession();
    look_.reset();
    for (apex::u32 i = 0; i < kTargetCount; ++i) {
        placeTarget(engine, i);
    }
}

void AimTrainer::updateStatus(apex::Engine &engine) noexcept
{
    const apex::u32 accuracy = shots_ > 0 ? (hits_ * 100u) / shots_ : 0u;
    std::snprintf(status_, sizeof(status_),
                  "Score: %u | Precision: %u%% | Serie: %u | Ref: %.2f s | Temps: %u s",
                  static_cast<unsigned>(score_), static_cast<unsigned>(accuracy),
                  static_cast<unsigned>(aim_.streak), static_cast<double>(aim_.bestReaction),
                  static_cast<unsigned>(time_));
    engine.setStatus(status_);
}

void AimTrainer::drawCrosshair(apex::Engine &engine) const noexcept
{
    if (!grabbed_) {
        return;
    }
    const apex::Config &config = engine.config();
    const gamelogic::CrosshairLayout layout = gamelogic::crosshairFor(
        static_cast<apex::i32>(config.renderWidth),
        static_cast<apex::i32>(config.renderHeight));
    const apex::Vec3 outline(0.04f, 0.05f, 0.07f);
    const apex::Vec3 fill(0.96f, 0.98f, 1.0f);
    for (apex::u32 i = 0; i < layout.count; ++i) {
        const gamelogic::PixelRect &rect = layout.rects[i];
        engine.fillRect(rect.x - 1, rect.y - 1, rect.w + 2, rect.h + 2, outline);
    }
    for (apex::u32 i = 0; i < layout.count; ++i) {
        const gamelogic::PixelRect &rect = layout.rects[i];
        engine.fillRect(rect.x, rect.y, rect.w, rect.h, fill);
    }
}

void AimTrainer::onFrame(apex::Engine &engine, apex::f32 frameSeconds,
                         apex::f32 alpha) noexcept
{
    (void)alpha;
    // Look, camera and weapon run at the render rate, independent of the 60 Hz
    // fixed step. A click is latched for the next fixed step.
    const apex::Vec2 delta = engine.mouseDelta();
    look_.move(delta.x, delta.y, kSensitivity);
    if (engine.mouseClicked(apex::MouseButton::Left)) {
        clicked_ = true;
    }
    const Basis basis = cameraBasis(look_.yaw, look_.pitch);
    engine.camera().lookFrom(kEye, kEye + basis.forward);
    updateWeapon(engine, basis, frameSeconds);
}

void AimTrainer::onOverlay(apex::Engine &engine) noexcept
{
    drawCrosshair(engine);
}

void AimTrainer::onStart(apex::Engine &engine) noexcept
{
    engine.setClearColor(apex::Vec3(0.13f, 0.15f, 0.19f));
    engine.camera().setPerspective(70.0f);
    engine.setMouseCaptured(true);

    apex::World &world = engine.world();
    prefabs_.clear();
    buildAimPrefabs(prefabs_);

    // Physics: static range colliders and one static sphere per target. Shots
    // use PhysicsWorld::raycast instead of an angular test.
    apex::physics::PhysicsConfig physicsConfig;
    physicsConfig.gravity = apex::Vec3(0.0f, 0.0f, 0.0f);
    (void)physics_.init(physicsConfig);
    auto addStaticBox = [&](apex::Vec3 halfExtents, apex::Vec3 position) {
        apex::physics::BodyDesc desc;
        desc.type = apex::physics::BodyType::Static;
        desc.shape = apex::physics::Shape::box(halfExtents);
        desc.position = position;
        desc.friction = 0.8f;
        (void)physics_.addBody(desc);
    };
    addStaticBox(apex::Vec3(35.0f, 0.5f, 35.0f), apex::Vec3(0.0f, -0.5f, -12.0f));
    addStaticBox(apex::Vec3(23.0f, 6.0f, 0.4f), apex::Vec3(0.0f, 6.0f, -36.0f));
    addStaticBox(apex::Vec3(0.4f, 4.0f, 23.0f), apex::Vec3(-22.0f, 4.0f, -14.0f));
    addStaticBox(apex::Vec3(0.4f, 4.0f, 23.0f), apex::Vec3(22.0f, 4.0f, -14.0f));

    // Range: asphalt floor, brick back wall, concrete side walls.
    const apex::Entity floor = world.spawnEntity(apex::Mesh::Quad,
                                                 apex::Vec3(0.0f, 0.0f, -12.0f),
                                                 apex::Vec3(70.0f, 1.0f, 70.0f));
    world.setTexture(floor, apex::Texture::Asphalt);
    world.setColor(floor, apex::Vec3(0.85f, 0.85f, 0.88f));

    const apex::Entity backWall = world.spawnEntity(apex::Mesh::Box,
                                                    apex::Vec3(0.0f, 6.0f, -36.0f),
                                                    apex::Vec3(46.0f, 12.0f, 0.8f));
    world.setTexture(backWall, apex::Texture::Brick);
    world.setColor(backWall, apex::Vec3(0.95f, 0.90f, 0.85f));

    for (int side = -1; side <= 1; side += 2) {
        const apex::Entity wall = world.spawnEntity(
            apex::Mesh::Box, apex::Vec3(static_cast<apex::f32>(side) * 22.0f, 4.0f, -14.0f),
            apex::Vec3(0.8f, 8.0f, 46.0f));
        world.setTexture(wall, apex::Texture::Metal);
        world.setColor(wall, apex::Vec3(0.55f, 0.57f, 0.60f));
    }

    for (apex::u32 i = 0; i < kTargetCount; ++i) {
        targets_[i] = Target{};
        targetBody_[i] = apex::physics::kInvalidBody;
        placeTarget(engine, i);
    }

    spawnWeapon(engine);
}

void AimTrainer::onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept
{
    apex::World &world = engine.world();

    if (engine.isKeyDown(apex::Key::R)) {
        restart(engine);
    }

    // Escape gives the pointer back to the desktop, a click takes it again: the
    // window can be moved or closed without a hidden cursor.
    if (engine.isKeyDown(apex::Key::Escape)) {
        engine.setMouseCaptured(false);
        grabbed_ = false;
    }
    const bool clicked = clicked_;
    clicked_ = false;
    bool justGrabbed = false;
    if (!grabbed_ && clicked) {
        engine.setMouseCaptured(true);
        grabbed_ = true;
        justGrabbed = true;
    }

    const Basis basis = cameraBasis(look_.yaw, look_.pitch);

    if (!justGrabbed && clicked) {
        ++shots_;
        apex::u32 bestIndex = kTargetCount;
        apex::physics::RaycastHit hit;
        if (physics_.raycast(kEye, basis.forward, 100.0f, hit)) {
            for (apex::u32 i = 0; i < kTargetCount; ++i) {
                if (targetBody_[i] == hit.body) {
                    bestIndex = i;
                    break;
                }
            }
        }

        flashTimer_ = kFlashSeconds;
        slideTimer_ = kSlideSeconds;
        if (bestIndex < kTargetCount) {
            ++hits_;
            ++score_;
            aim_.registerHit(gamelogic::reactionSeconds(time_, targets_[bestIndex].appeared));
            placeTarget(engine, bestIndex);
        } else {
            aim_.registerMiss();
        }
        (void)world;
    }

    time_ += dt;
    if (time_ >= kSessionSeconds) {
        if (score_ > best_) {
            best_ = score_;
        }
        time_ = 0.0f;
        score_ = 0;
        hits_ = 0;
        shots_ = 0;
        aim_.resetSession();
        for (apex::u32 i = 0; i < kTargetCount; ++i) {
            targets_[i].appeared = 0.0f;
        }
    }

    updateStatus(engine);
}

} // namespace

int main()
{
    apex::Config config;
    config.title = "Renderbud | Aim Trainer";
    config.width = 960;
    config.height = 540;
    config.renderWidth = 640;
    config.renderHeight = 360;
    config.entityCapacity = kEntityCapacity;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }

    AimTrainer game;
    const bool ran = engine.run(game);
    engine.shutdown();
    return ran ? 0 : 1;
}
