// ApexPlatformer: 2D side-scrolling platformer written with the public API.
//
// The character is built from textured boxes (body, head, cap, arms, legs), the
// level uses brick platforms and a grass ground, and the camera is
// orthographic. A/D or arrows to run, Space to jump, Ctrl+Maj+R to restart.

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "apex/Renderbud.h"
#include "games/game_logic.h"
#include "platform/auto_update.h"

namespace {

constexpr apex::u32 kEntityCapacity = 256;
constexpr apex::f32 kGravity = 34.0f;
constexpr apex::f32 kMoveSpeed = 8.5f;
// With gravity 34, jump speed 16.5 gives a 4.0 m apex and a 0.97 s air time:
// every platform is reachable with margin, and the widest gap (5.5 m) is
// crossed at full run speed (8.5 m/s -> 8.25 m range).
constexpr apex::f32 kJumpSpeed = 16.5f;
constexpr apex::f32 kHalfWidth = 0.45f;
constexpr apex::f32 kHalfHeight = 0.75f;
constexpr apex::f32 kStartX = 0.0f;
constexpr apex::u32 kCoinCount = 9;
// Releasing Space early rises less, because gravity is stronger while the key
// is up. The press buffer and the coyote time live in gamelogic::JumpAids, so
// ApexGameCheck runs the same rule.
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
    void onFrame(apex::Engine &engine, apex::f32 frameSeconds, apex::f32 alpha) noexcept override;
    void onOverlay(apex::Engine &engine) noexcept override;

private:
    void restart(apex::Engine &engine) noexcept;
    void drawPauseMenu(apex::Engine &engine) noexcept;
    void drawWinOverlay(apex::Engine &engine) noexcept;
    void updateCharacter(apex::Engine &engine) noexcept;
    void updateStatus(apex::Engine &engine) noexcept;

    apex::f32 x_ = kStartX;
    apex::f32 y_ = 1.2f;
    apex::f32 prevX_ = kStartX;
    apex::f32 prevY_ = 1.2f;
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
    apex::f32 winTime_ = 0.0f;
    apex::f32 facing_ = 1.0f; // +1 faces right, -1 faces left
    gamelogic::JumpAids jump_;
    apex::physics::PhysicsWorld physics_;
    apex::physics::CharacterController controller_;

    apex::scene::PrefabLibrary prefabs_;
    apex::Entity characterRoot_;
    apex::Entity body_;
    apex::Entity head_;
    apex::Entity cap_;
    apex::Entity capBrim_;
    apex::Entity nose_;
    apex::Entity eye_;
    apex::Entity armFront_;
    apex::Entity armBack_;
    apex::Entity legFront_;
    apex::Entity legBack_;

    apex::Entity coinEntity_[kCoinCount]{};
    Coin coins_[kCoinCount]{};
    char status_[80]{};
    bool paused_ = false;
    bool showHelp_ = true;
    bool restartWasDown_ = false;
};

void buildPlatformerPrefabs(apex::scene::PrefabLibrary &lib) noexcept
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

    Prefab platform{};
    std::snprintf(platform.name, sizeof(platform.name), "%s", "platform");
    platform.nodeCount = 1;
    node(platform.nodes[0], "platform", -1);
    platform.nodes[0].render.mesh = Mesh::Box;
    platform.nodes[0].render.color = packColor(Vec3(1.0f));
    platform.nodes[0].hasCollider = true;
    platform.nodes[0].collider.shape = ColliderComponent::Shape::Box;
    platform.nodes[0].collider.halfExtents = Vec3(0.5f);
    (void)lib.add(platform);

    Prefab coin{};
    std::snprintf(coin.name, sizeof(coin.name), "%s", "coin");
    coin.nodeCount = 1;
    node(coin.nodes[0], "coin", -1);
    coin.nodes[0].render.mesh = Mesh::Cylinder;
    coin.nodes[0].render.texture = Texture::Metal;
    coin.nodes[0].render.color = packColor(Vec3(1.0f, 0.82f, 0.18f));
    coin.nodes[0].render.roughness = renderer::materialRoughness(Texture::Metal);
    coin.nodes[0].render.metallic = renderer::materialMetallic(Texture::Metal);
    coin.nodes[0].transform.rotation.x = kPi * 0.5f;
    coin.nodes[0].transform.scale = Vec3(0.42f, 0.10f, 0.42f);
    (void)lib.add(coin);

    Prefab goal{};
    std::snprintf(goal.name, sizeof(goal.name), "%s", "goal");
    goal.nodeCount = 3;
    node(goal.nodes[0], "goal", -1);
    goal.nodes[0].hasRender = false;
    node(goal.nodes[1], "pole", 0);
    goal.nodes[1].render.mesh = Mesh::Cylinder;
    goal.nodes[1].render.color = packColor(Vec3(0.85f, 0.85f, 0.88f));
    goal.nodes[1].transform.position = Vec3(0.0f, 1.6f, 0.1f);
    goal.nodes[1].transform.scale = Vec3(0.16f, 3.2f, 0.16f);
    node(goal.nodes[2], "banner", 0);
    goal.nodes[2].render.mesh = Mesh::Box;
    goal.nodes[2].render.color = packColor(Vec3(0.90f, 0.22f, 0.20f));
    goal.nodes[2].transform.position = Vec3(0.7f, 2.6f, 0.1f);
    goal.nodes[2].transform.scale = Vec3(1.3f, 0.8f, 0.08f);
    (void)lib.add(goal);

    // Profile character: built facing +X, so the orthographic side camera
    // sees the nose, one eye, the cap brim, one arm and one leg in profile.
    // Rotating the root by 180 degrees turns the hero to the left.
    Prefab character{};
    std::snprintf(character.name, sizeof(character.name), "%s", "character");
    character.nodeCount = 11;
    node(character.nodes[0], "character", -1);
    character.nodes[0].hasRender = false;
    node(character.nodes[1], "body", 0);
    character.nodes[1].render.mesh = Mesh::Box;
    character.nodes[1].render.color = packColor(Vec3(0.18f, 0.36f, 0.78f));
    character.nodes[1].transform.scale = Vec3(0.46f, 0.70f, 0.58f);
    node(character.nodes[2], "head", 0);
    character.nodes[2].render.mesh = Mesh::Box;
    character.nodes[2].render.texture = Texture::Wood;
    character.nodes[2].render.color = packColor(Vec3(1.0f, 0.84f, 0.68f));
    character.nodes[2].render.roughness = renderer::materialRoughness(Texture::Wood);
    character.nodes[2].render.metallic = renderer::materialMetallic(Texture::Wood);
    character.nodes[2].transform.position = Vec3(0.02f, 0.62f, 0.0f);
    character.nodes[2].transform.scale = Vec3(0.46f, 0.50f, 0.48f);
    node(character.nodes[3], "cap", 0);
    character.nodes[3].render.mesh = Mesh::Box;
    character.nodes[3].render.color = packColor(Vec3(0.86f, 0.20f, 0.18f));
    character.nodes[3].transform.position = Vec3(0.0f, 0.93f, 0.0f);
    character.nodes[3].transform.scale = Vec3(0.50f, 0.16f, 0.52f);
    node(character.nodes[4], "capBrim", 0);
    character.nodes[4].render.mesh = Mesh::Box;
    character.nodes[4].render.color = packColor(Vec3(0.70f, 0.14f, 0.12f));
    character.nodes[4].transform.position = Vec3(0.33f, 0.88f, 0.0f);
    character.nodes[4].transform.scale = Vec3(0.30f, 0.07f, 0.46f);
    node(character.nodes[5], "nose", 0);
    character.nodes[5].render.mesh = Mesh::Box;
    character.nodes[5].render.color = packColor(Vec3(1.0f, 0.78f, 0.60f));
    character.nodes[5].transform.position = Vec3(0.27f, 0.60f, 0.0f);
    character.nodes[5].transform.scale = Vec3(0.14f, 0.13f, 0.18f);
    node(character.nodes[6], "eye", 0);
    character.nodes[6].render.mesh = Mesh::Box;
    character.nodes[6].render.color = packColor(Vec3(0.06f, 0.07f, 0.09f));
    character.nodes[6].transform.position = Vec3(0.14f, 0.71f, 0.245f);
    character.nodes[6].transform.scale = Vec3(0.09f, 0.11f, 0.03f);
    node(character.nodes[7], "armFront", 0);
    character.nodes[7].render.mesh = Mesh::Box;
    character.nodes[7].render.color = packColor(Vec3(0.18f, 0.36f, 0.78f));
    character.nodes[7].transform.position = Vec3(0.02f, -0.02f, 0.37f);
    character.nodes[7].transform.scale = Vec3(0.20f, 0.52f, 0.16f);
    node(character.nodes[8], "armBack", 0);
    character.nodes[8].render.mesh = Mesh::Box;
    character.nodes[8].render.color = packColor(Vec3(0.14f, 0.28f, 0.62f));
    character.nodes[8].transform.position = Vec3(0.02f, -0.02f, -0.37f);
    character.nodes[8].transform.scale = Vec3(0.20f, 0.52f, 0.16f);
    node(character.nodes[9], "legFront", 0);
    character.nodes[9].render.mesh = Mesh::Box;
    character.nodes[9].render.color = packColor(Vec3(0.22f, 0.26f, 0.42f));
    character.nodes[9].transform.position = Vec3(0.0f, -0.68f, 0.18f);
    character.nodes[9].transform.scale = Vec3(0.28f, 0.55f, 0.20f);
    node(character.nodes[10], "legBack", 0);
    character.nodes[10].render.mesh = Mesh::Box;
    character.nodes[10].render.color = packColor(Vec3(0.16f, 0.20f, 0.34f));
    character.nodes[10].transform.position = Vec3(0.0f, -0.68f, -0.18f);
    character.nodes[10].transform.scale = Vec3(0.28f, 0.55f, 0.20f);
    (void)lib.add(character);
}

void Platformer::onStart(apex::Engine &engine) noexcept
{
    engine.setClearColor(apex::Vec3(0.46f, 0.70f, 0.93f)); // sky
    engine.camera().setOrthographic(7.0f);

    apex::World &world = engine.world();
    prefabs_.clear();
    buildPlatformerPrefabs(prefabs_);

    // Level: grass ground, brick platforms, instantiated from a prefab with
    // per-instance transform, texture and colour overrides.
    for (apex::u32 i = 0; i < kSolidCount; ++i) {
        const Solid &solid = kSolids[i];
        const apex::Texture texture = i == 0 ? apex::Texture::Grass : apex::Texture::Brick;
        apex::scene::PrefabOverride ov;
        ov.node = 0;
        ov.fields = apex::scene::kOverridePosition | apex::scene::kOverrideScale |
                    apex::scene::kOverrideTexture | apex::scene::kOverrideColor |
                    apex::scene::kOverrideMaterial;
        ov.transform.position = apex::Vec3(solid.x, solid.y, 0.0f);
        ov.transform.scale = apex::Vec3(solid.sx, solid.sy, 1.6f);
        ov.render.texture = texture;
        ov.render.color = apex::packColor(i == 0 ? apex::Vec3(0.85f, 0.95f, 0.85f)
                                                 : apex::Vec3(1.0f, 1.0f, 1.0f));
        ov.render.roughness = apex::renderer::materialRoughness(texture);
        ov.render.metallic = apex::renderer::materialMetallic(texture);
        const apex::Entity platform = prefabs_.instantiate(world, "platform", apex::Entity::invalid(),
                                                           &ov, 1u);
        if (apex::scene::ColliderComponent *collider = world.colliderAt(platform)) {
            collider->halfExtents = apex::Vec3(solid.sx * 0.5f, solid.sy * 0.5f, 0.8f);
        }
    }

    // Physics: one static box collider per solid and a box character controller
    // in the gameplay plane z = 0. The visual character stays at z = 0.9.
    (void)physics_.init();
    for (apex::u32 i = 0; i < kSolidCount; ++i) {
        const Solid &solid = kSolids[i];
        apex::physics::BodyDesc desc;
        desc.type = apex::physics::BodyType::Static;
        desc.shape = apex::physics::Shape::box(
            apex::Vec3(solid.sx * 0.5f, solid.sy * 0.5f, 0.8f));
        desc.position = apex::Vec3(solid.x, solid.y, 0.0f);
        desc.friction = 0.8f;
        (void)physics_.addBody(desc);
    }
    controller_.setBox(apex::Vec3(kHalfWidth, kHalfHeight, 0.8f));
    controller_.setPosition(apex::Vec3(kStartX, 1.2f, 0.0f));

    // Coins: thin cylinders facing the camera (axis along Z).
    for (apex::u32 i = 0; i < kCoinCount; ++i) {
        coins_[i] = kCoinLayout[i];
        apex::scene::PrefabOverride ov;
        ov.node = 0;
        ov.fields = apex::scene::kOverridePosition;
        ov.transform.position = apex::Vec3(coins_[i].x, coins_[i].y, 0.7f);
        coinEntity_[i] = prefabs_.instantiate(world, "coin", apex::Entity::invalid(), &ov, 1u);
    }

    // Goal flag: pole plus banner, two children of one prefab root.
    {
        apex::scene::PrefabOverride ov;
        ov.node = 0;
        ov.fields = apex::scene::kOverridePosition;
        ov.transform.position = apex::Vec3(86.0f, 0.0f, 0.0f);
        (void)prefabs_.instantiate(world, "goal", apex::Entity::invalid(), &ov, 1u);
    }

    // Character: one root plus the profile parts, from the character prefab.
    {
        apex::scene::PrefabOverride ov;
        ov.node = 0;
        ov.fields = apex::scene::kOverridePosition;
        ov.transform.position = apex::Vec3(x_, y_, 0.9f);
        apex::Entity nodes[11]{};
        characterRoot_ = prefabs_.instantiate(world, "character", apex::Entity::invalid(), &ov, 1u,
                                              nodes, 11u);
        body_ = nodes[1];
        head_ = nodes[2];
        cap_ = nodes[3];
        capBrim_ = nodes[4];
        nose_ = nodes[5];
        eye_ = nodes[6];
        armFront_ = nodes[7];
        armBack_ = nodes[8];
        legFront_ = nodes[9];
        legBack_ = nodes[10];
    }

    restart(engine);
    if (std::getenv("APEX_UI_PAUSE") != nullptr) {
        paused_ = true;
    }
    // Capture hook: show the profile hero celebrating at the goal.
    if (std::getenv("APEX_PLATFORMER_WIN") != nullptr) {
        won_ = true;
        winTime_ = 0.85f;
        x_ = 85.4f;
        prevX_ = x_;
        y_ = 1.2f;
        prevY_ = y_;
        controller_.setPosition(apex::Vec3(x_, y_, 0.0f));
        cameraX_ = apex::clampf(x_, -2.0f, 76.0f);
        apex::World &world = engine.world();
        world.setPosition(characterRoot_, apex::Vec3(x_, y_, 0.9f));
    }
}

void Platformer::restart(apex::Engine &engine) noexcept
{
    x_ = kStartX;
    y_ = 1.2f;
    prevX_ = x_;
    prevY_ = y_;
    velocityX_ = 0.0f;
    velocityY_ = 0.0f;
    onGround_ = false;
    controller_.setPosition(apex::Vec3(x_, y_, 0.0f));
    won_ = false;
    winTime_ = 0.0f;
    facing_ = 1.0f;
    collected_ = 0;
    jumps_ = 0;
    runTime_ = 0.0f;
    clock_ = 0.0f;
    jump_.reset();
    cameraX_ = x_;

    apex::World &world = engine.world();
    world.setPosition(characterRoot_, apex::Vec3(x_, y_, 0.9f));
    world.setRotationY(characterRoot_, 0.0f);
    world.setRotationZ(armFront_, 0.0f);
    world.setRotationZ(armBack_, 0.0f);
    world.setRotationZ(legFront_, 0.0f);
    world.setRotationZ(legBack_, 0.0f);
    world.setRotationZ(cap_, 0.0f);
    for (apex::u32 i = 0; i < kCoinCount; ++i) {
        coins_[i].taken = false;
        if (coinEntity_[i].valid()) {
            world.setPosition(coinEntity_[i], apex::Vec3(coins_[i].x, coins_[i].y, 0.7f));
            world.setScale(coinEntity_[i], apex::Vec3(0.42f, 0.10f, 0.42f));
        }
    }
}

void Platformer::updateCharacter(apex::Engine &engine) noexcept
{
    apex::World &world = engine.world();

    // Profile: the root faces right (+X) or left (-X), and limbs swing around
    // Z, the axis the side camera looks along, so the run reads from the side.
    world.setRotationY(characterRoot_, facing_ > 0.0f ? 0.0f : apex::kPi);
    if (won_) {
        // Victory dance: both arms raised and waving, legs kicking, cap spinning.
        const apex::f32 t = winTime_;
        world.setPosition(armFront_, apex::Vec3(0.02f, 0.30f + 0.05f * std::sin(t * 12.0f), 0.37f));
        world.setPosition(armBack_, apex::Vec3(0.02f, 0.30f - 0.05f * std::sin(t * 12.0f), -0.37f));
        world.setRotationZ(armFront_, std::sin(t * 9.0f) * 0.55f);
        world.setRotationZ(armBack_, -std::sin(t * 9.0f) * 0.55f);
        world.setRotationZ(legFront_, std::sin(t * 10.0f) * 0.35f);
        world.setRotationZ(legBack_, -std::sin(t * 10.0f) * 0.35f);
        world.setRotationZ(cap_, std::sin(t * 8.0f) * 0.30f);
        return;
    }
    world.setPosition(armFront_, apex::Vec3(0.02f, -0.02f, 0.37f));
    world.setPosition(armBack_, apex::Vec3(0.02f, -0.02f, -0.37f));
    world.setRotationZ(cap_, 0.0f);
    const apex::f32 swing = std::sin(runTime_ * 12.0f) * (onGround_ ? 0.55f : 0.15f);
    world.setRotationZ(armFront_, swing);
    world.setRotationZ(armBack_, -swing);
    world.setRotationZ(legFront_, -swing);
    world.setRotationZ(legBack_, swing);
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

void Platformer::drawWinOverlay(apex::Engine &engine) noexcept
{
    const apex::i32 w = static_cast<apex::i32>(engine.config().renderWidth);
    const apex::i32 h = static_cast<apex::i32>(engine.config().renderHeight);
    // Falling confetti behind the banner, animated from the win clock.
    const apex::Vec3 confetti[4] = {apex::Vec3(0.98f, 0.78f, 0.20f), apex::Vec3(0.96f, 0.32f, 0.30f),
                                    apex::Vec3(0.34f, 0.78f, 0.96f), apex::Vec3(0.52f, 0.90f, 0.44f)};
    for (apex::u32 i = 0; i < 40u; ++i) {
        const apex::f32 sx = apex::hash01(i, 11u);
        const apex::f32 sy = apex::hash01(i, 23u);
        const apex::f32 span = static_cast<apex::f32>(h + 30);
        const apex::f32 fall = std::fmod(winTime_ * (60.0f + 50.0f * sx) + sy * span, span);
        const apex::i32 cx = static_cast<apex::i32>(sx * static_cast<apex::f32>(w) +
                                                    std::sin(winTime_ * 3.0f + sy * 9.0f) * 16.0f);
        const apex::i32 cy = static_cast<apex::i32>(fall) - 16;
        engine.fillRect(cx, cy, 5, 4, confetti[i % 4u]);
    }
    // Pulsing gold banner in the upper third of the 640x360 frame.
    const char *title = "GAGNE !";
    const apex::i32 titlePx = 24;
    const apex::i32 titleW = engine.textWidth(title, titlePx);
    const apex::i32 bannerW = titleW + 64;
    const apex::i32 bannerH = 66;
    const apex::i32 bx = (w - bannerW) / 2;
    const apex::i32 by = 30 + static_cast<apex::i32>(std::sin(winTime_ * 6.0f) * 4.0f);
    engine.fillRect(bx - 4, by - 4, bannerW + 8, bannerH + 8, apex::Vec3(0.10f, 0.06f, 0.02f));
    engine.fillRect(bx, by, bannerW, bannerH,
                    apex::Vec3(0.98f, 0.72f + 0.10f * std::sin(winTime_ * 5.0f), 0.18f));
    engine.drawText(bx + (bannerW - titleW) / 2, by + 7, apex::Vec3(0.18f, 0.08f, 0.02f), title,
                    titlePx, true);
    char sub[64];
    std::snprintf(sub, sizeof(sub), "Pieces %u/%u   Temps %.1f s",
                  static_cast<unsigned>(collected_), static_cast<unsigned>(kCoinCount),
                  static_cast<double>(clock_));
    const apex::i32 subW = engine.textWidth(sub, 10);
    engine.drawText(bx + (bannerW - subW) / 2, by + 44, apex::Vec3(0.24f, 0.12f, 0.04f), sub, 10, true);
}

void Platformer::drawPauseMenu(apex::Engine &engine) noexcept
{
    apex::ui::Context &ui = engine.ui();
    const apex::ui::Theme &th = ui.theme();

    apex::ui::PanelOptions screen;
    screen.item.width = ui.width();
    screen.item.height = ui.height();
    screen.direction = apex::ui::Dir::Column;
    screen.align = apex::ui::Align::Center;
    screen.justify = apex::ui::Justify::Center;
    screen.background = apex::ui::Color::rgb(0x05070c, 150);
    ui.beginId(apex::ui::hashId("platformer.pause.screen"), screen);

    apex::ui::PanelOptions card;
    card.item.width = 380.0f;
    card.padding = 18.0f;
    card.gap = 10.0f;
    card.radius = 10.0f;
    card.background = th.panelBg;
    card.border = th.panelBorder;
    card.borderWidth = 1.0f;
    ui.beginId(apex::ui::hashId("platformer.pause.card"), card);

    apex::ui::LabelOptions title;
    title.fontSize = 26;
    title.bold = true;
    title.align = apex::ui::Align::Center;
    ui.label("PAUSE", title);
    apex::ui::LabelOptions sub;
    sub.color = th.textDim;
    sub.align = apex::ui::Align::Center;
    ui.label("Renderbud Platformer", sub);

    apex::ui::ButtonOptions primary;
    primary.primary = true;
    if (ui.buttonId(apex::ui::hashId("platformer.pause.resume"), "Reprendre", primary)) {
        paused_ = false;
    }
    if (ui.buttonId(apex::ui::hashId("platformer.pause.restart"), "Recommencer")) {
        paused_ = false;
        restart(engine);
    }
    apex::ui::CheckboxOptions co;
    co.id = apex::ui::hashId("platformer.pause.help");
    (void)ui.checkbox("Afficher les commandes", showHelp_, co);
    if (showHelp_) {
        apex::ui::LabelOptions hint;
        hint.fontSize = 12;
        hint.color = th.textDim;
        hint.align = apex::ui::Align::Center;
        ui.label("A/D courir  Espace sauter  Ctrl+Maj+R relancer", hint);
    }
    if (ui.buttonId(apex::ui::hashId("platformer.pause.quit"), "Quitter")) {
        engine.quit();
    }
    ui.end();
    ui.end();
}

void Platformer::onFrame(apex::Engine &engine, apex::f32 frameSeconds,
                         apex::f32 alpha) noexcept
{
    apex::World &world = engine.world();
    // Render the character and the camera between the two fixed states, so
    // motion stays smooth at any render rate.
    const apex::f32 rx = prevX_ + (x_ - prevX_) * alpha;
    const apex::f32 ry = prevY_ + (y_ - prevY_) * alpha;
    // Victory hop: the visual root bounces while the physics body stays put.
    const apex::f32 hop = won_ ? std::fabs(std::sin(winTime_ * 7.0f)) * 0.42f : 0.0f;
    world.setPosition(characterRoot_, apex::Vec3(rx, ry + hop, 0.9f));
    const apex::f32 dt = frameSeconds > 0.0f ? frameSeconds : (1.0f / 60.0f);
    const apex::f32 targetX = apex::clampf(rx, -2.0f, 76.0f);
    cameraX_ += (targetX - cameraX_) * (1.0f - std::exp(-9.0f * dt));
    engine.camera().lookFrom(apex::Vec3(cameraX_, 5.5f, 20.0f),
                             apex::Vec3(cameraX_, 5.5f, 0.0f));
}

void Platformer::onOverlay(apex::Engine &engine) noexcept
{
    apex::ui::Context &ui = engine.ui();
    if (ui.keyPressed(0x1B)) {
        paused_ = !paused_;
    }
    if (paused_) {
        drawPauseMenu(engine);
    }
    if (won_ && !paused_) {
        drawWinOverlay(engine);
    }
}

void Platformer::onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept
{
    if (paused_) {
        return;
    }
    apex::World &world = engine.world();

    const bool restartDown = engine.isKeyDown(apex::Key::Control) &&
                             engine.isKeyDown(apex::Key::Shift) &&
                             engine.isKeyDown(apex::Key::R);
    if (restartDown && !restartWasDown_) {
        restart(engine);
    }
    restartWasDown_ = restartDown;
    prevX_ = x_;
    prevY_ = y_;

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

    // The press is buffered and the ground stays valid a little after the edge.
    const bool spaceDown = engine.isKeyDown(apex::Key::Space);
    if (jump_.update(spaceDown, onGround_, dt)) {
        velocityY_ = kJumpSpeed;
        onGround_ = false;
        ++jumps_;
    }

    const apex::f32 gravityScale = (velocityY_ > 0.0f && !spaceDown) ? kJumpCutGravity : 1.0f;
    velocityY_ -= kGravity * gravityScale * dt;

    controller_.move(physics_, apex::Vec3(velocityX_ * dt, velocityY_ * dt, 0.0f));
    x_ = controller_.position.x;
    y_ = controller_.position.y;
    onGround_ = controller_.onGround;
    if (onGround_ && velocityY_ < 0.0f) {
        velocityY_ = 0.0f;
    }

    runTime_ += std::fabs(velocityX_) * dt;

    if (y_ < -30.0f) {
        x_ = kStartX;
        y_ = 1.2f;
        velocityX_ = 0.0f;
        velocityY_ = 0.0f;
        controller_.setPosition(apex::Vec3(x_, y_, 0.0f));
    }

    for (apex::u32 i = 0; i < kCoinCount; ++i) {
        if (coins_[i].taken || !coinEntity_[i].valid()) {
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
    if (std::fabs(velocityX_) > 0.15f) {
        facing_ = velocityX_ > 0.0f ? 1.0f : -1.0f;
    }
    if (x_ > 84.5f && !won_) {
        won_ = true;
        winTime_ = 0.0f;
        if (bestTime_ <= 0.0f || clock_ < bestTime_) {
            bestTime_ = clock_;
        }
    }
    if (won_) {
        winTime_ += dt;
    }

    updateCharacter(engine);

    updateStatus(engine);
}

} // namespace

int main()
{
    if (apex::update::checkAndRelaunch()) {
        return 0;
    }
    apex::Config config;
    config.title = "Renderbud | Platformer";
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
