#include "demo/DemoGame.h"

#include <cmath>

namespace apex::demo {

namespace {

// Golden angle (pi * (3 - sqrt(5))): spreads N cubes evenly over a disc without
// storing any position.
constexpr f32 kGoldenAngle = 2.399963229728653f;

// Integer hash, so the layout is identical on every platform and every run.
// No std::random and no per-entity RNG state: determinism is part of the design.
f32 hash01(u32 index, u32 salt) noexcept
{
    u32 x = index * 747796405u + salt * 2891336453u;
    x ^= x >> 16;
    x *= 2246822519u;
    x ^= x >> 13;
    x *= 3266489917u;
    x ^= x >> 16;
    return static_cast<f32>(x & 0x00FFFFFFu) / static_cast<f32>(0x01000000u);
}

} // namespace

void DemoGame::onStart(Engine &engine) noexcept
{
    engine.camera().lookFrom(glm::vec3(0.0f, 14.0f, 26.0f), glm::vec3(0.0f, 2.0f, 0.0f));

    World &world = engine.world();
    for (u32 i = 0; i < kCubeCount; ++i) {
        baseAngle_[i] = static_cast<f32>(i) * kGoldenAngle + hash01(i, 2u) * 0.5f;
        orbitSpeed_[i] = 0.08f + 0.22f * hash01(i, 3u);
        spinSpeed_[i] = 0.5f + 1.5f * hash01(i, 4u);
        radius_[i] = 3.0f + 9.0f * hash01(i, 1u);
        size_[i] = 0.35f + 0.55f * hash01(i, 5u);

        const f32 x = std::cos(baseAngle_[i]) * radius_[i];
        const f32 z = std::sin(baseAngle_[i]) * radius_[i];
        // The cube spans -0.5..0.5, so its centre sits half a size above the
        // ground to rest exactly on the grid.
        if (!world.spawn(x, size_[i] * 0.5f, z, size_[i])) {
            break; // world full: the capacity from Config is the hard limit
        }
    }
}

void DemoGame::onFixedUpdate(Engine &engine, f32 fixedDelta) noexcept
{
    // Fixed delta only: the same run always produces the same state.
    time_ += fixedDelta;

    World &world = engine.world();
    const u32 count = world.count();
    for (u32 i = 0; i < count; ++i) {
        const f32 angle = baseAngle_[i] + orbitSpeed_[i] * time_;
        world.setPosition(i, std::cos(angle) * radius_[i], size_[i] * 0.5f,
                          std::sin(angle) * radius_[i]);
        world.setRotationY(i, spinSpeed_[i] * time_);
    }
}

} // namespace apex::demo
