#include "animation/skin.h"

#include <cmath>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define APEX_ANIM_SSE2 1
#else
#define APEX_ANIM_SSE2 0
#endif

namespace apex::animation {

namespace {

void normalizeInfluences(const SkinVertex &vertex, usize paletteSize, u32 outJoints[4],
                         f32 outWeights[4]) noexcept
{
    f32 sum = 0.0f;
    for (u32 k = 0; k < 4u; ++k) {
        const f32 w = vertex.weights[k] > 0.0f ? vertex.weights[k] : 0.0f;
        outWeights[k] = w;
        sum += w;
    }
    if (sum <= 1e-8f) {
        outWeights[0] = 1.0f;
        outWeights[1] = 0.0f;
        outWeights[2] = 0.0f;
        outWeights[3] = 0.0f;
    } else {
        const f32 inv = 1.0f / sum;
        for (u32 k = 0; k < 4u; ++k) {
            outWeights[k] *= inv;
        }
    }
    for (u32 k = 0; k < 4u; ++k) {
        u32 joint = vertex.joints[k];
        if (paletteSize == 0) {
            joint = 0;
        } else if (joint >= paletteSize) {
            joint = static_cast<u32>(paletteSize - 1u);
        }
        outJoints[k] = joint;
    }
}

void skinVertexScalar(const SkinVertex &vertex, const std::vector<Mat4> &palette,
                      Vec3 &outPosition, Vec3 &outNormal) noexcept
{
    if (palette.empty()) {
        outPosition = vertex.position;
        outNormal = normalize(vertex.normal);
        return;
    }
    u32 joints[4]{};
    f32 weights[4]{};
    normalizeInfluences(vertex, palette.size(), joints, weights);
    Vec3 position(0.0f, 0.0f, 0.0f);
    Vec3 normal(0.0f, 0.0f, 0.0f);
    for (u32 k = 0; k < 4u; ++k) {
        if (weights[k] <= 0.0f) {
            continue;
        }
        const Mat4 &m = palette[joints[k]];
        position += transformPoint(m, vertex.position) * weights[k];
        normal += transformVector(m, vertex.normal) * weights[k];
    }
    outPosition = position;
    outNormal = normalize(normal);
}

} // namespace

bool skinningSimdEnabled() noexcept
{
    return APEX_ANIM_SSE2 != 0;
}

void skinMeshScalar(const Skeleton &skeleton, const Pose &pose, const SkinnedMesh &mesh,
                    const Mat4 &model, SkinningOutput &out) noexcept
{
    std::vector<Mat4> palette;
    skeleton.computeSkinPalette(pose, model, palette);
    const usize count = mesh.vertices.size();
    out.positions.resize(count);
    out.normals.resize(count);
    for (usize i = 0; i < count; ++i) {
        skinVertexScalar(mesh.vertices[i], palette, out.positions[i], out.normals[i]);
    }
}

void skinMeshCPU(const Skeleton &skeleton, const Pose &pose, const SkinnedMesh &mesh,
                 const Mat4 &model, SkinningOutput &out) noexcept
{
    std::vector<Mat4> palette;
    skeleton.computeSkinPalette(pose, model, palette);
    skinMeshCPU(mesh, palette, out);
}

void skinMeshCPU(const Skeleton &skeleton, const Pose &pose, const SkinnedMesh &mesh,
                 const Mat4 &model, SkinningOutput &out,
                 std::vector<Mat4> &paletteScratch) noexcept
{
    skeleton.computeSkinPalette(pose, model, paletteScratch);
    skinMeshCPU(mesh, paletteScratch, out);
}

void skinMeshCPU(const SkinnedMesh &mesh, const std::vector<Mat4> &palette,
                 SkinningOutput &out) noexcept
{
    const usize count = mesh.vertices.size();
    out.positions.resize(count);
    out.normals.resize(count);
    if (palette.empty()) {
        for (usize i = 0; i < count; ++i) {
            out.positions[i] = mesh.vertices[i].position;
            out.normals[i] = normalize(mesh.vertices[i].normal);
        }
        return;
    }
#if APEX_ANIM_SSE2
    usize i = 0;
    for (; i + 4u <= count; i += 4u) {
        const SkinVertex &v0 = mesh.vertices[i];
        const SkinVertex &v1 = mesh.vertices[i + 1u];
        const SkinVertex &v2 = mesh.vertices[i + 2u];
        const SkinVertex &v3 = mesh.vertices[i + 3u];
        const __m128 px = _mm_set_ps(v3.position.x, v2.position.x, v1.position.x, v0.position.x);
        const __m128 py = _mm_set_ps(v3.position.y, v2.position.y, v1.position.y, v0.position.y);
        const __m128 pz = _mm_set_ps(v3.position.z, v2.position.z, v1.position.z, v0.position.z);
        const __m128 nx0 = _mm_set_ps(v3.normal.x, v2.normal.x, v1.normal.x, v0.normal.x);
        const __m128 ny0 = _mm_set_ps(v3.normal.y, v2.normal.y, v1.normal.y, v0.normal.y);
        const __m128 nz0 = _mm_set_ps(v3.normal.z, v2.normal.z, v1.normal.z, v0.normal.z);
        __m128 accPx = _mm_setzero_ps();
        __m128 accPy = _mm_setzero_ps();
        __m128 accPz = _mm_setzero_ps();
        __m128 accNx = _mm_setzero_ps();
        __m128 accNy = _mm_setzero_ps();
        __m128 accNz = _mm_setzero_ps();
        u32 joints[4][4]{};
        f32 weights[4][4]{};
        normalizeInfluences(v0, palette.size(), joints[0], weights[0]);
        normalizeInfluences(v1, palette.size(), joints[1], weights[1]);
        normalizeInfluences(v2, palette.size(), joints[2], weights[2]);
        normalizeInfluences(v3, palette.size(), joints[3], weights[3]);
        for (u32 k = 0; k < 4u; ++k) {
            const Mat4 &m0 = palette[joints[0][k]];
            const Mat4 &m1 = palette[joints[1][k]];
            const Mat4 &m2 = palette[joints[2][k]];
            const Mat4 &m3 = palette[joints[3][k]];
            const __m128 c0r0 = _mm_set_ps(m3.m[0], m2.m[0], m1.m[0], m0.m[0]);
            const __m128 c0r1 = _mm_set_ps(m3.m[1], m2.m[1], m1.m[1], m0.m[1]);
            const __m128 c0r2 = _mm_set_ps(m3.m[2], m2.m[2], m1.m[2], m0.m[2]);
            const __m128 c1r0 = _mm_set_ps(m3.m[4], m2.m[4], m1.m[4], m0.m[4]);
            const __m128 c1r1 = _mm_set_ps(m3.m[5], m2.m[5], m1.m[5], m0.m[5]);
            const __m128 c1r2 = _mm_set_ps(m3.m[6], m2.m[6], m1.m[6], m0.m[6]);
            const __m128 c2r0 = _mm_set_ps(m3.m[8], m2.m[8], m1.m[8], m0.m[8]);
            const __m128 c2r1 = _mm_set_ps(m3.m[9], m2.m[9], m1.m[9], m0.m[9]);
            const __m128 c2r2 = _mm_set_ps(m3.m[10], m2.m[10], m1.m[10], m0.m[10]);
            const __m128 c3r0 = _mm_set_ps(m3.m[12], m2.m[12], m1.m[12], m0.m[12]);
            const __m128 c3r1 = _mm_set_ps(m3.m[13], m2.m[13], m1.m[13], m0.m[13]);
            const __m128 c3r2 = _mm_set_ps(m3.m[14], m2.m[14], m1.m[14], m0.m[14]);
            const __m128 rx = _mm_add_ps(
                _mm_add_ps(_mm_mul_ps(c0r0, px), _mm_mul_ps(c1r0, py)),
                _mm_add_ps(_mm_mul_ps(c2r0, pz), c3r0));
            const __m128 ry = _mm_add_ps(
                _mm_add_ps(_mm_mul_ps(c0r1, px), _mm_mul_ps(c1r1, py)),
                _mm_add_ps(_mm_mul_ps(c2r1, pz), c3r1));
            const __m128 rz = _mm_add_ps(
                _mm_add_ps(_mm_mul_ps(c0r2, px), _mm_mul_ps(c1r2, py)),
                _mm_add_ps(_mm_mul_ps(c2r2, pz), c3r2));
            const __m128 nx = _mm_add_ps(
                _mm_add_ps(_mm_mul_ps(c0r0, nx0), _mm_mul_ps(c1r0, ny0)),
                _mm_mul_ps(c2r0, nz0));
            const __m128 ny = _mm_add_ps(
                _mm_add_ps(_mm_mul_ps(c0r1, nx0), _mm_mul_ps(c1r1, ny0)),
                _mm_mul_ps(c2r1, nz0));
            const __m128 nz = _mm_add_ps(
                _mm_add_ps(_mm_mul_ps(c0r2, nx0), _mm_mul_ps(c1r2, ny0)),
                _mm_mul_ps(c2r2, nz0));
            const __m128 w = _mm_set_ps(weights[3][k], weights[2][k], weights[1][k],
                                        weights[0][k]);
            accPx = _mm_add_ps(accPx, _mm_mul_ps(w, rx));
            accPy = _mm_add_ps(accPy, _mm_mul_ps(w, ry));
            accPz = _mm_add_ps(accPz, _mm_mul_ps(w, rz));
            accNx = _mm_add_ps(accNx, _mm_mul_ps(w, nx));
            accNy = _mm_add_ps(accNy, _mm_mul_ps(w, ny));
            accNz = _mm_add_ps(accNz, _mm_mul_ps(w, nz));
        }
        const __m128 len2 = _mm_add_ps(
            _mm_add_ps(_mm_mul_ps(accNx, accNx), _mm_mul_ps(accNy, accNy)),
            _mm_mul_ps(accNz, accNz));
        const __m128 len = _mm_max_ps(_mm_sqrt_ps(len2), _mm_set1_ps(1e-8f));
        const __m128 inv = _mm_div_ps(_mm_set1_ps(1.0f), len);
        accNx = _mm_mul_ps(accNx, inv);
        accNy = _mm_mul_ps(accNy, inv);
        accNz = _mm_mul_ps(accNz, inv);
        alignas(16) f32 tx[4]{};
        alignas(16) f32 ty[4]{};
        alignas(16) f32 tz[4]{};
        alignas(16) f32 tnx[4]{};
        alignas(16) f32 tny[4]{};
        alignas(16) f32 tnz[4]{};
        _mm_store_ps(tx, accPx);
        _mm_store_ps(ty, accPy);
        _mm_store_ps(tz, accPz);
        _mm_store_ps(tnx, accNx);
        _mm_store_ps(tny, accNy);
        _mm_store_ps(tnz, accNz);
        for (u32 lane = 0; lane < 4u; ++lane) {
            out.positions[i + lane] = Vec3(tx[lane], ty[lane], tz[lane]);
            out.normals[i + lane] = Vec3(tnx[lane], tny[lane], tnz[lane]);
        }
    }
    for (; i < count; ++i) {
        skinVertexScalar(mesh.vertices[i], palette, out.positions[i], out.normals[i]);
    }
#else
    for (usize i = 0; i < count; ++i) {
        skinVertexScalar(mesh.vertices[i], palette, out.positions[i], out.normals[i]);
    }
#endif
}

} // namespace apex::animation
