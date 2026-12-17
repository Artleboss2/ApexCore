#include "demo/DemoGame.h"

#include <cmath>
#include <cstdio>

namespace apex::demo {

namespace {

constexpr Mesh kMeshes[3] = {Mesh::Box, Mesh::Sphere, Mesh::Cylinder};
constexpr Texture kTextures[3] = {Texture::Brick, Texture::Metal, Texture::Wood};

} // namespace

void DemoGame::onStart(Engine &engine) noexcept
{
    engine.setClearColor(Vec3(0.10f, 0.13f, 0.18f));
    engine.camera().lookFrom(Vec3(0.0f, 11.0f, 19.0f), Vec3(0.0f, 1.5f, 0.0f));

    World &world = engine.world();

    // Ground: one quad with the grass texture, 80 units wide.
    const u32 ground = world.spawn(Mesh::Quad, Vec3(0.0f, 0.0f, 0.0f), Vec3(80.0f, 1.0f, 80.0f));
    world.setTexture(ground, Texture::Grass);
    world.setColor(ground, Vec3(0.75f, 0.85f, 0.75f));


    for (u32 i = 0; i < kObjectCount; ++i) {
        baseAngle_[i] = static_cast<f32>(i) * 2.3999632f + hash01(i, 2u) * 0.5f;
        orbitSpeed_[i] = 0.10f + 0.25f * hash01(i, 3u);
        spinSpeed_[i] = 0.4f + 1.4f * hash01(i, 4u);
        radius_[i] = 3.0f + 9.0f * hash01(i, 1u);
        size_[i] = 0.5f + 0.9f * hash01(i, 5u);

        const Vec3 position(std::cos(baseAngle_[i]) * radius_[i], size_[i] * 0.5f,
                            std::sin(baseAngle_[i]) * radius_[i]);
        entity_[i] = world.spawn(kMeshes[i % 3], position, Vec3(size_[i]));
        world.setTexture(entity_[i], kTextures[i % 3]);
        world.setColor(entity_[i], Vec3(0.55f + 0.45f * hash01(i, 6u),
                                        0.55f + 0.45f * hash01(i, 7u),
                                        0.60f + 0.40f * hash01(i, 8u)));
    }

    // Cooked glTF crate (assets/runtime_crate.gltf -> .apxb): a real imported
    // mesh with submesh material and its embedded mip-mapped texture.
    assets::AssetError assetError;
    assetEntity_ = engine.spawnModel("assets/runtime_crate.apxb",
                                     Vec3(0.0f, 1.4f, 0.0f), Vec3(2.2f), &assetError);
    if (!assetEntity_.valid()) {
        std::fprintf(stderr, "[Demo] cooked asset unavailable: %s\n",
                     assetError.message);
    }

    // Cooked skinned glTF character (assets/runtime_character.gltf): two clips
    // driven by a state machine, drawn with the runtime CPU skinning path.
    assets::AssetError characterError;
    characterEntity_ = engine.spawnAnimatedModel(
        "assets/runtime_character.apxb", Vec3(-2.6f, 0.0f, 3.6f), Vec3(1.5f),
        &characterError);
    if (characterEntity_.valid()) {
        world.setRotationY(characterEntity_, 0.25f);
        animation::RuntimeAnimator &animator = engine.animations();
        const scene::SkinnedAnimationComponent *component =
            world.skinnedAnimationAt(characterEntity_);
        if (component != nullptr) {
            characterAnim_ = animation::RuntimeAnimHandle::fromToken(component->animatorToken);
            std::vector<animation::StateDef> states(2);
            std::snprintf(states[0].name, sizeof(states[0].name), "%s", "idle");
            states[0].clip = 0u;
            states[0].loop = true;
            std::snprintf(states[1].name, sizeof(states[1].name), "%s", "walk");
            states[1].clip = 1u;
            states[1].loop = true;
            std::vector<animation::TransitionDef> transitions(2);
            transitions[0].from = 0u;
            transitions[0].to = 1u;
            transitions[0].duration = 0.25f;
            std::snprintf(transitions[0].trigger, sizeof(transitions[0].trigger), "%s", "walk");
            transitions[1].from = 1u;
            transitions[1].to = 0u;
            transitions[1].duration = 0.2f;
            std::snprintf(transitions[1].trigger, sizeof(transitions[1].trigger), "%s", "stop");
            if (animator.configureStateMachine(characterAnim_, states, transitions, 0u)) {
                (void)animator.setTrigger(characterAnim_, "walk");
            }
        }
    } else {
        std::fprintf(stderr, "[Demo] cooked skinned character unavailable: %s\n",
                     characterError.message);
    }

    std::snprintf(status_, sizeof(status_), "Objets: %u | assets: %u | %s", world.count(),
                  static_cast<unsigned>(engine.assets().modelCount()),
                  engine.renderMode());
}

void DemoGame::onFixedUpdate(Engine &engine, f32 fixedDelta) noexcept
{
    time_ += fixedDelta;

    World &world = engine.world();
    const u32 count = world.count();
    // The first entity is the ground, skip it.
    for (u32 i = 0; i < kObjectCount && i + 1 < count; ++i) {
        const f32 angle = baseAngle_[i] + orbitSpeed_[i] * time_;
        const u32 index = entity_[i];
        world.setPosition(index, Vec3(std::cos(angle) * radius_[i], size_[i] * 0.5f,
                                      std::sin(angle) * radius_[i]));
        world.setRotationY(index, spinSpeed_[i] * time_);
        // Cylinders stand on their side to show the extra rotation axis.
        if (kMeshes[i % 3] == Mesh::Cylinder) {
            world.setRotationZ(index, kPi * 0.5f);
        }
    }

        if (assetEntity_.valid()) {
        world.setRotationY(assetEntity_, time_ * 0.45f);
        world.setPosition(assetEntity_,
                          Vec3(0.0f, 1.4f + 0.12f * std::sin(time_ * 1.7f), 0.0f));
    }

    engine.setStatus(status_);
}

} // namespace apex::demo
