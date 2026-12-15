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
#include <cstdio>
#include <cstdlib>

#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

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

// Closed solids only: their back faces never reach the screen, so half of a
// sphere's triangles can be dropped before any pixel work. Quads, car shells
// and tessellated patches stay two-sided, because a player may look at them
// from behind.
inline bool closedSolid(renderer::MeshId mesh) noexcept
{
    switch (mesh) {
    case renderer::MeshId::Box:
    case renderer::MeshId::Sphere:
    case renderer::MeshId::Cylinder:
    case renderer::MeshId::Prop:
        return true;
    default:
        return false;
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

// One table for the whole program, built before main runs. A function-local
// static would put a thread-safe initialisation guard in the pixel loop.
const SrgbTable g_srgb;

inline u32 encodeSrgb(f32 linear) noexcept
{
    const f32 scaled = clampf(linear, 0.0f, 1.0f) * 1023.0f + 0.5f;
    return static_cast<u32>(g_srgb.value[static_cast<u32>(scaled)]);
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

// One SSE estimate plus one Newton step: about 24 bits, four cycles, where a
// full division costs about twenty. The pixel loop needs 1/w on every pixel.
inline f32 fastRecip(f32 x) noexcept
{
#if defined(__SSE2__)
    const __m128 v = _mm_set_ss(x);
    __m128 r = _mm_rcp_ss(v);
    r = _mm_mul_ss(r, _mm_sub_ss(_mm_set_ss(2.0f), _mm_mul_ss(v, r)));
    return _mm_cvtss_f32(r);
#else
    return 1.0f / x;
#endif
}

// Unit normal without a square root and a divide: one SSE estimate plus one
// Newton step. The vertex stage runs it three times per triangle.
inline Vec3 normalizeFast(Vec3 v) noexcept
{
    const f32 lengthSquared = v.x * v.x + v.y * v.y + v.z * v.z;
    if (lengthSquared < 1e-12f) {
        return Vec3(0.0f, 0.0f, 0.0f);
    }
    const f32 inv = fastRecip(std::sqrt(lengthSquared));
    return Vec3(v.x * inv, v.y * inv, v.z * inv);
}

// One texel of a 64x64 atlas tile. The +16384 keeps the cast positive for the
// negative coordinates a wrapped UV produces, and the mask does the wrap.
inline u32 sampleTexel(const u32 *atlas, u32 tileBase, f32 u, f32 v) noexcept
{
    const i32 tx = static_cast<i32>(u * 64.0f + 16384.0f) & 63;
    const i32 ty = static_cast<i32>(v * 64.0f + 16384.0f) & 63;
    return atlas[tileBase + static_cast<u32>(ty) * renderer::kAtlasSize +
                 static_cast<u32>(tx)];
}

// Four texels averaged, for a face whose texture is smaller than a pixel. A
// mip chain would be better, but a 2x2 box already removes most of the
// shimmering of a distant tiled ground, and it costs four loads that stay in
// the same cache line pair.
inline u32 sampleTexelBox2(const u32 *atlas, u32 tileBase, f32 u, f32 v) noexcept
{
    const i32 tx = static_cast<i32>(u * 64.0f + 16384.0f) & 63;
    const i32 ty = static_cast<i32>(v * 64.0f + 16384.0f) & 63;
    const i32 tx1 = (tx + 1) & 63;
    const i32 ty1 = (ty + 1) & 63;
    const usize row0 = tileBase + static_cast<u32>(ty) * renderer::kAtlasSize;
    const usize row1 = tileBase + static_cast<u32>(ty1) * renderer::kAtlasSize;
    const u32 a = atlas[row0 + static_cast<u32>(tx)];
    const u32 b = atlas[row0 + static_cast<u32>(tx1)];
    const u32 c = atlas[row1 + static_cast<u32>(tx)];
    const u32 d = atlas[row1 + static_cast<u32>(tx1)];
    const u32 r = (((a >> 16) & 0xFFu) + ((b >> 16) & 0xFFu) + ((c >> 16) & 0xFFu) +
                   ((d >> 16) & 0xFFu)) >> 2;
    const u32 g = (((a >> 8) & 0xFFu) + ((b >> 8) & 0xFFu) + ((c >> 8) & 0xFFu) +
                   ((d >> 8) & 0xFFu)) >> 2;
    const u32 bl = ((a & 0xFFu) + (b & 0xFFu) + (c & 0xFFu) + (d & 0xFFu)) >> 2;
    return (r << 16) | (g << 8) | bl;
}

// Floor division for a positive divisor: the rounding a scan line needs, since
// C++ truncates toward zero.
inline i64 floorDiv(i64 a, i64 b) noexcept
{
    i64 q = a / b;
    if (a < 0 && a % b != 0) {
        --q;
    }
    return q;
}

// Narrow [lo, hi] with one edge equation: w + step*t >= 0 for t = x - pxMin.
// Returns false when the whole row is outside that edge.
inline bool rowSpan(i64 w, i64 step, i32 pxMin, i64 &lo, i64 &hi) noexcept
{
    if (step > 0) {
        // t >= -w/step, rounded up.
        const i64 t = -floorDiv(w, step);
        const i64 x = static_cast<i64>(pxMin) + t;
        if (x > lo) {
            lo = x;
        }
        return true;
    }
    if (step < 0) {
        // t <= w/(-step), rounded down.
        const i64 t = floorDiv(w, -step);
        const i64 x = static_cast<i64>(pxMin) + t;
        if (x < hi) {
            hi = x;
        }
        return true;
    }
    return w >= 0;
}

// One triangle after setup. Every interpolant is a plane equation in screen
// space, so the scan loop only adds: no edge function and no barycentric
// multiply per pixel. Flat faces shade with one integer multiply per channel
// (lightR, curve folded in); curved faces interpolate the normal and the world
// position and run the Phong sum per pixel.
struct Span {
    const u32 *atlas = nullptr;
    u16 *depth = nullptr;
    u32 *target = nullptr;
    u32 width = 0;
    u32 tileBase = 0;

    // Flat faces: one 8.8 light factor per channel and a specular add, all in
    // the encoded (sRGB) space of the buffer.
    u32 lightR = 0;
    u32 lightG = 0;
    u32 lightB = 0;
    u32 spec = 0;
    // Curved faces: tint, eye and specular strength for the per-pixel sum.
    Vec3 base{1.0f, 1.0f, 1.0f};
    Vec3 camera{0.0f, 0.0f, 0.0f};
    f32 specular = 0.0f;
    Vec3 skyLinear{0.0f, 0.0f, 0.0f};
    u32 skyR = 0;
    u32 skyG = 0;
    u32 skyB = 0;
    u32 fog = 0;
    bool fogVaries = false;
    // The face draws its texture smaller than a pixel: average 2x2 texels so a
    // distant tiled ground does not sparkle.
    bool boxFilter = false;
    // Fade toward the tile average with distance: from farStart metres the
    // detail of the tile is below one pixel, so it turns into its average colour
    // (what a mip level would give) instead of a moire pattern.
    f32 farStart = 1.0e9f;
    f32 farScale = 0.0f;
    u32 averageColor = 0;
    // Depth units pulled toward the eye for this face (see Surface::depthBias).
    u16 depthBias = 0;

    i32 pxMin = 0;
    i32 pxMax = 0;
    i32 pyMin = 0;
    i32 pyMax = 0;

    // Interpolants at the first pixel, then one gradient per step of x and y.
    f32 iw = 0.0f;
    f32 u = 0.0f;
    f32 v = 0.0f;
    f32 nx = 0.0f, ny = 0.0f, nz = 0.0f;
    f32 wx = 0.0f, wy = 0.0f, wz = 0.0f;
    f32 diwX = 0.0f, diwY = 0.0f;
    f32 duX = 0.0f, duY = 0.0f;
    f32 dvX = 0.0f, dvY = 0.0f;
    f32 dnxX = 0.0f, dnxY = 0.0f;
    f32 dnyX = 0.0f, dnyY = 0.0f;
    f32 dnzX = 0.0f, dnzY = 0.0f;
    f32 dwxX = 0.0f, dwxY = 0.0f;
    f32 dwyX = 0.0f, dwyY = 0.0f;
    f32 dwzX = 0.0f, dwzY = 0.0f;
    i64 w0 = 0, w1 = 0, w2 = 0;
    i64 sx0 = 0, sx1 = 0, sx2 = 0;
    i64 sy0 = 0, sy1 = 0, sy2 = 0;
};

template <bool kCurved>
inline u32 rasterizeSpan(const Span &s) noexcept
{
    u64 pixels = 0;
    [[maybe_unused]] const Vec3 light = normalize(Vec3(kLightX, kLightY, kLightZ));
    [[maybe_unused]] const bool shiny = s.specular > 0.001f;

    f32 iw = s.iw;
    f32 u = s.u;
    f32 v = s.v;
    [[maybe_unused]] f32 nx = s.nx;
    [[maybe_unused]] f32 ny = s.ny;
    [[maybe_unused]] f32 nz = s.nz;
    [[maybe_unused]] f32 wx = s.wx;
    [[maybe_unused]] f32 wy = s.wy;
    [[maybe_unused]] f32 wz = s.wz;
    i64 w0 = s.w0;
    i64 w1 = s.w1;
    i64 w2 = s.w2;

    for (i32 y = s.pyMin; y <= s.pyMax; ++y) {
        f32 riw = iw;
        f32 ru = u;
        f32 rv = v;
        [[maybe_unused]] f32 rnx = nx;
        [[maybe_unused]] f32 rny = ny;
        [[maybe_unused]] f32 rnz = nz;
        [[maybe_unused]] f32 rwx = wx;
        [[maybe_unused]] f32 rwy = wy;
        [[maybe_unused]] f32 rwz = wz;
        i64 rw0 = w0;
        i64 rw1 = w1;
        i64 rw2 = w2;
        u16 *depthRow = s.depth + static_cast<usize>(y) * s.width;
        u32 *colorRow = s.target + static_cast<usize>(y) * s.width;

        // ---- Exact span of the row. The three edge equations say where the
        // triangle starts and stops, so the loop runs over the pixels it covers
        // instead of the bounding box: a sphere made of 480 small triangles
        // visits its own area, not ten times that.
        i64 lo = s.pxMin;
        i64 hi = s.pxMax;
        if (!rowSpan(rw0, s.sx0, s.pxMin, lo, hi) ||
            !rowSpan(rw1, s.sx1, s.pxMin, lo, hi) ||
            !rowSpan(rw2, s.sx2, s.pxMin, lo, hi) || lo > hi) {
            lo = 1;
            hi = 0;
        } else {
            pixels += static_cast<u64>(hi - lo + 1);
        }
        if (lo > s.pxMin && lo <= hi) {
            const f32 skip = static_cast<f32>(lo - s.pxMin);
            riw += s.diwX * skip;
            ru += s.duX * skip;
            rv += s.dvX * skip;
            if constexpr (kCurved) {
                rnx += s.dnxX * skip;
                rny += s.dnyX * skip;
                rnz += s.dnzX * skip;
                rwx += s.dwxX * skip;
                rwy += s.dwyX * skip;
                rwz += s.dwzX * skip;
            }
        }

        for (i32 x = static_cast<i32>(lo); x <= static_cast<i32>(hi); ++x) {
            {
                // Depth is the distance to the eye, in linear steps of 3.8 mm
                // over 250 m. The usual 16-bit NDC z spends almost every level
                // near the eye and fights at 50 m: this one keeps the road on
                // the ground and the hills on the grass.
                const f32 viewDepth = fastRecip(riw);
                const f32 depthMeters = viewDepth * (65535.0f / 250.0f);
                const f32 biased = depthMeters - static_cast<f32>(s.depthBias);
                const u16 depth = static_cast<u16>(biased > 0.0f ? biased : 0.0f);
                if (depth <= depthRow[x]) {
                    u32 texel = s.boxFilter
                                    ? sampleTexelBox2(s.atlas, s.tileBase, ru * viewDepth,
                                                      rv * viewDepth)
                                    : sampleTexel(s.atlas, s.tileBase, ru * viewDepth,
                                                  rv * viewDepth);
                    if (s.farScale > 0.0f) {
                        const f32 far = (viewDepth - s.farStart) * s.farScale;
                        if (far > 0.0f) {
                            const f32 t = far > 1.0f ? 1.0f : far;
                            const u32 avg = s.averageColor;
                            const u32 r = static_cast<u32>(
                                static_cast<f32>((texel >> 16) & 0xFFu) * (1.0f - t) +
                                static_cast<f32>((avg >> 16) & 0xFFu) * t);
                            const u32 g = static_cast<u32>(
                                static_cast<f32>((texel >> 8) & 0xFFu) * (1.0f - t) +
                                static_cast<f32>((avg >> 8) & 0xFFu) * t);
                            const u32 b = static_cast<u32>(
                                static_cast<f32>(texel & 0xFFu) * (1.0f - t) +
                                static_cast<f32>(avg & 0xFFu) * t);
                            texel = (r << 16) | (g << 8) | b;
                        }
                    }
                    u32 pixel = 0;

                    if constexpr (kCurved) {
                        // Per-pixel lighting: the normal and the world position
                        // arrive divided by w, one multiply by the depth gives
                        // them back. A coarse sphere then still reads as round
                        // metal instead of a faceted ball.
                        f32 ax = rnx * viewDepth;
                        f32 ay = rny * viewDepth;
                        f32 az = rnz * viewDepth;
                        const f32 normalLength = std::sqrt(ax * ax + ay * ay + az * az);
                        if (normalLength > 1e-6f) {
                            const f32 invNormal = 1.0f / normalLength;
                            ax *= invNormal;
                            ay *= invNormal;
                            az *= invNormal;
                        }
                        const f32 nDotL = ax * light.x + ay * light.y + az * light.z;
                        const f32 diffuse = nDotL > 0.0f ? nDotL : 0.0f;
                        const f32 ambient = 0.33f + 0.20f * (0.5f + 0.5f * ay);
                        const f32 lum = ambient + 0.68f * diffuse;

                        f32 highlight = 0.0f;
                        if (shiny && diffuse > 0.0f) {
                            const f32 ex = s.camera.x - rwx * viewDepth;
                            const f32 ey = s.camera.y - rwy * viewDepth;
                            const f32 ez = s.camera.z - rwz * viewDepth;
                            const f32 viewLength = std::sqrt(ex * ex + ey * ey + ez * ez);
                            if (viewLength > 1e-5f) {
                                const f32 invView = 1.0f / viewLength;
                                f32 hx = ex * invView + light.x;
                                f32 hy = ey * invView + light.y;
                                f32 hz = ez * invView + light.z;
                                const f32 halfLength =
                                    std::sqrt(hx * hx + hy * hy + hz * hz);
                                if (halfLength > 1e-5f) {
                                    const f32 d = (ax * hx + ay * hy + az * hz) / halfLength;
                                    // No visible highlight below 0.55, and no
                                    // denormal squarings either.
                                    if (d > 0.55f) {
                                        f32 p = d * d;
                                        p *= p;
                                        p *= p;
                                        p *= p;
                                        p *= p;
                                        p *= p;
                                        highlight = s.specular * p;
                                    }
                                }
                            }
                        }

                        const f32 tr = static_cast<f32>((texel >> 16) & 0xFFu) *
                                       (1.0f / 255.0f);
                        const f32 tg = static_cast<f32>((texel >> 8) & 0xFFu) *
                                       (1.0f / 255.0f);
                        const f32 tb = static_cast<f32>(texel & 0xFFu) *
                                       (1.0f / 255.0f);
                        const f32 rr = s.base.x * tr * lum + highlight;
                        const f32 gg = s.base.y * tg * lum + highlight;
                        const f32 bb = s.base.z * tb * lum + highlight;
                        const f32 fog = clampf((viewDepth - 70.0f) * (1.0f / 130.0f),
                                               0.0f, 0.85f);
                        pixel = packRgb(lerp(rr, s.skyLinear.x, fog),
                                        lerp(gg, s.skyLinear.y, fog),
                                        lerp(bb, s.skyLinear.z, fog));
                    } else {
                        // Shading in integer space: lightR already carries the
                        // sRGB curve, so this matches the per-pixel path.
                        u32 r = (((texel >> 16) & 0xFFu) * s.lightR) >> 8;
                        u32 g = (((texel >> 8) & 0xFFu) * s.lightG) >> 8;
                        u32 b = ((texel & 0xFFu) * s.lightB) >> 8;
                        r += s.spec;
                        g += s.spec;
                        b += s.spec;
                        r = r > 255u ? 255u : r;
                        g = g > 255u ? 255u : g;
                        b = b > 255u ? 255u : b;

                        u32 fog = s.fog;
                        if (s.fogVaries) {
                            const f32 t = (viewDepth - 70.0f) * (217.0f / 130.0f);
                            fog = static_cast<u32>(t < 0.0f ? 0.0f
                                                           : (t > 217.0f ? 217.0f : t));
                        }
                        if (fog != 0u) {
                            // 0..217 in 8 bits: fog never hides a face
                            // completely, so the shift blend stays in range.
                            const i32 f = static_cast<i32>(fog);
                            r = static_cast<u32>(static_cast<i32>(r) +
                                                 (((static_cast<i32>(s.skyR) -
                                                    static_cast<i32>(r)) * f) >> 8));
                            g = static_cast<u32>(static_cast<i32>(g) +
                                                 (((static_cast<i32>(s.skyG) -
                                                    static_cast<i32>(g)) * f) >> 8));
                            b = static_cast<u32>(static_cast<i32>(b) +
                                                 (((static_cast<i32>(s.skyB) -
                                                    static_cast<i32>(b)) * f) >> 8));
                        }
                        pixel = (r << 16) | (g << 8) | b;
                    }

                    colorRow[x] = pixel;
                    depthRow[x] = depth;
                }
            }
            riw += s.diwX;
            ru += s.duX;
            rv += s.dvX;
            if constexpr (kCurved) {
                rnx += s.dnxX;
                rny += s.dnyX;
                rnz += s.dnzX;
                rwx += s.dwxX;
                rwy += s.dwyX;
                rwz += s.dwzX;
            }
        }

        w0 += s.sy0;
        w1 += s.sy1;
        w2 += s.sy2;
        iw += s.diwY;
        u += s.duY;
        v += s.dvY;
        if constexpr (kCurved) {
            nx += s.dnxY;
            ny += s.dnyY;
            nz += s.dnzY;
            wx += s.dwxY;
            wy += s.dwyY;
            wz += s.dwzY;
        }
    }

    return static_cast<u32>(pixels);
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
    scissorWidth_ = static_cast<i32>(width);
    scissorHeight_ = static_cast<i32>(height);

    // Flush denormals to zero. A specular term raised to the 32nd power falls
    // far below 1e-38, and on x86 a denormal multiply costs about a hundred
    // cycles instead of one: the whole pixel loop would crawl for nothing.
#if defined(__SSE2__)
    _mm_setcsr(_mm_getcsr() | 0x8040u);
#endif

    // One strip per core, main thread included. APEX_THREADS lets a capture or
    // a benchmark force the single-threaded path for comparison.
    u32 workers = 0;
    const u32 cores = std::thread::hardware_concurrency();
    if (cores > 1) {
        workers = cores - 1u;
        if (workers > kMaxWorkers) {
            workers = kMaxWorkers;
        }
    }
    if (const char *setting = std::getenv("APEX_THREADS")) {
        const int parsed = std::atoi(setting);
        workers = parsed > 0 ? static_cast<u32>(parsed - 1) : 0u;
        if (workers > kMaxWorkers) {
            workers = kMaxWorkers;
        }
    }

    for (u32 i = 0; i < workers; ++i) {
        workers_[i] = std::thread([this, i] { worker(i); });
    }
    workerCount_ = workers;
    std::printf("[ApexCore] render threads: %u\n", static_cast<unsigned>(workers + 1u));
    return true;
}

void CpuRaster::shutdown() noexcept
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) {
            return;
        }
        stop_ = true;
    }
    wake_.notify_all();
    for (u32 i = 0; i < workerCount_; ++i) {
        if (workers_[i].joinable()) {
            workers_[i].join();
        }
    }
    workerCount_ = 0;
}

CpuRaster::~CpuRaster()
{
    shutdown();
}

CpuRaster::FrameStats CpuRaster::frameStats() const noexcept
{
    FrameStats stats;
    const u32 bands = bandCount_;
    for (u32 i = 0; i < bands && i < kMaxWorkers + 1u; ++i) {
        stats.triangles += bandTriangles_[i];
        stats.pixels += bandPixels_[i];
    }
    return stats;
}

void CpuRaster::setScissor(i32 x, i32 y, i32 width, i32 height) noexcept
{
    if (width <= 0 || height <= 0) {
        scissorX_ = 0;
        scissorY_ = 0;
        scissorWidth_ = static_cast<i32>(width_);
        scissorHeight_ = static_cast<i32>(height_);
        return;
    }
    scissorX_ = x < 0 ? 0 : (x > static_cast<i32>(width_) ? static_cast<i32>(width_) : x);
    scissorY_ = y < 0 ? 0 : (y > static_cast<i32>(height_) ? static_cast<i32>(height_) : y);
    scissorWidth_ = x + width > static_cast<i32>(width_) ? static_cast<i32>(width_) - scissorX_
                                                         : width;
    scissorHeight_ = y + height > static_cast<i32>(height_)
                         ? static_cast<i32>(height_) - scissorY_
                         : height;
}

void CpuRaster::worker(u32 index) noexcept
{
    u32 seen = 0;
    for (;;) {
        Job job;
        u32 bands = 1;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this, seen] { return stop_ || generation_ != seen; });
            if (stop_) {
                return;
            }
            seen = generation_;
            job = job_;
            bands = bands_;
        }

        renderBand(job, index + 1u, bands);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (--pending_ == 0u) {
                done_.notify_one();
            }
        }
    }
}

void CpuRaster::execute(const renderer::RenderCommand *commands, u32 count, u32 *target,
                        const renderer::Geometry &geometry, const u32 *atlas,
                        Vec3 skyColor, Vec3 cameraPosition) noexcept
{
    if (depth_ == nullptr || target == nullptr) {
        return;
    }

    // Tile averages, once per program: sixteen small sums that turn a distant
    // ground into a smooth colour instead of a moire pattern.
    if (!averagesReady_) {
        const u32 tileSize = renderer::kTileSize;
        const u32 count = tileSize * tileSize;
        for (u32 tile = 0; tile < 16u; ++tile) {
            const u32 tileX = (tile % 4u) * tileSize;
            const u32 tileY = (tile / 4u) * tileSize;
            u64 r = 0;
            u64 g = 0;
            u64 b = 0;
            for (u32 y = 0; y < tileSize; ++y) {
                for (u32 x = 0; x < tileSize; ++x) {
                    const u32 texel = atlas[(tileY + y) * renderer::kAtlasSize + tileX + x];
                    r += (texel >> 16) & 0xFFu;
                    g += (texel >> 8) & 0xFFu;
                    b += texel & 0xFFu;
                }
            }
            tileAverage_[tile] = (static_cast<u32>(r / count) << 16) |
                                 (static_cast<u32>(g / count) << 8) |
                                 static_cast<u32>(b / count);
        }
        averagesReady_ = true;
    }

    Job job;
    job.commands = commands;
    job.count = count;
    job.target = target;
    job.geometry = &geometry;
    job.atlas = atlas;
    job.sky = skyColor;
    job.camera = cameraPosition;
    job.width = width_;
    job.height = height_;

    for (u32 i = 0; i < kMaxWorkers + 1u; ++i) {
        bandTriangles_[i] = 0;
        bandPixels_[i] = 0;
    }

    if (workerCount_ == 0) {
        bandCount_ = 1;
        renderBand(job, 0, 1);
        return;
    }

    const u32 bands = workerCount_ + 1u;
    bandCount_ = bands;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        job_ = job;
        bands_ = bands;
        pending_ = workerCount_;
        ++generation_;
    }
    wake_.notify_all();

    renderBand(job, 0, bands);

    std::unique_lock<std::mutex> lock(mutex_);
    done_.wait(lock, [this] { return pending_ == 0u; });
}

void CpuRaster::renderBand(const Job &job, u32 band, u32 bands) noexcept
{
    const u32 top = static_cast<u32>((static_cast<u64>(job.height) * band) / bands);
    const u32 bottom = static_cast<u32>((static_cast<u64>(job.height) * (band + 1u)) / bands);
    if (top >= bottom) {
        return;
    }

    for (u32 i = 0; i < job.count; ++i) {
        const renderer::RenderCommand &command = job.commands[i];
        switch (static_cast<renderer::CommandType>(command.type)) {
        case renderer::CommandType::Clear: {
            const f32 cr = static_cast<f32>((command.color >> 16) & 0xFFu) * (1.0f / 255.0f);
            const f32 cg = static_cast<f32>((command.color >> 8) & 0xFFu) * (1.0f / 255.0f);
            const f32 cb = static_cast<f32>(command.color & 0xFFu) * (1.0f / 255.0f);
            const u32 clearPixel = packRgb(cr, cg, cb);
            const u32 x0 = static_cast<u32>(scissorX_);
            const u32 x1 = x0 + static_cast<u32>(scissorWidth_);
            const i32 clearTop = static_cast<i32>(top) < scissorY_ ? scissorY_
                                                                  : static_cast<i32>(top);
            const i32 clearBottom = static_cast<i32>(bottom) > scissorY_ + scissorHeight_
                                        ? scissorY_ + scissorHeight_
                                        : static_cast<i32>(bottom);
            for (i32 y = clearTop; y < clearBottom; ++y) {
                u32 *row = job.target + static_cast<usize>(y) * job.width;
                u16 *depthRow = depth_ + static_cast<usize>(y) * job.width;
                for (u32 x = x0; x < x1; ++x) {
                    row[x] = clearPixel;
                    depthRow[x] = 0xFFFFu;
                }
            }
            break;
        }
        case renderer::CommandType::DrawIndexed:
            drawIndexed(job, command, top, bottom, band);
            break;
        case renderer::CommandType::SetPipeline:
        case renderer::CommandType::Present:
            break;
        }
    }
}

void CpuRaster::drawIndexed(const Job &job, const renderer::RenderCommand &command,
                            u32 bandTop, u32 bandBottom, u32 band) noexcept
{
    const renderer::MeshRange &range = job.geometry->meshes[command.mesh];
    if (range.indexCount == 0) {
        return;
    }

    const Mat4 mvp = *reinterpret_cast<const Mat4 *>(command.mvp);
    const Mat4 model = *reinterpret_cast<const Mat4 *>(command.model);

    Surface surface;
    surface.base = Vec3(static_cast<f32>((command.color >> 16) & 0xFFu) * (1.0f / 255.0f),
                        static_cast<f32>((command.color >> 8) & 0xFFu) * (1.0f / 255.0f),
                        static_cast<f32>(command.color & 0xFFu) * (1.0f / 255.0f));
    surface.camera = job.camera;
    surface.specular = specularFor(static_cast<renderer::TextureId>(command.texture));
    surface.uvMeters = command.uvMeters > 0.01f ? command.uvMeters : 1.0f;
    // APEX_NOBIAS turns the road bias off: the same binary then measures the
    // cost of the bias alone, which is the only per-pixel change it made.
    static const bool biasEnabled = std::getenv("APEX_NOBIAS") == nullptr;
    surface.depthBias = biasEnabled &&
                                static_cast<renderer::MeshId>(command.mesh) == renderer::MeshId::Track
                            ? 4u
                            : 0u;

    const Vec3 light = normalize(Vec3(kLightX, kLightY, kLightZ));

    // A baked closed mesh starts at vertex 0; a cached patch points at its own
    // slice and must stay two-sided. APEX_NOCULL turns the cull off: a scene that
    // loses faces with it on has a winding problem, not a culling problem.
    static const bool cullEnabled = std::getenv("APEX_NOCULL") == nullptr;
    const bool cull = cullEnabled && command.firstVertex == 0u &&
                      closedSolid(static_cast<renderer::MeshId>(command.mesh));

    for (u32 i = 0; i + 2 < command.indexCount; i += 3) {
        // Base vertex: baked meshes store absolute indices (base 0), a cached
        // Bezier patch stores its topology once per resolution and points at its
        // own vertex slice with firstVertex, like a base-vertex draw.
        const u32 base = command.firstVertex;
        const u32 i0 = job.geometry->indices[command.firstIndex + i + 0] + base;
        const u32 i1 = job.geometry->indices[command.firstIndex + i + 1] + base;
        const u32 i2 = job.geometry->indices[command.firstIndex + i + 2] + base;

        const renderer::Vertex *v[3] = {&job.geometry->vertices[i0],
                                        &job.geometry->vertices[i1],
                                        &job.geometry->vertices[i2]};

        // Back face of a closed solid: the cheapest pixel is the one that is
        // never scanned. One normal, one world position, one dot product.
        if (cull) {
            const Vec3 wp = transformPoint(model, v[0]->position);
            const Vec3 wn = normalizeFast(transformVector(model, v[0]->normal));
            if (wn.x * (surface.camera.x - wp.x) + wn.y * (surface.camera.y - wp.y) +
                wn.z * (surface.camera.z - wp.z) <= 0.0f) {
                continue;
            }
        }

        // ---- Vertex stage: transform and fog. Lighting waits for the pixel.
        ClipVertex input[3];
        bool anyOutside = false;
        for (u32 k = 0; k < 3; ++k) {
            const Vec4 clip = transform(mvp, Vec4(v[k]->position.x, v[k]->position.y,
                                                  v[k]->position.z, 1.0f));
            const Vec3 worldPosition = transformPoint(model, v[k]->position);
            const Vec3 worldNormal = normalizeFast(transformVector(model, v[k]->normal));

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
            // Texture coordinates from the world position, not from the model:
            // one repeat covers a fixed number of metres, so a brick is a brick
            // on a 40 m wall and on a 1 m crate, and no face is squashed. The
            // projection plane follows the face normal (triplanar, per vertex).
            const f32 meters = command.uvMeters > 0.01f ? command.uvMeters : 1.0f;
            const f32 invMeters = 1.0f / meters;
            const f32 ax = std::fabs(input[0].nx);
            const f32 ay = std::fabs(input[0].ny);
            const f32 az = std::fabs(input[0].nz);
            for (u32 k = 0; k < 3; ++k) {
                if (ax >= ay && ax >= az) {
                    input[k].u = input[k].wz * invMeters;
                    input[k].v = input[k].wy * invMeters;
                } else if (ay >= az) {
                    input[k].u = input[k].wx * invMeters;
                    input[k].v = input[k].wz * invMeters;
                } else {
                    input[k].u = input[k].wx * invMeters;
                    input[k].v = input[k].wy * invMeters;
                }
            }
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
                        const f32 s = (input[0].nx * vx + input[0].ny * vy +
                                       input[0].nz * vz) / halfLength;
                        // Below 0.55 the 32nd power is invisible, and the
                        // squarings would only produce denormals.
                        if (s > 0.55f) {
                            f32 p = s * s;
                            p *= p;
                            p *= p;
                            p *= p;
                            p *= p;
                            flatSpec = surface.specular * p;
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
                const f32 invW = fastRecip(src[k]->clip.w);
                const f32 ndcX = src[k]->clip.x * invW;
                const f32 ndcY = src[k]->clip.y * invW;
                const f32 ndcZ = src[k]->clip.z * invW;

                ScreenVertex &out = sv[k];
                out.x = (ndcX * 0.5f + 0.5f) * static_cast<f32>(job.width);
                out.y = (0.5f - ndcY * 0.5f) * static_cast<f32>(job.height);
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
            rasterizeTriangle(sv, command.texture, job, surface, bandTop, bandBottom, band);
            if (band == 0u) {
                ++bandTriangles_[0]; // the scene, counted once, not once per band
            }
        }
    }
}

void CpuRaster::rasterizeTriangle(ScreenVertex *sv, u32 texture, const Job &job,
                                  const Surface &surface, u32 bandTop, u32 bandBottom,
                                  u32 band) noexcept
{
    const u32 *target = job.target;
    const u32 *atlas = job.atlas;
    const Vec3 skyColor = job.sky;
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

    // Pixel bounding box.
    const i32 minX = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    const i32 maxX = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    const i32 minY = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    const i32 maxY = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);

    i32 pxMin = (minX >> kSubPixelBits) < 0 ? 0 : (minX >> kSubPixelBits);
    i32 pxMax = (maxX >> kSubPixelBits) >= static_cast<i32>(job.width)
                    ? static_cast<i32>(job.width) - 1
                    : (maxX >> kSubPixelBits);
    const i32 bandLow = static_cast<i32>(bandTop);
    const i32 bandHigh = static_cast<i32>(bandBottom) - 1;
    i32 pyMin = (minY >> kSubPixelBits) < 0 ? 0 : (minY >> kSubPixelBits);
    i32 pyMax = (maxY >> kSubPixelBits) >= static_cast<i32>(job.height)
                    ? static_cast<i32>(job.height) - 1
                    : (maxY >> kSubPixelBits);
    // Scissor: an editor panel never needs the pixels behind it.
    if (pxMin < scissorX_) {
        pxMin = scissorX_;
    }
    if (pxMax > scissorX_ + scissorWidth_ - 1) {
        pxMax = scissorX_ + scissorWidth_ - 1;
    }
    if (pyMin < scissorY_) {
        pyMin = scissorY_;
    }
    if (pyMax > scissorY_ + scissorHeight_ - 1) {
        pyMax = scissorY_ + scissorHeight_ - 1;
    }
    // Keep the scan inside the strip owned by this thread.
    if (pyMin < bandLow) {
        pyMin = bandLow;
    }
    if (pyMax > bandHigh) {
        pyMax = bandHigh;
    }
    if (pxMin > pxMax || pyMin > pyMax) {
        return;
    }

    // Edge stepping: constant increment per pixel step, integers only.
    const i64 stepX0 = -static_cast<i64>(y2 - y1) * kSubPixelScale;
    const i64 stepX1 = -static_cast<i64>(y0 - y2) * kSubPixelScale;
    const i64 stepX2 = -static_cast<i64>(y1 - y0) * kSubPixelScale;

    const i32 sampleOffset = kSubPixelScale / 2;

    // ---- Scan setup. Flat faces (ground, walls, boxes, quads) take the integer
    // shade and carry most of the screen; curved faces pay for per-pixel Phong.
    // Both walk plane equations, so the pixel loop only adds.
    const f32 areaF = (sv[1].x - sv[0].x) * (sv[2].y - sv[0].y) -
                      (sv[2].x - sv[0].x) * (sv[1].y - sv[0].y);
    if (std::fabs(areaF) < 1e-6f) {
        return;
    }
    const f32 invAreaF = fastRecip(areaF);
    // Gradient of each barycentric weight over one step of x and of y.
    const f32 kx0 = (sv[1].y - sv[2].y) * invAreaF;
    const f32 kx1 = (sv[0].y - sv[2].y) * invAreaF;
    const f32 kx2 = -(kx0 + kx1);
    const f32 ky0 = (sv[2].x - sv[1].x) * invAreaF;
    const f32 ky1 = (sv[0].x - sv[2].x) * invAreaF;
    const f32 ky2 = -(ky0 + ky1);

    // Barycentric weights at the centre of the first pixel of the span.
    const f32 firstX = static_cast<f32>(pxMin) + 0.5f;
    const f32 firstY = static_cast<f32>(pyMin) + 0.5f;
    const f32 l0 = ((sv[1].x - firstX) * (sv[2].y - firstY) -
                    (sv[2].x - firstX) * (sv[1].y - firstY)) * invAreaF;
    const f32 l1 = ((sv[2].x - firstX) * (sv[0].y - firstY) -
                    (sv[0].x - firstX) * (sv[2].y - firstY)) * invAreaF;
    const f32 l2 = 1.0f - l0 - l1;

    Span span;
    span.atlas = atlas;
    span.depth = depth_;
    span.target = const_cast<u32 *>(target);
    span.width = job.width;
    span.tileBase = tileBase;
    span.base = surface.base;
    span.camera = surface.camera;
    span.specular = surface.specular;
    span.skyLinear = skyColor;
    // Detail of the tile fades out between 2 and 8 repeats away. On a floor seen
    // at a grazing angle the repeat lines of the tile become long diagonal bands
    // well before 4 repeats, so the fade has to start early.
    const f32 meters = surface.uvMeters > 0.01f ? surface.uvMeters : 1.0f;
    // Only a face that recedes in depth gets the fade: an orthographic camera,
    // or a wall seen head on, keeps its texture at every distance.
    const f32 invWLo = std::fmin(sv[0].invW, std::fmin(sv[1].invW, sv[2].invW));
    const f32 invWHi = std::fmax(sv[0].invW, std::fmax(sv[1].invW, sv[2].invW));
    const bool recedes = invWHi > 0.0f && (invWHi - invWLo) > 0.01f * invWHi;
    span.farStart = 2.0f * meters;
    span.farScale = recedes ? 1.0f / (6.0f * meters) : 0.0f;
    span.averageColor = tileAverage_[texture & 15u];
    span.depthBias = surface.depthBias;
    span.skyR = encodeSrgb(job.sky.x);
    span.skyG = encodeSrgb(job.sky.y);
    span.skyB = encodeSrgb(job.sky.z);

    // Fog follows the view depth, which is 1/(1/w): the two ends of the triangle
    // bound it. A face near the eye pays nothing for fog.
    // 1/w >= 1/70 means no fog at all, 1/w <= 1/200 means full fog: the two
    // tests avoid a division for the near and far faces, which are most of them.
    auto fogAt = [](f32 invW) -> u32 {
        if (invW >= 0.0142857f) {
            return 0u;
        }
        if (invW <= 0.005f) {
            return 217u;
        }
        const f32 t = (1.0f / invW - 70.0f) * (217.0f / 130.0f);
        return static_cast<u32>(t);
    };
    span.fog = fogAt(sv[0].invW);
    span.fogVaries = span.fog != fogAt(sv[1].invW) || span.fog != fogAt(sv[2].invW);

    span.iw = l0 * sv[0].invW + l1 * sv[1].invW + l2 * sv[2].invW;
    span.u = l0 * sv[0].u + l1 * sv[1].u + l2 * sv[2].u;
    span.v = l0 * sv[0].v + l1 * sv[1].v + l2 * sv[2].v;
    span.nx = l0 * sv[0].nx + l1 * sv[1].nx + l2 * sv[2].nx;
    span.ny = l0 * sv[0].ny + l1 * sv[1].ny + l2 * sv[2].ny;
    span.nz = l0 * sv[0].nz + l1 * sv[1].nz + l2 * sv[2].nz;
    span.wx = l0 * sv[0].wx + l1 * sv[1].wx + l2 * sv[2].wx;
    span.wy = l0 * sv[0].wy + l1 * sv[1].wy + l2 * sv[2].wy;
    span.wz = l0 * sv[0].wz + l1 * sv[1].wz + l2 * sv[2].wz;

    span.diwX = sv[0].invW * kx0 + sv[1].invW * kx1 + sv[2].invW * kx2;
    span.diwY = sv[0].invW * ky0 + sv[1].invW * ky1 + sv[2].invW * ky2;
    span.duX = sv[0].u * kx0 + sv[1].u * kx1 + sv[2].u * kx2;
    span.duY = sv[0].u * ky0 + sv[1].u * ky1 + sv[2].u * ky2;
    span.dvX = sv[0].v * kx0 + sv[1].v * kx1 + sv[2].v * kx2;
    span.dvY = sv[0].v * ky0 + sv[1].v * ky1 + sv[2].v * ky2;
    span.dnxX = sv[0].nx * kx0 + sv[1].nx * kx1 + sv[2].nx * kx2;
    span.dnxY = sv[0].nx * ky0 + sv[1].nx * ky1 + sv[2].nx * ky2;
    span.dnyX = sv[0].ny * kx0 + sv[1].ny * kx1 + sv[2].ny * kx2;
    span.dnyY = sv[0].ny * ky0 + sv[1].ny * ky1 + sv[2].ny * ky2;
    span.dnzX = sv[0].nz * kx0 + sv[1].nz * kx1 + sv[2].nz * kx2;
    span.dnzY = sv[0].nz * ky0 + sv[1].nz * ky1 + sv[2].nz * ky2;
    span.dwxX = sv[0].wx * kx0 + sv[1].wx * kx1 + sv[2].wx * kx2;
    span.dwxY = sv[0].wx * ky0 + sv[1].wx * ky1 + sv[2].wx * ky2;
    span.dwyX = sv[0].wy * kx0 + sv[1].wy * kx1 + sv[2].wy * kx2;
    span.dwyY = sv[0].wy * ky0 + sv[1].wy * ky1 + sv[2].wy * ky2;
    span.dwzX = sv[0].wz * kx0 + sv[1].wz * kx1 + sv[2].wz * kx2;
    span.dwzY = sv[0].wz * ky0 + sv[1].wz * ky1 + sv[2].wz * ky2;

    // Minification: the face is far away when its farthest corner is. Estimate
    // the texels per pixel from the steepest gradient and the far depth.
    const f32 farInvW = std::fmin(sv[0].invW, std::fmin(sv[1].invW, sv[2].invW));
    if (farInvW > 1e-6f) {
        const f32 gradient = std::fmax(std::fmax(std::fabs(span.duX), std::fabs(span.duY)),
                                       std::fmax(std::fabs(span.dvX), std::fabs(span.dvY)));
        span.boxFilter = gradient * (1.0f / farInvW) * 64.0f > 1.4f;
    }

    const i32 sampleX = pxMin * kSubPixelScale + sampleOffset;
    const i32 sampleY = pyMin * kSubPixelScale + sampleOffset;
    span.w0 = edgeFunction(x1, y1, x2, y2, sampleX, sampleY);
    span.w1 = edgeFunction(x2, y2, x0, y0, sampleX, sampleY);
    span.w2 = edgeFunction(x0, y0, x1, y1, sampleX, sampleY);
    span.sx0 = stepX0;
    span.sx1 = stepX1;
    span.sx2 = stepX2;
    span.sy0 = static_cast<i64>(x2 - x1) * kSubPixelScale;
    span.sy1 = static_cast<i64>(x0 - x2) * kSubPixelScale;
    span.sy2 = static_cast<i64>(x1 - x0) * kSubPixelScale;
    span.pxMin = pxMin;
    span.pxMax = pxMax;
    span.pyMin = pyMin;
    span.pyMax = pyMax;

    if (sv[0].flat) {
        // The buffer is sRGB and the transfer curve is a square root:
        // sqrt(texel * base * lum) = sqrt(texel) * sqrt(base * lum). The light
        // folds into one 8.8 factor per channel, so the pixel keeps an integer
        // texel and drops three table lookups from the inner loop.
        const f32 lum = clampf(sv[0].flatLum, 0.0f, 4.0f);
        span.lightR = static_cast<u32>(std::sqrt(clampf(baseR * lum, 0.0f, 4.0f)) *
                                       256.0f + 0.5f);
        span.lightG = static_cast<u32>(std::sqrt(clampf(baseG * lum, 0.0f, 4.0f)) *
                                       256.0f + 0.5f);
        span.lightB = static_cast<u32>(std::sqrt(clampf(baseB * lum, 0.0f, 4.0f)) *
                                       256.0f + 0.5f);
        span.spec = static_cast<u32>(std::sqrt(clampf(sv[0].flatSpec, 0.0f, 1.0f)) *
                                     255.0f + 0.5f);
        bandPixels_[band] += rasterizeSpan<false>(span);
    } else {
        bandPixels_[band] += rasterizeSpan<true>(span);
    }
}

} // namespace apex::backend
