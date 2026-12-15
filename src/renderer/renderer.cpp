#include "renderer/renderer.h"

#include <cmath>

#include "core/arena.h"
#include "core/world.h"

namespace apex::renderer {

bool Renderer::init(memory::ArenaAllocator &arena, u32 maxCommands) noexcept
{
    commands_ = arena.allocateArray<RenderCommand>(maxCommands);
    if (commands_ == nullptr) {
        return false;
    }
    maxCommands_ = maxCommands;
    return true;
}

void Renderer::begin(Vec3 clearColor) noexcept
{
    count_ = 0;
    overflowed_ = false;
    clearColor_ = packColor(clearColor);

    RenderCommand &clear = commands_[count_++];
    clear = RenderCommand{};
    clear.type = static_cast<u32>(CommandType::Clear);
    clear.color = clearColor_;

    RenderCommand &pipeline = commands_[count_++];
    pipeline = RenderCommand{};
    pipeline.type = static_cast<u32>(CommandType::SetPipeline);
    pipeline.mesh = 0; // the only pipeline: lit, textured, opaque
}

void Renderer::draw(const Geometry &geometry, MeshId mesh, TextureId texture, u32 color,
                    const Mat4 &model, const Mat4 &viewProjection, Vec2 uvScale,
                    f32 uvMeters) noexcept
{
    // Two commands are reserved for the frame markers, one for the present.
    if (count_ + 2 >= maxCommands_) {
        overflowed_ = true;
        return;
    }

    const u32 meshIndex = static_cast<u32>(mesh);
    if (meshIndex >= kMeshCount) {
        return;
    }
    const MeshRange &range = geometry.meshes[meshIndex];
    if (range.indexCount == 0) {
        return;
    }

    const Mat4 mvp = viewProjection * model;

    // View culling: the entity centre must land inside the clip volume. Huge
    // objects (a 400 m ground plane) skip the test: their centre is usually far
    // outside the view even when they cover the screen.
    const f32 columnX = std::sqrt(model.m[0] * model.m[0] + model.m[1] * model.m[1] +
                                  model.m[2] * model.m[2]);
    const f32 columnY = std::sqrt(model.m[4] * model.m[4] + model.m[5] * model.m[5] +
                                  model.m[6] * model.m[6]);
    const f32 columnZ = std::sqrt(model.m[8] * model.m[8] + model.m[9] * model.m[9] +
                                  model.m[10] * model.m[10]);
    const f32 maxScale = std::fmax(columnX, std::fmax(columnY, columnZ));

    // The mesh knows its own size: the entity scale alone says nothing about a
    // baked mesh (the track is 50 m across and has a scale of 1).
    const f32 meshRadius = geometry.meshRadius[meshIndex] > 0.0f
                               ? geometry.meshRadius[meshIndex]
                               : 1.0f;
    const f32 extent = maxScale * meshRadius;
    if (extent <= 24.0f) {
        const Vec4 centre = transform(mvp, Vec4(0.0f, 0.0f, 0.0f, 1.0f));
        // Margin in clip space, about the object's half extent.
        const f32 radius = 0.9f * extent;
        if (centre.w <= 0.001f || centre.x < -(centre.w + radius) ||
            centre.x > (centre.w + radius) || centre.y < -(centre.w + radius) ||
            centre.y > (centre.w + radius) || centre.z < -(centre.w + radius) ||
            centre.z > (centre.w + radius)) {
            return;
        }
    }

    RenderCommand &command = commands_[count_++];
    command = RenderCommand{};
    command.type = static_cast<u32>(CommandType::DrawIndexed);
    command.mesh = meshIndex;
    command.texture = static_cast<u32>(texture);
    command.color = color;
    command.indexCount = range.indexCount;
    command.firstIndex = range.firstIndex;
    // Baked indices are absolute into the shared array: no base vertex.
    command.firstVertex = 0;
    command.instanceCount = 1;
    command.uvScaleX = uvScale.x > 0.0f ? uvScale.x : 1.0f;
    command.uvScaleY = uvScale.y > 0.0f ? uvScale.y : 1.0f;
    command.uvMeters = uvMeters > 0.01f ? uvMeters : 1.0f;
    for (u32 i = 0; i < 16; ++i) {
        command.mvp[i] = mvp.m[i];
        command.model[i] = model.m[i];
    }
}

void Renderer::drawRange(u32 firstVertex, u32 firstIndex, u32 indexCount, TextureId texture,
                         u32 color, const Mat4 &model, const Mat4 &viewProjection,
                         Vec2 uvScale) noexcept
{
    if (count_ + 2 >= maxCommands_ || indexCount == 0) {
        if (count_ + 2 >= maxCommands_) {
            overflowed_ = true;
        }
        return;
    }

    const Mat4 mvp = viewProjection * model;

    RenderCommand &command = commands_[count_++];
    command = RenderCommand{};
    command.type = static_cast<u32>(CommandType::DrawIndexed);
    command.mesh = 0;
    command.texture = static_cast<u32>(texture);
    command.color = color;
    command.indexCount = indexCount;
    command.firstIndex = firstIndex;
    command.firstVertex = firstVertex;
    command.instanceCount = 1;
    command.uvScaleX = uvScale.x > 0.0f ? uvScale.x : 1.0f;
    command.uvScaleY = uvScale.y > 0.0f ? uvScale.y : 1.0f;
    for (u32 i = 0; i < 16; ++i) {
        command.mvp[i] = mvp.m[i];
        command.model[i] = model.m[i];
    }
}

void Renderer::end() noexcept
{
    if (count_ < maxCommands_) {
        RenderCommand &present = commands_[count_++];
        present = RenderCommand{};
        present.type = static_cast<u32>(CommandType::Present);
        return;
    }
    overflowed_ = true;
}

} // namespace apex::renderer
