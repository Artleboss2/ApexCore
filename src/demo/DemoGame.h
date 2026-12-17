#pragma once

#include "apex/Renderbud.h"

namespace apex::demo {

// Example game written only with the public API: a ring of textured boxes,
// spheres and cylinders, plus a tiled ground. Copy this file to start.
class DemoGame final : public Game {
public:
    void onStart(Engine &engine) noexcept override;
    void onFixedUpdate(Engine &engine, f32 fixedDelta) noexcept override;

private:
    static constexpr u32 kObjectCount = 96;

    f32 baseAngle_[kObjectCount]{};
    f32 orbitSpeed_[kObjectCount]{};
    f32 spinSpeed_[kObjectCount]{};
    f32 radius_[kObjectCount]{};
    f32 size_[kObjectCount]{};
    u32 entity_[kObjectCount]{};
    Entity assetEntity_ = Entity::invalid();
    Entity characterEntity_ = Entity::invalid();
    animation::RuntimeAnimHandle characterAnim_;

    f32 time_ = 0.0f;
    char status_[64]{};
};

} // namespace apex::demo
