// CPU rasterizer.
//
// Consumes the same command buffer as a GPU backend and writes 0x00RRGGBB
// pixels into the window back buffer. Design points:
//   * 32x32 tiles: a tile's colour and depth stay in L1, so the depth test
//     never leaves the cache and no lock is needed.
//   * 16-bit depth buffer: half the bandwidth of a 32-bit Z buffer.
//   * 28.4 fixed-point screen coordinates: integer edge functions, no crack at
//     triangle seams, no floating point in the inner loop.
//   * Near-plane clipping in clip space, so a ground plane that the camera sits
//     inside still covers the screen.

#include "backend_cpu/cpu_raster.h"

#include <cmath>

#include "core/arena.h"

namespace apex::backend {

namespace {

constexpr u32 kSubPixelBits = 4;
constexpr i32 kSubPixelScale = 1 << kSubPixelBits; // 16 sub-pixel steps per pixel
constexpr f32 kLightX = 0.40f;
constexpr f32 kLightY = 0.82f;
constexpr f32 kLightZ = 0.41f;
// Triangles closer than this to the eye plane are clipped away.
constexpr f32 kNearW = 0.02f;

// A vertex in homogeneous clip space, with the attributes the rasterizer needs.
struct ClipVertex {
    Vec4 clip;
    f32 u = 0.0f;
    f32 v = 0.0f;
    f32 r = 0.0f;
    f32 g = 0.0f;
    f32 b = 0.0f;
};

inline i64 edgeFunction(i32 ax, i32 ay, i32 bx, i32 by, i32 px, i32 py) noexcept
{
    return static_cast<i64>(bx - ax) * static_cast<i64>(py - ay) -
           static_cast<i64>(by - ay) * static_cast<i64>(px - ax);
}

// Shading happens in linear light; the buffer is sRGB. A square root is a
// cheap, good-enough transfer curve and keeps mid tones from looking black.
inline f32 encodeSrgb(f32 linear) noexcept
{
    return std::sqrt(clampf(linear, 0.0f, 1.0f));
}

inline u32 packRgb(f32 r, f32 g, f32 b) noexcept
{
    const u32 ir = static_cast<u32>(encodeSrgb(r) * 255.0f + 0.5f);
    const u32 ig = static_cast<u32>(encodeSrgb(g) * 255.0f + 0.5f);
    const u32 ib = static_cast<u32>(encodeSrgb(b) * 255.0f + 0.5f);
    return (ir << 16) | (ig << 8) | ib;
}

inline void sampleAtlas(const u32 *atlas, u32 textureId, f32 u, f32 v,
                        f32 &outR, f32 &outG, f32 &outB) noexcept
{
    // Wrap without std::floor: texel coordinates are already bounded.
    f32 wu = u - static_cast<f32>(static_cast<i32>(u));
    if (wu < 0.0f) {
        wu += 1.0f;
    }
    f32 wv = v - static_cast<f32>(static_cast<i32>(v));
    if (wv < 0.0f) {
        wv += 1.0f;
    }

    const u32 texel = atlas[renderer::atlasUv(textureId, wu, wv)];
    outR = static_cast<f32>((texel >> 16) & 0xFFu) * (1.0f / 255.0f);
    outG = static_cast<f32>((texel >> 8) & 0xFFu) * (1.0f / 255.0f);
    outB = static_cast<f32>(texel & 0xFFu) * (1.0f / 255.0f);
}

inline ClipVertex mixClip(const ClipVertex &a, const ClipVertex &b, f32 t) noexcept
{
    ClipVertex out;
    out.clip.x = a.clip.x + (b.clip.x - a.clip.x) * t;
    out.clip.y = a.clip.y + (b.clip.y - a.clip.y) * t;
    out.clip.z = a.clip.z + (b.clip.z - a.clip.z) * t;
    out.clip.w = a.clip.w + (b.clip.w - a.clip.w) * t;
    out.u = a.u + (b.u - a.u) * t;
    out.v = a.v + (b.v - a.v) * t;
    out.r = a.r + (b.r - a.r) * t;
    out.g = a.g + (b.g - a.g) * t;
    out.b = a.b + (b.b - a.b) * t;
    return out;
}

} // namespace

bool CpuRaster::init(memory::ArenaAllocator &arena, u32 width, u32 height) noexcept
{
    if (width == 0 || height == 0) {
        return false;
    }
    // 16-bit depth halves the bandwidth of a 32-bit Z buffer and still gives
    // 65k levels, enough at a small internal resolution.
    depth_ = arena.allocateArray<u16>(static_cast<usize>(width) * height);
    if (depth_ == nullptr) {
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

void CpuRaster::execute(const renderer::RenderCommand *commands, u32 count, u32 *target,
                        const renderer::Geometry &geometry, const u32 *atlas,
                        Vec3 skyColor) noexcept
{
    if (depth_ == nullptr || target == nullptr) {
        return;
    }

    const usize pixels = static_cast<usize>(width_) * height_;

    for (u32 i = 0; i < count; ++i) {
        const renderer::RenderCommand &command = commands[i];
        switch (static_cast<renderer::CommandType>(command.type)) {
        case renderer::CommandType::Clear: {
            const f32 cr = static_cast<f32>((command.color >> 16) & 0xFFu) * (1.0f / 255.0f);
            const f32 cg = static_cast<f32>((command.color >> 8) & 0xFFu) * (1.0f / 255.0f);
            const f32 cb = static_cast<f32>(command.color & 0xFFu) * (1.0f / 255.0f);
            const u32 clearPixel = packRgb(cr, cg, cb);
            for (usize p = 0; p < pixels; ++p) {
                target[p] = clearPixel;
            }
            for (usize p = 0; p < pixels; ++p) {
                depth_[p] = 0xFFFFu;
            }
            break;
        }
        case renderer::CommandType::DrawIndexed:
            drawIndexed(command, target, geometry, atlas, skyColor);
            break;
        case renderer::CommandType::SetPipeline:
        case renderer::CommandType::Present:
            break;
        }
    }
}

void CpuRaster::drawIndexed(const renderer::RenderCommand &command, u32 *target,
                            const renderer::Geometry &geometry, const u32 *atlas,
                            Vec3 skyColor) noexcept
{
    const renderer::MeshRange &range = geometry.meshes[command.mesh];
    if (range.indexCount == 0) {
        return;
    }

    const Mat4 mvp = *reinterpret_cast<const Mat4 *>(command.mvp);
    const Mat4 model = *reinterpret_cast<const Mat4 *>(command.model);

    const f32 baseR = static_cast<f32>((command.color >> 16) & 0xFFu) * (1.0f / 255.0f);
    const f32 baseG = static_cast<f32>((command.color >> 8) & 0xFFu) * (1.0f / 255.0f);
    const f32 baseB = static_cast<f32>(command.color & 0xFFu) * (1.0f / 255.0f);

    const Vec3 light = normalize(Vec3(kLightX, kLightY, kLightZ));

    for (u32 i = 0; i + 2 < command.indexCount; i += 3) {
        const u32 i0 = geometry.indices[command.firstIndex + i + 0];
        const u32 i1 = geometry.indices[command.firstIndex + i + 1];
        const u32 i2 = geometry.indices[command.firstIndex + i + 2];

        // Indices are absolute into the global vertex array, so firstVertex is
        // only metadata for a GPU backend's base-vertex call.
        const renderer::Vertex *v[3] = {&geometry.vertices[i0], &geometry.vertices[i1],
                                        &geometry.vertices[i2]};

        // ---- Vertex stage: transform, light, fog.
        ClipVertex input[3];
        bool anyOutside = false;
        for (u32 k = 0; k < 3; ++k) {
            const Vec4 clip = transform(mvp, Vec4(v[k]->position.x, v[k]->position.y,
                                                  v[k]->position.z, 1.0f));

            const Vec3 worldNormal = normalize(transformVector(model, v[k]->normal));
            const f32 nDotL = dot(worldNormal, light);
            const f32 diffuse = nDotL > 0.0f ? nDotL : 0.0f;
            const f32 ambient = 0.34f + 0.22f * (0.5f + 0.5f * worldNormal.y);
            const f32 shade = ambient + 0.66f * diffuse;

            // Distance fog toward the sky colour keeps the world edges soft.
            // clip.w is the view depth of the vertex.
            const f32 fog = clampf((clip.w - 70.0f) * (1.0f / 130.0f), 0.0f, 0.85f);
            const f32 r = lerp(baseR * shade, skyColor.x, fog);
            const f32 g = lerp(baseG * shade, skyColor.y, fog);
            const f32 b = lerp(baseB * shade, skyColor.z, fog);

            ClipVertex &out = input[k];
            out.clip = clip;
            out.u = v[k]->uv.x * command.uvScaleX;
            out.v = v[k]->uv.y * command.uvScaleY;
            out.r = r;
            out.g = g;
            out.b = b;
            if (clip.w < kNearW) {
                anyOutside = true;
            }
        }

        // ---- Near plane clipping (Sutherland-Hodgman against w >= kNearW).
        ClipVertex polygon[4];
        u32 polygonCount = 0;
        if (!anyOutside) {
            polygon[0] = input[0];
            polygon[1] = input[1];
            polygon[2] = input[2];
            polygonCount = 3;
        } else {
            for (u32 k = 0; k < 3; ++k) {
                const ClipVertex &a = input[k];
                const ClipVertex &b = input[(k + 1) % 3];
                const bool insideA = a.clip.w >= kNearW;
                const bool insideB = b.clip.w >= kNearW;
                if (insideA && polygonCount < 4) {
                    polygon[polygonCount++] = a;
                }
                if (insideA != insideB && polygonCount < 4) {
                    const f32 t = (kNearW - a.clip.w) / (b.clip.w - a.clip.w);
                    polygon[polygonCount++] = mixClip(a, b, t);
                }
            }
            if (polygonCount < 3) {
                continue;
            }
        }

        // ---- Project and rasterize the resulting fan.
        for (u32 fan = 1; fan + 1 < polygonCount; ++fan) {
            const ClipVertex *src[3] = {&polygon[0], &polygon[fan], &polygon[fan + 1]};
            ScreenVertex sv[3];
            for (u32 k = 0; k < 3; ++k) {
                const f32 invW = 1.0f / src[k]->clip.w;
                const f32 ndcX = src[k]->clip.x * invW;
                const f32 ndcY = src[k]->clip.y * invW;
                const f32 ndcZ = src[k]->clip.z * invW;

                ScreenVertex &out = sv[k];
                out.x = (ndcX * 0.5f + 0.5f) * static_cast<f32>(width_);
                out.y = (0.5f - ndcY * 0.5f) * static_cast<f32>(height_);
                out.z = ndcZ * 0.5f + 0.5f;
                out.u = src[k]->u * invW;
                out.v = src[k]->v * invW;
                out.invW = invW;
                out.r = src[k]->r;
                out.g = src[k]->g;
                out.b = src[k]->b;
            }
            rasterizeTriangle(sv, command.texture, target, atlas);
        }
    }
}

void CpuRaster::rasterizeTriangle(ScreenVertex *sv, u32 texture, u32 *target,
                                  const u32 *atlas) noexcept
{
    i32 x0 = static_cast<i32>(sv[0].x * static_cast<f32>(kSubPixelScale));
    i32 y0 = static_cast<i32>(sv[0].y * static_cast<f32>(kSubPixelScale));
    i32 x1 = static_cast<i32>(sv[1].x * static_cast<f32>(kSubPixelScale));
    i32 y1 = static_cast<i32>(sv[1].y * static_cast<f32>(kSubPixelScale));
    i32 x2 = static_cast<i32>(sv[2].x * static_cast<f32>(kSubPixelScale));
    i32 y2 = static_cast<i32>(sv[2].y * static_cast<f32>(kSubPixelScale));

    i64 area = edgeFunction(x0, y0, x1, y1, x2, y2);
    if (area == 0) {
        return;
    }
    if (area < 0) {
        // Two-sided rasterization: swap the winding instead of culling, so a
        // flipped quad still shows up.
        const i32 tx = x1;
        const i32 ty = y1;
        x1 = x2;
        y1 = y2;
        x2 = tx;
        y2 = ty;
        ScreenVertex tv = sv[1];
        sv[1] = sv[2];
        sv[2] = tv;
        area = -area;
    }
    const f32 inverseArea = 1.0f / static_cast<f32>(area);

    // Pixel bounding box.
    const i32 minX = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    const i32 maxX = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    const i32 minY = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    const i32 maxY = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);

    const i32 pxMin = (minX >> kSubPixelBits) < 0 ? 0 : (minX >> kSubPixelBits);
    const i32 pyMin = (minY >> kSubPixelBits) < 0 ? 0 : (minY >> kSubPixelBits);
    const i32 pxMax = (maxX >> kSubPixelBits) >= static_cast<i32>(width_)
                          ? static_cast<i32>(width_) - 1
                          : (maxX >> kSubPixelBits);
    const i32 pyMax = (maxY >> kSubPixelBits) >= static_cast<i32>(height_)
                          ? static_cast<i32>(height_) - 1
                          : (maxY >> kSubPixelBits);
    if (pxMin > pxMax || pyMin > pyMax) {
        return;
    }

    // Edge stepping: constant increment per pixel step, integers only.
    const i64 stepX0 = -static_cast<i64>(y2 - y1) * kSubPixelScale;
    const i64 stepX1 = -static_cast<i64>(y0 - y2) * kSubPixelScale;
    const i64 stepX2 = -static_cast<i64>(y1 - y0) * kSubPixelScale;

    const i32 sampleOffset = kSubPixelScale / 2;

    for (i32 tileY = (pyMin / static_cast<i32>(kTileSize)) * static_cast<i32>(kTileSize);
         tileY <= pyMax; tileY += static_cast<i32>(kTileSize)) {
        const i32 tileYEnd = tileY + static_cast<i32>(kTileSize) - 1;
        const i32 yStart = tileY < pyMin ? pyMin : tileY;
        const i32 yEnd = tileYEnd > pyMax ? pyMax : tileYEnd;

        for (i32 tileX = (pxMin / static_cast<i32>(kTileSize)) * static_cast<i32>(kTileSize);
             tileX <= pxMax; tileX += static_cast<i32>(kTileSize)) {
            const i32 tileXEnd = tileX + static_cast<i32>(kTileSize) - 1;
            const i32 xStart = tileX < pxMin ? pxMin : tileX;
            const i32 xEnd = tileXEnd > pxMax ? pxMax : tileXEnd;

            for (i32 y = yStart; y <= yEnd; ++y) {
                const i32 sampleY = y * kSubPixelScale + sampleOffset;
                const i32 sampleX0 = xStart * kSubPixelScale + sampleOffset;

                i64 w0 = edgeFunction(x1, y1, x2, y2, sampleX0, sampleY);
                i64 w1 = edgeFunction(x2, y2, x0, y0, sampleX0, sampleY);
                i64 w2 = edgeFunction(x0, y0, x1, y1, sampleX0, sampleY);

                u16 *depthRow = depth_ + static_cast<usize>(y) * width_;
                u32 *colorRow = target + static_cast<usize>(y) * width_;

                for (i32 x = xStart; x <= xEnd; ++x) {
                    if (w0 >= 0 && w1 >= 0 && w2 >= 0) {
                        const f32 l0 = static_cast<f32>(w0) * inverseArea;
                        const f32 l1 = static_cast<f32>(w1) * inverseArea;
                        const f32 l2 = static_cast<f32>(w2) * inverseArea;

                        const f32 z = l0 * sv[0].z + l1 * sv[1].z + l2 * sv[2].z;
                        const u16 depth = static_cast<u16>(clampf(z, 0.0f, 1.0f) * 65535.0f);

                        if (depth <= depthRow[x]) {
                            const f32 invW = l0 * sv[0].invW + l1 * sv[1].invW +
                                             l2 * sv[2].invW;
                            f32 r = l0 * sv[0].r + l1 * sv[1].r + l2 * sv[2].r;
                            f32 g = l0 * sv[0].g + l1 * sv[1].g + l2 * sv[2].g;
                            f32 b = l0 * sv[0].b + l1 * sv[1].b + l2 * sv[2].b;

                            if (invW > 1e-8f) {
                                const f32 texU = (l0 * sv[0].u * sv[0].invW +
                                                  l1 * sv[1].u * sv[1].invW +
                                                  l2 * sv[2].u * sv[2].invW) / invW;
                                const f32 texV = (l0 * sv[0].v * sv[0].invW +
                                                  l1 * sv[1].v * sv[1].invW +
                                                  l2 * sv[2].v * sv[2].invW) / invW;

                                f32 tr = 1.0f;
                                f32 tg = 1.0f;
                                f32 tb = 1.0f;
                                sampleAtlas(atlas, texture, texU, texV, tr, tg, tb);
                                r *= tr;
                                g *= tg;
                                b *= tb;
                            }

                            colorRow[x] = packRgb(r, g, b);
                            depthRow[x] = depth;
                        }
                    }

                    w0 += stepX0;
                    w1 += stepX1;
                    w2 += stepX2;
                }
            }
        }
    }
}

} // namespace apex::backend
