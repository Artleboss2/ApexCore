// {{PROJECT_NAME}} - template 2D.
// Sprite 2D, camera orthographique, controles clavier et HUD.
// A/D ou fleches: courir, Espace: sauter, R: recommencer, Echap: quitter.

#include <cmath>
#include <cstdio>

#include "apex/Renderbud.h"

namespace {

// Jump speed 17 with gravity 30 gives a 4.8 m apex and a 1.13 s air time:
// every platform of scene.apex is reachable with margin.
constexpr apex::f32 kGravity = 30.0f;
constexpr apex::f32 kMoveSpeed = 7.5f;
constexpr apex::f32 kJumpSpeed = 17.0f;
constexpr apex::f32 kHalfWidth = 0.4f;
constexpr apex::f32 kHalfHeight = 0.45f;

struct Platform {
    apex::f32 x;
    apex::f32 y;
    apex::f32 sx;
    apex::f32 sy;
};

// Same layout as scene.apex: ground and four platforms.
constexpr Platform kPlatforms[] = {
    {0.0f, -0.5f, 24.0f, 1.0f},
    {-4.0f, 2.0f, 3.0f, 0.5f},
    {3.5f, 3.6f, 3.0f, 0.5f},
    {9.0f, 2.4f, 3.5f, 0.5f},
    {-10.0f, 4.2f, 3.0f, 0.5f},
};
constexpr apex::u32 kPlatformCount = sizeof(kPlatforms) / sizeof(kPlatforms[0]);

class Template2D final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override
    {
        engine.setClearColor(apex::Vec3(0.45f, 0.68f, 0.92f));
        engine.camera().setOrthographic(6.5f);
        engine.camera().lookFrom(apex::Vec3(0.0f, 5.0f, 18.0f), apex::Vec3(0.0f, 5.0f, 0.0f));

        apex::World &world = engine.world();
        apex::scene::SceneInfo info;
        apex::scene::SceneError error;
        if (!apex::scene::loadScene(world, "scene.apex", &info, &error)) {
            std::fprintf(stderr, "scene.apex: ligne %u: %s\n", error.line, error.message);
        }

        // The player is a textured box (a sprite); the target is a spinning coin.
        player_ = world.spawn(apex::Mesh::Box, apex::Vec3(x_, y_, 1.0f),
                              apex::Vec3(kHalfWidth * 2.0f, kHalfHeight * 2.0f, 0.7f));
        world.setTexture(player_, apex::Texture::White);
        world.setColor(player_, apex::Vec3(0.95f, 0.52f, 0.22f));
        world.setRoughness(player_, 0.7f);

        target_ = world.spawn(apex::Mesh::Sphere, apex::Vec3(9.0f, 3.95f, 1.0f),
                              apex::Vec3(0.55f, 0.55f, 0.35f));
        world.setTexture(target_, apex::Texture::Metal);
        world.setColor(target_, apex::Vec3(1.0f, 0.84f, 0.20f));

        updateHud();
        engine.setStatus(hud_);
    }

    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override
    {
        time_ += dt;
        apex::World &world = engine.world();
        prevX_ = x_;
        prevY_ = y_;

        apex::f32 wanted = 0.0f;
        if (engine.isKeyDown(apex::Key::A) || engine.isKeyDown(apex::Key::Left)) {
            wanted -= kMoveSpeed;
        }
        if (engine.isKeyDown(apex::Key::D) || engine.isKeyDown(apex::Key::Right)) {
            wanted += kMoveSpeed;
        }
        velocityX_ += apex::clampf(wanted - velocityX_, -50.0f * dt, 50.0f * dt);

        if (engine.isKeyDown(apex::Key::Space) && grounded_) {
            velocityY_ = kJumpSpeed;
            grounded_ = false;
        }
        velocityY_ -= kGravity * dt;
        if (velocityY_ < -30.0f) {
            velocityY_ = -30.0f;
        }

        x_ += velocityX_ * dt;
        if (x_ < -11.0f) {
            x_ = -11.0f;
            velocityX_ = 0.0f;
        }
        if (x_ > 11.0f) {
            x_ = 11.0f;
            velocityX_ = 0.0f;
        }

        const apex::f32 previousFeet = y_ - kHalfHeight;
        y_ += velocityY_ * dt;
        grounded_ = false;
        if (velocityY_ <= 0.0f) {
            for (apex::u32 i = 0; i < kPlatformCount; ++i) {
                const Platform &platform = kPlatforms[i];
                const apex::f32 top = platform.y + platform.sy * 0.5f;
                const bool overlapX = x_ + kHalfWidth > platform.x - platform.sx * 0.5f &&
                                      x_ - kHalfWidth < platform.x + platform.sx * 0.5f;
                const apex::f32 feet = y_ - kHalfHeight;
                if (overlapX && previousFeet >= top - 0.02f && feet <= top) {
                    y_ = top + kHalfHeight;
                    velocityY_ = 0.0f;
                    grounded_ = true;
                    break;
                }
            }
        }
        if (y_ < -8.0f) {
            resetPlayer();
        }

        // Coin: bob and pick up. After a pickup it moves to the next platform.
        const apex::f32 dx = x_ - targetX_;
        const apex::f32 dy = y_ - targetY_;
        if (dx * dx + dy * dy < 0.75f) {
            ++score_;
            targetSlot_ = (targetSlot_ + 1u) % kPlatformCount;
            if (targetSlot_ == 0u) {
                targetSlot_ = 1u;
            }
            targetX_ = kPlatforms[targetSlot_].x;
            targetY_ = kPlatforms[targetSlot_].y + kPlatforms[targetSlot_].sy * 0.5f + 1.3f;
        }
        const apex::f32 bob = std::sin(time_ * 3.0f) * 0.12f;
        world.setPosition(target_, apex::Vec3(targetX_, targetY_ + bob, 1.0f));
        world.setRotationY(target_, time_ * 2.5f);

        world.setRotationZ(player_, apex::clampf(velocityX_ * 0.012f, -0.15f, 0.15f));

        updateHud();
        engine.setStatus(hud_);
    }

    void onFrame(apex::Engine &engine, apex::f32 frameSeconds, apex::f32 alpha) noexcept override
    {
        apex::World &world = engine.world();
        const apex::f32 rx = prevX_ + (x_ - prevX_) * alpha;
        const apex::f32 ry = prevY_ + (y_ - prevY_) * alpha;
        world.setPosition(player_, apex::Vec3(rx, ry, 1.0f));
        const apex::f32 dt = frameSeconds > 0.0f ? frameSeconds : (1.0f / 60.0f);
        const apex::f32 wantedCamera = apex::clampf(rx * 0.35f, -4.0f, 4.0f);
        cameraX_ += (wantedCamera - cameraX_) * (1.0f - std::exp(-8.0f * dt));
        engine.camera().lookFrom(apex::Vec3(cameraX_, 5.0f, 18.0f),
                                 apex::Vec3(cameraX_, 5.0f, 0.0f));
    }

    void onOverlay(apex::Engine &engine) noexcept override
    {
        if (engine.isKeyDown(apex::Key::Escape)) {
            engine.quit();
        }
        if (engine.isKeyDown(apex::Key::R)) {
            resetPlayer();
            score_ = 0;
        }
        engine.fillRect(16, 16, 390, 56, apex::Vec3(0.06f, 0.08f, 0.13f));
        engine.drawText(26, 22, apex::Vec3(1.0f, 0.92f, 0.65f), hud_, 16, true);
        engine.drawText(26, 46, apex::Vec3(0.80f, 0.84f, 0.92f),
                        "A/D: bouger  Espace: sauter  R: reset  Echap: quitter", 11);
    }

private:
    void resetPlayer() noexcept
    {
        x_ = 0.0f;
        y_ = 1.0f;
        prevX_ = x_;
        prevY_ = y_;
        velocityX_ = 0.0f;
        velocityY_ = 0.0f;
        grounded_ = false;
    }

    void updateHud() noexcept
    {
        std::snprintf(hud_, sizeof(hud_), "Score: %u", score_);
    }

    apex::f32 x_ = 0.0f;
    apex::f32 y_ = 1.0f;
    apex::f32 prevX_ = 0.0f;
    apex::f32 prevY_ = 1.0f;
    apex::f32 cameraX_ = 0.0f;
    apex::f32 velocityX_ = 0.0f;
    apex::f32 velocityY_ = 0.0f;
    apex::f32 targetX_ = 9.0f;
    apex::f32 targetY_ = 3.95f;
    apex::f32 time_ = 0.0f;
    apex::u32 targetSlot_ = 3u;
    apex::u32 score_ = 0u;
    bool grounded_ = false;
    apex::u32 player_ = apex::World::kInvalidEntity;
    apex::u32 target_ = apex::World::kInvalidEntity;
    char hud_[48] = "Score: 0";
};

} // namespace

int main()
{
    apex::Config config;
    config.title = "{{PROJECT_NAME}}";
    config.width = 960;
    config.height = 540;
    config.renderWidth = 640;
    config.renderHeight = 360;
    config.entityCapacity = 256;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }
    Template2D game;
    const bool ran = engine.run(game);
    engine.shutdown();
    return ran ? 0 : 1;
}
