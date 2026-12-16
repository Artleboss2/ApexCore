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
    apex::u32 ball = apex::World::kInvalidEntity;
    apex::u32 bullseye = apex::World::kInvalidEntity;
};

class AimTrainer final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override;
    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override;
    void onOverlay(apex::Engine &engine) noexcept override;

private:
    void placeTarget(apex::Engine &engine, apex::u32 index) noexcept;
    void spawnWeapon(apex::Engine &engine) noexcept;
    void updateWeapon(apex::Engine &engine, const Basis &basis) noexcept;
    void restart(apex::Engine &engine) noexcept;
    void updateStatus(apex::Engine &engine) noexcept;

    gamelogic::Look look_;
    // False after Escape: the pointer is free, a click takes it back.
    bool grabbed_ = true;
    // Movement and clicks of the frames since the last fixed step: at 100 fps
    // two frames happen between two steps, and nothing must be lost.
    apex::f32 pendingLookX_ = 0.0f;
    apex::f32 pendingLookY_ = 0.0f;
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

    // Weapon parts.
    apex::u32 slide_ = apex::World::kInvalidEntity;
    apex::u32 frame_ = apex::World::kInvalidEntity;
    apex::u32 barrel_ = apex::World::kInvalidEntity;
    apex::u32 grip_ = apex::World::kInvalidEntity;
    apex::u32 guard_ = apex::World::kInvalidEntity;
    apex::u32 magazine_ = apex::World::kInvalidEntity;
    apex::u32 sight_ = apex::World::kInvalidEntity;
    apex::u32 rearSight_ = apex::World::kInvalidEntity;
    apex::u32 flash_ = apex::World::kInvalidEntity;

    char status_[96]{};
};

void AimTrainer::spawnWeapon(apex::Engine &engine) noexcept
{
    apex::World &world = engine.world();

    auto part = [&](apex::Mesh mesh, apex::Vec3 position, apex::Vec3 size,
                    apex::Vec3 color, apex::Texture texture) -> apex::u32 {
        const apex::u32 index = world.spawn(mesh, position, size);
        world.setColor(index, color);
        world.setTexture(index, texture);
        return index;
    };

    // Proportions of a service pistol, from photographs: the slide is the outer
    // body and covers the barrel (the muzzle is flush, not 10 cm proud), the
    // frame under it carries the trigger guard, the grip leans back 20 degrees
    // and ends on a magazine floor plate.
    slide_ = part(apex::Mesh::Box, kEye, apex::Vec3(0.032f, 0.040f, 0.20f),
                  apex::Vec3(0.30f, 0.32f, 0.36f), apex::Texture::Metal);
    frame_ = part(apex::Mesh::Box, kEye, apex::Vec3(0.028f, 0.030f, 0.165f),
                  apex::Vec3(0.16f, 0.17f, 0.19f), apex::Texture::Metal);
    barrel_ = part(apex::Mesh::Box, kEye, apex::Vec3(0.014f, 0.014f, 0.012f),
                   apex::Vec3(0.05f, 0.05f, 0.06f), apex::Texture::Metal);
    grip_ = part(apex::Mesh::Box, kEye, apex::Vec3(0.030f, 0.105f, 0.050f),
                 apex::Vec3(0.26f, 0.17f, 0.11f), apex::Texture::Wood);
    guard_ = part(apex::Mesh::Box, kEye, apex::Vec3(0.024f, 0.008f, 0.050f),
                  apex::Vec3(0.14f, 0.15f, 0.17f), apex::Texture::Metal);
    magazine_ = part(apex::Mesh::Box, kEye, apex::Vec3(0.032f, 0.010f, 0.052f),
                     apex::Vec3(0.12f, 0.13f, 0.15f), apex::Texture::Metal);
    sight_ = part(apex::Mesh::Box, kEye, apex::Vec3(0.008f, 0.010f, 0.010f),
                  apex::Vec3(0.85f, 0.75f, 0.30f), apex::Texture::White);
    rearSight_ = part(apex::Mesh::Box, kEye, apex::Vec3(0.026f, 0.010f, 0.012f),
                      apex::Vec3(0.20f, 0.21f, 0.24f), apex::Texture::Metal);
    flash_ = part(apex::Mesh::Box, kEye, apex::Vec3(0.0f),
                  apex::Vec3(1.0f, 0.85f, 0.35f), apex::Texture::White);

}

void AimTrainer::updateWeapon(apex::Engine &engine, const Basis &basis) noexcept
{
    apex::World &world = engine.world();

    const apex::Vec3 root = kEye + basis.forward * 0.52f + basis.right * 0.19f -
                            basis.up * 0.20f;

    // The slide points along the view axis: rotationY then rotationX match the
    // camera basis used to build `forward`.
    // The slide cycles: back 3.2 cm, then forward, in 70 ms. The frame, the grip
    // and the muzzle stay put, the way they do on a real pistol.
    if (slideTimer_ > 0.0f) {
        slideTimer_ -= engine.frameMs() * 0.001f;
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

    // Slide: 20 cm long, its bottom on the frame, its top 11 cm above the root.
    world.setPosition(slide_, root + basis.forward * (0.145f + slideOffset) +
                                  basis.up * 0.090f);
    world.setRotationY(slide_, look_.yaw);
    world.setRotationX(slide_, look_.pitch);

    // Frame under the slide: it carries the trigger guard and the grip.
    world.setPosition(frame_, root + basis.forward * 0.130f + basis.up * 0.055f);
    world.setRotationY(frame_, look_.yaw);
    world.setRotationX(frame_, look_.pitch);

    // Muzzle: flush with the front face of the slide, not 10 cm proud.
    world.setPosition(barrel_, root + basis.forward * 0.246f + basis.up * 0.090f);
    world.setRotationY(barrel_, look_.yaw);
    world.setRotationX(barrel_, look_.pitch);

    // The grip starts inside the frame and leans back 20 degrees.
    world.setPosition(grip_, root + basis.forward * 0.055f - basis.up * 0.005f);
    world.setRotationY(grip_, look_.yaw);
    world.setRotationX(grip_, look_.pitch + 0.30f);

    // Trigger guard, under the front of the frame.
    world.setPosition(guard_, root + basis.forward * 0.115f + basis.up * 0.028f);
    world.setRotationY(guard_, look_.yaw);
    world.setRotationX(guard_, look_.pitch);

    // Magazine floor plate, on the bottom face of the grip. The grip leans back
    // 20 degrees, so the plate sits 1.5 cm forward of the grip centre.
    world.setPosition(magazine_, root + basis.forward * 0.070f - basis.up * 0.055f);
    world.setRotationY(magazine_, look_.yaw);
    world.setRotationX(magazine_, look_.pitch + 0.30f);

    // Front and rear sights, both on the slide, so they move with it.
    world.setPosition(sight_, root + basis.forward * (0.225f + slideOffset) +
                                  basis.up * 0.115f);
    world.setRotationY(sight_, look_.yaw);
    world.setRotationX(sight_, look_.pitch);

    world.setPosition(rearSight_, root + basis.forward * (0.055f + slideOffset) +
                                      basis.up * 0.115f);
    world.setRotationY(rearSight_, look_.yaw);
    world.setRotationX(rearSight_, look_.pitch);

    // Muzzle flash: the box is scaled up for a few frames after a shot.
    if (flashTimer_ > 0.0f) {
        flashTimer_ -= engine.frameMs() * 0.001f;
        world.setPosition(flash_, root + basis.forward * 0.30f + basis.up * 0.090f);
        world.setScale(flash_, apex::Vec3(0.16f));
        world.setRotationY(flash_, look_.yaw + flashTimer_ * 40.0f);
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

    const apex::Vec3 bullseyePosition = target.position + apex::Vec3(0.0f, 0.0f,
                                                                     target.radius * 0.72f);

    apex::World &world = engine.world();
    if (target.ball == apex::World::kInvalidEntity) {
        target.ball = world.spawn(apex::Mesh::Sphere, target.position,
                                  apex::Vec3(target.radius * 2.0f));
        world.setTexture(target.ball, apex::Texture::White);
        world.setColor(target.ball, apex::Vec3(0.88f, 0.16f, 0.13f));

        target.bullseye = world.spawn(apex::Mesh::Sphere, bullseyePosition,
                                      apex::Vec3(target.radius * 0.9f));
        world.setTexture(target.bullseye, apex::Texture::White);
        world.setColor(target.bullseye, apex::Vec3(0.96f, 0.95f, 0.90f));
    } else {
        world.setPosition(target.ball, target.position);
        world.setScale(target.ball, apex::Vec3(target.radius * 2.0f));
        world.setPosition(target.bullseye, bullseyePosition);
        world.setScale(target.bullseye, apex::Vec3(target.radius * 0.9f));
    }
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

void AimTrainer::onOverlay(apex::Engine &engine) noexcept
{
    // Input is read once per drawn frame and used by the fixed step.
    const apex::Vec2 delta = engine.mouseDelta();
    pendingLookX_ += delta.x;
    pendingLookY_ += delta.y;
    if (engine.mouseClicked(apex::MouseButton::Left)) {
        clicked_ = true;
    }
}

void AimTrainer::onStart(apex::Engine &engine) noexcept
{
    engine.setClearColor(apex::Vec3(0.13f, 0.15f, 0.19f));
    engine.camera().setPerspective(70.0f);
    engine.setMouseCaptured(true);

    apex::World &world = engine.world();

    // Range: asphalt floor, brick back wall, concrete side walls.
    const apex::u32 floor = world.spawn(apex::Mesh::Quad, apex::Vec3(0.0f, 0.0f, -12.0f),
                                        apex::Vec3(70.0f, 1.0f, 70.0f));
    world.setTexture(floor, apex::Texture::Asphalt);
    world.setColor(floor, apex::Vec3(0.85f, 0.85f, 0.88f));

    const apex::u32 backWall = world.spawn(apex::Mesh::Box, apex::Vec3(0.0f, 6.0f, -36.0f),
                                           apex::Vec3(46.0f, 12.0f, 0.8f));
    world.setTexture(backWall, apex::Texture::Brick);
    world.setColor(backWall, apex::Vec3(0.95f, 0.90f, 0.85f));

    for (int side = -1; side <= 1; side += 2) {
        const apex::u32 wall = world.spawn(
            apex::Mesh::Box, apex::Vec3(static_cast<apex::f32>(side) * 22.0f, 4.0f, -14.0f),
            apex::Vec3(0.8f, 8.0f, 46.0f));
        world.setTexture(wall, apex::Texture::Metal);
        world.setColor(wall, apex::Vec3(0.55f, 0.57f, 0.60f));
    }

    for (apex::u32 i = 0; i < kTargetCount; ++i) {
        targets_[i] = Target{};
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

    look_.move(pendingLookX_, pendingLookY_, kSensitivity);
    pendingLookX_ = 0.0f;
    pendingLookY_ = 0.0f;

    const Basis basis = cameraBasis(look_.yaw, look_.pitch);
    engine.camera().lookFrom(kEye, kEye + basis.forward);
    updateWeapon(engine, basis);

    if (!justGrabbed && clicked) {
        ++shots_;
        apex::f32 bestDistance = 1.0e30f;
        apex::u32 bestIndex = kTargetCount;

        for (apex::u32 i = 0; i < kTargetCount; ++i) {
            const apex::Vec3 toTarget = targets_[i].position - kEye;
            const apex::f32 distance = apex::length(toTarget);
            if (distance < 0.5f) {
                continue;
            }
            const apex::f32 cosAngle = apex::dot(toTarget / distance, basis.forward);
            const apex::f32 angularRadius = std::atan(targets_[i].radius / distance);
            if (cosAngle > std::cos(angularRadius) && distance < bestDistance) {
                bestDistance = distance;
                bestIndex = i;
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
