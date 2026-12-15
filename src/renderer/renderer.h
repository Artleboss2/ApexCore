#pragma once

// Shared rendering front-end: turns the scene into a flat command buffer.
//
// This file knows nothing about the OS, the window, or how pixels reach the
// screen. The same command buffer feeds the CPU rasterizer or a native GPU
// backend, with identical vertex layouts and matrices.

#include "core/camera.h"
#include "core/math.h"
#include "core/types.h"
#include "renderer/mesh.h"

namespace apex {
class World;
}

namespace apex::renderer {

enum class CommandType : u32 {
    Clear = 0,
    SetPipeline = 1,
    DrawIndexed = 2,
    Present = 3,
};

// One draw call. 160 bytes, fixed layout, trivially copyable: the GPU backend
// and the CPU rasterizer read the exact same struct.
struct RenderCommand {
    u32 type = 0;
    u32 mesh = 0;
    u32 texture = 0;
    u32 color = 0;      // 0x00RRGGBB
    u32 indexCount = 0;
    u32 firstIndex = 0;
    u32 firstVertex = 0;
    u32 instanceCount = 1;
    // Texture repeat count for this draw: a 60 m road tile must not stretch one
    // 64 px image across 60 m, it has to tile.
    f32 uvScaleX = 1.0f;
    f32 uvScaleY = 1.0f;
    // World size of one texture repeat, for flat faces: the rasterizer builds the
    // texture coordinates from the world position, so a brick stays 25 cm on a
    // 40 m wall and on a 1 m crate.
    f32 uvMeters = 1.0f;
    f32 mvp[16]{};      // view-projection * model
    f32 model[16]{};    // model matrix, for lighting
};

class Renderer {
public:
    Renderer() = default;

    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 maxCommands) noexcept;

    // Resets the buffer and pushes the clear colour.
    void begin(Vec3 clearColor) noexcept;

    // Appends one instanced draw for an entity. The command is skipped when the
    // entity falls outside the view volume. The mesh indices are absolute into
    // the shared arrays, so the base vertex of that command is zero.
    void draw(const Geometry &geometry, MeshId mesh, TextureId texture, u32 color,
              const Mat4 &model, const Mat4 &viewProjection, Vec2 uvScale,
              f32 uvMeters = 1.0f) noexcept;

    // Same path as draw(), for geometry that already knows its ranges: a
    // tessellated Bezier patch submits its cached vertex and index slice. The
    // indices are relative to firstVertex, exactly like a base-vertex draw.
    void drawRange(u32 firstVertex, u32 firstIndex, u32 indexCount, TextureId texture,
                   u32 color, const Mat4 &model, const Mat4 &viewProjection,
                   Vec2 uvScale) noexcept;

    // Closes the frame: pushes the present command.
    void end() noexcept;

    [[nodiscard]] const RenderCommand *commands() const noexcept { return commands_; }
    [[nodiscard]] u32 commandCount() const noexcept { return count_; }
    [[nodiscard]] u32 clearColor() const noexcept { return clearColor_; }
    [[nodiscard]] bool overflowed() const noexcept { return overflowed_; }

private:
    RenderCommand *commands_ = nullptr;
    u32 maxCommands_ = 0;
    u32 count_ = 0;
    u32 clearColor_ = 0;
    bool overflowed_ = false;
};

} // namespace apex::renderer
