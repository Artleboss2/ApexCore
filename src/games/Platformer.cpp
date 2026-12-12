// ApexPlatformer: 2D side-scrolling platformer written with the public API.
//
// The whole game is this file: a camera in orthographic mode, boxes for the
// platforms, an axis-aligned collision solver and a fixed-step player physics.
// A/D or arrows to run, Space to jump, R to restart.

#include <cmath>
#include <cstdio>

#include "apex/ApexCore.h"

namespace {

constexpr apex::u32 kEntityCapacity = 160;
constexpr apex::f32 kGravity = 34.0f;
constexpr apex::f32 kMoveSpeed = 8.5f;
constexpr apex::f32 kJumpSpeed = 12.5f;
constexpr apex::f32 kHalfWidth = 0.45f;
constexpr apex::f32 kHalfHeight = 0.70f;
constexpr apex::f32 kStartX = 0.0f;

// Solids of the level: centre + full size, in world units.
struct Solid {
    apex::f32 x;
    apex::f32 y;
    apex::f32 sx;
    apex::f32 sy;
};

constexpr Solid kSolids[] = {
    {40.0f, -0.5f, 100.0f, 1.0f}, // ground, from x = -10 to x = 90
    {10.0f, 2.5f, 6.0f, 0.6f},
    {18.0f, 4.0f, 5.0f, 0.6f},
    {27.0f, 2.0f, 4.0f, 0.6f},
    {35.0f, 5.0f, 6.0f, 0.6f},
    {46.0f, 3.0f, 5.0f, 0.6f},
    {57.0f, 5.5f, 6.0f, 0.6f},
    {68.0f, 2.5f, 5.0f, 0.6f},
    {76.0f, 4.5f, 6.0f, 0.6f},
};
constexpr apex::u32 kSolidCount = sizeof(kSolids) / sizeof(kSolids[0]);

struct Coin {
    apex::f32 x;
    apex::f32 y;
    bool taken;
};

constexpr apex::u32 kCoinCount = 9;

constexpr Coin kCoinLayout[kCoinCount] = {
    {10.0f, 3.6f, false}, {18.0f, 5.1f, false}, {27.0f, 3.1f, false},
    {35.0f, 6.1f, false}, {46.0f, 4.1f, false}, {57.0f, 6.6f, false},
    {68.0f, 3.6f, false}, {76.0f, 5.6f, false}, {86.0f, 1.6f, false},
};

apex::f32 clampf(apex::f32 v, apex::f32 lo, apex::f32 hi) noexcept
{
    return v < lo ? lo : (v > hi ? hi : v);
}

class Platformer final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override;
    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override;

private:
    void restart(apex::Engine &engine) noexcept;
    void updateStatus(apex::Engine &engine) noexcept;
    void resolveHorizontal() noexcept;
    void resolveVertical() noexcept;

    apex::f32 x_ = kStartX;
    apex::f32 y_ = 1.2f;
    apex::f32 velocityX_ = 0.0f;
    apex::f32 velocityY_ = 0.0f;
    apex::f32 cameraX_ = 0.0f;
    bool onGround_ = false;
    bool won_ = false;
    apex::u32 jumps_ = 0;
    apex::u32 collected_ = 0;

    apex::u32 player_ = apex::World::kInvalidEntity;
    apex::u32 coinEntity_[kCoinCount]{};
    Coin coins_[kCoinCount]{};
    char status_[80]{};
};

void Platformer::onStart(apex::Engine &engine) noexcept
{
    engine.setGridVisible(false);
    engine.setClearColor(glm::vec3(0.42f, 0.66f, 0.90f)); // sky
    engine.camera().setOrthographic(9.0f);

    apex::World &world = engine.world();

    // Level geometry.
    for (apex::u32 i = 0; i < kSolidCount; ++i) {
        const Solid &solid = kSolids[i];
        const apex::u32 index = world.spawn(
            glm::vec3(solid.x, solid.y, 0.0f), glm::vec3(solid.sx, solid.sy, 1.0f));
        if (index == apex::World::kInvalidEntity) {
            break;
        }
        // Ground and platforms get different colours so the depth reads fast.
        world.setColor(index, i == 0 ? glm::vec3(0.25f, 0.52f, 0.28f)
                                     : glm::vec3(0.38f, 0.46f, 0.62f));
    }

    // Coins, in front of the platforms so they are never hidden. The layout is
    // copied into a mutable array: the game state changes, the template does not.
    for (apex::u32 i = 0; i < kCoinCount; ++i) {
        coins_[i] = kCoinLayout[i];
        coinEntity_[i] = world.spawn(glm::vec3(coins_[i].x, coins_[i].y, 0.6f),
                                     glm::vec3(0.45f, 0.45f, 0.45f));
        world.setColor(coinEntity_[i], glm::vec3(1.0f, 0.80f, 0.18f));
    }

    // Decorative clouds: no collision, just depth in the background.
    const apex::f32 cloudX[4] = {6.0f, 24.0f, 48.0f, 72.0f};
    for (apex::u32 i = 0; i < 4; ++i) {
        const apex::u32 index = world.spawn(glm::vec3(cloudX[i], 11.0f + 0.6f * static_cast<apex::f32>(i % 2), -2.0f),
                                            glm::vec3(5.0f, 0.7f, 1.0f));
        world.setColor(index, glm::vec3(0.92f, 0.95f, 1.0f));
    }

    // Goal flag.
    const apex::u32 flag = world.spawn(glm::vec3(86.0f, 1.3f, 0.2f),
                                       glm::vec3(0.25f, 2.6f, 0.4f));
    world.setColor(flag, glm::vec3(0.95f, 0.86f, 0.25f));

    // Player.
    player_ = world.spawn(glm::vec3(x_, y_, 0.8f),
                          glm::vec3(kHalfWidth * 2.0f, kHalfHeight * 2.0f, 0.8f));
    world.setColor(player_, glm::vec3(0.90f, 0.24f, 0.20f));

    restart(engine);
}

void Platformer::restart(apex::Engine &engine) noexcept
{
    x_ = kStartX;
    y_ = 1.2f;
    velocityX_ = 0.0f;
    velocityY_ = 0.0f;
    onGround_ = false;
    won_ = false;
    cameraX_ = x_;
    collected_ = 0;
    jumps_ = 0;

    // The coins come back with the level.
    apex::World &world = engine.world();
    for (apex::u32 i = 0; i < kCoinCount; ++i) {
        coins_[i].taken = false;
        if (coinEntity_[i] != apex::World::kInvalidEntity) {
            world.setPosition(coinEntity_[i], glm::vec3(coins_[i].x, coins_[i].y, 0.6f));
        }
    }
}

void Platformer::updateStatus(apex::Engine &engine) noexcept
{
    std::snprintf(status_, sizeof(status_), "Pieces: %u/%u | Distance: %d m | Sauts: %u%s",
                  static_cast<unsigned>(collected_), static_cast<unsigned>(kCoinCount),
                  static_cast<int>(x_), static_cast<unsigned>(jumps_),
                  won_ ? " | GAGNE !" : "");
    engine.setStatus(status_);
}

void Platformer::resolveHorizontal() noexcept
{
    for (apex::u32 i = 0; i < kSolidCount; ++i) {
        const Solid &solid = kSolids[i];
        const apex::f32 dx = kHalfWidth + solid.sx * 0.5f;
        const apex::f32 dy = kHalfHeight + solid.sy * 0.5f;
        if (std::fabs(x_ - solid.x) < dx && std::fabs(y_ - solid.y) < dy) {
            if (velocityX_ > 0.0f) {
                x_ = solid.x - dx;
            } else if (velocityX_ < 0.0f) {
                x_ = solid.x + dx;
            }
            velocityX_ = 0.0f;
        }
    }
}

void Platformer::resolveVertical() noexcept
{
    onGround_ = false;
    for (apex::u32 i = 0; i < kSolidCount; ++i) {
        const Solid &solid = kSolids[i];
        const apex::f32 dx = kHalfWidth + solid.sx * 0.5f;
        const apex::f32 dy = kHalfHeight + solid.sy * 0.5f;
        if (std::fabs(x_ - solid.x) < dx && std::fabs(y_ - solid.y) < dy) {
            if (velocityY_ <= 0.0f) {
                y_ = solid.y + dy; // landed on top
                onGround_ = true;
            } else {
                y_ = solid.y - dy; // hit the underside
            }
            velocityY_ = 0.0f;
        }
    }
}

void Platformer::onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept
{
    apex::World &world = engine.world();

    if (engine.isKeyDown(apex::Key::R)) {
        restart(engine);
    }

    // ---- Horizontal movement: accelerate toward the wanted speed.
    apex::f32 wanted = 0.0f;
    if (engine.isKeyDown(apex::Key::A) || engine.isKeyDown(apex::Key::Left)) {
        wanted -= kMoveSpeed;
    }
    if (engine.isKeyDown(apex::Key::D) || engine.isKeyDown(apex::Key::Right)) {
        wanted += kMoveSpeed;
    }
    const apex::f32 acceleration = (onGround_ ? 70.0f : 35.0f) * dt;
    const apex::f32 delta = wanted - velocityX_;
    velocityX_ += clampf(delta, -acceleration, acceleration);

    // ---- Jump.
    if (engine.isKeyDown(apex::Key::Space) && onGround_) {
        velocityY_ = kJumpSpeed;
        onGround_ = false;
        ++jumps_;
    }

    // ---- Gravity, then move and resolve one axis at a time.
    velocityY_ -= kGravity * dt;

    x_ += velocityX_ * dt;
    resolveHorizontal();
    y_ += velocityY_ * dt;
    resolveVertical();

    // ---- Fell out of the level: respawn at the start, keep the coins.
    if (y_ < -30.0f) {
        x_ = kStartX;
        y_ = 1.2f;
        velocityX_ = 0.0f;
        velocityY_ = 0.0f;
    }

    // ---- Coins.
    for (apex::u32 i = 0; i < kCoinCount; ++i) {
        if (coins_[i].taken || coinEntity_[i] == apex::World::kInvalidEntity) {
            continue;
        }
        if (std::fabs(x_ - coins_[i].x) < 0.85f && std::fabs(y_ - coins_[i].y) < 0.9f) {
            coins_[i].taken = true;
            ++collected_;
            world.setPosition(coinEntity_[i], glm::vec3(0.0f, -200.0f, 0.0f));
        }
    }

    // ---- Goal.
    if (x_ > 84.5f) {
        won_ = true;
    }

    // ---- Player transform and camera follow.
    world.setPosition(player_, glm::vec3(x_, y_, 0.8f));
    // The player box tilts a little with speed: cheap sense of motion.
    world.setRotationY(player_, -velocityX_ * 0.02f);

    cameraX_ = clampf(x_, -2.0f, 76.0f);
    engine.camera().lookFrom(glm::vec3(cameraX_, 6.0f, 20.0f),
                             glm::vec3(cameraX_, 6.0f, 0.0f));

    updateStatus(engine);
}

} // namespace

int main()
{
    apex::Config config;
    config.title = "ApexCore | Platformer";
    config.width = 1280;
    config.height = 720;
    config.entityCapacity = kEntityCapacity;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }

    Platformer game;
    const bool ran = engine.run(game);
    engine.shutdown();
    return ran ? 0 : 1;
}
