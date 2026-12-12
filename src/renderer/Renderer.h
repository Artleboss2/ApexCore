#pragma once

#include "core/Types.h"
#include "core/World.h"
#include "math/Camera.h"
#include "memory/StaticPool.h"
#include "renderer/InstanceData.h"
#include "renderer/Mesh.h"
#include "renderer/ShaderProgram.h"

namespace apex::memory {
class ArenaAllocator;
}

namespace apex::renderer {

// Instanced 3D renderer: one shader program, two meshes (a procedural grid quad
// and a unit box), one instance stream.
class Renderer {
public:
    static constexpr u32 kMaxInstances = core::World::kMaxEntities;

    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;

    // The arena is used only to hold the shader sources while they are compiled
    // and is reset before returning. Must be called before World::init().
    [[nodiscard]] bool init(memory::ArenaAllocator &arena) noexcept;
    void shutdown() noexcept;

    // The camera belongs to the game side (Engine::camera), so the renderer
    // stays stateless apart from its GPU handles.
    void drawWorld(const core::World &world, f32 alpha, const math::Camera &camera,
                   u32 framebufferWidth, u32 framebufferHeight) noexcept;

    // 2D games hide the ground grid; 3D games keep it.
    void setGridVisible(bool visible) noexcept { gridVisible_ = visible; }
    void setClearColor(f32 r, f32 g, f32 b) noexcept;

private:
    ShaderProgram program_;
    memory::StaticPool<Mesh, 2> meshPool_;
    Mesh *box_ = nullptr;
    Mesh *ground_ = nullptr;

    u32 instanceBuffer_ = 0;
    u32 groundInstanceBuffer_ = 0;

    // Instance staging area: 128 KiB, reserved at start-up. The render loop
    // writes into this array and uploads it; no per-frame allocation.
    InstanceData staging_[kMaxInstances];

    i32 uViewProjection_ = -1;
    i32 uLightDirection_ = -1;
    i32 uCameraPosition_ = -1;
    i32 uMode_ = -1;

    f32 clearR_ = 0.020f;
    f32 clearG_ = 0.026f;
    f32 clearB_ = 0.035f;
    bool gridVisible_ = true;

    u32 viewportWidth_ = 0;
    u32 viewportHeight_ = 0;
};

} // namespace apex::renderer
