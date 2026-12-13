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
    f32 nx = 0.0f;
    f32 ny = 0.0f;
    f32 nz = 0.0f;
    f32 wx = 0.0f;
    f32 wy = 0.0f;
    f32 wz = 0.0f;
    f32 flatLum = 0.0f;
    f32 flatSpec = 0.0f;
    bool flat = false;
};

// Specular strength per material: metal and paint take a highlight, brick and
// grass stay matte.
inline f32 specularFor(renderer::TextureId texture) noexcept
{
    switch (texture) {
    case renderer::TextureId::Metal:
        return 0.80f;
    case renderer::TextureId::White:
        return 0.45f;
    case renderer::TextureId::Checker:
        return 0.30f;
    case renderer::TextureId::Target:
        return 0.35f;
    case renderer::TextureId::Wood:
        return 0.12f;
    // Matte surfaces skip the half-vector work entirely: grass and brick cover
    // most pixels, and a highlight there would only cost time.
    case renderer::TextureId::Asphalt:
    case renderer::TextureId::Brick:
    case renderer::TextureId::Grass:
    default:
        return 0.0f;
    }
}

inline i64 edgeFunction(i32 ax, i32 ay, i32 bx, i32 by, i32 px, i32 py) noexcept
{
    return static_cast<i64>(bx - ax) * static_cast<i64>(py - ay) -
           static_cast<i64>(by - ay) * static_cast<i64>(px - ax);
}

// Shading happens in linear light; the buffer is sRGB. A square root is a
// cheap, good-enough transfer curve and keeps mid tones from looking black.
// The curve is baked into a 1 KiB table: the pixel loop would otherwise pay
// three square roots for every pixel of the screen.
struct SrgbTable {
    f32 value[1024]{};

    SrgbTable() noexcept
    {
        for (u32 i = 0; i < 1024; ++i) {
            const f32 linear = static_cast<f32>(i) * (1.0f / 1023.0f);
            value[i] = std::sqrt(linear) * 255.0f + 0.5f;
        }
    }
};

inline u32 encodeSrgb(f32 linear) noexcept
{
    static const SrgbTable table;
    const f32 scaled = clampf(linear, 0.0f, 1.0f) * 1023.0f + 0.5f;
    return static_cast<u32>(table.value[static_cast<u32>(scaled)]);
}

inline u32 packRgb(f32 r, f32 g, f32 b) noexcept
{
    return (encodeSrgb(r) << 16) | (encodeSrgb(g) << 8) | encodeSrgb(b);
}

// tileBase is the first pixel of the 64x64 atlas tile: the draw works it out
// once, so the pixel loop never divides to find the tile.
inline void sampleAtlas(const u32 *atlas, u32 tileBase, f32 u, f32 v,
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

    const u32 px = static_cast<u32>(wu * static_cast<f32>(renderer::kTileSize))
                   & (renderer::kTileSize - 1u);
    const u32 py = static_cast<u32>(wv * static_cast<f32>(renderer::kTileSize))
                   & (renderer::kTileSize - 1u);
    const u32 texel = atlas[tileBase + py * renderer::kAtlasSize + px];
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
    out.nx = a.nx + (b.nx - a.nx) * t;
    out.ny = a.ny + (b.ny - a.ny) * t;
    out.nz = a.nz + (b.nz - a.nz) * t;
    out.wx = a.wx + (b.wx - a.wx) * t;
    out.wy = a.wy + (b.wy - a.wy) * t;
    out.wz = a.wz + (b.wz - a.wz) * t;
    out.flatLum = a.flatLum + (b.flatLum - a.flatLum) * t;
    out.flatSpec = a.flatSpec + (b.flatSpec - a.flatSpec) * t;
    out.flat = a.flat;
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
                        Vec3 skyColor, Vec3 cameraPosition) noexcept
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
            drawIndexed(command, target, geometry, atlas, skyColor, cameraPosition);
            break;
        case renderer::CommandType::SetPipeline:
        case renderer::CommandType::Present:
            break;
        }
    }
}

void CpuRaster::drawIndexed(const renderer::RenderCommand &command, u32 *target,
                            const renderer::Geometry &geometry, const u32 *atlas,
                            Vec3 skyColor, Vec3 cameraPosition) noexcept
{
    const renderer::MeshRange &range = geometry.meshes[command.mesh];
    if (range.indexCount == 0) {
        return;
    }

    const Mat4 mvp = *reinterpret_cast<const Mat4 *>(command.mvp);
    const Mat4 model = *reinterpret_cast<const Mat4 *>(command.model);

    Surface surface;
    surface.base = Vec3(static_cast<f32>((command.color >> 16) & 0xFFu) * (1.0f / 255.0f),
                        static_cast<f32>((command.color >> 8) & 0xFFu) * (1.0f / 255.0f),
                        static_cast<f32>(command.color & 0xFFu) * (1.0f / 255.0f));
    surface.camera = cameraPosition;
    surface.specular = specularFor(static_cast<renderer::TextureId>(command.texture));

    const Vec3 light = normalize(Vec3(kLightX, kLightY, kLightZ));

    for (u32 i = 0; i + 2 < command.indexCount; i += 3) {
        const u32 i0 = geometry.indices[command.firstIndex + i + 0];
        const u32 i1 = geometry.indices[command.firstIndex + i + 1];
        const u32 i2 = geometry.indices[command.firstIndex + i + 2];

        // Indices are absolute into the global vertex array, so firstVertex is
        // only metadata for a GPU backend's base-vertex call.
        const renderer::Vertex *v[3] = {&geometry.vertices[i0], &geometry.vertices[i1],
                                        &geometry.vertices[i2]};

        // ---- Vertex stage: transform and fog. Lighting waits for the pixel.
        ClipVertex input[3];
        bool anyOutside = false;
        for (u32 k = 0; k < 3; ++k) {
            const Vec4 clip = transform(mvp, Vec4(v[k]->position.x, v[k]->position.y,
                                                  v[k]->position.z, 1.0f));
            const Vec3 worldPosition = transformPoint(model, v[k]->position);
            const Vec3 worldNormal = normalize(transformVector(model, v[k]->normal));

            // Distance fog toward the sky colour keeps the world edges soft.
            // clip.w is the view depth of the vertex.
            ClipVertex &out = input[k];
            out.clip = clip;
            out.u = v[k]->uv.x * command.uvScaleX;
            out.v = v[k]->uv.y * command.uvScaleY;
            out.nx = worldNormal.x;
            out.ny = worldNormal.y;
            out.nz = worldNormal.z;
            out.wx = worldPosition.x;
            out.wy = worldPosition.y;
            out.wz = worldPosition.z;
            if (clip.w < kNearW) {
                anyOutside = true;
            }
        }

        // A face whose three normals agree is flat: light it once here instead
        // of doing the same sum for every pixel it covers.
        bool flat = false;
        f32 flatLum = 0.0f;
        f32 flatSpec = 0.0f;
        const f32 same01 = input[0].nx * input[1].nx + input[0].ny * input[1].ny +
                           input[0].nz * input[1].nz;
        const f32 same02 = input[0].nx * input[2].nx + input[0].ny * input[2].ny +
                           input[0].nz * input[2].nz;
        if (same01 > 0.9999f && same02 > 0.9999f) {
            flat = true;
            const f32 nDotL = input[0].nx * light.x + input[0].ny * light.y +
                              input[0].nz * light.z;
            const f32 diffuse = nDotL > 0.0f ? nDotL : 0.0f;
            const f32 ambient = 0.33f + 0.20f * (0.5f + 0.5f * input[0].ny);
            flatLum = ambient + 0.68f * diffuse;
            if (surface.specular > 0.001f && diffuse > 0.0f) {
                // One highlight per face, aimed from the face centre.
                const f32 cx = (input[0].wx + input[1].wx + input[2].wx) * (1.0f / 3.0f);
                const f32 cy = (input[0].wy + input[1].wy + input[2].wy) * (1.0f / 3.0f);
                const f32 cz = (input[0].wz + input[1].wz + input[2].wz) * (1.0f / 3.0f);
                f32 vx = surface.camera.x - cx;
                f32 vy = surface.camera.y - cy;
                f32 vz = surface.camera.z - cz;
                const f32 viewLength = std::sqrt(vx * vx + vy * vy + vz * vz);
                if (viewLength > 1e-5f) {
                    const f32 invView = 1.0f / viewLength;
                    vx = vx * invView + light.x;
                    vy = vy * invView + light.y;
                    vz = vz * invView + light.z;
                    const f32 halfLength = std::sqrt(vx * vx + vy * vy + vz * vz);
                    if (halfLength > 1e-5f) {
                        f32 s = (input[0].nx * vx + input[0].ny * vy + input[0].nz * vz) /
                                halfLength;
                        if (s > 0.0f) {
                            s *= s;
                            s *= s;
                            s *= s;
                            s *= s;
                            s *= s;
                            flatSpec = surface.specular * s;
                        }
                    }
                }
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
                out.nx = src[k]->nx * invW;
                out.ny = src[k]->ny * invW;
                out.nz = src[k]->nz * invW;
                out.wx = src[k]->wx * invW;
                out.wy = src[k]->wy * invW;
                out.wz = src[k]->wz * invW;
                out.flatLum = flatLum;
                out.flatSpec = flatSpec;
                out.flat = flat;
            }
            rasterizeTriangle(sv, command.texture, target, atlas, surface, skyColor);
        }
    }
}

void CpuRaster::rasterizeTriangle(ScreenVertex *sv, u32 texture, u32 *target,
                                  const u32 *atlas, const Surface &surface,
                                  Vec3 skyColor) noexcept
{
    const Vec3 light = normalize(Vec3(kLightX, kLightY, kLightZ));
    const bool shiny = surface.specular > 0.001f;
    const u32 tileBase = ((texture / 4u) * renderer::kTileSize) * renderer::kAtlasSize +
                         (texture % 4u) * renderer::kTileSize;
    const f32 baseR = surface.base.x;
    const f32 baseG = surface.base.y;
    const f32 baseB = surface.base.z;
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
                            const f32 wRecip = invW > 1e-8f ? 1.0f / invW : 0.0f;
                            f32 r = 1.0f;
                            f32 g = 1.0f;
                            f32 b = 1.0f;

                            if (wRecip > 0.0f) {
                                const f32 texU = (l0 * sv[0].u * sv[0].invW +
                                                  l1 * sv[1].u * sv[1].invW +
                                                  l2 * sv[2].u * sv[2].invW) * wRecip;
                                const f32 texV = (l0 * sv[0].v * sv[0].invW +
                                                  l1 * sv[1].v * sv[1].invW +
                                                  l2 * sv[2].v * sv[2].invW) * wRecip;
                                sampleAtlas(atlas, tileBase, texU, texV, r, g, b);
                            }

                            // ---- Pixel stage: lighting per pixel, not per vertex.
                            // The normal is interpolated across the face and the
                            // highlight follows the surface curvature, so a coarse
                            // 20-triangle sphere still reads as round metal.
                            f32 lum = 0.0f;
                            f32 specular = 0.0f;
                            if (sv[0].flat) {
                                // Flat face: one lighting sum per triangle.
                                lum = sv[0].flatLum;
                                specular = sv[0].flatSpec;
                            } else {
                                f32 nx = (l0 * sv[0].nx * sv[0].invW +
                                          l1 * sv[1].nx * sv[1].invW +
                                          l2 * sv[2].nx * sv[2].invW) * wRecip;
                                f32 ny = (l0 * sv[0].ny * sv[0].invW +
                                          l1 * sv[1].ny * sv[1].invW +
                                          l2 * sv[2].ny * sv[2].invW) * wRecip;
                                f32 nz = (l0 * sv[0].nz * sv[0].invW +
                                          l1 * sv[1].nz * sv[1].invW +
                                          l2 * sv[2].nz * sv[2].invW) * wRecip;
                                const f32 normalLength = std::sqrt(nx * nx + ny * ny + nz * nz);
                                if (normalLength > 1e-6f) {
                                    const f32 invNormal = 1.0f / normalLength;
                                    nx *= invNormal;
                                    ny *= invNormal;
                                    nz *= invNormal;
                                }

                                const f32 nDotL = nx * light.x + ny * light.y + nz * light.z;
                                const f32 diffuse = nDotL > 0.0f ? nDotL : 0.0f;
                                const f32 ambient = 0.33f + 0.20f * (0.5f + 0.5f * ny);
                                lum = ambient + 0.68f * diffuse;

                                if (shiny && diffuse > 0.0f) {
                                    // Half vector between the light and the eye,
                                    // with the Phong exponent 32 built from squarings.
                                    const f32 wx = (l0 * sv[0].wx * sv[0].invW +
                                                    l1 * sv[1].wx * sv[1].invW +
                                                    l2 * sv[2].wx * sv[2].invW) * wRecip;
                                    const f32 wy = (l0 * sv[0].wy * sv[0].invW +
                                                    l1 * sv[1].wy * sv[1].invW +
                                                    l2 * sv[2].wy * sv[2].invW) * wRecip;
                                    const f32 wz = (l0 * sv[0].wz * sv[0].invW +
                                                    l1 * sv[1].wz * sv[1].invW +
                                                    l2 * sv[2].wz * sv[2].invW) * wRecip;
                                    f32 vx = surface.camera.x - wx;
                                    f32 vy = surface.camera.y - wy;
                                    f32 vz = surface.camera.z - wz;
                                    const f32 viewLength =
                                        std::sqrt(vx * vx + vy * vy + vz * vz);
                                    if (viewLength > 1e-5f) {
                                        const f32 invView = 1.0f / viewLength;
                                        vx = vx * invView + light.x;
                                        vy = vy * invView + light.y;
                                        vz = vz * invView + light.z;
                                        const f32 halfLength =
                                            std::sqrt(vx * vx + vy * vy + vz * vz);
                                        if (halfLength > 1e-5f) {
                                            f32 s = (nx * vx + ny * vy + nz * vz) / halfLength;
                                            if (s > 0.0f) {
                                                s *= s; // 2
                                                s *= s; // 4
                                                s *= s; // 8
                                                s *= s; // 16
                                                s *= s; // 32
                                                specular = surface.specular * s;
                                            }
                                        }
                                    }
                                }
                            }

                            // Fog from the pixel's own view depth. Interpolating fog
                            // from the corners bends it badly on a clipped ground
                            // plane: the whole field would fade to sky.
                            const f32 viewDepth = wRecip > 0.0f ? 1.0f / wRecip : 0.0f;
                            const f32 fog = clampf((viewDepth - 70.0f) * (1.0f / 130.0f),
                                                   0.0f, 0.85f);
                            const f32 rr = baseR * r * lum + specular;
                            const f32 gg = baseG * g * lum + specular;
                            const f32 bb = baseB * b * lum + specular;
                            colorRow[x] = packRgb(lerp(rr, skyColor.x, fog),
                                                  lerp(gg, skyColor.y, fog),
                                                  lerp(bb, skyColor.z, fog));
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
