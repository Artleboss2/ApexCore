// ApexPlatformer: 2D side-scrolling platformer written with the public API.
//
// The character is built from textured boxes (body, head, cap, arms, legs), the
// level uses brick platforms and a grass ground, and the camera is
// orthographic. A/D or arrows to run, Space to jump, R to restart.

#include <cmath>
#include <cstdio>

#include "apex/ApexCore.h"

namespace {

constexpr apex::u32 kEntityCapacity = 256;
constexpr apex::f32 kGravity = 34.0f;
constexpr apex::f32 kMoveSpeed = 8.5f;
constexpr apex::f32 kJumpSpeed = 12.5f;
constexpr apex::f32 kHalfWidth = 0.45f;
constexpr apex::f32 kHalfHeight = 0.75f;
constexpr apex::f32 kStartX = 0.0f;
constexpr apex::u32 kCoinCount = 9;
// Jump aids: a press counts for 0.12 s and the ground stays valid 0.10 s after
// the edge, so a jump taken just before landing is not lost. Releasing Space
// early rises less, because gravity is stronger while the key is up.
constexpr apex::f32 kCoyoteSeconds = 0.10f;
constexpr apex::f32 kJumpBufferSeconds = 0.12f;
constexpr apex::f32 kJumpCutGravity = 2.2f;

struct Solid {
    apex::f32 x;
    apex::f32 y;
    apex::f32 sx;
    apex::f32 sy;
};

constexpr Solid kSolids[] = {
    {40.0f, -0.5f, 100.0f, 1.0f}, // ground, x = -10..90
    {10.0f, 2.5f, 6.0f, 0.7f},
    {18.0f, 4.0f, 5.0f, 0.7f},
    {27.0f, 2.0f, 4.0f, 0.7f},
    {35.0f, 5.0f, 6.0f, 0.7f},
    {46.0f, 3.0f, 5.0f, 0.7f},
    {57.0f, 5.5f, 6.0f, 0.7f},
    {68.0f, 2.5f, 5.0f, 0.7f},
    {76.0f, 4.5f, 6.0f, 0.7f},
};
constexpr apex::u32 kSolidCount = sizeof(kSolids) / sizeof(kSolids[0]);

struct Coin {
    apex::f32 x;
    apex::f32 y;
    bool taken;
};

constexpr Coin kCoinLayout[kCoinCount] = {
    {10.0f, 3.6f, false}, {18.0f, 5.1f, false}, {27.0f, 3.1f, false},
    {35.0f, 6.1f, false}, {46.0f, 4.1f, false}, {57.0f, 6.6f, false},
    {68.0f, 3.6f, false}, {76.0f, 5.6f, false}, {86.0f, 1.6f, false},
};

class Platformer final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override;
    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override;

private:
    void restart(apex::Engine &engine) noexcept;
    void updateCharacter(apex::Engine &engine) noexcept;
    void resolveHorizontal() noexcept;
    void resolveVertical() noexcept;
    void updateStatus(apex::Engine &engine) noexcept;

    apex::f32 x_ = kStartX;
    apex::f32 y_ = 1.2f;
    apex::f32 velocityX_ = 0.0f;
    apex::f32 velocityY_ = 0.0f;
    apex::f32 cameraX_ = 0.0f;
    apex::f32 runTime_ = 0.0f;
    bool onGround_ = false;
    bool won_ = false;
    apex::u32 jumps_ = 0;
    apex::u32 collected_ = 0;
    apex::f32 clock_ = 0.0f;
    apex::f32 bestTime_ = 0.0f;
    apex::f32 coyoteTimer_ = 0.0f;
    apex::f32 jumpBuffer_ = 0.0f;
    bool spaceWasDown_ = false;

    apex::u32 body_ = apex::World::kInvalidEntity;
    apex::u32 head_ = apex::World::kInvalidEntity;
    apex::u32 cap_ = apex::World::kInvalidEntity;
    apex::u32 armLeft_ = apex::World::kInvalidEntity;
    apex::u32 armRight_ = apex::World::kInvalidEntity;
    apex::u32 legLeft_ = apex::World::kInvalidEntity;
    apex::u32 legRight_ = apex::World::kInvalidEntity;

    apex::u32 coinEntity_[kCoinCount]{};
    Coin coins_[kCoinCount]{};
    char status_[80]{};
};

void Platformer::onStart(apex::Engine &engine) noexcept
{
    engine.setClearColor(apex::Vec3(0.46f, 0.70f, 0.93f)); // sky
    engine.camera().setOrthographic(7.0f);

    apex::World &world = engine.world();

    // Level: grass ground, brick platforms.
    for (apex::u32 i = 0; i < kSolidCount; ++i) {
        const Solid &solid = kSolids[i];
        const apex::u32 index = world.spawn(
            apex::Mesh::Box, apex::Vec3(solid.x, solid.y, 0.0f),
            apex::Vec3(solid.sx, solid.sy, 1.6f));
        if (index == apex::World::kInvalidEntity) {
            break;
        }
        world.setTexture(index, i == 0 ? apex::Texture::Grass : apex::Texture::Brick);
        world.setColor(index, i == 0 ? apex::Vec3(0.85f, 0.95f, 0.85f)
                                     : apex::Vec3(1.0f, 1.0f, 1.0f));
    }

    // Coins: thin cylinders facing the camera (axis along Z).
    for (apex::u32 i = 0; i < kCoinCount; ++i) {
        coins_[i] = kCoinLayout[i];
        coinEntity_[i] = world.spawn(apex::Mesh::Cylinder,
                                     apex::Vec3(coins_[i].x, coins_[i].y, 0.7f),
                                     apex::Vec3(0.42f, 0.10f, 0.42f));
        world.setTexture(coinEntity_[i], apex::Texture::Metal);
        world.setColor(coinEntity_[i], apex::Vec3(1.0f, 0.82f, 0.18f));
        world.setRotationX(coinEntity_[i], apex::kPi * 0.5f);
    }

    // Goal flag: pole plus banner.
    const apex::u32 pole = world.spawn(apex::Mesh::Cylinder,
                                       apex::Vec3(86.0f, 1.6f, 0.1f),
                                       apex::Vec3(0.16f, 3.2f, 0.16f));
    world.setColor(pole, apex::Vec3(0.85f, 0.85f, 0.88f));
    const apex::u32 banner = world.spawn(apex::Mesh::Box,
                                         apex::Vec3(86.7f, 2.6f, 0.1f),
                                         apex::Vec3(1.3f, 0.8f, 0.08f));
    world.setColor(banner, apex::Vec3(0.90f, 0.22f, 0.20f));

    // Character, built from seven boxes.
    body_ = world.spawn(apex::Mesh::Box, apex::Vec3(x_, y_, 0.9f), apex::Vec3(0.78f, 0.70f, 0.62f));
    world.setColor(body_, apex::Vec3(0.18f, 0.36f, 0.78f));
    head_ = world.spawn(apex::Mesh::Box, apex::Vec3(x_, y_ + 0.62f, 0.9f), apex::Vec3(0.58f, 0.52f, 0.55f));
    world.setTexture(head_, apex::Texture::Wood);
    world.setColor(head_, apex::Vec3(1.0f, 0.84f, 0.68f));
    cap_ = world.spawn(apex::Mesh::Box, apex::Vec3(x_, y_ + 0.93f, 0.9f), apex::Vec3(0.64f, 0.16f, 0.60f));
    world.setColor(cap_, apex::Vec3(0.86f, 0.20f, 0.18f));
    armLeft_ = world.spawn(apex::Mesh::Box, apex::Vec3(x_ - 0.50f, y_ - 0.02f, 0.9f),
                           apex::Vec3(0.18f, 0.52f, 0.45f));
    world.setColor(armLeft_, apex::Vec3(1.0f, 0.84f, 0.68f));
    armRight_ = world.spawn(apex::Mesh::Box, apex::Vec3(x_ + 0.50f, y_ - 0.02f, 0.9f),
                            apex::Vec3(0.18f, 0.52f, 0.45f));
    world.setColor(armRight_, apex::Vec3(1.0f, 0.84f, 0.68f));
    legLeft_ = world.spawn(apex::Mesh::Box, apex::Vec3(x_ - 0.20f, y_ - 0.68f, 0.9f),
                           apex::Vec3(0.28f, 0.55f, 0.55f));
    world.setColor(legLeft_, apex::Vec3(0.22f, 0.26f, 0.42f));
    legRight_ = world.spawn(apex::Mesh::Box, apex::Vec3(x_ + 0.20f, y_ - 0.68f, 0.9f),
                            apex::Vec3(0.28f, 0.55f, 0.55f));
    world.setColor(legRight_, apex::Vec3(0.22f, 0.26f, 0.42f));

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
    collected_ = 0;
    jumps_ = 0;
    runTime_ = 0.0f;
    clock_ = 0.0f;
    coyoteTimer_ = 0.0f;
    jumpBuffer_ = 0.0f;
    spaceWasDown_ = false;
    cameraX_ = x_;

    apex::World &world = engine.world();
    for (apex::u32 i = 0; i < kCoinCount; ++i) {
        coins_[i].taken = false;
        if (coinEntity_[i] != apex::World::kInvalidEntity) {
            world.setPosition(coinEntity_[i], apex::Vec3(coins_[i].x, coins_[i].y, 0.7f));
            world.setScale(coinEntity_[i], apex::Vec3(0.42f, 0.10f, 0.42f));
        }
    }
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
                y_ = solid.y + dy;
                onGround_ = true;
            } else {
                y_ = solid.y - dy;
            }
            velocityY_ = 0.0f;
        }
    }
}

void Platformer::updateCharacter(apex::Engine &engine) noexcept
{
    apex::World &world = engine.world();

    // Legs swing while running, arms follow: a cheap run cycle made of rotation.
    const apex::f32 swing = std::sin(runTime_ * 12.0f) * (onGround_ ? 0.55f : 0.15f);

    world.setPosition(body_, apex::Vec3(x_, y_, 0.9f));
    world.setPosition(head_, apex::Vec3(x_, y_ + 0.62f, 0.9f));
    world.setPosition(cap_, apex::Vec3(x_, y_ + 0.93f, 0.9f));
    world.setPosition(armLeft_, apex::Vec3(x_ - 0.50f, y_ - 0.02f, 0.9f));
    world.setPosition(armRight_, apex::Vec3(x_ + 0.50f, y_ - 0.02f, 0.9f));
    world.setPosition(legLeft_, apex::Vec3(x_ - 0.20f, y_ - 0.68f, 0.9f));
    world.setPosition(legRight_, apex::Vec3(x_ + 0.20f, y_ - 0.68f, 0.9f));

    world.setRotationX(armLeft_, swing);
    world.setRotationX(armRight_, -swing);
    world.setRotationX(legLeft_, -swing);
    world.setRotationX(legRight_, swing);
}

void Platformer::updateStatus(apex::Engine &engine) noexcept
{
    std::snprintf(status_, sizeof(status_),
                  "Pieces: %u/%u | Temps: %.1f s | Record: %.1f s | Sauts: %u%s",
                  static_cast<unsigned>(collected_), static_cast<unsigned>(kCoinCount),
                  static_cast<double>(clock_), static_cast<double>(bestTime_),
                  static_cast<unsigned>(jumps_), won_ ? " | GAGNE !" : "");
    engine.setStatus(status_);
}

void Platformer::onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept
{
    apex::World &world = engine.world();

    if (engine.isKeyDown(apex::Key::R)) {
        restart(engine);
    }

    apex::f32 wanted = 0.0f;
    if (engine.isKeyDown(apex::Key::A) || engine.isKeyDown(apex::Key::Left)) {
        wanted -= kMoveSpeed;
    }
    if (engine.isKeyDown(apex::Key::D) || engine.isKeyDown(apex::Key::Right)) {
        wanted += kMoveSpeed;
    }
    const apex::f32 acceleration = (onGround_ ? 70.0f : 35.0f) * dt;
    const apex::f32 delta = wanted - velocityX_;
    velocityX_ += apex::clampf(delta, -acceleration, acceleration);

    // A press fills a short buffer and the ground stays valid a little after
    // the edge: a jump asked just before landing still happens.
    const bool spaceDown = engine.isKeyDown(apex::Key::Space);
    if (spaceDown && !spaceWasDown_) {
        jumpBuffer_ = kJumpBufferSeconds;
    } else {
        jumpBuffer_ = apex::clampf(jumpBuffer_ - dt, 0.0f, kJumpBufferSeconds);
    }
    spaceWasDown_ = spaceDown;

    coyoteTimer_ = onGround_ ? kCoyoteSeconds
                             : apex::clampf(coyoteTimer_ - dt, 0.0f, kCoyoteSeconds);

    if (jumpBuffer_ > 0.0f && coyoteTimer_ > 0.0f) {
        velocityY_ = kJumpSpeed;
        onGround_ = false;
        coyoteTimer_ = 0.0f;
        jumpBuffer_ = 0.0f;
        ++jumps_;
    }

    const apex::f32 gravityScale = (velocityY_ > 0.0f && !spaceDown) ? kJumpCutGravity : 1.0f;
    velocityY_ -= kGravity * gravityScale * dt;

    x_ += velocityX_ * dt;
    resolveHorizontal();
    y_ += velocityY_ * dt;
    resolveVertical();

    runTime_ += std::fabs(velocityX_) * dt;

    if (y_ < -30.0f) {
        x_ = kStartX;
        y_ = 1.2f;
        velocityX_ = 0.0f;
        velocityY_ = 0.0f;
    }

    for (apex::u32 i = 0; i < kCoinCount; ++i) {
        if (coins_[i].taken || coinEntity_[i] == apex::World::kInvalidEntity) {
            continue;
        }
        if (std::fabs(x_ - coins_[i].x) < 0.85f && std::fabs(y_ - coins_[i].y) < 0.9f) {
            coins_[i].taken = true;
            ++collected_;
            // Shrink to nothing instead of popping out: no extra entity.
            world.setScale(coinEntity_[i], apex::Vec3(0.0f));
        }
    }

    clock_ += dt;
    if (x_ > 84.5f && !won_) {
        won_ = true;
        if (bestTime_ <= 0.0f || clock_ < bestTime_) {
            bestTime_ = clock_;
        }
    }

    updateCharacter(engine);

    const apex::f32 targetX = apex::clampf(x_, -2.0f, 76.0f);
    cameraX_ += (targetX - cameraX_) * (1.0f - std::exp(-9.0f * dt));
    engine.camera().lookFrom(apex::Vec3(cameraX_, 5.5f, 20.0f),
                             apex::Vec3(cameraX_, 5.5f, 0.0f));

    updateStatus(engine);
}

} // namespace

int main()
{
    apex::Config config;
    config.title = "ApexCore | Platformer";
    config.width = 960;
    config.height = 540;
    config.renderWidth = 640;
    config.renderHeight = 360;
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
