// ApexAimTrainer: first-person aim trainer written with the public API.
//
// Mouse look (cursor captured), click to shoot, six targets that respawn on a
// hit, a 60 second session and a status line in the title bar.
// Click to shoot, R to restart the session, Escape to quit.

#include <cmath>
#include <cstdio>

#include <glm/geometric.hpp>

#include "apex/ApexCore.h"

namespace {

constexpr apex::u32 kEntityCapacity = 32;
constexpr apex::u32 kTargetCount = 6;
constexpr apex::f32 kSensitivity = 0.0022f;
constexpr apex::f32 kSessionSeconds = 60.0f;
constexpr glm::vec3 kEye(0.0f, 1.7f, 0.0f);

// Deterministic spread, same positions on every run.
apex::f32 hash01(apex::u32 index, apex::u32 salt) noexcept
{
    apex::u32 x = index * 747796405u + salt * 2891336453u;
    x ^= x >> 16;
    x *= 2246822519u;
    x ^= x >> 13;
    x *= 3266489917u;
    x ^= x >> 16;
    return static_cast<apex::f32>(x & 0x00FFFFFFu) / static_cast<apex::f32>(0x01000000u);
}

struct Target {
    glm::vec3 position{0.0f};
    apex::f32 radius = 0.5f;
    apex::u32 entity = apex::World::kInvalidEntity;
};

class AimTrainer final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override;
    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override;

private:
    void placeTarget(apex::Engine &engine, apex::u32 index) noexcept;
    void restart(apex::Engine &engine) noexcept;
    void updateStatus(apex::Engine &engine) noexcept;
    [[nodiscard]] glm::vec3 forward() const noexcept;

    apex::f32 yaw_ = 0.0f;
    apex::f32 pitch_ = 0.0f;
    apex::f32 time_ = 0.0f;
    apex::u32 score_ = 0;
    apex::u32 hits_ = 0;
    apex::u32 shots_ = 0;
    apex::u32 best_ = 0;
    apex::u32 spawnCounter_ = 0;

    Target targets_[kTargetCount]{};
    apex::u32 crosshair_ = apex::World::kInvalidEntity;
    char status_[96]{};
};

glm::vec3 AimTrainer::forward() const noexcept
{
    const apex::f32 cp = std::cos(pitch_);
    return glm::vec3(std::sin(yaw_) * cp, std::sin(pitch_), -std::cos(yaw_) * cp);
}

void AimTrainer::placeTarget(apex::Engine &engine, apex::u32 index) noexcept
{
    Target &target = targets_[index];
    const apex::u32 seed = spawnCounter_++;

    // Always in front of the player: z between -12 and -30.
    target.position = glm::vec3(-14.0f + 28.0f * hash01(seed, 1u),
                                0.6f + 7.0f * hash01(seed, 2u),
                                -12.0f - 18.0f * hash01(seed, 3u));
    target.radius = 0.40f + 0.45f * hash01(seed, 4u);

    apex::World &world = engine.world();
    if (target.entity == apex::World::kInvalidEntity) {
        target.entity = world.spawn(target.position, glm::vec3(target.radius * 2.0f));
    } else {
        world.setPosition(target.entity, target.position);
        world.setScale(target.entity, glm::vec3(target.radius * 2.0f));
    }

    // Each target gets its own colour so a hit is easy to confirm.
    const apex::f32 r = 0.35f + 0.65f * hash01(seed, 5u);
    const apex::f32 g = 0.35f + 0.65f * hash01(seed, 6u);
    const apex::f32 b = 0.65f + 0.35f * hash01(seed, 7u);
    world.setColor(target.entity, glm::vec3(r, g, b));
}

void AimTrainer::restart(apex::Engine &engine) noexcept
{
    time_ = 0.0f;
    score_ = 0;
    hits_ = 0;
    shots_ = 0;
    yaw_ = 0.0f;
    pitch_ = 0.0f;
    for (apex::u32 i = 0; i < kTargetCount; ++i) {
        placeTarget(engine, i);
    }
}

void AimTrainer::updateStatus(apex::Engine &engine) noexcept
{
    const apex::u32 accuracy = shots_ > 0 ? (hits_ * 100u) / shots_ : 0u;
    std::snprintf(status_, sizeof(status_),
                  "Score: %u | Precision: %u%% | Temps: %u s | Record: %u",
                  static_cast<unsigned>(score_), static_cast<unsigned>(accuracy),
                  static_cast<unsigned>(time_), static_cast<unsigned>(best_));
    engine.setStatus(status_);
}

void AimTrainer::onStart(apex::Engine &engine) noexcept
{
    engine.setGridVisible(false);
    engine.setClearColor(glm::vec3(0.035f, 0.045f, 0.075f));
    engine.camera().setPerspective(70.0f);
    engine.setMouseCaptured(true);

    apex::World &world = engine.world();

    for (apex::u32 i = 0; i < kTargetCount; ++i) {
        targets_[i] = Target{};
        placeTarget(engine, i);
    }

    // The crosshair is a tiny box planted in front of the eye: it always sits
    // on the aim axis, so no UI library is needed.
    crosshair_ = world.spawn(glm::vec3(0.0f, 0.0f, -0.7f), glm::vec3(0.012f));
    world.setColor(crosshair_, glm::vec3(1.0f, 0.95f, 0.6f));
}

void AimTrainer::onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept
{
    apex::World &world = engine.world();

    if (engine.isKeyDown(apex::Key::R)) {
        restart(engine);
    }

    // ---- Mouse look: pixels to radians, pitch clamped so the view never flips.
    const glm::vec2 delta = engine.mouseDelta();
    yaw_ += delta.x * kSensitivity;
    pitch_ -= delta.y * kSensitivity;
    const apex::f32 pitchLimit = 1.35f;
    pitch_ = pitch_ < -pitchLimit ? -pitchLimit : (pitch_ > pitchLimit ? pitchLimit : pitch_);

    const glm::vec3 aim = forward();
    engine.camera().lookFrom(kEye, kEye + aim);

    // Crosshair kept 0.7 m in front of the eye.
    world.setPosition(crosshair_, kEye + aim * 0.7f);

    // ---- Shooting: the closest target whose angular radius contains the aim.
    if (engine.mouseClicked(apex::MouseButton::Left)) {
        ++shots_;
        apex::f32 bestDistance = 1.0e30f;
        apex::u32 bestIndex = kTargetCount;

        for (apex::u32 i = 0; i < kTargetCount; ++i) {
            const glm::vec3 toTarget = targets_[i].position - kEye;
            const apex::f32 distance = glm::length(toTarget);
            if (distance < 0.5f) {
                continue;
            }
            const apex::f32 cosAngle = glm::dot(toTarget / distance, aim);
            const apex::f32 angularRadius = std::atan(targets_[i].radius / distance);
            if (cosAngle > std::cos(angularRadius) && distance < bestDistance) {
                bestDistance = distance;
                bestIndex = i;
            }
        }

        if (bestIndex < kTargetCount) {
            ++hits_;
            ++score_;
            placeTarget(engine, bestIndex);
        }
    }

    // ---- 60 second session.
    time_ += dt;
    if (time_ >= kSessionSeconds) {
        if (score_ > best_) {
            best_ = score_;
        }
        time_ = 0.0f;
        score_ = 0;
        hits_ = 0;
        shots_ = 0;
    }

    updateStatus(engine);
}

} // namespace

int main()
{
    apex::Config config;
    config.title = "ApexCore | Aim Trainer";
    config.width = 1280;
    config.height = 720;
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
