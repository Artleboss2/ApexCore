#pragma once

// CPU skinning: four weighted joint influences per vertex. The SIMD path
// processes four vertices at a time with SSE2; a scalar reference path is kept
// for tests and non-x86 targets.

#include <vector>

#include "animation/skeleton.h"

namespace apex::animation {

struct SkinVertex {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec2 uv{0.0f, 0.0f};
    Vec3 color{0.8f, 0.8f, 0.8f};
    u32 joints[4]{0u, 0u, 0u, 0u};
    f32 weights[4]{1.0f, 0.0f, 0.0f, 0.0f};
};

struct SkinnedMesh {
    std::vector<SkinVertex> vertices;
    std::vector<u32> indices;
};

struct SkinningOutput {
    std::vector<Vec3> positions;
    std::vector<Vec3> normals;
};

[[nodiscard]] bool skinningSimdEnabled() noexcept;
void skinMeshCPU(const Skeleton &skeleton, const Pose &pose, const SkinnedMesh &mesh,
                 const Mat4 &model, SkinningOutput &out) noexcept;
// Zero-allocation runtime variants: paletteScratch and out are preallocated.
void skinMeshCPU(const Skeleton &skeleton, const Pose &pose, const SkinnedMesh &mesh,
                 const Mat4 &model, SkinningOutput &out,
                 std::vector<Mat4> &paletteScratch) noexcept;
void skinMeshCPU(const SkinnedMesh &mesh, const std::vector<Mat4> &palette,
                 SkinningOutput &out) noexcept;
void skinMeshScalar(const Skeleton &skeleton, const Pose &pose, const SkinnedMesh &mesh,
                    const Mat4 &model, SkinningOutput &out) noexcept;

} // namespace apex::animation
