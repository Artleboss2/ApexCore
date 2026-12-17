// {{PROJECT_NAME}} - template 3D.
// Camera perspective, decorations chargees de scene.apex, lumiere, joueur,
// gravite simple et HUD.
// ZQSD/WASD ou fleches: bouger, Espace: sauter, R: recommencer, Echap: quitter.

#include <cmath>
#include <cstdio>

#include "apex/Renderbud.h"

namespace {

constexpr apex::f32 kGravity = 22.0f;
constexpr apex::f32 kMoveSpeed = 6.5f;
constexpr apex::f32 kJumpSpeed = 8.5f;
constexpr apex::f32 kPlayerHalf = 0.45f;
constexpr apex::f32 kGroundY = 0.0f;

struct PickupSpot {
    apex::f32 x;
    apex::f32 z;
};

constexpr PickupSpot kPickupSpots[] = {
    {3.5f, -2.0f},
    {-3.0f, -1.5f},
    {4.5f, 2.0f},
    {-2.5f, 3.0f},
};
constexpr apex::u32 kPickupSpotCount = sizeof(kPickupSpots) / sizeof(kPickupSpots[0]);

class Template3D final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override
    {
        engine.setClearColor(apex::Vec3(0.08f, 0.11f, 0.16f));
        engine.camera().setPerspective(55.0f);
        engine.camera().setClipPlanes(0.1f, 250.0f);

        apex::World &world = engine.world();
        apex::scene::SceneInfo info;
        apex::scene::SceneError error;
        if (!apex::scene::loadScene(world, "scene.apex", &info, &error)) {
            std::fprintf(stderr, "scene.apex: ligne %u: %s\n", error.line, error.message);
        }
        // Key light: warm sun from the upper left.
        (void)world.addDirectionalLight(apex::Vec3(-0.45f, -0.9f, -0.35f),
                                         apex::Vec3(1.0f, 0.95f, 0.86f), 2.0f);

        player_ = world.spawn(apex::Mesh::Box, apex::Vec3(0.0f, kPlayerHalf, 3.0f),
                              apex::Vec3(kPlayerHalf * 2.0f, kPlayerHalf * 2.0f,
                                         kPlayerHalf * 2.0f));
        world.setTexture(player_, apex::Texture::Metal);
        world.setColor(player_, apex::Vec3(0.95f, 0.55f, 0.22f));

        pickup_ = world.spawn(apex::Mesh::Sphere,
                              apex::Vec3(kPickupSpots[0].x, 0.9f, kPickupSpots[0].z),
                              apex::Vec3(0.75f, 0.75f, 0.75f));
        world.setTexture(pickup_, apex::Texture::Metal);
        world.setColor(pickup_, apex::Vec3(1.0f, 0.84f, 0.20f));

        updateCamera(engine);
        updateHud();
        engine.setStatus(hud_);
    }

    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override
    {
        time_ += dt;
        apex::World &world = engine.world();

        apex::f32 forward = 0.0f;
        apex::f32 strafe = 0.0f;
        if (engine.isKeyDown(apex::Key::W) || engine.isKeyDown(apex::Key::Up)) {
            forward -= 1.0f;
        }
        if (engine.isKeyDown(apex::Key::S) || engine.isKeyDown(apex::Key::Down)) {
            forward += 1.0f;
        }
        if (engine.isKeyDown(apex::Key::A) || engine.isKeyDown(apex::Key::Left)) {
            strafe -= 1.0f;
        }
        if (engine.isKeyDown(apex::Key::D) || engine.isKeyDown(apex::Key::Right)) {
            strafe += 1.0f;
        }
        const apex::f32 length = std::sqrt(forward * forward + strafe * strafe);
        if (length > 1.0f) {
            forward /= length;
            strafe /= length;
        }
        const apex::f32 wantedX = strafe * kMoveSpeed;
        const apex::f32 wantedZ = forward * kMoveSpeed;
        velocityX_ += apex::clampf(wantedX - velocityX_, -40.0f * dt, 40.0f * dt);
        velocityZ_ += apex::clampf(wantedZ - velocityZ_, -40.0f * dt, 40.0f * dt);

        if (engine.isKeyDown(apex::Key::Space) && grounded_) {
            velocityY_ = kJumpSpeed;
            grounded_ = false;
        }
        velocityY_ -= kGravity * dt;
        if (velocityY_ < -30.0f) {
            velocityY_ = -30.0f;
        }

        x_ = apex::clampf(x_ + velocityX_ * dt, -8.5f, 8.5f);
        z_ = apex::clampf(z_ + velocityZ_ * dt, -4.2f, 5.5f);
        y_ += velocityY_ * dt;

        // Simple physics: the ground plane stops the player at y = 0.
        const apex::f32 floor = kGroundY + kPlayerHalf;
        if (y_ <= floor) {
            y_ = floor;
            velocityY_ = 0.0f;
            grounded_ = true;
        } else {
            grounded_ = false;
        }
        if (length > 0.05f) {
            world.setRotationY(player_, std::atan2(strafe, -forward));
        }
        world.setPosition(player_, apex::Vec3(x_, y_, z_));

        // Pickup: bob, spin, collect and move to the next spot.
        const apex::f32 pickupX = kPickupSpots[pickupSlot_].x;
        const apex::f32 pickupZ = kPickupSpots[pickupSlot_].z;
        const apex::f32 dx = x_ - pickupX;
        const apex::f32 dz = z_ - pickupZ;
        if (dx * dx + dz * dz < 1.2f) {
            ++score_;
            pickupSlot_ = (pickupSlot_ + 1u) % kPickupSpotCount;
        }
        const apex::f32 bob = std::sin(time_ * 3.0f) * 0.15f;
        world.setPosition(pickup_, apex::Vec3(kPickupSpots[pickupSlot_].x, 0.9f + bob,
                                              kPickupSpots[pickupSlot_].z));
        world.setRotationY(pickup_, time_ * 2.0f);

        updateCamera(engine);
        updateHud();
        engine.setStatus(hud_);
    }

    void onOverlay(apex::Engine &engine) noexcept override
    {
        if (engine.isKeyDown(apex::Key::Escape)) {
            engine.quit();
        }
        if (engine.isKeyDown(apex::Key::R)) {
            x_ = 0.0f;
            y_ = kPlayerHalf;
            z_ = 3.0f;
            velocityX_ = 0.0f;
            velocityY_ = 0.0f;
            velocityZ_ = 0.0f;
            score_ = 0u;
            pickupSlot_ = 0u;
        }
        engine.fillRect(16, 16, 390, 56, apex::Vec3(0.05f, 0.07f, 0.11f));
        engine.drawText(26, 22, apex::Vec3(1.0f, 0.92f, 0.65f), hud_, 16, true);
        engine.drawText(26, 46, apex::Vec3(0.80f, 0.84f, 0.92f),
                        "ZQSD/WASD: bouger  Espace: sauter  R: reset  Echap: quitter", 11);
    }

private:
    void updateCamera(apex::Engine &engine) noexcept
    {
        engine.camera().lookFrom(apex::Vec3(x_ * 0.55f, y_ + 4.2f, z_ + 8.5f),
                                 apex::Vec3(x_ * 0.55f, y_ + 0.7f, z_ - 0.5f));
    }

    void updateHud() noexcept
    {
        std::snprintf(hud_, sizeof(hud_), "Score: %u", score_);
    }

    apex::f32 x_ = 0.0f;
    apex::f32 y_ = kPlayerHalf;
    apex::f32 z_ = 3.0f;
    apex::f32 velocityX_ = 0.0f;
    apex::f32 velocityY_ = 0.0f;
    apex::f32 velocityZ_ = 0.0f;
    apex::f32 time_ = 0.0f;
    apex::u32 pickupSlot_ = 0u;
    apex::u32 score_ = 0u;
    bool grounded_ = false;
    apex::u32 player_ = apex::World::kInvalidEntity;
    apex::u32 pickup_ = apex::World::kInvalidEntity;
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
    Template3D game;
    const bool ran = engine.run(game);
    engine.shutdown();
    return ran ? 0 : 1;
}
