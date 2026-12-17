// CPU rasterizer.
//
// Consumes the same command buffer as a GPU backend and writes 0x00RRGGBB
// pixels into the window back buffer. Design points:
//   * Linear HDR pipeline: the rasterizer shades into an f32 RGB buffer
//     (linear light, values above 1 allowed), then resolves it: exposure,
//     ACES tone mapping, exact sRGB table, ordered dithering.
//   * Physically based shading: Cook-Torrance GGX (D_GGX, G_Smith,
//     F_Schlick), metal/roughness material, sorted directional/point/spot
//     light buffer, sky/ground ambient and tangent-space normal mapping.
//   * 64x64 tiles with binning: triangles are clipped and projected once per
//     frame, binned into the tiles they cover in submission order, then each
//     tile is drawn by one thread. Colour and depth stay in cache, pixels are
//     disjoint and the output is identical whatever the thread count.
//   * Linear depth buffer in metres: f32 by default, u16 as a low-memory option
//     (APEX_DEPTH16=1). Range comes from the camera near and far planes.
//   * 28.4 fixed-point screen coordinates: integer edge functions, no crack at
//     triangle seams, no floating point in the inner loop.
//   * View-volume clipping in clip space, so a ground plane that the camera sits
//     inside still covers the screen and a face beyond the far plane is dropped.

#include "backend_cpu/cpu_raster.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <type_traits>

#if defined(__SSE2__)
#include <emmintrin.h>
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
// u16 depth: 0 is the near plane, 65534 the far plane, 65535 means untouched.
// f32 depth keeps view depth in metres and uses +FLT_MAX as untouched.
constexpr f32 kDepth16Max = 65534.0f;
constexpr f32 kDepthClear = std::numeric_limits<f32>::max();

// Debug views that display values as linear-to-sRGB channels (no ACES tone
// map): linear buffer, albedo, normals, roughness and wireframe.
inline bool debugEncodeView(u32 view) noexcept
{
    return view == 1u || view == 3u || view == 4u || view == 6u || view == 8u;
}

// Debug views handled entirely in the resolve pass from auxiliary buffers.
[[maybe_unused]] inline bool debugResolveOnlyView(u32 view) noexcept
{
    return view == 5u || view == 7u;
}


// MSAA sample positions inside one pixel, in eighths of a pixel from the pixel
// centre. 2x uses two diagonal samples; 4x uses the rotated grid.
constexpr i32 kMsaa2X8[2] = {-2, 2};
constexpr i32 kMsaa2Y8[2] = {-2, 2};
constexpr i32 kMsaa4X8[4] = {-3, 1, 3, -1};
constexpr i32 kMsaa4Y8[4] = {-1, -3, 1, 3};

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
    f32 tx = 1.0f;
    f32 ty = 0.0f;
    f32 tz = 0.0f;
    f32 tangentSign = 1.0f;
};

// Cook-Torrance PBR terms (metallic/roughness workflow).
// D_GGX: GGX/Trowbridge-Reitz normal distribution. alpha = roughness^2.
inline f32 distributionGGX(f32 nDotH, f32 alpha2) noexcept
{
    const f32 d = nDotH * nDotH * (alpha2 - 1.0f) + 1.0f;
    return alpha2 / (kPi * d * d + 1e-7f);
}

// G_Smith: separable Smith visibility term with GGX partial masking.
inline f32 geometrySmith(f32 nDotV, f32 nDotL, f32 alpha) noexcept
{
    const f32 a2 = alpha * alpha;
    const f32 gv = 2.0f * nDotV /
                   (nDotV + std::sqrt(a2 + (1.0f - a2) * nDotV * nDotV) + 1e-7f);
    const f32 gl = 2.0f * nDotL /
                   (nDotL + std::sqrt(a2 + (1.0f - a2) * nDotL * nDotL) + 1e-7f);
    return gv * gl;
}

// F_Schlick: Fresnel reflectance, scalar per F0 channel.
inline f32 fresnelSchlick(f32 cosTheta, f32 f0) noexcept
{
    const f32 c = 1.0f - clampf(cosTheta, 0.0f, 1.0f);
    const f32 c2 = c * c;
    return f0 + (1.0f - f0) * c2 * c2 * c;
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

// Output side: exact sRGB transfer function, baked into a 1024-entry table
// (one lookup per channel and per pixel instead of a power). The table holds
// the 8-bit range 0..255 as a float so the dither offset can be added before
// the final truncation.
struct SrgbTable {
    f32 value[1024]{};

    SrgbTable() noexcept
    {
        for (u32 i = 0; i < 1024; ++i) {
            const f32 linear = static_cast<f32>(i) * (1.0f / 1023.0f);
            const f32 encoded = linear <= 0.0031308f
                                    ? 12.92f * linear
                                    : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
            value[i] = encoded * 255.0f;
        }
    }
};

// Input side: 8-bit sRGB texel or colour byte to linear light.
struct LinearInputTable {
    f32 value[256]{};

    LinearInputTable() noexcept
    {
        for (u32 i = 0; i < 256; ++i) {
            const f32 c = static_cast<f32>(i) * (1.0f / 255.0f);
            value[i] = c <= 0.04045f ? c * (1.0f / 12.92f)
                                     : std::pow((c + 0.055f) * (1.0f / 1.055f), 2.4f);
        }
    }
};

// Two tables for the whole program, built before main runs. A function-local
// static would put a thread-safe initialisation guard in the pixel loop.
const SrgbTable g_srgb;
const LinearInputTable g_linearInput;

inline f32 decodeSrgb(u32 byte) noexcept
{
    return g_linearInput.value[byte & 0xFFu];
}

// Ordered 4x4 Bayer matrix: one value in (0, 1) per pixel, added before the
// 8-bit quantization so a smooth gradient does not step from one level to the
// next in visible bands.
inline f32 bayerOffset(u32 x, u32 y) noexcept
{
    static constexpr f32 kMatrix[16] = {0.0f, 8.0f, 2.0f, 10.0f, 12.0f, 4.0f, 14.0f, 6.0f,
                                        3.0f, 11.0f, 1.0f, 9.0f, 15.0f, 7.0f, 13.0f, 5.0f};
    return (kMatrix[((y & 3u) << 2) | (x & 3u)] + 0.5f) * (1.0f / 16.0f) - 0.5f;
}

// Adds the ordered dither offset, then quantizes to 8 bits. Clamp and cast
// are branch-free: a branch on a per-pixel value mispredicts on every band.
inline u32 quantizeByte(f32 value255, f32 dither) noexcept
{
    const f32 v = value255 + 0.5f + dither;
    return static_cast<u32>(clampf(v, 0.0f, 255.0f));
}

// Debug linear view: exact sRGB table, no tone map.
inline u32 encodeSrgb(f32 linear, f32 dither) noexcept
{
    const f32 scaled = clampf(linear, 0.0f, 1.0f) * 1023.0f + 0.5f;
    return quantizeByte(g_srgb.value[static_cast<u32>(scaled)], dither);
}

// Inline copies of the matrix helpers: the geometry pass transforms every
// vertex many times per frame, and keeping the arithmetic here avoids a call
// per vertex and per attribute. The operation order matches math.cpp exactly.
inline Vec4 xform4(const Mat4 &m, const Vec4 &v) noexcept
{
    return Vec4(m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z + m.m[12] * v.w,
                m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z + m.m[13] * v.w,
                m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z + m.m[14] * v.w,
                m.m[3] * v.x + m.m[7] * v.y + m.m[11] * v.z + m.m[15] * v.w);
}

inline Vec3 xformPoint(const Mat4 &m, const Vec3 &p) noexcept
{
    const Vec4 r = xform4(m, Vec4(p.x, p.y, p.z, 1.0f));
    const f32 w = r.w != 0.0f ? r.w : 1.0f;
    return Vec3(r.x / w, r.y / w, r.z / w);
}

inline Vec3 xformVector(const Mat4 &m, const Vec3 &v) noexcept
{
    return Vec3(m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z,
                m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z,
                m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z);
}

// Same as xformPoint() for an affine model matrix (last row 0,0,0,1): w is
// exactly 1, so dividing by it changes nothing and the instruction is skipped.
inline Vec3 xformPointAffine(const Mat4 &m, const Vec3 &p) noexcept
{
    return Vec3(m.m[0] * p.x + m.m[4] * p.y + m.m[8] * p.z + m.m[12],
                m.m[1] * p.x + m.m[5] * p.y + m.m[9] * p.z + m.m[13],
                m.m[2] * p.x + m.m[6] * p.y + m.m[10] * p.z + m.m[14]);
}

// Fast log2 for LOD selection: the IEEE exponent with a linear mantissa, one
// conversion and one multiply, no branch and no polynomial. The worst error
// is about 0.086 in log2, under a twentieth of a mip level.
[[maybe_unused]] inline f32 fastLog2(f32 x) noexcept
{
    if (x <= 0.0f) {
        return 0.0f;
    }
    const i32 bits = static_cast<i32>(std::bit_cast<u32>(x));
    return static_cast<f32>(bits) * 1.1920929e-7f - 127.0f;
}

#if defined(__SSE2__)
// One texel load: RGBA f32, 16 bytes, one SSE move.
inline __m128 fetchTexel4(const MipLevel &m, u32 tx, u32 ty) noexcept
{
    return _mm_loadu_ps(m.base + static_cast<usize>(ty) * m.rowStride + tx * 4u);
}

// Bilinear sample: texel centres sit at (i + 0.5) / tileSize, so the sample
// point is shifted by half a texel before the floor and the wrap. Both axes
// are floored together in SSE with no branch; negative texel indices wrap
// with the same two's-complement mask as positive ones. Returns (r, g, b, 1):
// four loads and three blends.
inline __m128 sampleBilinear(const MipLevel &m, f32 u, f32 v) noexcept
{
    // Adding 256 (an integer) does not change the wrapped tile result, so the
    // coordinate stays positive and truncation is floor: no branch, no
    // compare and no correction step. The -0.5 keeps the sample on texel
    // centres.
    const f32 ts = m.ts;
    // Lane 0 holds u and lane 1 holds v (set_ps takes the lanes high to low).
    const __m128 t = _mm_sub_ps(
        _mm_mul_ps(_mm_set_ps(0.0f, 0.0f, v + 256.0f, u + 256.0f), _mm_set1_ps(ts)),
        _mm_set1_ps(0.5f));
    const __m128i fi = _mm_cvttps_epi32(t);
    const __m128 fr = _mm_sub_ps(t, _mm_cvtepi32_ps(fi));
    const u32 mask = m.mask;
    const u32 x0 = static_cast<u32>(_mm_cvtsi128_si32(fi)) & mask;
    const u32 y0 = static_cast<u32>(
                       _mm_cvtsi128_si32(_mm_shuffle_epi32(fi, _MM_SHUFFLE(1, 1, 1, 1)))) &
                   mask;
    const u32 x1 = (x0 + 1u) & mask;
    const u32 y1 = (y0 + 1u) & mask;
    const f32 fx = _mm_cvtss_f32(fr);
    const f32 fy = _mm_cvtss_f32(_mm_shuffle_ps(fr, fr, _MM_SHUFFLE(1, 1, 1, 1)));
    const __m128 t00 = fetchTexel4(m, x0, y0);
    const __m128 t10 = fetchTexel4(m, x1, y0);
    const __m128 t01 = fetchTexel4(m, x0, y1);
    const __m128 t11 = fetchTexel4(m, x1, y1);
    // Sum of weights: the two rows blend in parallel, so the dependency chain
    // is two multiplies and two adds instead of three serial lerps.
    const __m128 wx0 = _mm_set1_ps(1.0f - fx);
    const __m128 wx1 = _mm_set1_ps(fx);
    const __m128 wy0 = _mm_set1_ps(1.0f - fy);
    const __m128 wy1 = _mm_set1_ps(fy);
    const __m128 top = _mm_add_ps(_mm_mul_ps(t00, wx0), _mm_mul_ps(t10, wx1));
    const __m128 bot = _mm_add_ps(_mm_mul_ps(t01, wx0), _mm_mul_ps(t11, wx1));
    return _mm_add_ps(_mm_mul_ps(top, wy0), _mm_mul_ps(bot, wy1));
}
#else
inline void fetchScalarTexel(const MipLevel &m, u32 tx, u32 ty, f32 &r, f32 &g,
                             f32 &b) noexcept
{
    const f32 *p = m.base + static_cast<usize>(ty) * m.rowStride + tx * 4u;
    r = p[0];
    g = p[1];
    b = p[2];
}

inline void sampleBilinear(const MipLevel &m, f32 u, f32 v, f32 &outR, f32 &outG,
                           f32 &outB) noexcept
{
    f32 wu = u - static_cast<f32>(static_cast<i32>(u));
    if (wu < 0.0f) {
        wu += 1.0f;
    }
    f32 wv = v - static_cast<f32>(static_cast<i32>(v));
    if (wv < 0.0f) {
        wv += 1.0f;
    }
    const f32 ts = m.ts;
    const f32 x = wu * ts - 0.5f;
    const f32 y = wv * ts - 0.5f;
    i32 xi = static_cast<i32>(x);
    if (static_cast<f32>(xi) > x) {
        --xi;
    }
    i32 yi = static_cast<i32>(y);
    if (static_cast<f32>(yi) > y) {
        --yi;
    }
    const f32 fx = x - static_cast<f32>(xi);
    const f32 fy = y - static_cast<f32>(yi);
    const u32 mask = m.mask;
    const u32 x0 = static_cast<u32>(xi) & mask;
    const u32 x1 = (x0 + 1u) & mask;
    const u32 y0 = static_cast<u32>(yi) & mask;
    const u32 y1 = (y0 + 1u) & mask;
    f32 r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
    fetchScalarTexel(m, x0, y0, r00, g00, b00);
    fetchScalarTexel(m, x1, y0, r10, g10, b10);
    fetchScalarTexel(m, x0, y1, r01, g01, b01);
    fetchScalarTexel(m, x1, y1, r11, g11, b11);
    const f32 topR = r00 + (r10 - r00) * fx;
    const f32 topG = g00 + (g10 - g00) * fx;
    const f32 topB = b00 + (b10 - b00) * fx;
    const f32 botR = r01 + (r11 - r01) * fx;
    const f32 botG = g01 + (g11 - g01) * fx;
    const f32 botB = b01 + (b11 - b01) * fx;
    outR = topR + (botR - topR) * fy;
    outG = topG + (botG - topG) * fy;
    outB = topB + (botB - topB) * fy;
}
#endif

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
    out.tx = a.tx + (b.tx - a.tx) * t;
    out.ty = a.ty + (b.ty - a.ty) * t;
    out.tz = a.tz + (b.tz - a.tz) * t;
    out.tangentSign = a.tangentSign;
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

// One SSE sqrt instruction, no libm call and no errno check.
inline f32 fastSqrt(f32 x) noexcept
{
#if defined(__SSE2__)
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x)));
#else
    return x > 0.0f ? std::sqrt(x) : 0.0f;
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
    const f32 inv = fastRecip(fastSqrt(lengthSquared));
    return Vec3(v.x * inv, v.y * inv, v.z * inv);
}

// ACES filmic tone map, Narkowicz fit. Linear HDR in, display-referred 0..1
// out: highlights roll off smoothly instead of clipping at 1.
inline f32 acesToneMap(f32 x) noexcept
{
    if (x <= 0.0f) {
        return 0.0f;
    }
    constexpr f32 a = 2.51f;
    constexpr f32 b = 0.03f;
    constexpr f32 c = 2.43f;
    constexpr f32 d = 0.59f;
    constexpr f32 e = 0.14f;
    const f32 mapped = (x * (a * x + b)) * fastRecip(x * (c * x + d) + e);
    return clampf(mapped, 0.0f, 1.0f);
}

// Common tone path: the 1024-entry table holds ACES(y) already encoded through
// the exact sRGB table. The index is u = sqrt(y/(1+y)) with y the exposed
// linear value, so one lookup replaces the rational tone curve and the power.
inline f32 toneLookup(const f32 *lut, f32 linear, f32 exposure) noexcept
{
    const f32 y = linear * exposure;
    if (y <= 0.0f) {
        return lut[0];
    }
    const f32 t = 1.0f - fastRecip(1.0f + y);
    const f32 u = fastSqrt(t);
    const f32 pos = u * 1023.0f + 0.5f;
    const u32 idx = pos >= 1023.0f ? 1023u : static_cast<u32>(pos);
    return lut[idx];
}

// Tone maps and quantizes one pixel. The sqrt, reciprocal and table index run
// on the three channels at once in one SSE vector; only the three table loads
// are scalar. Each channel: u = sqrt(y/(1+y)), table[u] = ACES(y) in sRGB.
inline u32 resolvePixel(const f32 *lut, f32 r, f32 g, f32 b, f32 exposure,
                        f32 dither) noexcept
{
#if defined(__SSE2__)
    __m128 v = _mm_set_ps(0.0f, b, g, r);
    v = _mm_max_ps(_mm_mul_ps(v, _mm_set1_ps(exposure)), _mm_setzero_ps());
    const __m128 denom = _mm_add_ps(v, _mm_set1_ps(1.0f));
    __m128 inv = _mm_rcp_ps(denom);
    inv = _mm_mul_ps(inv, _mm_sub_ps(_mm_set1_ps(2.0f), _mm_mul_ps(denom, inv)));
    const __m128 t = _mm_max_ps(_mm_sub_ps(_mm_set1_ps(1.0f), inv), _mm_setzero_ps());
    const __m128 u = _mm_sqrt_ps(t);
    __m128 pos = _mm_add_ps(_mm_mul_ps(u, _mm_set1_ps(1023.0f)), _mm_set1_ps(0.5f));
    pos = _mm_min_ps(pos, _mm_set1_ps(1023.0f));
    const __m128i index = _mm_cvttps_epi32(pos);
    const i32 i0 = _mm_cvtsi128_si32(index);
    const i32 i1 = _mm_cvtsi128_si32(_mm_shuffle_epi32(index, _MM_SHUFFLE(0, 0, 0, 1)));
    const i32 i2 = _mm_cvtsi128_si32(_mm_shuffle_epi32(index, _MM_SHUFFLE(0, 0, 0, 2)));
    // Quantize the three channels at once: add the dither bias, clamp to
    // 0..255, truncate to integers, pack into 0x00RRGGBB.
    __m128 e = _mm_set_ps(0.0f, lut[static_cast<u32>(i2)], lut[static_cast<u32>(i1)],
                          lut[static_cast<u32>(i0)]);
    e = _mm_add_ps(e, _mm_set1_ps(0.5f + dither));
    e = _mm_max_ps(_mm_min_ps(e, _mm_set1_ps(255.0f)), _mm_setzero_ps());
    const __m128i q = _mm_cvttps_epi32(e);
    const u32 R = static_cast<u32>(_mm_cvtsi128_si32(q));
    const u32 G = static_cast<u32>(
        _mm_cvtsi128_si32(_mm_shuffle_epi32(q, _MM_SHUFFLE(0, 0, 0, 1))));
    const u32 B = static_cast<u32>(
        _mm_cvtsi128_si32(_mm_shuffle_epi32(q, _MM_SHUFFLE(0, 0, 0, 2))));
    return (R << 16) | (G << 8) | B;
#else
    const u32 R = quantizeByte(toneLookup(lut, r, exposure), dither);
    const u32 G = quantizeByte(toneLookup(lut, g, exposure), dither);
    const u32 B = quantizeByte(toneLookup(lut, b, exposure), dither);
    return (R << 16) | (G << 8) | B;
#endif
}

#if defined(__SSE2__)
// Tone encodes four pixels of one channel at once: 0..255 as floats.
inline __m128 toneEncode4(const f32 *lut, __m128 v, f32 exposure) noexcept
{
    v = _mm_max_ps(_mm_mul_ps(v, _mm_set1_ps(exposure)), _mm_setzero_ps());
    const __m128 denom = _mm_add_ps(v, _mm_set1_ps(1.0f));
    __m128 inv = _mm_rcp_ps(denom);
    inv = _mm_mul_ps(inv, _mm_sub_ps(_mm_set1_ps(2.0f), _mm_mul_ps(denom, inv)));
    const __m128 t = _mm_max_ps(_mm_sub_ps(_mm_set1_ps(1.0f), inv), _mm_setzero_ps());
    const __m128 u = _mm_sqrt_ps(t);
    __m128 pos = _mm_add_ps(_mm_mul_ps(u, _mm_set1_ps(1023.0f)), _mm_set1_ps(0.5f));
    pos = _mm_min_ps(pos, _mm_set1_ps(1023.0f));
    alignas(16) i32 index[4];
    _mm_store_si128(reinterpret_cast<__m128i *>(index), _mm_cvttps_epi32(pos));
    return _mm_set_ps(lut[static_cast<u32>(index[3])], lut[static_cast<u32>(index[2])],
                      lut[static_cast<u32>(index[1])], lut[static_cast<u32>(index[0])]);
}
#endif

// Floor division for a positive divisor: the rounding a scan line needs, since
// C++ truncates toward zero.
inline i64 floorDiv(i64 a, i64 b) noexcept
{
    // b > 0. The edge-equation operands fit well inside 53 bits, so the double
    // quotient is within one of the exact result; the remainder correction
    // makes it bit-exact with the integer division while avoiding the slow
    // 64-bit idiv on every scan line.
    const f64 qd = static_cast<f64>(a) / static_cast<f64>(b);
    i64 q = static_cast<i64>(qd);
    const i64 r = a - q * b;
    if (r < 0) {
        --q;
    } else if (r >= b) {
        ++q;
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
// multiply per pixel. The pixel loop writes linear light (three floats) into
// the HDR colour buffer. Flat faces shade with one multiply per channel;
// curved faces interpolate the normal and the world position and run the
// Phong sum per pixel.
struct Span {
    // Mip levels of this draw's texture tile, shared read-only and prepared
    // once per command.
    const MipLevel *mips = nullptr;
    f32 mipBias = 0.0f;
    i32 mipBiasFix = 0;
    u32 mipCount = renderer::kAtlasMipCount;
    f32 texelSize = 64.0f;
    i32 lodOffsetBits = 115 << 23;
    // Derivative and 1/w gradient vectors for the pixel loop, packed once per
    // triangle: (du/dx, dv/dx, du/dy, dv/dy) and (diw/dx, diw/dx, diw/dy, diw/dy).
    f32 duv4[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    f32 diw4[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    u32 maxAniso = 16;
    f32 *depthF32 = nullptr;
    u16 *depthU16 = nullptr;
    // MSAA sample targets (null outside MSAA).
    u32 *msaaColor = nullptr;
    f32 *msaaDepthF32 = nullptr;
    u16 *msaaDepthU16 = nullptr;
    u32 samples = 1;
    const f32 *toneLut = nullptr;
    f32 exposure = 1.0f;
    bool debugLinear = false;
    bool debugEncode = false;
    bool debugWire = false;
    bool debugOverdraw = false;
    u32 debugView = 0;
    f32 invEdge0 = 0.0f;
    f32 invEdge1 = 0.0f;
    f32 invEdge2 = 0.0f;
    f32 *colorR = nullptr;
    f32 *colorG = nullptr;
    f32 *colorB = nullptr;
    u16 *overdraw = nullptr;
    u32 width = 0;
    bool simd = false;

    // PBR surface and the sorted light buffer of the frame.
    Vec3 base{1.0f, 1.0f, 1.0f};
    Vec3 camera{0.0f, 0.0f, 0.0f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    f32 roughness = 0.65f;
    f32 metallic = 0.0f;
    f32 normalStrength = 0.0f;
    f32 tangentSign = 1.0f;
    bool normalMap = false;
    // Extended material state (alpha modes, presets, double-sided).
    u32 alphaMode = 0;
    f32 alphaCutoff = 0.5f;
    f32 opacity = 1.0f;
    u32 preset = 0;
    f32 animTime = 0.0f;
    bool doubleSided = false;
    f32 uvOffsetX = 0.0f;
    f32 uvOffsetY = 0.0f;
    f32 normalOffsetX = 0.0f;
    f32 normalOffsetY = 0.0f;
    const renderer::LightBuffer *lights = nullptr;
    const ShadowFrame *shadow = nullptr;
    const MipLevel *normalMips = nullptr;
    Vec3 skyLinear{0.0f, 0.0f, 0.0f};
    f32 fogT = 0.0f;
    bool fogVaries = false;
    // Polygon offset: offset = polyFactor * depthSlope + polyUnits * depthUnit.
    f32 polyFactor = 0.0f;
    f32 polyUnits = 0.0f;
    bool polyActive = false;
    // |diw/dx|max in 1/m per pixel: slope scale for a linear view depth.
    f32 diwAbsMax = 0.0f;
    f32 depthUnitMeters = 1.0f;
    f32 nearPlane = 0.1f;
    f32 depth16Scale = 1.0f;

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
    f32 tx = 1.0f, ty = 0.0f, tz = 0.0f;
    f32 diwX = 0.0f, diwY = 0.0f;
    f32 duX = 0.0f, duY = 0.0f;
    f32 dvX = 0.0f, dvY = 0.0f;
    f32 dnxX = 0.0f, dnxY = 0.0f;
    f32 dnyX = 0.0f, dnyY = 0.0f;
    f32 dnzX = 0.0f, dnzY = 0.0f;
    f32 dwxX = 0.0f, dwxY = 0.0f;
    f32 dwyX = 0.0f, dwyY = 0.0f;
    f32 dwzX = 0.0f, dwzY = 0.0f;
    f32 dtxX = 0.0f, dtxY = 0.0f;
    f32 dtyX = 0.0f, dtyY = 0.0f;
    f32 dtzX = 0.0f, dtzY = 0.0f;
    i64 w0 = 0, w1 = 0, w2 = 0;
    i64 sx0 = 0, sx1 = 0, sx2 = 0;
    i64 sy0 = 0, sy1 = 0, sy2 = 0;
};

// Texture filtering for one pixel: per-pixel UV derivatives, mip LOD, then
// bilinear, trilinear or anisotropic taps. Kept out of the scan loop (noinline)
// so the interpolants stay in registers and the loop does not spill 272 floats
// to the stack on every pixel.
inline void sampleMipChain(const Span &s, const MipLevel *mips, f32 viewDepth, f32 ru,
                           f32 rv, f32 &outR, f32 &outG, f32 &outB, f32 offU = 0.0f,
                           f32 offV = 0.0f) noexcept
{
    // Per-pixel UV derivatives: uv = (u/w) / (1/w), so the divided coordinate
    // needs the w term in its derivative.
    const f32 uvU = ru * viewDepth + offU;
    const f32 uvV = rv * viewDepth + offV;
#if defined(__SSE2__)
    // Footprint vector in mip-0 texels per screen step:
    // lanes (du/dx, dv/dx, du/dy, dv/dy). The two triangle vectors are
    // preloaded once per triangle in Span.
    const __m128 uv4 = _mm_set_ps(uvV, uvU, uvV, uvU);
    const __m128 d4 = _mm_mul_ps(
        _mm_sub_ps(_mm_loadu_ps(s.duv4), _mm_mul_ps(uv4, _mm_loadu_ps(s.diw4))),
        _mm_set1_ps(viewDepth));
    const __m128 sq = _mm_mul_ps(d4, d4);
    const __m128 pairSum =
        _mm_add_ps(sq, _mm_shuffle_ps(sq, sq, _MM_SHUFFLE(2, 3, 0, 1)));
    // 0.5 * log2(footprint^2 * texelSize^2) in 16.16 fixed point straight from
    // the IEEE bits: ((bits - offset) >> 8) + bias. No float conversion: the
    // texture size is folded into the exponent offset.
    const __m128i lodFixV = _mm_add_epi32(
        _mm_srai_epi32(
            _mm_sub_epi32(_mm_castps_si128(pairSum), _mm_set1_epi32(s.lodOffsetBits)),
            8),
        _mm_set1_epi32(s.mipBiasFix));
    const i32 lodA = _mm_cvtsi128_si32(lodFixV);
    const i32 lodB =
        _mm_cvtsi128_si32(_mm_shuffle_epi32(lodFixV, _MM_SHUFFLE(2, 2, 2, 2)));
#else
    const f32 dudx = (s.duX - uvU * s.diwX) * viewDepth;
    const f32 dvdx = (s.dvX - uvV * s.diwX) * viewDepth;
    const f32 dudy = (s.duY - uvU * s.diwY) * viewDepth;
    const f32 dvdy = (s.dvY - uvV * s.diwY) * viewDepth;
    const f32 axS = dudx * s.texelSize;
    const f32 ayS = dvdx * s.texelSize;
    const f32 bxS = dudy * s.texelSize;
    const f32 byS = dvdy * s.texelSize;
    const f32 maxLodF = static_cast<f32>(s.mipCount > 0u ? s.mipCount - 1u : 0u);
    f32 lodMajor = 0.5f * fastLog2(axS * axS + ayS * ayS) + s.mipBias;
    f32 lodMinor = 0.5f * fastLog2(bxS * bxS + byS * byS) + s.mipBias;
    lodMajor = lodMajor < 0.0f ? 0.0f : (lodMajor > maxLodF ? maxLodF : lodMajor);
    lodMinor = lodMinor < 0.0f ? 0.0f : (lodMinor > maxLodF ? maxLodF : lodMinor);
    const i32 lodA = static_cast<i32>(lodMajor * 65536.0f);
    const i32 lodB = static_cast<i32>(lodMinor * 65536.0f);
#endif
    const i32 kMaxLodFix = static_cast<i32>(s.mipCount > 0u ? s.mipCount - 1u : 0u) << 16;
    const i32 lodAc = lodA < 0 ? 0 : (lodA > kMaxLodFix ? kMaxLodFix : lodA);
    const i32 lodBc = lodB < 0 ? 0 : (lodB > kMaxLodFix ? kMaxLodFix : lodB);
    const i32 lodMajFix = lodAc > lodBc ? lodAc : lodBc;
    const i32 lodMinFix = lodAc > lodBc ? lodBc : lodAc;
    f32 tr = 0.0f;
    f32 tg = 0.0f;
    f32 tb = 0.0f;
    const i32 ratioFix = lodMajFix - lodMinFix;
    if (ratioFix < 49152) {  // 0.75 mip level in 16.16
        // Near-isotropic footprint: one trilinear sample.
        const u32 l0 = static_cast<u32>(lodMajFix >> 16);
        const f32 frac = static_cast<f32>(lodMajFix & 0xFFFF) * (1.0f / 65536.0f);
#if defined(__SSE2__)
        __m128 tex;
        if (frac < 0.02f || l0 + 1u >= s.mipCount) {
            tex = sampleBilinear(mips[l0], uvU, uvV);
        } else {
            const __m128 lo = sampleBilinear(mips[l0], uvU, uvV);
            const __m128 hi = sampleBilinear(mips[l0 + 1u], uvU, uvV);
            tex = _mm_add_ps(lo, _mm_mul_ps(_mm_sub_ps(hi, lo), _mm_set1_ps(frac)));
        }
        tr = _mm_cvtss_f32(tex);
        tg = _mm_cvtss_f32(_mm_shuffle_ps(tex, tex, _MM_SHUFFLE(1, 1, 1, 1)));
        tb = _mm_cvtss_f32(_mm_shuffle_ps(tex, tex, _MM_SHUFFLE(2, 2, 2, 2)));
#else
        if (frac < 0.02f || l0 + 1u >= s.mipCount) {
            sampleBilinear(mips[l0], uvU, uvV, tr, tg, tb);
        } else {
            f32 r0, g0, b0, r1, g1, b1;
            sampleBilinear(mips[l0], uvU, uvV, r0, g0, b0);
            sampleBilinear(mips[l0 + 1u], uvU, uvV, r1, g1, b1);
            tr = r0 + (r1 - r0) * frac;
            tg = g0 + (g1 - g0) * frac;
            tb = b0 + (b1 - b0) * frac;
        }
#endif
    } else {
        // Grazing footprint: 2 to 16 taps along the major axis, each bilinear
        // at the minor-axis mip (nearest mip, no second blend).
        i32 shift = (ratioFix + 16384) >> 16;  // floor(ratio + 0.25)
        shift = shift < 1 ? 1 : (shift > 4 ? 4 : shift);
        u32 taps = 1u << static_cast<u32>(shift);
        if (taps > s.maxAniso) {
            taps = s.maxAniso;
        }
#if defined(__SSE2__)
        const __m128 dpair =
            (lodBc > lodAc) ? _mm_shuffle_ps(d4, d4, _MM_SHUFFLE(3, 2, 3, 2)) : d4;
        const f32 duMajor = _mm_cvtss_f32(dpair);
        const f32 dvMajor =
            _mm_cvtss_f32(_mm_shuffle_ps(dpair, dpair, _MM_SHUFFLE(1, 1, 1, 1)));
#else
        const f32 duMajor = lodBc > lodAc ? dudy : dudx;
        const f32 dvMajor = lodBc > lodAc ? dvdy : dvdx;
#endif
        const u32 mip = static_cast<u32>((lodMinFix + 32768) >> 16);
        // Normalize by the number of taps really taken (maxAniso may clamp it).
        const f32 invTaps = 1.0f / static_cast<f32>(taps);
        const MipLevel &lv = mips[mip];
#if defined(__SSE2__)
        __m128 acc = _mm_setzero_ps();
        for (u32 i = 0; i < taps; ++i) {
            const f32 off = (static_cast<f32>(i) + 0.5f) * invTaps - 0.5f;
            acc = _mm_add_ps(
                acc, sampleBilinear(lv, uvU + off * duMajor, uvV + off * dvMajor));
        }
        const __m128 tex = _mm_mul_ps(acc, _mm_set1_ps(invTaps));
        tr = _mm_cvtss_f32(tex);
        tg = _mm_cvtss_f32(_mm_shuffle_ps(tex, tex, _MM_SHUFFLE(1, 1, 1, 1)));
        tb = _mm_cvtss_f32(_mm_shuffle_ps(tex, tex, _MM_SHUFFLE(2, 2, 2, 2)));
#else
        f32 accR = 0.0f;
        f32 accG = 0.0f;
        f32 accB = 0.0f;
        for (u32 i = 0; i < taps; ++i) {
            const f32 off = (static_cast<f32>(i) + 0.5f) * invTaps - 0.5f;
            f32 r;
            f32 g;
            f32 b;
            sampleBilinear(lv, uvU + off * duMajor, uvV + off * dvMajor, r, g, b);
            accR += r;
            accG += g;
            accB += b;
        }
        tr = accR * invTaps;
        tg = accG * invTaps;
        tb = accB * invTaps;
#endif
    }
    outR = tr;
    outG = tg;
    outB = tb;
}

inline void sampleFiltered(const Span &s, f32 viewDepth, f32 ru, f32 rv, f32 &outR,
                           f32 &outG, f32 &outB) noexcept
{
    sampleMipChain(s, s.mips, viewDepth, ru, rv, outR, outG, outB, s.uvOffsetX,
                   s.uvOffsetY);
}

// Bilinear alpha lookup on the base mip of the current page. Alpha is linear
// data, so it is not sRGB-decoded; the same wrap mask and UV offset as the
// colour sample are used.
inline f32 sampleAlpha(const Span &s, f32 viewDepth, f32 ru, f32 rv) noexcept
{
    if (s.mips == nullptr || s.mipCount == 0u) {
        return 1.0f;
    }
    const MipLevel &m = s.mips[0];
    const f32 u = ru * viewDepth + s.uvOffsetX;
    const f32 v = rv * viewDepth + s.uvOffsetY;
    const f32 tU = (u + 256.0f) * m.ts - 0.5f;
    const f32 tV = (v + 256.0f) * m.ts - 0.5f;
    const i32 ix = static_cast<i32>(std::floor(tU));
    const i32 iy = static_cast<i32>(std::floor(tV));
    const f32 fx = tU - static_cast<f32>(ix);
    const f32 fy = tV - static_cast<f32>(iy);
    const u32 x0 = static_cast<u32>(ix) & m.mask;
    const u32 y0 = static_cast<u32>(iy) & m.mask;
    const u32 x1 = (x0 + 1u) & m.mask;
    const u32 y1 = (y0 + 1u) & m.mask;
    auto at = [&](u32 x, u32 y) noexcept -> f32 {
        return m.base[static_cast<usize>(y) * m.rowStride + x * 4u + 3u];
    };
    const f32 top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * fx;
    const f32 bot = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * fx;
    return top + (bot - top) * fy;
}

// ---- Quad texture filtering ------------------------------------------------
// The four lanes of a quad sample different texels. Each lane loads its own
// bilinear corners, the four RGBA loads are transposed into R/G/B vectors, and
// the blend weights run across the lanes in Vec4f. Formula order is the same
// as sampleBilinear(), so a lane stays within 1 ULP of the scalar path.

[[maybe_unused]] inline void fetchTexels4(const MipLevel &m, const u32 xs[4],
                                          const u32 ys[4], Vec4f &r, Vec4f &g,
                                          Vec4f &b) noexcept
{
#if defined(__SSE2__)
    __m128 t0 = fetchTexel4(m, xs[0], ys[0]);
    __m128 t1 = fetchTexel4(m, xs[1], ys[1]);
    __m128 t2 = fetchTexel4(m, xs[2], ys[2]);
    __m128 t3 = fetchTexel4(m, xs[3], ys[3]);
    _MM_TRANSPOSE4_PS(t0, t1, t2, t3);
    r.m = t0;
    g.m = t1;
    b.m = t2;
#else
    alignas(16) f32 rv[4];
    alignas(16) f32 gv[4];
    alignas(16) f32 bv[4];
    for (u32 k = 0; k < 4u; ++k) {
        const f32 *p = m.base + static_cast<usize>(ys[k]) * m.rowStride + xs[k] * 4u;
        rv[k] = p[0];
        gv[k] = p[1];
        bv[k] = p[2];
    }
    r = Vec4f::loadu(rv);
    g = Vec4f::loadu(gv);
    b = Vec4f::loadu(bv);
#endif
}

inline void sampleBilinearQuad(const MipLevel &m, const Vec4f &u4, const Vec4f &v4,
                               Vec4f &outR, Vec4f &outG, Vec4f &outB) noexcept
{
    const f32 ts = m.ts;
    // Same +256 wrap trick as sampleBilinear(): the shifted coordinate stays
    // positive so truncation is floor, and the tile mask wraps both signs.
    const Vec4f tU = (u4 + 256.0f) * ts - 0.5f;
    const Vec4f tV = (v4 + 256.0f) * ts - 0.5f;
    const u32 mask = m.mask;
    alignas(16) u32 x0[4];
    alignas(16) u32 x1[4];
    alignas(16) u32 y0[4];
    alignas(16) u32 y1[4];
    alignas(16) f32 fxa[4];
    alignas(16) f32 fya[4];
#if defined(__SSE2__)
    const __m128i fiU = _mm_cvttps_epi32(tU.m);
    const __m128i fiV = _mm_cvttps_epi32(tV.m);
    _mm_store_ps(fxa, _mm_sub_ps(tU.m, _mm_cvtepi32_ps(fiU)));
    _mm_store_ps(fya, _mm_sub_ps(tV.m, _mm_cvtepi32_ps(fiV)));
    const __m128i maskI = _mm_set1_epi32(static_cast<i32>(mask));
    const __m128i oneI = _mm_set1_epi32(1);
    const __m128i x0v = _mm_and_si128(fiU, maskI);
    const __m128i y0v = _mm_and_si128(fiV, maskI);
    const __m128i x1v = _mm_and_si128(_mm_add_epi32(x0v, oneI), maskI);
    const __m128i y1v = _mm_and_si128(_mm_add_epi32(y0v, oneI), maskI);
    _mm_store_si128(reinterpret_cast<__m128i *>(x0), x0v);
    _mm_store_si128(reinterpret_cast<__m128i *>(y0), y0v);
    _mm_store_si128(reinterpret_cast<__m128i *>(x1), x1v);
    _mm_store_si128(reinterpret_cast<__m128i *>(y1), y1v);
#else
    alignas(16) f32 tu[4];
    alignas(16) f32 tv[4];
    tU.store(tu);
    tV.store(tv);
    for (u32 k = 0; k < 4u; ++k) {
        const i32 ix = static_cast<i32>(tu[k]);
        const i32 iy = static_cast<i32>(tv[k]);
        fxa[k] = tu[k] - static_cast<f32>(ix);
        fya[k] = tv[k] - static_cast<f32>(iy);
        x0[k] = static_cast<u32>(ix) & mask;
        y0[k] = static_cast<u32>(iy) & mask;
        x1[k] = (x0[k] + 1u) & mask;
        y1[k] = (y0[k] + 1u) & mask;
    }
#endif
#if defined(__SSE2__)
    // Pixel-major blend: each pixel's four RGBA corners are blended directly
    // with broadcast weights, then a single 4x4 transpose turns the four RGBA
    // results into the R/G/B lane vectors. Same multiply/add order as the
    // scalar sampleBilinear(), so each lane stays bit-identical.
    __m128 outs[4];
    const __m128 oneP = _mm_set1_ps(1.0f);
    for (u32 k = 0; k < 4u; ++k) {
        const __m128 t00 = fetchTexel4(m, x0[k], y0[k]);
        const __m128 t10 = fetchTexel4(m, x1[k], y0[k]);
        const __m128 t01 = fetchTexel4(m, x0[k], y1[k]);
        const __m128 t11 = fetchTexel4(m, x1[k], y1[k]);
        const __m128 wx1 = _mm_set1_ps(fxa[k]);
        const __m128 wx0 = _mm_sub_ps(oneP, wx1);
        const __m128 wy1 = _mm_set1_ps(fya[k]);
        const __m128 wy0 = _mm_sub_ps(oneP, wy1);
        const __m128 top =
            _mm_add_ps(_mm_mul_ps(t00, wx0), _mm_mul_ps(t10, wx1));
        const __m128 bot =
            _mm_add_ps(_mm_mul_ps(t01, wx0), _mm_mul_ps(t11, wx1));
        outs[k] = _mm_add_ps(_mm_mul_ps(top, wy0), _mm_mul_ps(bot, wy1));
    }
    _MM_TRANSPOSE4_PS(outs[0], outs[1], outs[2], outs[3]);
    outR.m = outs[0];
    outG.m = outs[1];
    outB.m = outs[2];
#else
    Vec4f r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
    fetchTexels4(m, x0, y0, r00, g00, b00);
    fetchTexels4(m, x1, y0, r10, g10, b10);
    fetchTexels4(m, x0, y1, r01, g01, b01);
    fetchTexels4(m, x1, y1, r11, g11, b11);
    const Vec4f fx = Vec4f::loadu(fxa);
    const Vec4f fy = Vec4f::loadu(fya);
    const Vec4f wx0 = Vec4f::set1(1.0f) - fx;
    const Vec4f wx1 = fx;
    const Vec4f wy0 = Vec4f::set1(1.0f) - fy;
    const Vec4f wy1 = fy;
    const Vec4f topR = r00 * wx0 + r10 * wx1;
    const Vec4f topG = g00 * wx0 + g10 * wx1;
    const Vec4f topB = b00 * wx0 + b10 * wx1;
    const Vec4f botR = r01 * wx0 + r11 * wx1;
    const Vec4f botG = g01 * wx0 + g11 * wx1;
    const Vec4f botB = b01 * wx0 + b11 * wx1;
    outR = topR * wy0 + botR * wy1;
    outG = topG * wy0 + botG * wy1;
    outB = topB * wy0 + botB * wy1;
#endif
}

struct QuadLodLane {
    bool iso = true;
    u32 l0 = 0;
    f32 frac = 0.0f;
    u32 mip = 0;
    u32 taps = 1;
    f32 invTaps = 1.0f;
    f32 duMajor = 0.0f;
    f32 dvMajor = 0.0f;
};

// Vectorised sampleMipChain for the four pixels of a quad: same derivative,
// LOD and footprint rules. When the four lanes share a mip the bilinear,
// trilinear and anisotropic taps run in Vec4f; mixed footprints or mips within
// one quad fall back to the scalar sampleMipChain per lane.
inline void sampleMipChainQuad(const Span &s, const MipLevel *mips, const Vec4f &viewDepth,
                               const Vec4f &ru, const Vec4f &rv, Vec4f &outR,
                               Vec4f &outG, Vec4f &outB) noexcept
{
    const Vec4f uvU4 = ru * viewDepth;
    const Vec4f uvV4 = rv * viewDepth;
    const Vec4f dudx4 = (Vec4f::set1(s.duX) - uvU4 * Vec4f::set1(s.diwX)) * viewDepth;
    const Vec4f dvdx4 = (Vec4f::set1(s.dvX) - uvV4 * Vec4f::set1(s.diwX)) * viewDepth;
    const Vec4f dudy4 = (Vec4f::set1(s.duY) - uvU4 * Vec4f::set1(s.diwY)) * viewDepth;
    const Vec4f dvdy4 = (Vec4f::set1(s.dvY) - uvV4 * Vec4f::set1(s.diwY)) * viewDepth;

    const i32 kMaxLodFix = static_cast<i32>(s.mipCount > 0u ? s.mipCount - 1u : 0u) << 16;
    QuadLodLane lanes[4];
    bool allIso = true;
    bool allAniso = true;
#if defined(__SSE2__)
    // Same pair sum, log2 bit-trick and clamps as sampleMipChain(), one lane
    // per pixel in SSE2.
    const __m128i zeroI = _mm_setzero_si128();
    const __m128i maxLodI = _mm_set1_epi32(kMaxLodFix);
    const __m128i oneI = _mm_set1_epi32(1);
    auto selectI = [](const __m128i &mask, const __m128i &a, const __m128i &b) noexcept {
        return _mm_or_si128(_mm_and_si128(mask, a), _mm_andnot_si128(mask, b));
    };
    auto maxI = [&](const __m128i &a, const __m128i &b) noexcept {
        return selectI(_mm_cmpgt_epi32(a, b), a, b);
    };
    auto minI = [&](const __m128i &a, const __m128i &b) noexcept {
        return selectI(_mm_cmpgt_epi32(b, a), a, b);
    };
    auto clampLodI = [&](const __m128i &v) noexcept {
        const __m128i neg = _mm_cmpgt_epi32(zeroI, v);
        const __m128i lo = _mm_or_si128(_mm_and_si128(neg, zeroI), _mm_andnot_si128(neg, v));
        const __m128i over = _mm_cmpgt_epi32(lo, maxLodI);
        return _mm_or_si128(_mm_and_si128(over, maxLodI), _mm_andnot_si128(over, lo));
    };
    const __m128i biasI = _mm_set1_epi32(s.lodOffsetBits);
    const __m128i mipBiasI = _mm_set1_epi32(s.mipBiasFix);
    const __m128 pairX = _mm_add_ps(_mm_mul_ps(dudx4.m, dudx4.m),
                                    _mm_mul_ps(dvdx4.m, dvdx4.m));
    const __m128 pairY = _mm_add_ps(_mm_mul_ps(dudy4.m, dudy4.m),
                                    _mm_mul_ps(dvdy4.m, dvdy4.m));
    const __m128i lodFixA = _mm_add_epi32(
        _mm_srai_epi32(_mm_sub_epi32(_mm_castps_si128(pairX), biasI), 8), mipBiasI);
    const __m128i lodFixB = _mm_add_epi32(
        _mm_srai_epi32(_mm_sub_epi32(_mm_castps_si128(pairY), biasI), 8), mipBiasI);
    const __m128i lodAc = clampLodI(lodFixA);
    const __m128i lodBc = clampLodI(lodFixB);
    const __m128i lodMaj = maxI(lodAc, lodBc);
    const __m128i lodMin = minI(lodAc, lodBc);
    const __m128i ratio = _mm_sub_epi32(lodMaj, lodMin);
    const __m128i isoMask = _mm_cmplt_epi32(ratio, _mm_set1_epi32(49152));
    const __m128i l0V = _mm_srli_epi32(lodMaj, 16);
    const __m128 fracV = _mm_mul_ps(
        _mm_cvtepi32_ps(_mm_and_si128(lodMaj, _mm_set1_epi32(0xFFFF))),
        _mm_set1_ps(1.0f / 65536.0f));
    const __m128i shiftRaw = _mm_srai_epi32(_mm_add_epi32(ratio, _mm_set1_epi32(16384)), 16);
    const __m128i shiftV = minI(maxI(shiftRaw, oneI), _mm_set1_epi32(4));
    const __m128i mipV = _mm_srai_epi32(_mm_add_epi32(lodMin, _mm_set1_epi32(32768)), 16);
    const __m128 selB = _mm_castsi128_ps(_mm_cmpgt_epi32(lodBc, lodAc));
    const __m128 duV = _mm_or_ps(_mm_and_ps(selB, dudy4.m), _mm_andnot_ps(selB, dudx4.m));
    const __m128 dvV = _mm_or_ps(_mm_and_ps(selB, dvdy4.m), _mm_andnot_ps(selB, dvdx4.m));
    alignas(16) i32 isoA[4];
    alignas(16) i32 l0A[4];
    alignas(16) i32 shiftA[4];
    alignas(16) f32 fracA[4];
    alignas(16) f32 duA[4];
    alignas(16) f32 dvA[4];
    _mm_store_si128(reinterpret_cast<__m128i *>(isoA), isoMask);
    _mm_store_si128(reinterpret_cast<__m128i *>(l0A), l0V);
    _mm_store_si128(reinterpret_cast<__m128i *>(shiftA), shiftV);
    _mm_store_ps(fracA, fracV);
    _mm_store_ps(duA, duV);
    _mm_store_ps(dvA, dvV);
    alignas(16) f32 invA[4];
    alignas(16) i32 mipA[4];
    _mm_store_si128(reinterpret_cast<__m128i *>(mipA), mipV);
    alignas(16) f32 tapsF[4];
    for (u32 k = 0; k < 4u; ++k) {
        const bool iso = isoA[k] != 0;
        QuadLodLane &lane = lanes[k];
        lane.iso = iso;
        if (iso) {
            lane.l0 = static_cast<u32>(l0A[k]);
            lane.frac = fracA[k];
        } else {
            u32 taps = 1u << static_cast<u32>(shiftA[k]);
            if (taps > s.maxAniso) {
                taps = s.maxAniso;
            }
            lane.taps = taps;
            lane.mip = static_cast<u32>(mipA[k]);
            lane.duMajor = duA[k];
            lane.dvMajor = dvA[k];
            tapsF[k] = static_cast<f32>(taps);
        }
        allIso = allIso && iso;
        allAniso = allAniso && !iso;
    }
    if (allAniso) {
        const Vec4f taps4 = Vec4f::loadu(tapsF);
        (Vec4f::set1(1.0f) / taps4).store(invA);
        for (u32 k = 0; k < 4u; ++k) {
            lanes[k].invTaps = invA[k];
        }
    }
#else
    alignas(16) f32 dudxA[4];
    alignas(16) f32 dvdxA[4];
    alignas(16) f32 dudyA[4];
    alignas(16) f32 dvdyA[4];
    dudx4.store(dudxA);
    dvdx4.store(dvdxA);
    dudy4.store(dudyA);
    dvdy4.store(dvdyA);
    for (u32 k = 0; k < 4u; ++k) {
        const f32 pairX = dudxA[k] * dudxA[k] + dvdxA[k] * dvdxA[k];
        const f32 pairY = dudyA[k] * dudyA[k] + dvdyA[k] * dvdyA[k];
        const i32 lodFixA = ((std::bit_cast<i32>(pairX) - s.lodOffsetBits) >> 8) + s.mipBiasFix;
        const i32 lodFixB = ((std::bit_cast<i32>(pairY) - s.lodOffsetBits) >> 8) + s.mipBiasFix;
        const i32 lodAc = lodFixA < 0 ? 0 : (lodFixA > kMaxLodFix ? kMaxLodFix : lodFixA);
        const i32 lodBc = lodFixB < 0 ? 0 : (lodFixB > kMaxLodFix ? kMaxLodFix : lodFixB);
        const i32 lodMajFix = lodAc > lodBc ? lodAc : lodBc;
        const i32 lodMinFix = lodAc > lodBc ? lodBc : lodAc;
        const i32 ratioFix = lodMajFix - lodMinFix;
        QuadLodLane &lane = lanes[k];
        if (ratioFix < 49152) {
            lane.iso = true;
            lane.l0 = static_cast<u32>(lodMajFix >> 16);
            lane.frac = static_cast<f32>(lodMajFix & 0xFFFF) * (1.0f / 65536.0f);
        } else {
            lane.iso = false;
            i32 shift = (ratioFix + 16384) >> 16;
            shift = shift < 1 ? 1 : (shift > 4 ? 4 : shift);
            u32 taps = 1u << static_cast<u32>(shift);
            if (taps > s.maxAniso) {
                taps = s.maxAniso;
            }
            lane.taps = taps;
            lane.mip = static_cast<u32>((lodMinFix + 32768) >> 16);
            lane.invTaps = 1.0f / static_cast<f32>(taps);
            lane.duMajor = lodBc > lodAc ? dudyA[k] : dudxA[k];
            lane.dvMajor = lodBc > lodAc ? dvdyA[k] : dvdxA[k];
        }
        allIso = allIso && lane.iso;
        allAniso = allAniso && !lane.iso;
    }
#endif

    bool sameIndex = true;
    if (allIso) {
        for (u32 k = 1; k < 4u; ++k) {
            if (lanes[k].l0 != lanes[0].l0) {
                sameIndex = false;
            }
        }
    } else if (allAniso) {
        for (u32 k = 1; k < 4u; ++k) {
            if (lanes[k].mip != lanes[0].mip) {
                sameIndex = false;
            }
        }
    } else {
        sameIndex = false;
    }

    if (allIso && sameIndex) {
        const u32 l0 = lanes[0].l0;
        alignas(16) f32 fracA[4];
        bool allSingle = true;
        for (u32 k = 0; k < 4u; ++k) {
            if (lanes[k].frac < 0.02f || l0 + 1u >= s.mipCount) {
                fracA[k] = 0.0f;
            } else {
                fracA[k] = lanes[k].frac;
                allSingle = false;
            }
        }
        Vec4f loR, loG, loB;
        sampleBilinearQuad(mips[l0], uvU4, uvV4, loR, loG, loB);
        if (allSingle) {
            outR = loR;
            outG = loG;
            outB = loB;
            return;
        }
        Vec4f hiR, hiG, hiB;
        sampleBilinearQuad(mips[l0 + 1u], uvU4, uvV4, hiR, hiG, hiB);
        const Vec4f frac4 = Vec4f::loadu(fracA);
        outR = loR + (hiR - loR) * frac4;
        outG = loG + (hiG - loG) * frac4;
        outB = loB + (hiB - loB) * frac4;
        return;
    }

    if (allAniso && sameIndex) {
        const MipLevel &lv = mips[lanes[0].mip];
        alignas(16) f32 invA[4];
        alignas(16) f32 duA[4];
        alignas(16) f32 dvA[4];
        u32 maxTaps = 1;
        for (u32 k = 0; k < 4u; ++k) {
            invA[k] = lanes[k].invTaps;
            duA[k] = lanes[k].duMajor;
            dvA[k] = lanes[k].dvMajor;
            if (lanes[k].taps > maxTaps) {
                maxTaps = lanes[k].taps;
            }
        }
        const Vec4f invTaps4 = Vec4f::loadu(invA);
        const Vec4f du4 = Vec4f::loadu(duA);
        const Vec4f dv4 = Vec4f::loadu(dvA);
        Vec4f accR = Vec4f::zero();
        Vec4f accG = Vec4f::zero();
        Vec4f accB = Vec4f::zero();
        bool sameTaps = true;
        for (u32 k = 1; k < 4u; ++k) {
            if (lanes[k].taps != lanes[0].taps) {
                sameTaps = false;
            }
        }
        if (sameTaps) {
            // Common case: all four pixels use the same tap count, so every
            // lane is active on every tap and no mask/select is needed.
            const u32 taps = lanes[0].taps;
            for (u32 i = 0; i < taps; ++i) {
                const Vec4f off =
                    Vec4f::set1(static_cast<f32>(i) + 0.5f) * invTaps4 - 0.5f;
                Vec4f sr, sg, sb;
                sampleBilinearQuad(lv, uvU4 + off * du4, uvV4 + off * dv4, sr, sg, sb);
                accR += sr;
                accG += sg;
                accB += sb;
            }
        } else {
            for (u32 i = 0; i < maxTaps; ++i) {
                const Vec4f off =
                    Vec4f::set1(static_cast<f32>(i) + 0.5f) * invTaps4 - 0.5f;
                Vec4f sr, sg, sb;
                sampleBilinearQuad(lv, uvU4 + off * du4, uvV4 + off * dv4, sr, sg, sb);
                u32 bits = 0u;
                for (u32 k = 0; k < 4u; ++k) {
                    if (i < lanes[k].taps) {
                        bits |= 1u << k;
                    }
                }
                const Vec4Mask active = Vec4Mask::fromBits(bits);
                accR += vecSelect(active, sr, Vec4f::zero());
                accG += vecSelect(active, sg, Vec4f::zero());
                accB += vecSelect(active, sb, Vec4f::zero());
            }
        }
        outR = accR * invTaps4;
        outG = accG * invTaps4;
        outB = accB * invTaps4;
        return;
    }

    alignas(16) f32 vda[4];
    alignas(16) f32 rua[4];
    alignas(16) f32 rva[4];
    viewDepth.store(vda);
    ru.store(rua);
    rv.store(rva);
    alignas(16) f32 rrA[4];
    alignas(16) f32 rgA[4];
    alignas(16) f32 rbA[4];
    for (u32 k = 0; k < 4u; ++k) {
        f32 r;
        f32 g;
        f32 b;
        sampleMipChain(s, mips, vda[k], rua[k], rva[k], r, g, b);
        rrA[k] = r;
        rgA[k] = g;
        rbA[k] = b;
    }
    outR = Vec4f::loadu(rrA);
    outG = Vec4f::loadu(rgA);
    outB = Vec4f::loadu(rbA);
}

// Cascaded shadow lookup for one receiver point: pick the cascade from the
// camera-space depth, apply a normal offset and a slope-scaled depth bias, then
// run a 3x3 or 5x5 PCF kernel. Returns 1 (fully lit) outside every cascade, so
// distant geometry keeps its unshadowed directional light.
inline f32 shadowVisibility(const ShadowFrame &sh, f32 px, f32 py, f32 pz, f32 gnx,
                            f32 gny, f32 gnz, f32 lx, f32 ly, f32 lz) noexcept
{
    if (!sh.active || sh.maps == nullptr || sh.cascades == nullptr || sh.count == 0u ||
        sh.resolution == 0u) {
        return 1.0f;
    }
    const f32 nDotL = gnx * lx + gny * ly + gnz * lz;
    if (nDotL <= 0.0f) {
        return 1.0f;
    }
    const f32 viewDepth = (px - sh.cameraPosition.x) * sh.cameraForward.x +
                          (py - sh.cameraPosition.y) * sh.cameraForward.y +
                          (pz - sh.cameraPosition.z) * sh.cameraForward.z;
    if (viewDepth < 0.0f) {
        return 1.0f;
    }
    u32 ci = 0u;
    while (ci + 1u < sh.count && viewDepth > sh.cascades[ci].splitEnd) {
        ++ci;
    }
    const ShadowCascade &c = sh.cascades[ci];
    if (viewDepth > c.splitEnd) {
        return 1.0f;
    }

    const f32 ndl = clampf(nDotL, 0.05f, 1.0f);
    const f32 sinTheta = fastSqrt(std::fmax(0.0f, 1.0f - ndl * ndl));
    const f32 tanTheta = sinTheta / ndl;
    // Normal offset pushes the receiver along its geometric normal before the
    // light projection, and the slope bias covers the remaining depth gradient
    // of a plane seen at a grazing light angle.
    const f32 normalOffset = c.texelWorld * (1.0f + 0.5f * (1.0f - ndl));
    const f32 biasWorld = c.texelWorld * clampf(0.35f + 0.75f * tanTheta, 0.35f, 3.0f);
    const Vec4 clip = transform(c.lightClip,
                                Vec4(px + gnx * normalOffset, py + gny * normalOffset,
                                     pz + gnz * normalOffset, 1.0f));
    const f32 u = clip.x * 0.5f + 0.5f;
    const f32 v = 0.5f - clip.y * 0.5f;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
        return 1.0f;
    }
    const f32 receiver = clip.z * 0.5f + 0.5f - biasWorld / c.zRange;
    if (receiver <= 0.0f) {
        return 1.0f;
    }

    const i32 res = static_cast<i32>(sh.resolution);
    const f32 *plane = sh.maps + static_cast<usize>(ci) * sh.resolution * sh.resolution;
    const i32 cx = static_cast<i32>(u * static_cast<f32>(res));
    const i32 cy = static_cast<i32>(v * static_cast<f32>(res));
    const i32 radius = sh.pcfTaps >= 5u ? 2 : 1;
    i32 x0 = cx - radius;
    i32 x1 = cx + radius;
    i32 y0 = cy - radius;
    i32 y1 = cy + radius;
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 >= res ? res - 1 : x1;
    y1 = y1 >= res ? res - 1 : y1;
    if (x0 > x1 || y0 > y1) {
        return 1.0f;
    }
    u32 lit = 0u;
    for (i32 yy = y0; yy <= y1; ++yy) {
        const f32 *row = plane + static_cast<usize>(yy) * sh.resolution;
        for (i32 xx = x0; xx <= x1; ++xx) {
            lit += receiver <= row[xx] ? 1u : 0u;
        }
    }
    const f32 total = static_cast<f32>((x1 - x0 + 1) * (y1 - y0 + 1));
    return static_cast<f32>(lit) / total;
}

// Fixed hemisphere kernel for SSAO (16 points) and 16 rotations around the
// normal, built once before main. Points are on a golden-angle spiral, z > 0,
// with lengths growing toward the rim.
struct SsaoTables {
    f32 points[16][3]{};
    f32 rotCos[16]{};
    f32 rotSin[16]{};
    SsaoTables() noexcept
    {
        for (u32 i = 0; i < 16u; ++i) {
            const f32 t = (static_cast<f32>(i) + 0.5f) / 16.0f;
            const f32 r = std::sqrt(1.0f - t * t);
            const f32 angle = static_cast<f32>(i) * 2.39996323f + 0.4f;
            const f32 scale = 0.10f + 0.90f * t * t;
            points[i][0] = std::cos(angle) * r * scale;
            points[i][1] = std::sin(angle) * r * scale;
            points[i][2] = t * scale;
        }
        for (u32 i = 0; i < 16u; ++i) {
            const f32 angle = static_cast<f32>(i) * (2.0f * kPi / 16.0f);
            rotCos[i] = std::cos(angle);
            rotSin[i] = std::sin(angle);
        }
    }
};
const SsaoTables g_ssao;

inline Vec3 worldFromDepth(const ViewInfo &view, u32 width, u32 height, f32 px, f32 py,
                           f32 depth, f32 tanHalf) noexcept
{
    const f32 ndcX = ((px + 0.5f) / static_cast<f32>(width)) * 2.0f - 1.0f;
    const f32 ndcY = 1.0f - ((py + 0.5f) / static_cast<f32>(height)) * 2.0f;
    if (view.orthographic) {
        const f32 hw = view.orthoHalfHeight * view.aspect;
        return view.position + view.right * (ndcX * hw) +
               view.up * (ndcY * view.orthoHalfHeight) + view.forward * depth;
    }
    Vec3 dir = view.forward + view.right * (ndcX * tanHalf * view.aspect) +
               view.up * (ndcY * tanHalf);
    const f32 len = std::sqrt(dot(dir, dir));
    if (len > 1e-6f) {
        dir = dir * (1.0f / len);
    }
    const f32 cosF = dot(dir, view.forward);
    const f32 t = cosF > 1e-4f ? depth / cosF : depth;
    return view.position + dir * t;
}

inline bool projectWorld(const ViewInfo &view, u32 width, u32 height, const Vec3 &p,
                         f32 tanHalf, f32 &sx, f32 &sy, f32 &viewZ) noexcept
{
    const Vec3 rel = p - view.position;
    const f32 vx = dot(rel, view.right);
    const f32 vy = dot(rel, view.up);
    viewZ = dot(rel, view.forward);
    if (viewZ <= view.nearPlane) {
        return false;
    }
    f32 ndcX;
    f32 ndcY;
    if (view.orthographic) {
        const f32 hh = view.orthoHalfHeight;
        ndcX = vx / (hh * view.aspect);
        ndcY = vy / hh;
    } else {
        ndcX = vx / (viewZ * tanHalf * view.aspect);
        ndcY = vy / (viewZ * tanHalf);
    }
    sx = (ndcX * 0.5f + 0.5f) * static_cast<f32>(width);
    sy = (0.5f - ndcY * 0.5f) * static_cast<f32>(height);
    return sx >= 0.0f && sx < static_cast<f32>(width) && sy >= 0.0f &&
           sy < static_cast<f32>(height);
}

// Cook-Torrance shading of one pixel: base color (tint * linear texture), TBN
// normal mapping, ambient sky/ground with simple hemisphere occlusion, and the
// sorted punctual light buffer (directional, point, spot).
inline void shadePbr(const Span &s, f32 viewDepth, f32 ru, f32 rv, f32 inNx, f32 inNy,
                     f32 inNz, f32 inTx, f32 inTy, f32 inTz, f32 px, f32 py, f32 pz,
                     f32 tr, f32 tg, f32 tb, f32 &outR, f32 &outG, f32 &outB) noexcept
{
    f32 nLen = fastSqrt(inNx * inNx + inNy * inNy + inNz * inNz);
    f32 nx = inNx;
    f32 ny = inNy;
    f32 nz = inNz;
    if (nLen > 1e-6f) {
        const f32 inv = 1.0f / nLen;
        nx *= inv;
        ny *= inv;
        nz *= inv;
    } else {
        nx = 0.0f;
        ny = 1.0f;
        nz = 0.0f;
    }

    // Double-sided materials shade back faces with the normal flipped toward
    // the eye, so both sides of a leaf or a glass pane receive the same light.
    if (s.doubleSided) {
        const Vec3 toEye = normalize(s.camera - Vec3(px, py, pz));
        if (nx * toEye.x + ny * toEye.y + nz * toEye.z < 0.0f) {
            nx = -nx;
            ny = -ny;
            nz = -nz;
        }
    }

    // Geometric normal for the shadow bias: it stays smooth on curved faces
    // and excludes the normal-map detail that must not drive self-shadowing.
    const f32 gnx = nx;
    const f32 gny = ny;
    const f32 gnz = nz;

    Vec3 albedo(s.base.x * tr, s.base.y * tg, s.base.z * tb);
    if (s.preset == static_cast<u32>(renderer::MaterialPreset::Foliage)) {
        // Deterministic colour variation from the world position.
        const f32 variation = 0.85f + 0.30f * (0.5f + 0.5f * std::sin(px * 3.1f + py * 2.3f + pz * 1.7f));
        albedo = albedo * variation;
    }
    const f32 metallic = clampf(s.metallic, 0.0f, 1.0f);
    const f32 rough = clampf(s.roughness, 0.045f, 1.0f);
    if (s.debugView == 3u) {  // Albedo
        outR = albedo.x;
        outG = albedo.y;
        outB = albedo.z;
        return;
    }
    if (s.debugView == 6u) {  // Roughness
        outR = rough;
        outG = rough;
        outB = rough;
        return;
    }

    if (s.normalMap) {
        f32 mr = 0.0f;
        f32 mg = 0.0f;
        f32 mb = 1.0f;
        sampleMipChain(s, s.normalMips, viewDepth, ru, rv, mr, mg, mb, s.normalOffsetX,
                       s.normalOffsetY);
        // Tangent frame: Gram-Schmidt orthogonalisation, fallback for poles.
        f32 tx = inTx;
        f32 ty = inTy;
        f32 tz = inTz;
        const f32 tDotN = tx * nx + ty * ny + tz * nz;
        tx -= nx * tDotN;
        ty -= ny * tDotN;
        tz -= nz * tDotN;
        f32 tLen = fastSqrt(tx * tx + ty * ty + tz * tz);
        if (tLen < 1e-5f) {
            const f32 ax = std::fabs(ny) < 0.9f ? 0.0f : 1.0f;
            const f32 ay = std::fabs(ny) < 0.9f ? 1.0f : 0.0f;
            tx = ay * nz - 0.0f * ny;
            ty = 0.0f * nx - ax * nz;
            tz = ax * ny - ay * nx;
            tLen = fastSqrt(tx * tx + ty * ty + tz * tz);
        }
        const f32 invT = tLen > 1e-6f ? 1.0f / tLen : 0.0f;
        tx *= invT;
        ty *= invT;
        tz *= invT;
        const f32 bx = (ny * tz - nz * ty) * s.tangentSign;
        const f32 by = (nz * tx - nx * tz) * s.tangentSign;
        const f32 bz = (nx * ty - ny * tx) * s.tangentSign;
        mr *= s.normalStrength;
        mg *= s.normalStrength;
        const f32 mnx = tx * mr + bx * mg + nx * mb;
        const f32 mny = ty * mr + by * mg + ny * mb;
        const f32 mnz = tz * mr + bz * mg + nz * mb;
        const f32 mLen = fastSqrt(mnx * mnx + mny * mny + mnz * mnz);
        if (mLen > 1e-6f) {
            const f32 inv = 1.0f / mLen;
            nx = mnx * inv;
            ny = mny * inv;
            nz = mnz * inv;
        }
    }

    if (s.debugView == 4u) {  // Normals
        outR = nx * 0.5f + 0.5f;
        outG = ny * 0.5f + 0.5f;
        outB = nz * 0.5f + 0.5f;
        return;
    }

    const f32 alpha = rough * rough;
    const f32 alpha2 = alpha * alpha;
    const Vec3 f0(0.04f + (albedo.x - 0.04f) * metallic,
                  0.04f + (albedo.y - 0.04f) * metallic,
                  0.04f + (albedo.z - 0.04f) * metallic);
    const Vec3 diffuse(albedo.x * (1.0f - metallic), albedo.y * (1.0f - metallic),
                       albedo.z * (1.0f - metallic));

    const f32 vx0 = s.camera.x - px;
    const f32 vy0 = s.camera.y - py;
    const f32 vz0 = s.camera.z - pz;
    const f32 vLen = fastSqrt(vx0 * vx0 + vy0 * vy0 + vz0 * vz0);
    const f32 invV = vLen > 1e-6f ? 1.0f / vLen : 0.0f;
    const f32 vx = vx0 * invV;
    const f32 vy = vy0 * invV;
    const f32 vz = vz0 * invV;
    const f32 nDotV = std::fmax(nx * vx + ny * vy + nz * vz, 1e-4f);

    Vec3 Lo(0.0f, 0.0f, 0.0f);
    auto addLight = [&](f32 lx, f32 ly, f32 lz, f32 rr, f32 rg, f32 rb) noexcept {
        const f32 nDotL = nx * lx + ny * ly + nz * lz;
        if (nDotL <= 0.0f) {
            return;
        }
        f32 hx = lx + vx;
        f32 hy = ly + vy;
        f32 hz = lz + vz;
        const f32 hLen2 = hx * hx + hy * hy + hz * hz;
        if (hLen2 < 1e-8f) {
            return;
        }
        const f32 invH = 1.0f / fastSqrt(hLen2);
        hx *= invH;
        hy *= invH;
        hz *= invH;
        const f32 nDotH = clampf(nx * hx + ny * hy + nz * hz, 0.0f, 1.0f);
        const f32 vDotH = clampf(vx * hx + vy * hy + vz * hz, 0.0f, 1.0f);
        const f32 D = distributionGGX(nDotH, alpha2);
        const f32 G = geometrySmith(nDotV, nDotL, alpha);
        const f32 k = D * G / (4.0f * nDotV * nDotL + 1e-6f);
        const f32 fR = fresnelSchlick(vDotH, f0.x);
        const f32 fG = fresnelSchlick(vDotH, f0.y);
        const f32 fB = fresnelSchlick(vDotH, f0.z);
        const f32 invPi = 1.0f / kPi;
        Lo.x += (diffuse.x * invPi + fR * k) * rr * nDotL;
        Lo.y += (diffuse.y * invPi + fG * k) * rg * nDotL;
        Lo.z += (diffuse.z * invPi + fB * k) * rb * nDotL;
    };

    if (s.lights != nullptr && s.lights->count > 0u) {
        const renderer::LightBuffer &buffer = *s.lights;
        for (u32 i = 0; i < buffer.count; ++i) {
            const renderer::Light &light = buffer.lights[i];
            f32 rr = light.color.x * light.intensity;
            f32 rg = light.color.y * light.intensity;
            f32 rb = light.color.z * light.intensity;
            f32 lx = 0.0f;
            f32 ly = 0.0f;
            f32 lz = 0.0f;
            if (light.type == renderer::LightType::Directional) {
                lx = -light.direction.x;
                ly = -light.direction.y;
                lz = -light.direction.z;
                if (s.shadow != nullptr && s.shadow->active && s.shadow->lightIndex == i) {
                    const f32 visibility = shadowVisibility(*s.shadow, px, py, pz, gnx, gny,
                                                            gnz, lx, ly, lz);
                    if (visibility <= 0.0f) {
                        continue;
                    }
                    rr *= visibility;
                    rg *= visibility;
                    rb *= visibility;
                }
            } else {
                const f32 tox = light.position.x - px;
                const f32 toy = light.position.y - py;
                const f32 toz = light.position.z - pz;
                const f32 d2 = tox * tox + toy * toy + toz * toz;
                if (d2 < 1e-8f) {
                    continue;
                }
                const f32 dist = fastSqrt(d2);
                if (dist >= light.range) {
                    continue;
                }
                const f32 ratio = dist / light.range;
                const f32 r2 = ratio * ratio;
                const f32 win = 1.0f - r2 * r2;
                const f32 att = (win > 0.0f ? win * win : 0.0f) /
                                (d2 > 0.01f ? d2 : 0.01f);
                const f32 invD = 1.0f / dist;
                lx = tox * invD;
                ly = toy * invD;
                lz = toz * invD;
                if (light.type == renderer::LightType::Spot) {
                    const f32 cosA = -(light.direction.x * lx + light.direction.y * ly +
                                       light.direction.z * lz);
                    const f32 denom = light.innerCos - light.outerCos;
                    f32 t = denom > 1e-5f
                                ? clampf((cosA - light.outerCos) / denom, 0.0f, 1.0f)
                                : (cosA >= light.innerCos ? 1.0f : 0.0f);
                    const f32 cone = t * t * (3.0f - 2.0f * t);
                    if (cone <= 0.0f) {
                        continue;
                    }
                    rr *= att * cone;
                    rg *= att * cone;
                    rb *= att * cone;
                } else {
                    rr *= att;
                    rg *= att;
                    rb *= att;
                }
            }
            addLight(lx, ly, lz, rr, rg, rb);
        }
    } else {
        // Fallback key light when the caller passes an empty buffer.
        const Vec3 L = normalize(Vec3(kLightX, kLightY, kLightZ));
        addLight(L.x, L.y, L.z, 2.2f, 2.134f, 2.046f);
    }

    // Ambient: hemispherical sky/ground irradiance and simple hemisphere
    // occlusion derived from the normal elevation.
    const Vec3 skyAmb(0.30f, 0.33f, 0.38f);
    const Vec3 groundAmb(0.09f, 0.08f, 0.07f);
    const f32 up = clampf(0.5f + 0.5f * ny, 0.0f, 1.0f);
    const f32 hemiR = groundAmb.x + (skyAmb.x - groundAmb.x) * up;
    const f32 hemiG = groundAmb.y + (skyAmb.y - groundAmb.y) * up;
    const f32 hemiB = groundAmb.z + (skyAmb.z - groundAmb.z) * up;
    const f32 ao = 0.55f + 0.45f * up;
    // Simple sky reflection: smooth metal mirrors the hemisphere, rough metal
    // fades toward diffuse; dielectric F0 (0.04) stays a faint rim.
    const f32 ambSpec = (1.0f - 0.55f * rough) * ao;
    outR = Lo.x + diffuse.x * hemiR * ao + f0.x * hemiR * ambSpec + s.emissive.x;
    outG = Lo.y + diffuse.y * hemiG * ao + f0.y * hemiG * ambSpec + s.emissive.y;
    outB = Lo.z + diffuse.z * hemiB * ao + f0.z * hemiB * ambSpec + s.emissive.z;
}

// Quad version of shadowVisibility(): the light projection, normal offset,
// bias, cascade lookup and PCF loop run for the four pixels at once. Adjacent
// pixels nearly always land in the same cascade; a quad that straddles a split
// falls back to the scalar lookup per lane. Every lane applies the same checks
// and formula order as the scalar function, so the result stays within 1 ULP.
inline Vec4f shadowVisibilityQuad(const ShadowFrame &sh, const Vec4f &px, const Vec4f &py,
                                  const Vec4f &pz, const Vec4f &gnx, const Vec4f &gny,
                                  const Vec4f &gnz, f32 lx, f32 ly, f32 lz) noexcept
{
    const Vec4f one = Vec4f::set1(1.0f);
    if (!sh.active || sh.maps == nullptr || sh.cascades == nullptr || sh.count == 0u ||
        sh.resolution == 0u) {
        return one;
    }
    const Vec4f zero = Vec4f::zero();
    const Vec4f nDotL = gnx * lx + gny * ly + gnz * lz;
    Vec4Mask valid = nDotL.cmpGt(zero);
    const Vec4f viewDepth = (px - Vec4f::set1(sh.cameraPosition.x)) *
                                Vec4f::set1(sh.cameraForward.x) +
                            (py - Vec4f::set1(sh.cameraPosition.y)) *
                                Vec4f::set1(sh.cameraForward.y) +
                            (pz - Vec4f::set1(sh.cameraPosition.z)) *
                                Vec4f::set1(sh.cameraForward.z);
    valid = valid & viewDepth.cmpGe(zero);

    alignas(16) f32 vda[4];
    viewDepth.store(vda);
    // Scalar per-lane fallback: stores the receiver data only when a quad is
    // split across cascades or touches the shadow map border.
    auto scalarFallback = [&]() noexcept -> Vec4f {
        alignas(16) f32 pxa[4];
        alignas(16) f32 pya[4];
        alignas(16) f32 pza[4];
        alignas(16) f32 nxa[4];
        alignas(16) f32 nya[4];
        alignas(16) f32 nza[4];
        px.store(pxa);
        py.store(pya);
        pz.store(pza);
        gnx.store(nxa);
        gny.store(nya);
        gnz.store(nza);
        alignas(16) f32 visA[4];
        for (u32 k = 0; k < 4u; ++k) {
            visA[k] = shadowVisibility(sh, pxa[k], pya[k], pza[k], nxa[k], nya[k], nza[k], lx,
                                       ly, lz);
        }
        return Vec4f::loadu(visA);
    };

    u32 validBits = valid.bits();
    u32 ciA[4] = {0u, 0u, 0u, 0u};
    for (u32 k = 0; k < 4u; ++k) {
        if ((validBits & (1u << k)) == 0u) {
            continue;
        }
        u32 ci = 0u;
        while (ci + 1u < sh.count && vda[k] > sh.cascades[ci].splitEnd) {
            ++ci;
        }
        ciA[k] = ci;
        if (vda[k] > sh.cascades[ci].splitEnd) {
            validBits &= ~(1u << k);
        }
    }
    if (validBits == 0u) {
        return one;
    }

    u32 cascadeIndex = 0u;
    bool haveCascade = false;
    bool sameCascade = true;
    for (u32 k = 0; k < 4u; ++k) {
        if ((validBits & (1u << k)) == 0u) {
            continue;
        }
        if (!haveCascade) {
            cascadeIndex = ciA[k];
            haveCascade = true;
        } else if (ciA[k] != cascadeIndex) {
            sameCascade = false;
        }
    }
    if (!sameCascade) {
        return scalarFallback();
    }

    const ShadowCascade &c = sh.cascades[cascadeIndex];
    const Vec4f ndl = nDotL.clamped(0.05f, 1.0f);
    const Vec4f sinTheta = (one - ndl * ndl).maxWith(zero).sqrt();
    const Vec4f tanTheta = sinTheta / ndl;
    const Vec4f normalOffset = Vec4f::set1(c.texelWorld) *
                               (one + Vec4f::set1(0.5f) * (one - ndl));
    const Vec4f biasWorld = Vec4f::set1(c.texelWorld) *
                            (Vec4f::set1(0.35f) + Vec4f::set1(0.75f) * tanTheta)
                                .clamped(0.35f, 3.0f);
    const Vec4f qx = px + gnx * normalOffset;
    const Vec4f qy = py + gny * normalOffset;
    const Vec4f qz = pz + gnz * normalOffset;
    const Vec4f cx4 = Vec4f::set1(c.lightClip.m[0]) * qx +
                      Vec4f::set1(c.lightClip.m[4]) * qy +
                      Vec4f::set1(c.lightClip.m[8]) * qz +
                      Vec4f::set1(c.lightClip.m[12]);
    const Vec4f cy4 = Vec4f::set1(c.lightClip.m[1]) * qx +
                      Vec4f::set1(c.lightClip.m[5]) * qy +
                      Vec4f::set1(c.lightClip.m[9]) * qz +
                      Vec4f::set1(c.lightClip.m[13]);
    const Vec4f cz4 = Vec4f::set1(c.lightClip.m[2]) * qx +
                      Vec4f::set1(c.lightClip.m[6]) * qy +
                      Vec4f::set1(c.lightClip.m[10]) * qz +
                      Vec4f::set1(c.lightClip.m[14]);
    const Vec4f u = cx4 * 0.5f + 0.5f;
    const Vec4f v = Vec4f::set1(0.5f) - cy4 * 0.5f;
    valid = valid & u.cmpGe(zero) & u.cmpLe(one) & v.cmpGe(zero) & v.cmpLe(one);
    const Vec4f receiver = (cz4 * 0.5f + 0.5f) - biasWorld / Vec4f::set1(c.zRange);
    valid = valid & receiver.cmpGt(zero);
    if (!valid.any()) {
        return one;
    }

    const Vec4f uSafe = vecSelect(valid, u, zero);
    const Vec4f vSafe = vecSelect(valid, v, zero);
    alignas(16) f32 ua[4];
    alignas(16) f32 va[4];
    alignas(16) f32 recA[4];
    uSafe.store(ua);
    vSafe.store(va);
    receiver.store(recA);
    const i32 res = static_cast<i32>(sh.resolution);
    const f32 resF = static_cast<f32>(res);
    const i32 radius = sh.pcfTaps >= 5u ? 2 : 1;
    validBits = valid.bits();
    i32 cxa[4];
    i32 cya[4];
    bool interior = true;
    for (u32 k = 0; k < 4u; ++k) {
        if ((validBits & (1u << k)) == 0u) {
            // Safe in-map address for the vectorised tap loop; the lane's
            // visibility is forced to 1 below.
            cxa[k] = radius;
            cya[k] = radius;
            continue;
        }
        cxa[k] = static_cast<i32>(ua[k] * resF);
        cya[k] = static_cast<i32>(va[k] * resF);
        if (cxa[k] < radius || cxa[k] + radius >= res || cya[k] < radius ||
            cya[k] + radius >= res) {
            interior = false;
        }
    }
    if (!interior) {
        // A tap grid clipped by the shadow map border: use the scalar lookup
        // per lane so the clamped bounds and tap counts stay exact.
        return scalarFallback();
    }
    if (validBits == 0u) {
        return one;
    }

    const f32 *plane =
        sh.maps + static_cast<usize>(cascadeIndex) * sh.resolution * sh.resolution;
    const i32 span = radius * 2 + 1;
    const f32 total = static_cast<f32>(span * span);
    alignas(16) f32 visA[4];
#if defined(__SSE2__)
    // Interior kernel: load the four lanes' tap row from the map, compare all
    // four receivers at once and accumulate the per-lane lit count in an
    // integer vector. Same tap order and comparison as the scalar lookup, so
    // the resulting fractions are identical.
    const f32 *basePtr[4];
    for (u32 k = 0; k < 4u; ++k) {
        basePtr[k] = plane + static_cast<usize>(cya[k] - radius) * sh.resolution +
                     static_cast<usize>(cxa[k] - radius);
    }
    __m128i lit = _mm_setzero_si128();
    const __m128 rec4 = _mm_load_ps(recA);
    auto tap = [&](usize off) noexcept {
        const __m128 vals =
            _mm_set_ps(basePtr[3][off], basePtr[2][off], basePtr[1][off], basePtr[0][off]);
        const __m128 m = _mm_cmple_ps(rec4, vals);
        lit = _mm_sub_epi32(lit, _mm_castps_si128(m));
    };
    if (radius == 1) {
        const usize r = static_cast<usize>(sh.resolution);
        tap(0u);
        tap(1u);
        tap(2u);
        tap(r);
        tap(r + 1u);
        tap(r + 2u);
        tap(2u * r);
        tap(2u * r + 1u);
        tap(2u * r + 2u);
    } else {
        for (i32 yy = 0; yy < span; ++yy) {
            const usize roff = static_cast<usize>(yy) * sh.resolution;
            for (i32 xx = 0; xx < span; ++xx) {
                tap(roff + static_cast<usize>(xx));
            }
        }
    }
    alignas(16) f32 litF[4];
    _mm_store_ps(litF, _mm_cvtepi32_ps(lit));
    for (u32 k = 0; k < 4u; ++k) {
        visA[k] = (validBits & (1u << k)) != 0u ? litF[k] / total : 1.0f;
    }
#else
    for (u32 k = 0; k < 4u; ++k) {
        if ((validBits & (1u << k)) == 0u) {
            visA[k] = 1.0f;
            continue;
        }
        const f32 rec = recA[k];
        const f32 *row = plane + static_cast<usize>(cya[k] - radius) * sh.resolution +
                         static_cast<usize>(cxa[k] - radius);
        u32 lit = 0u;
        for (i32 yy = 0; yy < span; ++yy) {
            const f32 *r = row + static_cast<usize>(yy) * sh.resolution;
            for (i32 xx = 0; xx < span; ++xx) {
                lit += rec <= r[xx] ? 1u : 0u;
            }
        }
        visA[k] = static_cast<f32>(lit) / total;
    }
#endif
    return Vec4f::loadu(visA);
}

// Same Cook-Torrance shading as shadePbr(), evaluated on the four pixels of a
// quad at once. Every operation keeps the scalar expression order (same
// multiplies, same adds, same divisions) so each lane stays within 1 ULP of
// shadePbr(). Only the normal rendering view uses this path: debug views,
// MSAA and wireframe stay on the scalar loop. Shadow map lookups keep their
// PCF loop per lane because cascade selection and the tap grid are scalar.
inline void shadePbrQuad(const Span &s, const Vec4f &viewDepth, const Vec4f &ru,
                         const Vec4f &rv, const Vec4f &inNx, const Vec4f &inNy,
                         const Vec4f &inNz, const Vec4f &inTx, const Vec4f &inTy,
                         const Vec4f &inTz, const Vec4f &px, const Vec4f &py,
                         const Vec4f &pz, const Vec4f &tr, const Vec4f &tg,
                         const Vec4f &tb, Vec4f &outR, Vec4f &outG, Vec4f &outB) noexcept
{
    const Vec4f zero = Vec4f::zero();
    const Vec4f one = Vec4f::set1(1.0f);

    const Vec4f nLen = (inNx * inNx + inNy * inNy + inNz * inNz).sqrt();
    const Vec4Mask nValid = nLen.cmpGt(Vec4f::set1(1e-6f));
    const Vec4f invN = one / nLen;
    Vec4f nx = vecSelect(nValid, inNx * invN, zero);
    Vec4f ny = vecSelect(nValid, inNy * invN, one);
    Vec4f nz = vecSelect(nValid, inNz * invN, zero);
    const Vec4f gnx = nx;
    const Vec4f gny = ny;
    const Vec4f gnz = nz;

    const Vec4f albR = Vec4f::set1(s.base.x) * tr;
    const Vec4f albG = Vec4f::set1(s.base.y) * tg;
    const Vec4f albB = Vec4f::set1(s.base.z) * tb;
    const Vec4f metallic = Vec4f::set1(clampf(s.metallic, 0.0f, 1.0f));
    const Vec4f rough = Vec4f::set1(clampf(s.roughness, 0.045f, 1.0f));

    if (s.normalMap) {
        Vec4f mr;
        Vec4f mg;
        Vec4f mb;
        sampleMipChainQuad(s, s.normalMips, viewDepth, ru, rv, mr, mg, mb);
        Vec4f tx = inTx;
        Vec4f ty = inTy;
        Vec4f tz = inTz;
        const Vec4f tDotN = tx * nx + ty * ny + tz * nz;
        tx = tx - nx * tDotN;
        ty = ty - ny * tDotN;
        tz = tz - nz * tDotN;
        Vec4f tLen = (tx * tx + ty * ty + tz * tz).sqrt();
        const Vec4Mask shortT = tLen.cmpLt(Vec4f::set1(1e-5f));
        const Vec4Mask nySmall = ny.abs().cmpLt(Vec4f::set1(0.9f));
        const Vec4f ax = vecSelect(nySmall, zero, one);
        const Vec4f ay = vecSelect(nySmall, one, zero);
        const Vec4f ftx = ay * nz - zero * ny;
        const Vec4f fty = zero * nx - ax * nz;
        const Vec4f ftz = ax * ny - ay * nx;
        const Vec4f ftLen = (ftx * ftx + fty * fty + ftz * ftz).sqrt();
        tx = vecSelect(shortT, ftx, tx);
        ty = vecSelect(shortT, fty, ty);
        tz = vecSelect(shortT, ftz, tz);
        tLen = vecSelect(shortT, ftLen, tLen);
        const Vec4f invT = vecSelect(tLen.cmpGt(Vec4f::set1(1e-6f)), one / tLen, zero);
        tx = tx * invT;
        ty = ty * invT;
        tz = tz * invT;
        const Vec4f sign = Vec4f::set1(s.tangentSign);
        const Vec4f bx = (ny * tz - nz * ty) * sign;
        const Vec4f by = (nz * tx - nx * tz) * sign;
        const Vec4f bz = (nx * ty - ny * tx) * sign;
        mr = mr * Vec4f::set1(s.normalStrength);
        mg = mg * Vec4f::set1(s.normalStrength);
        const Vec4f mnx = tx * mr + bx * mg + nx * mb;
        const Vec4f mny = ty * mr + by * mg + ny * mb;
        const Vec4f mnz = tz * mr + bz * mg + nz * mb;
        const Vec4f mLen = (mnx * mnx + mny * mny + mnz * mnz).sqrt();
        const Vec4Mask mValid = mLen.cmpGt(Vec4f::set1(1e-6f));
        const Vec4f invM = one / mLen;
        nx = vecSelect(mValid, mnx * invM, nx);
        ny = vecSelect(mValid, mny * invM, ny);
        nz = vecSelect(mValid, mnz * invM, nz);
    }

    const Vec4f alpha = rough * rough;
    const Vec4f alpha2 = alpha * alpha;
    const Vec4f f0R = Vec4f::set1(0.04f) + (albR - Vec4f::set1(0.04f)) * metallic;
    const Vec4f f0G = Vec4f::set1(0.04f) + (albG - Vec4f::set1(0.04f)) * metallic;
    const Vec4f f0B = Vec4f::set1(0.04f) + (albB - Vec4f::set1(0.04f)) * metallic;
    const Vec4f diffuseR = albR * (one - metallic);
    const Vec4f diffuseG = albG * (one - metallic);
    const Vec4f diffuseB = albB * (one - metallic);

    const Vec4f vx0 = Vec4f::set1(s.camera.x) - px;
    const Vec4f vy0 = Vec4f::set1(s.camera.y) - py;
    const Vec4f vz0 = Vec4f::set1(s.camera.z) - pz;
    const Vec4f vLen = (vx0 * vx0 + vy0 * vy0 + vz0 * vz0).sqrt();
    const Vec4f invV = vecSelect(vLen.cmpGt(Vec4f::set1(1e-6f)), one / vLen, zero);
    const Vec4f vx = vx0 * invV;
    const Vec4f vy = vy0 * invV;
    const Vec4f vz = vz0 * invV;
    const Vec4f nDotV = (nx * vx + ny * vy + nz * vz).maxWith(Vec4f::set1(1e-4f));

    Vec4f LoR = zero;
    Vec4f LoG = zero;
    Vec4f LoB = zero;
    auto addLight = [&](const Vec4f &lx, const Vec4f &ly, const Vec4f &lz,
                        const Vec4f &rr, const Vec4f &rg, const Vec4f &rb) noexcept {
        const Vec4f nDotL = nx * lx + ny * ly + nz * lz;
        const Vec4Mask litMask = nDotL.cmpGt(zero);
        if (!litMask.any()) {
            return;
        }
        Vec4Mask active = litMask;
        const Vec4f hx = lx + vx;
        const Vec4f hy = ly + vy;
        const Vec4f hz = lz + vz;
        const Vec4f hLen2 = hx * hx + hy * hy + hz * hz;
        active = active & hLen2.cmpGe(Vec4f::set1(1e-8f));
        const Vec4f invH = one / hLen2.sqrt();
        const Vec4f hxn = hx * invH;
        const Vec4f hyn = hy * invH;
        const Vec4f hzn = hz * invH;
        const Vec4f nDotH = (nx * hxn + ny * hyn + nz * hzn).clamped(0.0f, 1.0f);
        const Vec4f vDotH = (vx * hxn + vy * hyn + vz * hzn).clamped(0.0f, 1.0f);
        const Vec4f d = nDotH * nDotH * (alpha2 - one) + one;
        const Vec4f D = alpha2 / (Vec4f::set1(kPi) * d * d + Vec4f::set1(1e-7f));
        const Vec4f a2 = alpha2;
        const Vec4f gv = (Vec4f::set1(2.0f) * nDotV) /
                         (nDotV + (a2 + (one - a2) * nDotV * nDotV).sqrt() +
                                      Vec4f::set1(1e-7f));
        const Vec4f gl = (Vec4f::set1(2.0f) * nDotL) /
                         (nDotL + (a2 + (one - a2) * nDotL * nDotL).sqrt() +
                                      Vec4f::set1(1e-7f));
        const Vec4f G = gv * gl;
        const Vec4f k = (D * G) /
                        (Vec4f::set1(4.0f) * nDotV * nDotL + Vec4f::set1(1e-6f));
        const Vec4f cF = one - vDotH;
        const Vec4f c2 = cF * cF;
        const Vec4f fR = f0R + (one - f0R) * c2 * c2 * cF;
        const Vec4f fG = f0G + (one - f0G) * c2 * c2 * cF;
        const Vec4f fB = f0B + (one - f0B) * c2 * c2 * cF;
        const Vec4f invPi = Vec4f::set1(1.0f / kPi);
        const Vec4f cr = (diffuseR * invPi + fR * k) * rr * nDotL;
        const Vec4f cg = (diffuseG * invPi + fG * k) * rg * nDotL;
        const Vec4f cb = (diffuseB * invPi + fB * k) * rb * nDotL;
        LoR += vecSelect(active, cr, zero);
        LoG += vecSelect(active, cg, zero);
        LoB += vecSelect(active, cb, zero);
    };

    if (s.lights != nullptr && s.lights->count > 0u) {
        const renderer::LightBuffer &buffer = *s.lights;
        for (u32 i = 0; i < buffer.count; ++i) {
            const renderer::Light &light = buffer.lights[i];
            const f32 rrS = light.color.x * light.intensity;
            const f32 rgS = light.color.y * light.intensity;
            const f32 rbS = light.color.z * light.intensity;
            Vec4f rr = Vec4f::set1(rrS);
            Vec4f rg = Vec4f::set1(rgS);
            Vec4f rb = Vec4f::set1(rbS);
            if (light.type == renderer::LightType::Directional) {
                const f32 lxs = -light.direction.x;
                const f32 lys = -light.direction.y;
                const f32 lzs = -light.direction.z;
                if (s.shadow != nullptr && s.shadow->active && s.shadow->lightIndex == i) {
                    const Vec4f vis = shadowVisibilityQuad(*s.shadow, px, py, pz, gnx, gny, gnz,
                                                           lxs, lys, lzs);
                    rr = rr * vis;
                    rg = rg * vis;
                    rb = rb * vis;
                }
                const Vec4f lx = Vec4f::set1(lxs);
                const Vec4f ly = Vec4f::set1(lys);
                const Vec4f lz = Vec4f::set1(lzs);
                addLight(lx, ly, lz, rr, rg, rb);
            } else {
                const Vec4f tox = Vec4f::set1(light.position.x) - px;
                const Vec4f toy = Vec4f::set1(light.position.y) - py;
                const Vec4f toz = Vec4f::set1(light.position.z) - pz;
                const Vec4f d2 = tox * tox + toy * toy + toz * toz;
                Vec4Mask ok = d2.cmpGe(Vec4f::set1(1e-8f));
                const Vec4f dist = d2.sqrt();
                ok = ok & dist.cmpLt(Vec4f::set1(light.range));
                if (!ok.any()) {
                    continue;
                }
                const Vec4f ratio = dist / Vec4f::set1(light.range);
                const Vec4f r2 = ratio * ratio;
                const Vec4f win = one - r2 * r2;
                const Vec4f winSq = vecSelect(win.cmpGt(zero), win * win, zero);
                const Vec4f d2Safe = vecSelect(d2.cmpGt(Vec4f::set1(0.01f)), d2,
                                              Vec4f::set1(0.01f));
                const Vec4f att = winSq / d2Safe;
                const Vec4f invD = one / dist;
                Vec4f lx = vecSelect(ok, tox * invD, zero);
                Vec4f ly = vecSelect(ok, toy * invD, zero);
                Vec4f lz = vecSelect(ok, toz * invD, zero);
                Vec4f scale = vecSelect(ok, att, zero);
                if (light.type == renderer::LightType::Spot) {
                    const Vec4f cosA = -(Vec4f::set1(light.direction.x) * lx +
                                         Vec4f::set1(light.direction.y) * ly +
                                         Vec4f::set1(light.direction.z) * lz);
                    const f32 denom = light.innerCos - light.outerCos;
                    Vec4f t;
                    if (denom > 1e-5f) {
                        t = ((cosA - Vec4f::set1(light.outerCos)) / Vec4f::set1(denom))
                                .clamped(0.0f, 1.0f);
                    } else {
                        t = vecSelect(cosA.cmpGe(Vec4f::set1(light.innerCos)), one, zero);
                    }
                    const Vec4f cone = t * t * (Vec4f::set1(3.0f) - Vec4f::set1(2.0f) * t);
                    if (!(ok & cone.cmpGt(zero)).any()) {
                        continue;
                    }
                    scale = scale * cone;
                }
                addLight(lx, ly, lz, rr * scale, rg * scale, rb * scale);
            }
        }
    } else {
        const Vec3 L = normalize(Vec3(kLightX, kLightY, kLightZ));
        addLight(Vec4f::set1(L.x), Vec4f::set1(L.y), Vec4f::set1(L.z),
                 Vec4f::set1(2.2f), Vec4f::set1(2.134f), Vec4f::set1(2.046f));
    }

    const Vec3 skyAmb(0.30f, 0.33f, 0.38f);
    const Vec3 groundAmb(0.09f, 0.08f, 0.07f);
    const Vec4f up = (Vec4f::set1(0.5f) + Vec4f::set1(0.5f) * ny).clamped(0.0f, 1.0f);
    const Vec4f hemiR =
        Vec4f::set1(groundAmb.x) + (Vec4f::set1(skyAmb.x) - Vec4f::set1(groundAmb.x)) * up;
    const Vec4f hemiG =
        Vec4f::set1(groundAmb.y) + (Vec4f::set1(skyAmb.y) - Vec4f::set1(groundAmb.y)) * up;
    const Vec4f hemiB =
        Vec4f::set1(groundAmb.z) + (Vec4f::set1(skyAmb.z) - Vec4f::set1(groundAmb.z)) * up;
    const Vec4f ao = Vec4f::set1(0.55f) + Vec4f::set1(0.45f) * up;
    const Vec4f ambSpec = (one - Vec4f::set1(0.55f) * rough) * ao;
    outR = LoR + diffuseR * hemiR * ao + f0R * hemiR * ambSpec + Vec4f::set1(s.emissive.x);
    outG = LoG + diffuseG * hemiG * ao + f0G * hemiG * ambSpec + Vec4f::set1(s.emissive.y);
    outB = LoB + diffuseB * hemiB * ao + f0B * hemiB * ambSpec + Vec4f::set1(s.emissive.z);
}

// ---- Quad pixel loop -------------------------------------------------------

struct SpanInterp {
    f32 iw = 0.0f;
    f32 u = 0.0f;
    f32 v = 0.0f;
    f32 nx = 0.0f, ny = 0.0f, nz = 0.0f;
    f32 wx = 0.0f, wy = 0.0f, wz = 0.0f;
    f32 tx = 1.0f, ty = 0.0f, tz = 0.0f;
};

inline SpanInterp spanInterpStart(const Span &s) noexcept
{
    SpanInterp p;
    p.iw = s.iw;
    p.u = s.u;
    p.v = s.v;
    p.nx = s.nx;
    p.ny = s.ny;
    p.nz = s.nz;
    p.wx = s.wx;
    p.wy = s.wy;
    p.wz = s.wz;
    p.tx = s.tx;
    p.ty = s.ty;
    p.tz = s.tz;
    return p;
}

inline void spanInterpSkip(SpanInterp &p, const Span &s, i64 skipCount) noexcept
{
    const f32 skip = static_cast<f32>(skipCount);
    p.iw += s.diwX * skip;
    p.u += s.duX * skip;
    p.v += s.dvX * skip;
    p.nx += s.dnxX * skip;
    p.ny += s.dnyX * skip;
    p.nz += s.dnzX * skip;
    p.wx += s.dwxX * skip;
    p.wy += s.dwyX * skip;
    p.wz += s.dwzX * skip;
    p.tx += s.dtxX * skip;
    p.ty += s.dtyX * skip;
    p.tz += s.dtzX * skip;
}

inline void spanInterpStepX(SpanInterp &p, const Span &s) noexcept
{
    p.iw += s.diwX;
    p.u += s.duX;
    p.v += s.dvX;
    p.nx += s.dnxX;
    p.ny += s.dnyX;
    p.nz += s.dnzX;
    p.wx += s.dwxX;
    p.wy += s.dwyX;
    p.wz += s.dwzX;
    p.tx += s.dtxX;
    p.ty += s.dtyX;
    p.tz += s.dtzX;
}

inline void spanInterpStepY(SpanInterp &p, const Span &s) noexcept
{
    p.iw += s.diwY;
    p.u += s.duY;
    p.v += s.dvY;
    p.nx += s.dnxY;
    p.ny += s.dnyY;
    p.nz += s.dnzY;
    p.wx += s.dwxY;
    p.wy += s.dwyY;
    p.wz += s.dwzY;
    p.tx += s.dtxY;
    p.ty += s.dtyY;
    p.tz += s.dtzY;
}

// Unaligned pixels, odd rows and partial quads use the exact scalar pixel
// body: same depth test, coverage, texture filter, PBR shading and fog.
inline void rasterizeSegmentScalar(const Span &s, i32 y, i32 x0, i32 x1,
                                   SpanInterp &p) noexcept
{
    if (x0 > x1) {
        return;
    }
    const usize rowBase = static_cast<usize>(y) * s.width;
    f32 *rowR = s.colorR + rowBase;
    f32 *rowG = s.colorG + rowBase;
    f32 *rowB = s.colorB + rowBase;
    f32 *depthRow = s.depthF32 + rowBase;
    for (i32 x = x0; x <= x1; ++x) {
        const f32 viewDepth = fastRecip(p.iw);
        f32 biased = viewDepth;
        if (s.polyActive) {
            const f32 slope = s.diwAbsMax * viewDepth * viewDepth;
            biased += s.polyFactor * slope + s.polyUnits * s.depthUnitMeters;
        }
        const f32 depth = biased <= 0.0f ? 0.0f : biased;
        if (depth < depthRow[x]) {
            f32 alpha = 1.0f;
            bool keep = true;
            if (s.alphaMode == 1u || s.alphaMode == 2u) {
                alpha = sampleAlpha(s, viewDepth, p.u, p.v) * s.opacity;
                if (s.alphaMode == 1u && alpha < s.alphaCutoff) {
                    keep = false;
                }
            }
            if (keep) {
                f32 tr;
                f32 tg;
                f32 tb;
                sampleFiltered(s, viewDepth, p.u, p.v, tr, tg, tb);
                f32 rr;
                f32 gg;
                f32 bb;
                shadePbr(s, viewDepth, p.u, p.v, p.nx * viewDepth, p.ny * viewDepth,
                         p.nz * viewDepth, p.tx * viewDepth, p.ty * viewDepth,
                         p.tz * viewDepth, p.wx * viewDepth, p.wy * viewDepth,
                         p.wz * viewDepth, tr, tg, tb, rr, gg, bb);
                if (s.debugView <= 2u) {
                    f32 fog = s.fogT;
                    if (s.fogVaries) {
                        fog = clampf((viewDepth - 70.0f) * (1.0f / 130.0f), 0.0f, 0.85f);
                    }
                    if (fog > 0.0f) {
                        rr = lerp(rr, s.skyLinear.x, fog);
                        gg = lerp(gg, s.skyLinear.y, fog);
                        bb = lerp(bb, s.skyLinear.z, fog);
                    }
                }
                if (s.alphaMode == 2u) {
                    if (alpha > 0.0f) {
                        const f32 inv = 1.0f - alpha;
                        rowR[x] = rr * alpha + rowR[x] * inv;
                        rowG[x] = gg * alpha + rowG[x] * inv;
                        rowB[x] = bb * alpha + rowB[x] * inv;
                        depthRow[x] = depth;
                    }
                } else {
                    rowR[x] = rr;
                    rowG[x] = gg;
                    rowB[x] = bb;
                    depthRow[x] = depth;
                }
            }
        }
        spanInterpStepX(p, s);
    }
}

inline bool quadRowSpan(const Span &s, i64 ew0, i64 ew1, i64 ew2, i64 &lo,
                        i64 &hi) noexcept
{
    lo = s.pxMin;
    hi = s.pxMax;
    if (!rowSpan(ew0, s.sx0, s.pxMin, lo, hi) ||
        !rowSpan(ew1, s.sx1, s.pxMin, lo, hi) ||
        !rowSpan(ew2, s.sx2, s.pxMin, lo, hi) || lo > hi) {
        return false;
    }
    return true;
}

inline void rasterizeQuadPixels(const Span &s, i32 x, i32 y, const SpanInterp &p0,
                                const SpanInterp &p1) noexcept
{
    const Vec4f iw4 = Vec4f::set(p0.iw, p0.iw + s.diwX, p1.iw, p1.iw + s.diwX);
    const Vec4f u4 = Vec4f::set(p0.u, p0.u + s.duX, p1.u, p1.u + s.duX);
    const Vec4f v4 = Vec4f::set(p0.v, p0.v + s.dvX, p1.v, p1.v + s.dvX);
    const Vec4f nx4 = Vec4f::set(p0.nx, p0.nx + s.dnxX, p1.nx, p1.nx + s.dnxX);
    const Vec4f ny4 = Vec4f::set(p0.ny, p0.ny + s.dnyX, p1.ny, p1.ny + s.dnyX);
    const Vec4f nz4 = Vec4f::set(p0.nz, p0.nz + s.dnzX, p1.nz, p1.nz + s.dnzX);
    const Vec4f wx4 = Vec4f::set(p0.wx, p0.wx + s.dwxX, p1.wx, p1.wx + s.dwxX);
    const Vec4f wy4 = Vec4f::set(p0.wy, p0.wy + s.dwyX, p1.wy, p1.wy + s.dwyX);
    const Vec4f wz4 = Vec4f::set(p0.wz, p0.wz + s.dwzX, p1.wz, p1.wz + s.dwzX);
    const Vec4f tx4 = Vec4f::set(p0.tx, p0.tx + s.dtxX, p1.tx, p1.tx + s.dtxX);
    const Vec4f ty4 = Vec4f::set(p0.ty, p0.ty + s.dtyX, p1.ty, p1.ty + s.dtyX);
    const Vec4f tz4 = Vec4f::set(p0.tz, p0.tz + s.dtzX, p1.tz, p1.tz + s.dtzX);

    const usize row0 = static_cast<usize>(y) * s.width;
    const usize row1 = row0 + s.width;
    const Vec4f viewDepth4 = iw4.rcpNewton();
    Vec4f biased = viewDepth4;
    if (s.polyActive) {
        const Vec4f slope = Vec4f::set1(s.diwAbsMax) * viewDepth4 * viewDepth4;
        biased = biased + (Vec4f::set1(s.polyFactor) * slope +
                           Vec4f::set1(s.polyUnits * s.depthUnitMeters));
    }
    const Vec4f DepthVec = vecSelect(biased.cmpGt(Vec4f::zero()), biased, Vec4f::zero());
    const Vec4f oldDepth =
        Vec4f::loadPair(s.depthF32 + row0, s.depthF32 + row1, static_cast<u32>(x));
    const Vec4Mask pass = DepthVec.cmpLt(oldDepth);
    if (!pass.any()) {
        return;
    }

    Vec4f tr;
    Vec4f tg;
    Vec4f tb;
    sampleMipChainQuad(s, s.mips, viewDepth4, u4, v4, tr, tg, tb);
    Vec4f rr;
    Vec4f gg;
    Vec4f bb;
    shadePbrQuad(s, viewDepth4, u4, v4, nx4 * viewDepth4, ny4 * viewDepth4,
                 nz4 * viewDepth4, tx4 * viewDepth4, ty4 * viewDepth4,
                 tz4 * viewDepth4, wx4 * viewDepth4, wy4 * viewDepth4,
                 wz4 * viewDepth4, tr, tg, tb, rr, gg, bb);
    if (s.debugView <= 2u) {
        if (s.fogVaries) {
            const Vec4f fog =
                ((viewDepth4 - 70.0f) * (1.0f / 130.0f)).clamped(0.0f, 0.85f);
            rr = rr + (Vec4f::set1(s.skyLinear.x) - rr) * fog;
            gg = gg + (Vec4f::set1(s.skyLinear.y) - gg) * fog;
            bb = bb + (Vec4f::set1(s.skyLinear.z) - bb) * fog;
        } else if (s.fogT > 0.0f) {
            const Vec4f fog = Vec4f::set1(s.fogT);
            rr = rr + (Vec4f::set1(s.skyLinear.x) - rr) * fog;
            gg = gg + (Vec4f::set1(s.skyLinear.y) - gg) * fog;
            bb = bb + (Vec4f::set1(s.skyLinear.z) - bb) * fog;
        }
    }

    alignas(16) f32 rA[4];
    alignas(16) f32 gA[4];
    alignas(16) f32 bA[4];
    alignas(16) f32 dA[4];
    const u32 bits = pass.bits();
    f32 *rRows[2] = {s.colorR + row0, s.colorR + row1};
    f32 *gRows[2] = {s.colorG + row0, s.colorG + row1};
    f32 *bRows[2] = {s.colorB + row0, s.colorB + row1};
    f32 *dRows[2] = {s.depthF32 + row0, s.depthF32 + row1};
#if defined(__SSE2__)
    if (bits == 0xFu) {
        // All four lanes pass: write each row's pair with an 8-byte store.
        const u32 cx = static_cast<u32>(x);
        _mm_storel_pi(reinterpret_cast<__m64 *>(rRows[0] + cx), rr.m);
        _mm_storel_pi(reinterpret_cast<__m64 *>(rRows[1] + cx),
                      _mm_movehl_ps(rr.m, rr.m));
        _mm_storel_pi(reinterpret_cast<__m64 *>(gRows[0] + cx), gg.m);
        _mm_storel_pi(reinterpret_cast<__m64 *>(gRows[1] + cx),
                      _mm_movehl_ps(gg.m, gg.m));
        _mm_storel_pi(reinterpret_cast<__m64 *>(bRows[0] + cx), bb.m);
        _mm_storel_pi(reinterpret_cast<__m64 *>(bRows[1] + cx),
                      _mm_movehl_ps(bb.m, bb.m));
        _mm_storel_pi(reinterpret_cast<__m64 *>(dRows[0] + cx), DepthVec.m);
        _mm_storel_pi(reinterpret_cast<__m64 *>(dRows[1] + cx),
                      _mm_movehl_ps(DepthVec.m, DepthVec.m));
        return;
    }
#endif
    rr.store(rA);
    gg.store(gA);
    bb.store(bA);
    DepthVec.store(dA);
    for (u32 k = 0; k < 4u; ++k) {
        if ((bits & (1u << k)) == 0u) {
            continue;
        }
        const u32 ri = k >> 1;
        const u32 ci = static_cast<u32>(x) + (k & 1u);
        rRows[ri][ci] = rA[k];
        gRows[ri][ci] = gA[k];
        bRows[ri][ci] = bA[k];
        dRows[ri][ci] = dA[k];
    }
}

// 2x2 quad driver. Rows are walked two at a time; the intersection of their
// spans that lands on an even column runs in quads, everything else (left and
// right remainders, a row with no partner, an empty shared span) runs in the
// scalar segment helper. Interpolants advance by the same adds as the scalar
// loop (two dx steps per quad, two dy steps per row pair), so the lanes stay
// within 1 ULP of the scalar result.
inline u32 rasterizeSpanQuads(const Span &s) noexcept
{
    u64 pixels = 0;
    SpanInterp rowStart = spanInterpStart(s);
    i64 w0 = s.w0;
    i64 w1 = s.w1;
    i64 w2 = s.w2;
    for (i32 y = s.pyMin; y <= s.pyMax;) {
        i64 lo0 = 0;
        i64 hi0 = 0;
        const bool ok0 = quadRowSpan(s, w0, w1, w2, lo0, hi0);
        if (ok0) {
            pixels += static_cast<u64>(hi0 - lo0 + 1);
        }
        if (y + 1 > s.pyMax) {
            if (ok0) {
                SpanInterp p0 = rowStart;
                if (lo0 > s.pxMin) {
                    spanInterpSkip(p0, s, lo0 - s.pxMin);
                }
                rasterizeSegmentScalar(s, y, static_cast<i32>(lo0), static_cast<i32>(hi0), p0);
            }
            break;
        }
        const i64 e10 = w0 + s.sy0;
        const i64 e11 = w1 + s.sy1;
        const i64 e12 = w2 + s.sy2;
        i64 lo1 = 0;
        i64 hi1 = 0;
        const bool ok1 = quadRowSpan(s, e10, e11, e12, lo1, hi1);
        if (ok1) {
            pixels += static_cast<u64>(hi1 - lo1 + 1);
        }
        SpanInterp nextStart = rowStart;
        spanInterpStepY(nextStart, s);
        if (ok0 || ok1) {
            SpanInterp p0 = rowStart;
            SpanInterp p1 = nextStart;
            if (ok0 && lo0 > s.pxMin) {
                spanInterpSkip(p0, s, lo0 - s.pxMin);
            }
            if (ok1 && lo1 > s.pxMin) {
                spanInterpSkip(p1, s, lo1 - s.pxMin);
            }
            if (ok0 && ok1) {
                const i64 maxLo = lo0 > lo1 ? lo0 : lo1;
                const i64 minHi = hi0 < hi1 ? hi0 : hi1;
                // Any aligned x works for a 2x2 quad: start at the first column
                // shared by both rows so odd-width triangles keep their pixels in
                // quads instead of falling to the scalar remainder path.
                const i64 qLo = maxLo;
                if (qLo + 1 <= minHi) {
                    const i64 lastQuad = qLo + ((minHi - qLo + 1) / 2) * 2 - 2;
                    if (lo0 < qLo) {
                        rasterizeSegmentScalar(s, y, static_cast<i32>(lo0), static_cast<i32>(qLo - 1), p0);
                    }
                    if (lo1 < qLo) {
                        rasterizeSegmentScalar(s, y + 1, static_cast<i32>(lo1), static_cast<i32>(qLo - 1), p1);
                    }
                    for (i64 x = qLo; x <= lastQuad; x += 2) {
                        rasterizeQuadPixels(s, static_cast<i32>(x), y, p0, p1);
                        spanInterpStepX(p0, s);
                        spanInterpStepX(p0, s);
                        spanInterpStepX(p1, s);
                        spanInterpStepX(p1, s);
                    }
                    const i64 qEnd = lastQuad + 2;
                    if (qEnd <= hi0) {
                        rasterizeSegmentScalar(s, y, static_cast<i32>(qEnd), static_cast<i32>(hi0), p0);
                    }
                    if (qEnd <= hi1) {
                        rasterizeSegmentScalar(s, y + 1, static_cast<i32>(qEnd), static_cast<i32>(hi1), p1);
                    }
                } else {
                    rasterizeSegmentScalar(s, y, static_cast<i32>(lo0), static_cast<i32>(hi0), p0);
                    rasterizeSegmentScalar(s, y + 1, static_cast<i32>(lo1), static_cast<i32>(hi1), p1);
                }
            } else if (ok0) {
                rasterizeSegmentScalar(s, y, static_cast<i32>(lo0), static_cast<i32>(hi0), p0);
            } else {
                rasterizeSegmentScalar(s, y + 1, static_cast<i32>(lo1), static_cast<i32>(hi1), p1);
            }
        }
        rowStart = nextStart;
        spanInterpStepY(rowStart, s);
        w0 = e10 + s.sy0;
        w1 = e11 + s.sy1;
        w2 = e12 + s.sy2;
        y += 2;
    }
    return static_cast<u32>(pixels);
}

template <bool kDepth16, bool kMsaa>
inline u32 rasterizeSpan(const Span &s) noexcept
{
    if constexpr (!kDepth16 && !kMsaa) {
        if (s.simd && s.debugView == 0u && s.depthF32 != nullptr && s.colorR != nullptr) {
            return rasterizeSpanQuads(s);
        }
    }
    u64 pixels = 0;

    f32 iw = s.iw;
    f32 u = s.u;
    f32 v = s.v;
    f32 nx = s.nx;
    f32 ny = s.ny;
    f32 nz = s.nz;
    f32 wx = s.wx;
    f32 wy = s.wy;
    f32 wz = s.wz;
    f32 tx = s.tx;
    f32 ty = s.ty;
    f32 tz = s.tz;
    i64 w0 = s.w0;
    i64 w1 = s.w1;
    i64 w2 = s.w2;

    for (i32 y = s.pyMin; y <= s.pyMax; ++y) {
        f32 riw = iw;
        f32 ru = u;
        f32 rv = v;
        f32 rnx = nx;
        f32 rny = ny;
        f32 rnz = nz;
        f32 rwx = wx;
        f32 rwy = wy;
        f32 rwz = wz;
        f32 rtx = tx;
        f32 rty = ty;
        f32 rtz = tz;
        i64 rw0 = w0;
        i64 rw1 = w1;
        i64 rw2 = w2;
        using DepthT = std::conditional_t<kDepth16, u16, f32>;
        const usize rowPixels = static_cast<usize>(y) * s.width;
        DepthT *depthRow = [&]() noexcept {
            if constexpr (kMsaa) {
                if constexpr (kDepth16) {
                    return s.msaaDepthU16 + rowPixels * s.samples;
                } else {
                    return s.msaaDepthF32 + rowPixels * s.samples;
                }
            } else {
                if constexpr (kDepth16) {
                    return s.depthU16 + rowPixels;
                } else {
                    return s.depthF32 + rowPixels;
                }
            }
        }();
        u32 *msaaColorRow =
            kMsaa ? s.msaaColor + rowPixels * s.samples : nullptr;
        u16 *overdrawRow =
            s.overdraw != nullptr ? s.overdraw + rowPixels : nullptr;
        const usize rowBase = rowPixels;
        f32 *rowR = s.colorR + rowBase;
        f32 *rowG = s.colorG + rowBase;
        f32 *rowB = s.colorB + rowBase;

        // ---- Exact span of the row. The three edge equations say where the
        // triangle starts and stops, so the loop runs over the pixels it covers
        // instead of the bounding box: a sphere made of 480 small triangles
        // visits its own area, not ten times that.
        i64 lo = s.pxMin;
        i64 hi = s.pxMax;
        i64 ew0 = rw0;
        i64 ew1 = rw1;
        i64 ew2 = rw2;
        if constexpr (kMsaa) {
            // MSAA keeps the bounding box: a sample can sit outside the pixel
            // centre, so the exact-centre row span would cut covered pixels.
            lo = s.pxMin;
            hi = s.pxMax;
        } else {
            if (!rowSpan(rw0, s.sx0, s.pxMin, lo, hi) ||
                !rowSpan(rw1, s.sx1, s.pxMin, lo, hi) ||
                !rowSpan(rw2, s.sx2, s.pxMin, lo, hi) || lo > hi) {
                lo = 1;
                hi = 0;
            } else {
                pixels += static_cast<u64>(hi - lo + 1);
            }
        }
        if constexpr (!kMsaa) {
            if (lo > s.pxMin && lo <= hi) {
                const f32 skip = static_cast<f32>(lo - s.pxMin);
                riw += s.diwX * skip;
                ru += s.duX * skip;
                rv += s.dvX * skip;
                rnx += s.dnxX * skip;
                rny += s.dnyX * skip;
                rnz += s.dnzX * skip;
                rwx += s.dwxX * skip;
                rwy += s.dwyX * skip;
                rwz += s.dwzX * skip;
                rtx += s.dtxX * skip;
                rty += s.dtyX * skip;
                rtz += s.dtzX * skip;
                if (s.debugWire) {
                    const i64 iskip = lo - s.pxMin;
                    ew0 += s.sx0 * iskip;
                    ew1 += s.sx1 * iskip;
                    ew2 += s.sx2 * iskip;
                }
            }
        }

        for (i32 x = static_cast<i32>(lo); x <= static_cast<i32>(hi); ++x) {
            {
                // Depth is the view depth in metres (f32), or a linear 0..65534
                // ramp between the camera near and far planes for u16. Both
                // modes apply the same material polygon offset in metres:
                // slope = d(viewDepth)/dpixel = viewDepth^2 * |diw|.
                const f32 viewDepth = fastRecip(riw);
                f32 biased = viewDepth;
                if (s.polyActive) {
                    const f32 slope = s.diwAbsMax * viewDepth * viewDepth;
                    biased += s.polyFactor * slope + s.polyUnits * s.depthUnitMeters;
                }
                DepthT depth;
                if constexpr (kDepth16) {
                    const f32 scaled = (biased - s.nearPlane) * s.depth16Scale;
                    depth = scaled <= 0.0f
                                ? static_cast<u16>(0)
                                : (scaled >= kDepth16Max
                                       ? static_cast<u16>(65534u)
                                       : static_cast<u16>(scaled));
                } else {
                    depth = biased <= 0.0f ? 0.0f : biased;
                }
                u32 passMask = 1u;
                DepthT sampleDepth[4];
                if constexpr (kMsaa) {
                    // Per-sample coverage from the three edge equations at the
                    // rotated-grid positions, then one depth test per sample.
                    passMask = 0u;
                    const f32 dviewDx = -s.diwX * viewDepth * viewDepth;
                    const f32 dviewDy = -s.diwY * viewDepth * viewDepth;
                    const i32 *offX = s.samples == 2u ? kMsaa2X8 : kMsaa4X8;
                    const i32 *offY = s.samples == 2u ? kMsaa2Y8 : kMsaa4Y8;
                    for (u32 si = 0; si < s.samples; ++si) {
                        const i32 dx8 = offX[si];
                        const i32 dy8 = offY[si];
                        const i64 c0 = ew0 * 8 + static_cast<i64>(dx8) * s.sx0 +
                                       static_cast<i64>(dy8) * s.sy0;
                        const i64 c1 = ew1 * 8 + static_cast<i64>(dx8) * s.sx1 +
                                       static_cast<i64>(dy8) * s.sy1;
                        const i64 c2 = ew2 * 8 + static_cast<i64>(dx8) * s.sx2 +
                                       static_cast<i64>(dy8) * s.sy2;
                        if (c0 < 0 || c1 < 0 || c2 < 0) {
                            continue;
                        }
                        const f32 bs = biased + (static_cast<f32>(dx8) * 0.125f) * dviewDx +
                                       (static_cast<f32>(dy8) * 0.125f) * dviewDy;
                        DepthT sd;
                        if constexpr (kDepth16) {
                            const f32 scaled = (bs - s.nearPlane) * s.depth16Scale;
                            sd = scaled <= 0.0f
                                     ? static_cast<u16>(0)
                                     : (scaled >= kDepth16Max
                                            ? static_cast<u16>(65534u)
                                            : static_cast<u16>(scaled));
                        } else {
                            sd = bs <= 0.0f ? 0.0f : bs;
                        }
                        if (sd < depthRow[static_cast<usize>(x) * s.samples + si]) {
                            passMask |= 1u << si;
                            sampleDepth[si] = sd;
                        }
                    }
                }
                bool shade;
                if (s.debugOverdraw && overdrawRow != nullptr) {
                    if constexpr (kMsaa) {
                        if (passMask != 0u && overdrawRow[x] < 65535u) {
                            ++overdrawRow[x];
                        }
                    } else if (overdrawRow[x] < 65535u) {
                        ++overdrawRow[x];
                    }
                    shade = false;
                } else if constexpr (kMsaa) {
                    shade = passMask != 0u;
                } else {
                    shade = depth < depthRow[x];
                }
                f32 alpha = 1.0f;
                if (shade && (s.alphaMode == 1u || s.alphaMode == 2u)) {
                    alpha = sampleAlpha(s, viewDepth, ru, rv) * s.opacity;
                    if (s.alphaMode == 1u && alpha < s.alphaCutoff) {
                        shade = false;
                    }
                }
                if (shade) {
                    f32 tr;
                    f32 tg;
                    f32 tb;
                    sampleFiltered(s, viewDepth, ru, rv, tr, tg, tb);
                    f32 rr = 0.0f;
                    f32 gg = 0.0f;
                    f32 bb = 0.0f;
                    if (s.debugWire) {
                        const f32 d0 = static_cast<f32>(ew0) * s.invEdge0;
                        const f32 d1 = static_cast<f32>(ew1) * s.invEdge1;
                        const f32 d2 = static_cast<f32>(ew2) * s.invEdge2;
                        f32 dist = d0 < d1 ? d0 : d1;
                        dist = dist < d2 ? dist : d2;
                        if (dist < 0.0f) {
                            dist = 0.0f;
                        }
                        const f32 edge = clampf((1.3f - dist) / 0.8f, 0.0f, 1.0f);
                        const f32 lum = 0.2126f * s.base.x * tr + 0.7152f * s.base.y * tg +
                                        0.0722f * s.base.z * tb;
                        const f32 face = 0.035f + 0.16f * clampf(lum, 0.0f, 1.0f);
                        rr = face + (0.78f - face) * edge;
                        gg = face + (0.88f - face) * edge;
                        bb = face + (1.0f - face) * edge;
                    } else {
                        // Per-pixel PBR: the interpolated normal, tangent and world
                        // position arrive divided by w; one multiply by the view
                        // depth gives them back.
                        shadePbr(s, viewDepth, ru, rv, rnx * viewDepth, rny * viewDepth,
                                 rnz * viewDepth, rtx * viewDepth, rty * viewDepth,
                                 rtz * viewDepth, rwx * viewDepth, rwy * viewDepth,
                                 rwz * viewDepth, tr, tg, tb, rr, gg, bb);
                        if (s.debugView <= 2u) {
                            f32 fog = s.fogT;
                            if (s.fogVaries) {
                                fog = clampf((viewDepth - 70.0f) * (1.0f / 130.0f), 0.0f,
                                             0.85f);
                            }
                            if (fog > 0.0f) {
                                rr = lerp(rr, s.skyLinear.x, fog);
                                gg = lerp(gg, s.skyLinear.y, fog);
                                bb = lerp(bb, s.skyLinear.z, fog);
                            }
                        }
                    }

                    if constexpr (kMsaa) {
                        const f32 dither =
                            bayerOffset(static_cast<u32>(x), static_cast<u32>(y));
                        u32 pixel;
                        if (s.debugEncode) {
                            const u32 R = encodeSrgb(rr * s.exposure, dither);
                            const u32 G = encodeSrgb(gg * s.exposure, dither);
                            const u32 B = encodeSrgb(bb * s.exposure, dither);
                            pixel = (R << 16) | (G << 8) | B;
                        } else {
                            pixel = resolvePixel(s.toneLut, rr, gg, bb, s.exposure, dither);
                        }
                        const usize base = static_cast<usize>(x) * s.samples;
                        for (u32 si = 0; si < s.samples; ++si) {
                            if ((passMask & (1u << si)) != 0u) {
                                msaaColorRow[base + si] = pixel;
                                depthRow[base + si] = sampleDepth[si];
                            }
                        }
                        ++pixels;
                    } else if (s.alphaMode == 2u) {
                        // Sorted back-to-front blend. The depth write marks the
                        // pixel as touched for the resolve pass; a fully
                        // transparent fragment writes nothing.
                        if (alpha > 0.0f) {
                            const f32 inv = 1.0f - alpha;
                            rowR[x] = rr * alpha + rowR[x] * inv;
                            rowG[x] = gg * alpha + rowG[x] * inv;
                            rowB[x] = bb * alpha + rowB[x] * inv;
                            depthRow[x] = depth;
                        }
                    } else {
                        rowR[x] = rr;
                        rowG[x] = gg;
                        rowB[x] = bb;
                        depthRow[x] = depth;
                    }
                }
            }
            if constexpr (kMsaa) {
                ew0 += s.sx0;
                ew1 += s.sx1;
                ew2 += s.sx2;
            } else if (s.debugWire) {
                ew0 += s.sx0;
                ew1 += s.sx1;
                ew2 += s.sx2;
            }
            riw += s.diwX;
            ru += s.duX;
            rv += s.dvX;
            rnx += s.dnxX;
            rny += s.dnyX;
            rnz += s.dnzX;
            rwx += s.dwxX;
            rwy += s.dwyX;
            rwz += s.dwzX;
            rtx += s.dtxX;
            rty += s.dtyX;
            rtz += s.dtzX;
        }

        w0 += s.sy0;
        w1 += s.sy1;
        w2 += s.sy2;
        iw += s.diwY;
        u += s.duY;
        v += s.dvY;
        nx += s.dnxY;
        ny += s.dnyY;
        nz += s.dnzY;
        wx += s.dwxY;
        wy += s.dwyY;
        wz += s.dwzY;
        tx += s.dtxY;
        ty += s.dtyY;
        tz += s.dtzY;
    }

    return static_cast<u32>(pixels);
}

// ---- Shadow map depth rasterizer ------------------------------------------
// Depth-only triangle: clip against the light's near/far planes, project to the
// cascade map and scan with the same fixed-point edges as the main rasterizer.
// No attributes, no shading, no texture: only the depth plane is advanced.
struct ShadowVert {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f; // NDC depth in [-1, 1]
};

inline void shadowRasterTriangle(const ShadowVert &a, const ShadowVert &b,
                                 const ShadowVert &c, f32 *depth, i32 res) noexcept
{
    auto toFixed = [](f32 v) noexcept -> i32 {
        // Exact floor for the small fixed-point range, without a libm call.
        const f32 s = v * static_cast<f32>(kSubPixelScale);
        const i32 i = static_cast<i32>(s);
        return i - (static_cast<f32>(i) > s ? 1 : 0);
    };
    i32 x0 = toFixed((a.x * 0.5f + 0.5f) * static_cast<f32>(res));
    i32 y0 = toFixed((0.5f - a.y * 0.5f) * static_cast<f32>(res));
    i32 x1 = toFixed((b.x * 0.5f + 0.5f) * static_cast<f32>(res));
    i32 y1 = toFixed((0.5f - b.y * 0.5f) * static_cast<f32>(res));
    i32 x2 = toFixed((c.x * 0.5f + 0.5f) * static_cast<f32>(res));
    i32 y2 = toFixed((0.5f - c.y * 0.5f) * static_cast<f32>(res));

    i64 area = edgeFunction(x0, y0, x1, y1, x2, y2);
    if (area == 0) {
        return;
    }
    f32 d0 = clampf(a.z * 0.5f + 0.5f, 0.0f, 1.0f);
    f32 d1 = clampf(b.z * 0.5f + 0.5f, 0.0f, 1.0f);
    f32 d2 = clampf(c.z * 0.5f + 0.5f, 0.0f, 1.0f);
    if (area < 0) {
        const i32 tx = x1;
        const i32 ty = y1;
        x1 = x2;
        y1 = y2;
        x2 = tx;
        y2 = ty;
        const f32 td = d1;
        d1 = d2;
        d2 = td;
        area = -area;
    }

    const i32 minX = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    const i32 maxX = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    const i32 minY = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    const i32 maxY = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    i32 pxMin = (minX >> kSubPixelBits) < 0 ? 0 : (minX >> kSubPixelBits);
    i32 pxMax = (maxX >> kSubPixelBits) >= res ? res - 1 : (maxX >> kSubPixelBits);
    i32 pyMin = (minY >> kSubPixelBits) < 0 ? 0 : (minY >> kSubPixelBits);
    i32 pyMax = (maxY >> kSubPixelBits) >= res ? res - 1 : (maxY >> kSubPixelBits);
    if (pxMin > pxMax || pyMin > pyMax) {
        return;
    }

    const i64 sx0 = -static_cast<i64>(y2 - y1) * kSubPixelScale;
    const i64 sx1 = -static_cast<i64>(y0 - y2) * kSubPixelScale;
    const i64 sx2 = -static_cast<i64>(y1 - y0) * kSubPixelScale;
    const i64 sy0 = static_cast<i64>(x2 - x1) * kSubPixelScale;
    const i64 sy1 = static_cast<i64>(x0 - x2) * kSubPixelScale;
    const i64 sy2 = static_cast<i64>(x1 - x0) * kSubPixelScale;
    const i32 sampleX = pxMin * kSubPixelScale + kSubPixelScale / 2;
    const i32 sampleY = pyMin * kSubPixelScale + kSubPixelScale / 2;
    i64 w0 = edgeFunction(x1, y1, x2, y2, sampleX, sampleY);
    i64 w1 = edgeFunction(x2, y2, x0, y0, sampleX, sampleY);
    i64 w2 = edgeFunction(x0, y0, x1, y1, sampleX, sampleY);
    const f32 invArea = 1.0f / static_cast<f32>(area);
    const f32 dzdx = (static_cast<f32>(sx0) * d0 + static_cast<f32>(sx1) * d1 +
                      static_cast<f32>(sx2) * d2) *
                     invArea;
    for (i32 y = pyMin; y <= pyMax; ++y) {
        i64 lo = pxMin;
        i64 hi = pxMax;
        if (rowSpan(w0, sx0, pxMin, lo, hi) && rowSpan(w1, sx1, pxMin, lo, hi) &&
            rowSpan(w2, sx2, pxMin, lo, hi) && lo <= hi) {
            if (lo > pxMin) {
                const i64 skip = lo - pxMin;
                w0 += sx0 * skip;
                w1 += sx1 * skip;
                w2 += sx2 * skip;
            }
            f32 z = (static_cast<f32>(w0) * d0 + static_cast<f32>(w1) * d1 +
                     static_cast<f32>(w2) * d2) *
                    invArea;
            f32 *row = depth + static_cast<usize>(y) * static_cast<usize>(res);
            i64 x = lo;
#if defined(__SSE2__)
            // Four depth samples per step. Interpolating z one add at a time
            // keeps the exact scalar bit pattern; only the load, compare and
            // store run four wide (minps keeps the old value on NaN, like the
            // scalar `if (z < row[x])`).
            for (; x + 3 <= hi; x += 4) {
                const f32 z0 = z;
                const f32 z1 = z0 + dzdx;
                const f32 z2 = z1 + dzdx;
                const f32 z3 = z2 + dzdx;
                z = z3 + dzdx;
                const __m128 zv = _mm_set_ps(z3, z2, z1, z0);
                const __m128 old = _mm_loadu_ps(row + x);
                _mm_storeu_ps(row + x, _mm_min_ps(zv, old));
            }
#endif
            for (; x <= hi; ++x) {
                if (z < row[x]) {
                    row[x] = z;
                }
                z += dzdx;
            }
            // Restore the row-start edge values for the next row's stepping.
            if (lo > pxMin) {
                const i64 skip = lo - pxMin;
                w0 -= sx0 * skip;
                w1 -= sx1 * skip;
                w2 -= sx2 * skip;
            }
        }
        w0 += sy0;
        w1 += sy1;
        w2 += sy2;
    }
}

// Clips a triangle to the light depth range and fans the result into the depth
// rasterizer. Orthographic light projection keeps w = 1, so only z is clipped.
inline void shadowClipAndRaster(const Vec4 in[3], f32 *depth, i32 res) noexcept
{
    // Fully inside the light depth range (common case): rasterise the original
    // triangle directly, skipping both clipping passes.
    if (in[0].z >= -1.0f && in[0].z <= 1.0f && in[1].z >= -1.0f &&
        in[1].z <= 1.0f && in[2].z >= -1.0f && in[2].z <= 1.0f) {
        shadowRasterTriangle(ShadowVert{in[0].x, in[0].y, in[0].z},
                             ShadowVert{in[1].x, in[1].y, in[1].z},
                             ShadowVert{in[2].x, in[2].y, in[2].z}, depth, res);
        return;
    }
    ShadowVert poly[16];
    ShadowVert tmp[16];
    for (u32 i = 0; i < 3u; ++i) {
        poly[i] = ShadowVert{in[i].x, in[i].y, in[i].z};
    }
    u32 count = 3u;
    for (u32 pass = 0; pass < 2u && count >= 3u; ++pass) {
        const f32 limit = pass == 0u ? -1.0f : 1.0f;
        const bool keepGreater = pass == 0u;
        u32 out = 0u;
        for (u32 i = 0; i < count; ++i) {
            const ShadowVert &a = poly[i];
            const ShadowVert &b = poly[i + 1u == count ? 0u : i + 1u];
            const f32 da = keepGreater ? a.z - limit : limit - a.z;
            const f32 db = keepGreater ? b.z - limit : limit - b.z;
            if (da >= 0.0f) {
                tmp[out++] = a;
            }
            if ((da >= 0.0f) != (db >= 0.0f)) {
                const f32 t = da / (da - db);
                tmp[out++] = ShadowVert{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                                        a.z + (b.z - a.z) * t};
            }
        }
        count = out;
        for (u32 i = 0; i < count; ++i) {
            poly[i] = tmp[i];
        }
    }
    if (count < 3u) {
        return;
    }
    for (u32 fan = 1u; fan + 1u < count; ++fan) {
        shadowRasterTriangle(poly[0], poly[fan], poly[fan + 1u], depth, res);
    }
}

} // namespace

bool CpuRaster::init(memory::ArenaAllocator &arena, u32 width, u32 height,
                     AntiAliasing aa, const renderer::ShadowConfig &shadows,
                     const PostConfig &post) noexcept
{
    if (width == 0 || height == 0) {
        return false;
    }
    aa_ = aa;
    samples_ = aa == AntiAliasing::Msaa4 ? 4u : (aa == AntiAliasing::Msaa2 ? 2u : 1u);
    // Low-memory option: APEX_DEPTH16=1 stores u16 linear depth instead of f32
    // metres. Only the selected buffers are allocated in the arena.
    depth16_ = false;
    if (const char *setting = std::getenv("APEX_DEPTH16")) {
        depth16_ = std::atoi(setting) != 0;
    }
    occlusionEnabled_ = true;
    if (const char *setting = std::getenv("APEX_OCCLUSION")) {
        occlusionEnabled_ = std::atoi(setting) != 0;
    }
    // Shadow maps: allocate four planes at the requested resolution so the
    // cascade count can change at run time without reallocating. Quality Off
    // skips the allocation entirely.
    shadowResolution_ = shadows.resolution < 256u ? 256u
                        : (shadows.resolution > 2048u ? 2048u : shadows.resolution);
    shadowQuality_ = shadows.quality;
    shadowCascadeCount_ = renderer::shadowCascadeCount(shadowQuality_);
    shadowPcfTaps_ = shadowCascadeCount_ > 0u ? renderer::shadowPcfTaps(shadowQuality_) : 0u;
    shadowStaticBake_ = shadows.staticBake;
    shadowMapsValid_ = false;
    shadowHash_ = 0u;
    shadowMapCount_ = 0u;
    shadowAllocatedResolution_ = 0u;
    shadowMaps_ = nullptr;
    if (shadowCascadeCount_ > 0u) {
        const usize shadowTexels = static_cast<usize>(renderer::kMaxShadowCascades) *
                                   shadowResolution_ * shadowResolution_;
        shadowMaps_ = arena.allocateArray<f32>(shadowTexels);
        if (shadowMaps_ == nullptr) {
            return false;
        }
        shadowMapCount_ = renderer::kMaxShadowCascades;
        shadowAllocatedResolution_ = shadowResolution_;
    }
    bloomQuality_ = post.bloomQuality > 3u ? 3u : post.bloomQuality;
    ssaoQuality_ = post.ssaoQuality > 3u ? 3u : post.ssaoQuality;
    bloomThreshold_ = post.bloomThreshold >= 0.0f ? post.bloomThreshold : 0.5f;
    bloomIntensity_ = post.bloomIntensity >= 0.0f ? post.bloomIntensity : 0.75f;
    ssaoRadius_ = post.ssaoRadius > 0.01f ? post.ssaoRadius : 0.6f;
    ssaoStrength_ = clampf(post.ssaoStrength, 0.0f, 1.0f);
    const usize pixels = static_cast<usize>(width) * height;
    if (samples_ > 1u) {
        // MSAA stores tone-mapped colours and depths per sample; the planar HDR
        // buffer and the FXAA row scratch are not needed.
        msaaColor_ = arena.allocateArray<u32>(pixels * samples_);
        if (depth16_) {
            msaaDepthU16_ = arena.allocateArray<u16>(pixels * samples_);
        } else {
            msaaDepthF32_ = arena.allocateArray<f32>(pixels * samples_);
        }
    } else {
        if (depth16_) {
            depthU16_ = arena.allocateArray<u16>(pixels);
        } else {
            depthF32_ = arena.allocateArray<f32>(pixels);
        }
        // Linear HDR colour buffer, planar: one f32 plane per channel (R, G, B).
        color_ = arena.allocateArray<f32>(pixels * 3u);
    }
    i32 *bounds = arena.allocateArray<i32>(static_cast<usize>(height) * 2u);
    // Tile grid: 64x64 tiles, per-tile bin metadata and per-tile row bounds.
    tileCols_ = (width + kTileSize - 1u) / kTileSize;
    tileRows_ = (height + kTileSize - 1u) / kTileSize;
    tileCount_ = tileCols_ * tileRows_;
    binOffsets_ = arena.allocateArray<u32>(static_cast<usize>(tileCount_) + 1u);
    binCursor_ = arena.allocateArray<u32>(tileCount_);
    tileRowMinX_ = arena.allocateArray<i32>(static_cast<usize>(tileCount_) * kTileSize);
    tileRowMaxX_ = arena.allocateArray<i32>(static_cast<usize>(tileCount_) * kTileSize);
    tileOrder_ = arena.allocateArray<u32>(tileCount_);
    u32 *slotOffsets = arena.allocateArray<u32>(
        static_cast<usize>(kMaxWorkers + 1u) * (static_cast<usize>(tileCount_) + 1u));
    u32 *slotCursors = arena.allocateArray<u32>(
        static_cast<usize>(kMaxWorkers + 1u) * static_cast<usize>(tileCount_));
    if (slotOffsets != nullptr && slotCursors != nullptr) {
        for (u32 s = 0; s <= kMaxWorkers; ++s) {
            slotBinOffsets_[s] = slotOffsets + static_cast<usize>(s) * (tileCount_ + 1u);
            slotBinCursor_[s] = slotCursors + static_cast<usize>(s) * tileCount_;
        }
    }
    // Post-process buffers, always allocated so quality can be changed at run
    // time without reallocating. Bloom uses 1/4 and 1/8 interleaved RGB f32
    // pyramids with a second buffer for the separable blur; SSAO uses two
    // half-resolution f32 planes; overdraw is a u16 per-pixel counter.
    qWidth_ = (width + 3u) / 4u;
    qHeight_ = (height + 3u) / 4u;
    eWidth_ = (width + 7u) / 8u;
    eHeight_ = (height + 7u) / 8u;
    aoWidth_ = (width + 1u) / 2u;
    aoHeight_ = (height + 1u) / 2u;
    bloomQ0_ = arena.allocateArray<f32>(static_cast<usize>(qWidth_) * qHeight_ * 3u);
    bloomQ1_ = arena.allocateArray<f32>(static_cast<usize>(qWidth_) * qHeight_ * 3u);
    bloomE0_ = arena.allocateArray<f32>(static_cast<usize>(eWidth_) * eHeight_ * 3u);
    bloomE1_ = arena.allocateArray<f32>(static_cast<usize>(eWidth_) * eHeight_ * 3u);
    ao_ = arena.allocateArray<f32>(static_cast<usize>(aoWidth_) * aoHeight_);
    aoBlur_ = arena.allocateArray<f32>(static_cast<usize>(aoWidth_) * aoHeight_);
    overdraw_ = arena.allocateArray<u16>(pixels);
    bool buffersReady = bounds != nullptr && binOffsets_ != nullptr && binCursor_ != nullptr &&
                        tileRowMinX_ != nullptr && tileRowMaxX_ != nullptr &&
                        tileOrder_ != nullptr && slotBinOffsets_[0] != nullptr &&
                        slotBinCursor_[0] != nullptr;
    buffersReady = buffersReady && bloomQ0_ != nullptr && bloomQ1_ != nullptr &&
                   bloomE0_ != nullptr && bloomE1_ != nullptr && ao_ != nullptr &&
                   aoBlur_ != nullptr && overdraw_ != nullptr;
    if (samples_ > 1u) {
        buffersReady = buffersReady && msaaColor_ != nullptr;
        buffersReady = buffersReady &&
                       (depth16_ ? msaaDepthU16_ != nullptr : msaaDepthF32_ != nullptr);
    } else {
        buffersReady = buffersReady && color_ != nullptr;
        buffersReady = buffersReady &&
                       (depth16_ ? depthU16_ != nullptr : depthF32_ != nullptr);

    }
    if (!buffersReady) {
        return false;
    }
    rowMinX_ = bounds;
    rowMaxX_ = bounds + height;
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

    // Anisotropic filter cap: 1, 2, 4, 8 or 16 taps per pixel (APEX_ANISO).
    if (const char *setting = std::getenv("APEX_ANISO")) {
        const int parsed = std::atoi(setting);
        u32 taps = 1u;
        while (taps < 16u && static_cast<int>(taps + 1u) <= parsed) {
            taps <<= 1;
        }
        maxAniso_ = taps;
    }
    // 2x2 quad path (Vec4f). APEX_SIMD=0 forces the scalar pixel loop.
    if (const char *setting = std::getenv("APEX_SIMD")) {
        simdQuads_ = std::atoi(setting) != 0;
    }

    if (aa_ == AntiAliasing::Fxaa) {
        const usize bands = static_cast<usize>(workers + 1u);
        const usize w = static_cast<usize>(width);
        fxaaRows_ = arena.allocateArray<u16>(bands * 2u * w);
        fxaaPix_ = arena.allocateArray<u32>(bands * 3u * w);
        fxaaStash_ = arena.allocateArray<u32>(bands * 2u * w);
        if (fxaaRows_ == nullptr || fxaaPix_ == nullptr || fxaaStash_ == nullptr) {
            return false;
        }
    }
    for (u32 i = 0; i < workers; ++i) {
        workers_[i] = std::thread([this, i] { worker(i); });
    }
    workerCount_ = workers;
    const char *aaName = aa_ == AntiAliasing::Off
                             ? "off"
                             : (aa_ == AntiAliasing::Fxaa
                                    ? "fxaa"
                                    : (aa_ == AntiAliasing::Msaa2 ? "msaa2" : "msaa4"));
    std::printf("[Renderbud] render threads: %u | depth: %s | aa: %s\n",
                static_cast<unsigned>(workers + 1u),
                depth16_ ? "u16 linear (low memory)" : "f32 linear", aaName);
    return true;
}

void CpuRaster::setBloomQuality(u32 quality) noexcept
{
    bloomQuality_ = quality > 3u ? 3u : quality;
}

void CpuRaster::setSsaoQuality(u32 quality) noexcept
{
    ssaoQuality_ = quality > 3u ? 3u : quality;
}

void CpuRaster::setBloomSettings(f32 threshold, f32 intensity) noexcept
{
    if (threshold >= 0.0f) {
        bloomThreshold_ = threshold;
    }
    if (intensity >= 0.0f) {
        bloomIntensity_ = intensity;
    }
}

void CpuRaster::setSsaoSettings(f32 radius, f32 strength) noexcept
{
    if (radius > 0.01f) {
        ssaoRadius_ = radius;
    }
    ssaoStrength_ = clampf(strength, 0.0f, 1.0f);
}

PostConfig CpuRaster::postConfig() const noexcept
{
    PostConfig config;
    config.bloomQuality = bloomQuality_;
    config.ssaoQuality = ssaoQuality_;
    config.bloomThreshold = bloomThreshold_;
    config.bloomIntensity = bloomIntensity_;
    config.ssaoRadius = ssaoRadius_;
    config.ssaoStrength = ssaoStrength_;
    return config;
}

void CpuRaster::setShadowResolution(u32 resolution) noexcept
{
    if (shadowMaps_ == nullptr || shadowAllocatedResolution_ == 0u) {
        return;
    }
    u32 clamped = resolution < 256u ? 256u : (resolution > 2048u ? 2048u : resolution);
    if (clamped > shadowAllocatedResolution_) {
        clamped = shadowAllocatedResolution_;
    }
    if (clamped != shadowResolution_) {
        shadowResolution_ = clamped;
        shadowMapsValid_ = false;
    }
}

void CpuRaster::setShadowQuality(renderer::ShadowQuality quality) noexcept
{
    if (quality == renderer::ShadowQuality::Off) {
        shadowQuality_ = quality;
        shadowCascadeCount_ = 0u;
        shadowPcfTaps_ = 0u;
        shadowMapsValid_ = false;
        shadowFrame_.active = false;
        return;
    }
    if (shadowMaps_ == nullptr) {
        return;
    }
    shadowQuality_ = quality;
    shadowCascadeCount_ = renderer::shadowCascadeCount(quality);
    shadowPcfTaps_ = renderer::shadowPcfTaps(quality);
    shadowMapsValid_ = false;
}

void CpuRaster::setShadowStaticBake(bool enabled) noexcept
{
    if (shadowStaticBake_ != enabled) {
        shadowStaticBake_ = enabled;
        shadowMapsValid_ = false;
    }
}

renderer::ShadowConfig CpuRaster::shadowConfig() const noexcept
{
    renderer::ShadowConfig config;
    config.resolution = shadowResolution_;
    config.quality = shadowQuality_;
    config.staticBake = shadowStaticBake_;
    return config;
}

// Builds the light matrices of every cascade for the current camera and the
// directional light. Each cascade gets a square orthographic box around its
// camera frustum slice, snapped to its own texel grid, plus padding for
// casters just outside the slice. The z range is padded toward the light so
// tall or off-slice objects still reach the map.
void CpuRaster::buildShadowCascades(const ViewInfo &view,
                                    const renderer::Light &light) noexcept
{
    const u32 count = shadowCascadeCount_;
    if (count == 0u || shadowResolution_ == 0u) {
        return;
    }
    Vec3 dir = normalize(light.direction);
    if (dot(dir, dir) < 1e-8f) {
        dir = Vec3(0.0f, -1.0f, 0.0f);
    }
    Vec3 upRef(0.0f, 1.0f, 0.0f);
    if (std::fabs(dir.y) > 0.95f) {
        upRef = Vec3(0.0f, 0.0f, 1.0f);
    }
    Vec3 s = normalize(cross(dir, upRef));
    if (dot(s, s) < 1e-8f) {
        s = Vec3(1.0f, 0.0f, 0.0f);
    }
    const Vec3 u = cross(s, dir);

    const Vec3 fwd = normalize(view.forward);
    const Vec3 right = normalize(view.right);
    const Vec3 up = normalize(view.up);
    const f32 tanHalf = std::tan(view.fovY * 0.5f);
    auto sliceCorners = [&](f32 n, f32 far, Vec3 out[8]) noexcept {
        const f32 hhN = view.orthographic ? view.orthoHalfHeight : tanHalf * n;
        const f32 hhF = view.orthographic ? view.orthoHalfHeight : tanHalf * far;
        const f32 hwN = hhN * view.aspect;
        const f32 hwF = hhF * view.aspect;
        const Vec3 cN = view.position + fwd * n;
        const Vec3 cF = view.position + fwd * far;
        out[0] = cN - right * hwN - up * hhN;
        out[1] = cN + right * hwN - up * hhN;
        out[2] = cN + right * hwN + up * hhN;
        out[3] = cN - right * hwN + up * hhN;
        out[4] = cF - right * hwF - up * hhF;
        out[5] = cF + right * hwF - up * hhF;
        out[6] = cF + right * hwF + up * hhF;
        out[7] = cF - right * hwF + up * hhF;
    };

    const f32 camNear = std::fmax(view.nearPlane, 0.05f);
    const f32 camFar = std::fmin(view.farPlane, 160.0f);
    const f32 safeFar = camFar > camNear + 0.5f ? camFar : camNear + 0.5f;
    const f32 lambda = 0.80f;
    const f32 resF = static_cast<f32>(shadowResolution_);
    f32 previous = camNear;
    for (u32 i = 0; i < count; ++i) {
        const f32 p = static_cast<f32>(i + 1u) / static_cast<f32>(count);
        f32 split = lambda * camNear * std::pow(safeFar / camNear, p) +
                    (1.0f - lambda) * (camNear + (safeFar - camNear) * p);
        if (i + 1u == count) {
            split = safeFar;
        }
        Vec3 corners[8];
        sliceCorners(previous, split, corners);
        const Vec3 nearCentre = view.position + fwd * previous;
        const Vec3 farCentre = view.position + fwd * split;
        const Vec3 centre = (nearCentre + farCentre) * 0.5f;
        f32 radius = 0.0f;
        for (u32 k = 0; k < 8u; ++k) {
            const Vec3 d = corners[k] - centre;
            radius = std::fmax(radius, fastSqrt(dot(d, d)));
        }
        const f32 halfExtent = radius * 1.20f + 0.5f;
        const f32 texel = 2.0f * halfExtent / resF;
        const f32 cx = std::floor(dot(s, centre) / texel + 0.5f) * texel;
        const f32 cy = std::floor(dot(u, centre) / texel + 0.5f) * texel;
        f32 minD = 1e30f;
        f32 maxD = -1e30f;
        for (u32 k = 0; k < 8u; ++k) {
            const f32 d = dot(dir, corners[k]);
            minD = std::fmin(minD, d);
            maxD = std::fmax(maxD, d);
        }
        const f32 zMin = minD - (110.0f + radius * 1.5f);
        const f32 zMax = maxD + (20.0f + radius * 0.5f);
        const f32 zRange = std::fmax(zMax - zMin, 1.0f);
        const f32 invExtent = 1.0f / halfExtent;
        const f32 zScale = 2.0f / zRange;
        Mat4 m{};
        m.m[0] = s.x * invExtent;
        m.m[4] = s.y * invExtent;
        m.m[8] = s.z * invExtent;
        m.m[12] = -cx * invExtent;
        m.m[1] = u.x * invExtent;
        m.m[5] = u.y * invExtent;
        m.m[9] = u.z * invExtent;
        m.m[13] = -cy * invExtent;
        m.m[2] = dir.x * zScale;
        m.m[6] = dir.y * zScale;
        m.m[10] = dir.z * zScale;
        m.m[14] = -zMin * zScale - 1.0f;
        m.m[15] = 1.0f;
        ShadowCascade &c = shadowCascades_[i];
        c.lightClip = m;
        c.texelWorld = texel;
        c.zRange = zRange;
        c.splitEnd = split;
        previous = split;
    }
}

u64 CpuRaster::shadowSceneHash(const Job &job) const noexcept
{
    u64 hash = 1469598103934665603ull;
    auto mixWord = [&](u32 word) noexcept {
        hash ^= static_cast<u64>(word);
        hash *= 1099511628211ull;
    };
    auto mixFloat = [&](f32 value) noexcept {
        u32 bits = 0u;
        std::memcpy(&bits, &value, sizeof(bits));
        mixWord(bits);
    };
    mixWord(shadowResolution_);
    mixWord(shadowCascadeCount_);
    mixWord(shadowPcfTaps_);
    for (u32 c = 0; c < shadowCascadeCount_ && c < renderer::kMaxShadowCascades; ++c) {
        for (u32 i = 0; i < 16u; ++i) {
            mixFloat(shadowCascades_[c].lightClip.m[i]);
        }
        mixFloat(shadowCascades_[c].texelWorld);
        mixFloat(shadowCascades_[c].zRange);
        mixFloat(shadowCascades_[c].splitEnd);
    }
    mixWord(job.count);
    for (u32 i = 0; i < job.count; ++i) {
        const renderer::RenderCommand &cmd = job.commands[i];
        mixWord(cmd.type);
        mixWord(cmd.mesh);
        mixWord(cmd.firstIndex);
        mixWord(cmd.indexCount);
        mixWord(cmd.firstVertex);
        for (u32 k = 0; k < 16u; ++k) {
            mixFloat(cmd.model[k]);
        }
    }
    return hash;
}

void CpuRaster::renderShadowMap(const Job &job, u32 cascade) noexcept
{
    if (job.shadow == nullptr || job.geometry == nullptr || shadowMaps_ == nullptr) {
        return;
    }
    const ShadowFrame &sf = *job.shadow;
    if (cascade >= sf.count || sf.resolution == 0u ||
        cascade >= renderer::kMaxShadowCascades) {
        return;
    }
    const ShadowCascade &c = sf.cascades[cascade];
    const i32 res = static_cast<i32>(sf.resolution);
    const usize texels = static_cast<usize>(res) * static_cast<usize>(res);
    f32 *depth = shadowMaps_ + static_cast<usize>(cascade) * texels;
    for (usize i = 0; i < texels; ++i) {
        depth[i] = 1.0f;
    }

    const renderer::Geometry &geometry = *job.geometry;
    for (u32 ci = 0; ci < job.count; ++ci) {
        const renderer::RenderCommand &command = job.commands[ci];
        if (static_cast<renderer::CommandType>(command.type) !=
            renderer::CommandType::DrawIndexed) {
            continue;
        }
        if (command.mesh >= renderer::kMeshCount) {
            continue;
        }
        const renderer::MeshRange &range = geometry.meshes[command.mesh];
        if (range.indexCount == 0u) {
            continue;
        }
        const Mat4 model = *reinterpret_cast<const Mat4 *>(command.model);
        const Mat4 mvp = c.lightClip * model;
        const u32 base = command.firstVertex;
        for (u32 i = 0; i + 2u < command.indexCount; i += 3u) {
            const u32 i0 = geometry.indices[command.firstIndex + i + 0u] + base;
            const u32 i1 = geometry.indices[command.firstIndex + i + 1u] + base;
            const u32 i2 = geometry.indices[command.firstIndex + i + 2u] + base;
            const renderer::Vertex *v0 = &geometry.vertices[i0];
            const renderer::Vertex *v1 = &geometry.vertices[i1];
            const renderer::Vertex *v2 = &geometry.vertices[i2];
            auto lightTransform = [&](const renderer::Vertex *v) noexcept -> Vec4 {
                const f32 x = v->position.x;
                const f32 y = v->position.y;
                const f32 z = v->position.z;
                return Vec4(mvp.m[0] * x + mvp.m[4] * y + mvp.m[8] * z + mvp.m[12],
                            mvp.m[1] * x + mvp.m[5] * y + mvp.m[9] * z + mvp.m[13],
                            mvp.m[2] * x + mvp.m[6] * y + mvp.m[10] * z + mvp.m[14],
                            mvp.m[3] * x + mvp.m[7] * y + mvp.m[11] * z + mvp.m[15]);
            };
            const Vec4 in[3] = {lightTransform(v0), lightTransform(v1), lightTransform(v2)};
            // Whole triangle outside one clipping plane: skip without clipping.
            if ((in[0].x < -1.0f && in[1].x < -1.0f && in[2].x < -1.0f) ||
                (in[0].x > 1.0f && in[1].x > 1.0f && in[2].x > 1.0f) ||
                (in[0].y < -1.0f && in[1].y < -1.0f && in[2].y < -1.0f) ||
                (in[0].y > 1.0f && in[1].y > 1.0f && in[2].y > 1.0f) ||
                (in[0].z < -1.0f && in[1].z < -1.0f && in[2].z < -1.0f) ||
                (in[0].z > 1.0f && in[1].z > 1.0f && in[2].z > 1.0f)) {
                continue;
            }
            shadowClipAndRaster(in, depth, res);
        }
    }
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
    std::free(preparedDraws_);
    std::free(expandedCommands_);
    for (u32 s = 0; s <= kMaxWorkers; ++s) {
        std::free(slotTris_[s]);
        std::free(slotBinEntries_[s]);
    }
    std::free(binEntries_);
}

CpuRaster::FrameStats CpuRaster::frameStats() const noexcept
{
    FrameStats stats;
    const u32 bands = bandCount_;
    for (u32 i = 0; i < bands && i < kMaxWorkers + 1u; ++i) {
        stats.triangles += bandTriangles_[i];
        stats.pixels += bandPixels_[i];
    }
    stats.culledTriangles = occlusionStats_.culledTriangles;
    stats.culledDraws = occlusionStats_.culledDraws;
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

        runPass(job, index + 1u, bands);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (--pending_ == 0u) {
                done_.notify_one();
            }
        }
    }
}

void CpuRaster::execute(const renderer::RenderCommand *commands, u32 count, u32 *target,
                        const renderer::Geometry &geometry, const renderer::LinearAtlas *atlas,
                        const renderer::LightBuffer &lights, Vec3 skyColor,
                        const ViewInfo &view,
                        const renderer::RuntimeTextureTable *textures) noexcept
{
    const Vec3 cameraPosition = view.position;
    f32 nearPlane = view.nearPlane;
    f32 farPlane = view.farPlane;
    const bool msaa = samples_ > 1u;
    if (msaa) {
        if (msaaColor_ == nullptr ||
            (depth16_ ? msaaDepthU16_ == nullptr : msaaDepthF32_ == nullptr)) {
            return;
        }
    } else if (color_ == nullptr ||
               (depth16_ ? depthU16_ == nullptr : depthF32_ == nullptr) ||
               (aa_ == AntiAliasing::Fxaa &&
                (fxaaRows_ == nullptr || fxaaPix_ == nullptr || fxaaStash_ == nullptr))) {
        return;
    }
    if (target == nullptr || atlas == nullptr) {
        return;
    }
    if (nearPlane <= 0.0f || farPlane <= nearPlane) {
        nearPlane = 0.1f;
        farPlane = 1200.0f;
    }

    if (lutDirty_) {
        buildToneLut();
        lutDirty_ = false;
    }

    // Expand batched instanced commands into one command per instance. The
    // software rasterizer has no hardware instancing unit, so this is the CPU
    // equivalent of the GPU backend's per-instance draw loop.
    const renderer::RenderCommand *effectiveCommands = commands;
    u32 effectiveCount = count;
    bool hasInstances = false;
    for (u32 i = 0u; i < count; ++i) {
        const renderer::RenderCommand &c = commands[i];
        if (static_cast<renderer::CommandType>(c.type) == renderer::CommandType::DrawIndexed &&
            c.instanceCount > 1u && c.instances != nullptr) {
            hasInstances = true;
            break;
        }
    }
    if (hasInstances) {
        u32 total = 0u;
        for (u32 i = 0u; i < count; ++i) {
            const renderer::RenderCommand &c = commands[i];
            if (static_cast<renderer::CommandType>(c.type) == renderer::CommandType::DrawIndexed &&
                c.instanceCount > 1u && c.instances != nullptr) {
                total += c.instanceCount;
            } else {
                ++total;
            }
        }
        if (total > expandedCap_) {
            u32 newCap = expandedCap_ == 0u ? 256u : expandedCap_;
            while (newCap < total) {
                newCap *= 2u;
            }
            renderer::RenderCommand *grown = static_cast<renderer::RenderCommand *>(
                std::realloc(expandedCommands_, static_cast<usize>(newCap) * sizeof(renderer::RenderCommand)));
            if (grown == nullptr) {
                return;
            }
            expandedCommands_ = grown;
            expandedCap_ = newCap;
        }
        u32 out = 0u;
        for (u32 i = 0u; i < count; ++i) {
            renderer::RenderCommand c = commands[i];
            if (static_cast<renderer::CommandType>(c.type) == renderer::CommandType::DrawIndexed &&
                c.instanceCount > 1u && c.instances != nullptr) {
                for (u32 inst = 0u; inst < c.instanceCount; ++inst) {
                    renderer::RenderCommand copy = c;
                    std::memcpy(copy.mvp, c.instances[inst].mvp, sizeof(copy.mvp));
                    std::memcpy(copy.model, c.instances[inst].model, sizeof(copy.model));
                    copy.instanceCount = 1u;
                    copy.instances = nullptr;
                    expandedCommands_[out++] = copy;
                }
            } else {
                expandedCommands_[out++] = c;
            }
        }
        effectiveCommands = expandedCommands_;
        effectiveCount = out;
    }

    Job job;
    job.commands = effectiveCommands;
    job.count = effectiveCount;
    job.target = target;
    job.colorTarget = msaa ? nullptr : target;
    job.fxaaPix = fxaaPix_;
    job.fxaaStash = fxaaStash_;
    job.fxaaRows = fxaaRows_;
    job.color = color_;
    job.depthF32 = depthF32_;
    job.depthU16 = depthU16_;
    job.msaaColor = msaaColor_;
    job.msaaDepthF32 = msaaDepthF32_;
    job.msaaDepthU16 = msaaDepthU16_;
    job.samples = samples_;
    job.depth16 = depth16_;
    job.nearPlane = nearPlane;
    job.farPlane = farPlane;
    job.geometry = &geometry;
    job.atlas = atlas;
    job.textures = textures;
    job.lights = &lights;
    job.sky = skyColor;
    job.camera = cameraPosition;
    job.width = width_;
    job.height = height_;
    job.exposure = exposure_;
    job.debugView = static_cast<u32>(debugView_);
    // APEX_DEBUG_VIEW=occlusion (or APEX_OCCLUSION_DEBUG=1) selects the
    // occlusion debug overlay without touching the engine front-end.
    static const bool occlusionDebugEnv = []() noexcept {
        const char *viewEnv = std::getenv("APEX_DEBUG_VIEW");
        return (viewEnv != nullptr && std::strcmp(viewEnv, "occlusion") == 0) ||
               std::getenv("APEX_OCCLUSION_DEBUG") != nullptr;
    }();
    if (occlusionDebugEnv) {
        job.debugView = static_cast<u32>(DebugView::Occlusion);
    }
    job.maxAniso = maxAniso_;
    job.toneLut = toneLut_;
    job.view = &view;
    job.ao = ao_;
    job.aoBlur = aoBlur_;
    job.aoWidth = aoWidth_;
    job.aoHeight = aoHeight_;
    job.bloomQ0 = bloomQ0_;
    job.bloomQ1 = bloomQ1_;
    job.bloomE0 = bloomE0_;
    job.bloomE1 = bloomE1_;
    job.qWidth = qWidth_;
    job.qHeight = qHeight_;
    job.eWidth = eWidth_;
    job.eHeight = eHeight_;
    job.overdraw = overdraw_;
    job.bloomQuality = bloomQuality_;
    job.ssaoQuality = ssaoQuality_;
    job.bloomThreshold = bloomThreshold_;
    job.bloomIntensity = bloomIntensity_;
    job.ssaoRadius = ssaoRadius_;
    job.ssaoStrength = ssaoStrength_;
    const bool debugMode = job.debugView >= 3u;
    const bool postAllowed = !msaa && !debugMode;
    job.bloomActive = postAllowed && bloomQuality_ > 0u && bloomQ0_ != nullptr &&
                      bloomQ1_ != nullptr && bloomE0_ != nullptr && bloomE1_ != nullptr &&
                      color_ != nullptr;
    job.ssaoActive = postAllowed && ssaoQuality_ > 0u && ao_ != nullptr &&
                     aoBlur_ != nullptr &&
                     (depth16_ ? depthU16_ != nullptr : depthF32_ != nullptr);

    // Shadow pass setup: the strongest directional light in the sorted buffer
    // owns the cascaded map. With no directional light the shadow frame stays
    // inactive and the main pass is unchanged.
    bool shadowActive = false;
    if (shadowMaps_ != nullptr && shadowResolution_ > 0u && shadowCascadeCount_ > 0u &&
        lights.count > 0u) {
        u32 directional = 0u;
        bool found = false;
        for (u32 i = 0; i < lights.count; ++i) {
            if (lights.lights[i].type == renderer::LightType::Directional) {
                directional = i;
                found = true;
                break;
            }
        }
        if (found) {
            buildShadowCascades(view, lights.lights[directional]);
            shadowFrame_.maps = shadowMaps_;
            shadowFrame_.cascades = shadowCascades_;
            shadowFrame_.count = shadowCascadeCount_;
            shadowFrame_.resolution = shadowResolution_;
            shadowFrame_.pcfTaps = shadowPcfTaps_;
            shadowFrame_.lightIndex = directional;
            shadowFrame_.cameraPosition = view.position;
            shadowFrame_.cameraForward = view.forward;
            shadowFrame_.active = true;
            shadowActive = true;
        }
    }
    if (!shadowActive) {
        shadowFrame_.active = false;
    }
    job.shadow = shadowActive ? &shadowFrame_ : nullptr;

    for (u32 i = 0; i < kMaxWorkers + 1u; ++i) {
        bandTriangles_[i] = 0;
        bandPixels_[i] = 0;
    }

    const u32 bands = workerCount_ + 1u;
    bandCount_ = bands;
    auto dispatch = [&](const Job &passJob) noexcept {
        if (workerCount_ == 0) {
            bandCount_ = 1;
            runPass(passJob, 0, 1);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            job_ = passJob;
            bands_ = bands;
            pending_ = workerCount_;
            ++generation_;
        }
        wake_.notify_all();
        runPass(passJob, 0, bands);
        std::unique_lock<std::mutex> lock(mutex_);
        done_.wait(lock, [this] { return pending_ == 0u; });
    };

    // Shadow depth pass. In static bake mode the maps are reused while the
    // camera, light and command buffer hash do not change.
    bool runShadowPass = shadowActive;
    u64 shadowHash = 0u;
    if (shadowActive && shadowStaticBake_) {
        shadowHash = shadowSceneHash(job);
        if (shadowMapsValid_ && shadowHash == shadowHash_) {
            runShadowPass = false;
        }
    }
    if (runShadowPass) {
        job.pass = 3;
        dispatch(job);
        job.pass = 0;
        if (shadowActive) {
            shadowMapsValid_ = shadowStaticBake_;
            shadowHash_ = shadowHash;
        }
    } else if (shadowActive && !shadowStaticBake_) {
        shadowMapsValid_ = false;
    }

    // Software occlusion culling: rasterize the largest draws into a low-res
    // depth buffer, build its Hi-Z pyramid and mark the draw commands whose
    // boxes are entirely behind it. Culled commands are skipped by both the
    // tiled geometry pass and the band fallback; the shadow pass still sees
    // every command so shadows do not change.
    job.culledDraws = nullptr;
    // Small scenes gain nothing from the Hi-Z pass and pay its fixed cost
    // every frame: skip it below 48 draw commands.
    if (occlusionEnabled_ && job.count > 48u) {
        occlusionCuller_.cull(job.commands, job.count, geometry, view, width_, height_);
        if (occlusionCuller_.boxCount() == job.count) {
            job.culledDraws = occlusionCuller_.culled();
            occlusionStats_ = occlusionCuller_.stats();
        } else {
            occlusionStats_ = OcclusionStats{};
        }
    } else {
        occlusionCuller_.reset();
        occlusionStats_ = OcclusionStats{};
    }
    if (std::getenv("APEX_OCCLUSION_STATS") != nullptr) {
        const OcclusionStats &oc = occlusionStats_;
        std::fprintf(stderr,
                     "[occlusion] occluders %u (%u tris) | tested %u (%llu tris) | "
                     "culled %u (%llu tris) | kept %u | hiz %ux%u %u levels\n",
                     oc.occluderDraws, oc.occluderTriangles, oc.testedDraws,
                     static_cast<unsigned long long>(oc.testedTriangles), oc.culledDraws,
                     static_cast<unsigned long long>(oc.culledTriangles), oc.keptDraws,
                     oc.hiZWidth, oc.hiZHeight, oc.hiZLevels);
    }

    // Geometry pass: prepare the projected triangles and bin them into the
    // 64x64 tiles once, then let every thread pull tiles until the grid is
    // empty. If the command stream cannot be split (a clear after a draw), the
    // band path below handles the frame unchanged.
    job.tileMode = false;
    if (buildTileBins(job)) {
        job.draws = preparedDraws_;
        binOk_.store(true, std::memory_order_relaxed);
        job.pass = 14u;
        dispatch(job);
        job.pass = 0u;
        if (finalizeTileBins(job)) {
            job.tileMode = true;
            tileCursor_.store(0u, std::memory_order_relaxed);
        }
    }
    dispatch(job);
    if (job.tileMode) {
        // Merge the disjoint per-tile row bounds into the global bounds the
        // resolve and FXAA passes read. Rows with no triangle stay empty.
        const i32 emptyMin = scissorX_ + scissorWidth_;
        for (u32 y = 0; y < height_; ++y) {
            rowMinX_[y] = emptyMin;
            rowMaxX_[y] = -1;
        }
        for (u32 t = 0; t < tileCount_; ++t) {
            const i32 ty0 = static_cast<i32>((t / tileCols_) * kTileSize);
            const i32 *tileMin = tileRowMinX_ + static_cast<usize>(t) * kTileSize;
            const i32 *tileMax = tileRowMaxX_ + static_cast<usize>(t) * kTileSize;
            for (u32 r = 0; r < kTileSize; ++r) {
                const i32 y = ty0 + static_cast<i32>(r);
                if (y >= static_cast<i32>(height_)) {
                    break;
                }
                const i32 lo = tileMin[r];
                const i32 hi = tileMax[r];
                if (hi < lo) {
                    continue;
                }
                if (lo < rowMinX_[static_cast<usize>(y)]) {
                    rowMinX_[static_cast<usize>(y)] = lo;
                }
                if (hi > rowMaxX_[static_cast<usize>(y)]) {
                    rowMaxX_[static_cast<usize>(y)] = hi;
                }
            }
        }
        job.tileMode = false;
    }
    if (msaa) {
        job.pass = 2;
        dispatch(job);
    } else {
        if (job.ssaoActive) {
            job.pass = 4;
            dispatch(job);
            job.pass = 5;
            dispatch(job);
        }
        if (job.bloomActive) {
            job.pass = 6;
            dispatch(job);
            job.pass = 7;
            dispatch(job);
            job.pass = 8;
            dispatch(job);
            job.pass = 9;
            dispatch(job);
            job.pass = 10;
            dispatch(job);
            job.pass = 11;
            dispatch(job);
        }
        job.pass = 12;
        dispatch(job);
        if (aa_ == AntiAliasing::Fxaa && job.debugView <= 2u) {
        // Boundary pairs read neighbours owned by two bands, including the two
        // interior rows stashed before those bands rewrote them. The main
        // thread finishes the boundary rows once all bands are complete.
        const i32 sy0 = scissorY_;
        const i32 sy1 = scissorY_ + scissorHeight_;
        if (bands >= 2u && job.fxaaPix != nullptr && job.fxaaStash != nullptr &&
            job.fxaaRows != nullptr) {
            const u32 width = job.width;
            const usize rowBytes = static_cast<usize>(width) * sizeof(u32);
            u32 *m0 = job.fxaaPix;
            u32 *m1 = m0 + width;
            u32 *m2 = m1 + width;
            u32 *m3 = m2 + width;
            u16 *rowU = job.fxaaRows;
            u16 *rowD = rowU + width;
            for (u32 bi = 0; bi + 1u < bands; ++bi) {
                const i32 b = static_cast<i32>(
                    static_cast<u64>(height_) * (bi + 1u) / bands);
                if (b <= sy0 || b >= sy1) {
                    continue;
                }
                const i32 a = b - 1;
                if (a - 1 < sy0) {
                    std::memcpy(m0, job.target + static_cast<usize>(sy0) * width,
                                rowBytes);
                } else {
                    std::memcpy(m0,
                                job.fxaaStash +
                                    (static_cast<usize>(bi) * 2u + 1u) * width,
                                rowBytes);
                }
                std::memcpy(m1, job.target + static_cast<usize>(a) * width, rowBytes);
                std::memcpy(m2, job.target + static_cast<usize>(b) * width, rowBytes);
                if (b + 1 >= sy1) {
                    std::memcpy(m3,
                                job.target + static_cast<usize>(sy1 - 1) * width,
                                rowBytes);
                } else {
                    std::memcpy(m3,
                                job.fxaaStash +
                                    (static_cast<usize>(bi + 1u) * 2u + 0u) * width,
                                rowBytes);
                }
                fxaaProcessRow(a, m1, job.target + static_cast<usize>(a) * width,
                               m0, m2, rowU, rowD);
                fxaaProcessRow(b, m2, job.target + static_cast<usize>(b) * width,
                               m1, m3, rowU, rowD);
            }
        }
    }
    }
    // Occlusion debug view: keep the scene, then outline every tested box.
    // Blue = occluder, green = kept occludee, red = culled occludee.
    if (job.debugView == static_cast<u32>(DebugView::Occlusion) && job.target != nullptr &&
        occlusionCuller_.boxCount() == job.count) {
        const OcclusionBox *boxes = occlusionCuller_.boxes();
        const i32 w = static_cast<i32>(job.width);
        const i32 h = static_cast<i32>(job.height);
        auto plot = [&](i32 x, i32 y, u32 color) noexcept {
            if (x >= 0 && y >= 0 && x < w && y < h) {
                job.target[static_cast<usize>(y) * job.width + static_cast<usize>(x)] = color;
            }
        };
        // Culled boxes first, then occluders, then kept occludees on top so
        // the visible objects and the active occluders stay readable.
        for (u32 pass = 0; pass < 3u; ++pass) {
            const u8 wanted = pass == 0u ? 3u : (pass == 1u ? 1u : 2u);
            const u32 color = wanted == 1u ? 0x3F8CFFu
                              : (wanted == 3u ? 0xFF4545u : 0x4FE07Au);
            for (u32 ci = 0; ci < job.count; ++ci) {
                const OcclusionBox &box = boxes[ci];
                if (box.state != wanted || box.x1 < box.x0 || box.y1 < box.y0) {
                    continue;
                }
                const i32 x0 = box.x0 < 0 ? 0 : box.x0;
                const i32 y0 = box.y0 < 0 ? 0 : box.y0;
                const i32 x1 = box.x1 >= w ? w - 1 : box.x1;
                const i32 y1 = box.y1 >= h ? h - 1 : box.y1;
                if (x0 > x1 || y0 > y1) {
                    continue;
                }
                for (i32 t = 0; t < 2; ++t) {
                    const i32 yt = y0 + t;
                    const i32 yb = y1 - t;
                    const i32 xl = x0 + t;
                    const i32 xr = x1 - t;
                    if (yt <= y1 - t) {
                        for (i32 x = x0; x <= x1; ++x) {
                            plot(x, yt, color);
                        }
                    }
                    if (yb >= y0 + t) {
                        for (i32 x = x0; x <= x1; ++x) {
                            plot(x, yb, color);
                        }
                    }
                    if (xl <= x1 - t) {
                        for (i32 y = y0; y <= y1; ++y) {
                            plot(xl, y, color);
                        }
                    }
                    if (xr >= x0 + t) {
                        for (i32 y = y0; y <= y1; ++y) {
                            plot(xr, y, color);
                        }
                    }
                }
            }
        }
    }
}

void CpuRaster::ssaoComputeBand(const Job &job, u32 top, u32 bottom) noexcept
{
    if (job.view == nullptr || job.ao == nullptr || job.aoWidth == 0u ||
        job.aoHeight == 0u) {
        return;
    }
    const ViewInfo &view = *job.view;
    const u32 w = job.width;
    const u32 h = job.height;
    const u32 aow = job.aoWidth;
    const f32 tanHalf = std::tan(view.fovY * 0.5f);
    const f32 radius = job.ssaoRadius > 0.01f ? job.ssaoRadius : 0.6f;
    const f32 strength = clampf(job.ssaoStrength, 0.0f, 1.0f);
    const u32 sampleCount = job.ssaoQuality <= 1u ? 4u : (job.ssaoQuality == 2u ? 8u : 16u);
    auto readDepth = [&](i32 sx, i32 sy, f32 &out) noexcept -> bool {
        if (sx < 0 || sy < 0 || sx >= static_cast<i32>(w) || sy >= static_cast<i32>(h)) {
            return false;
        }
        const usize idx = static_cast<usize>(sy) * w + static_cast<usize>(sx);
        if (job.depth16) {
            const u16 raw = job.samples > 1u ? job.msaaDepthU16[idx * job.samples]
                                             : job.depthU16[idx];
            if (raw == 0xFFFFu) {
                return false;
            }
            out = job.nearPlane + (static_cast<f32>(raw) / kDepth16Max) *
                                      (job.farPlane - job.nearPlane);
        } else {
            const f32 raw = job.samples > 1u ? job.msaaDepthF32[idx * job.samples]
                                             : job.depthF32[idx];
            if (raw >= kDepthClear) {
                return false;
            }
            out = raw;
        }
        return true;
    };
    for (u32 ay = top; ay < bottom; ++ay) {
        i32 fy = static_cast<i32>(ay * 2u);
        if (fy >= static_cast<i32>(h)) {
            fy = static_cast<i32>(h) - 1;
        }
        for (u32 ax = 0; ax < aow; ++ax) {
            i32 fx = static_cast<i32>(ax * 2u);
            if (fx >= static_cast<i32>(w)) {
                fx = static_cast<i32>(w) - 1;
            }
            const usize outIndex = static_cast<usize>(ay) * aow + ax;
            f32 depth = 0.0f;
            if (!readDepth(fx, fy, depth) || depth <= 0.0f) {
                job.ao[outIndex] = 1.0f;
                continue;
            }
            const Vec3 p0 = worldFromDepth(view, w, h, static_cast<f32>(fx),
                                           static_cast<f32>(fy), depth, tanHalf);
            auto neighbour = [&](i32 sx, i32 sy) noexcept -> Vec3 {
                f32 nd;
                if (readDepth(sx, sy, nd) && nd > 0.0f) {
                    return worldFromDepth(view, w, h, static_cast<f32>(sx),
                                          static_cast<f32>(sy), nd, tanHalf);
                }
                return p0;
            };
            const Vec3 pR = neighbour(fx + 1, fy);
            const Vec3 pL = neighbour(fx - 1, fy);
            const Vec3 pD = neighbour(fx, fy + 1);
            const Vec3 pU = neighbour(fx, fy - 1);
            const Vec3 tx = pR - pL;
            const Vec3 ty = pD - pU;
            Vec3 n = cross(ty, tx);
            const f32 nLen = fastSqrt(dot(n, n));
            if (nLen > 1e-8f) {
                n = n * (1.0f / nLen);
            } else {
                n = normalize(view.position - p0);
                if (dot(n, n) < 1e-8f) {
                    n = -view.forward;
                }
            }
            if (dot(n, view.position - p0) < 0.0f) {
                n = -n;
            }
            const Vec3 ref = std::fabs(n.y) < 0.99f ? Vec3(0.0f, 1.0f, 0.0f)
                                                     : Vec3(1.0f, 0.0f, 0.0f);
            Vec3 tang = normalize(cross(ref, n));
            if (dot(tang, tang) < 1e-8f) {
                tang = Vec3(1.0f, 0.0f, 0.0f);
            }
            const Vec3 bitang = cross(n, tang);
            const u32 hash = (ax * 73856093u) ^ (ay * 19349663u);
            const u32 rot = (hash >> 3) & 15u;
            const f32 ca = g_ssao.rotCos[rot];
            const f32 sa = g_ssao.rotSin[rot];
            const Vec3 rt = tang * ca + bitang * sa;
            const Vec3 rb = bitang * ca - tang * sa;
            const Vec3 origin = p0 + n * (radius * 0.025f);
            const f32 bias = std::fmax(0.015f, depth * 0.0015f);
            f32 occ = 0.0f;
            for (u32 s = 0; s < sampleCount; ++s) {
                const f32 kx = g_ssao.points[s][0];
                const f32 ky = g_ssao.points[s][1];
                const f32 kz = g_ssao.points[s][2];
                const Vec3 sp = origin + rt * (kx * radius) + rb * (ky * radius) +
                                n * (kz * radius);
                f32 sx = 0.0f;
                f32 sy = 0.0f;
                f32 svz = 0.0f;
                if (!projectWorld(view, w, h, sp, tanHalf, sx, sy, svz)) {
                    continue;
                }
                const i32 ix = static_cast<i32>(sx);
                const i32 iy = static_cast<i32>(sy);
                f32 sceneDepth = 0.0f;
                if (!readDepth(ix, iy, sceneDepth)) {
                    continue;
                }
                const f32 range = std::fabs(depth - sceneDepth);
                const f32 rangeCheck =
                    clampf(radius / std::fmax(range, 0.0001f), 0.0f, 1.0f);
                if (svz > sceneDepth + bias) {
                    occ += rangeCheck;
                }
            }
            const f32 ao = 1.0f - strength * (occ / static_cast<f32>(sampleCount));
            job.ao[outIndex] = clampf(ao, 0.0f, 1.0f);
        }
    }
}

void CpuRaster::ssaoBlurBand(const Job &job, u32 top, u32 bottom) noexcept
{
    if (job.ao == nullptr || job.aoBlur == nullptr || job.aoWidth == 0u ||
        job.aoHeight == 0u) {
        return;
    }
    const u32 w = job.aoWidth;
    const u32 h = job.aoHeight;
    const u32 radius = job.ssaoQuality >= 3u ? 2u : 1u;
    static const f32 kWeight1[3] = {0.25f, 0.5f, 0.25f};
    static const f32 kWeight2[5] = {0.0625f, 0.25f, 0.375f, 0.25f, 0.0625f};
    const f32 *weight = radius == 2u ? kWeight2 : kWeight1;
    for (u32 y = top; y < bottom; ++y) {
        for (u32 x = 0; x < w; ++x) {
            f32 sum = 0.0f;
            f32 total = 0.0f;
            for (i32 dy = -static_cast<i32>(radius); dy <= static_cast<i32>(radius); ++dy) {
                i32 sy = static_cast<i32>(y) + dy;
                if (sy < 0) {
                    sy = 0;
                } else if (sy >= static_cast<i32>(h)) {
                    sy = static_cast<i32>(h) - 1;
                }
                for (i32 dx = -static_cast<i32>(radius); dx <= static_cast<i32>(radius); ++dx) {
                    i32 sx = static_cast<i32>(x) + dx;
                    if (sx < 0) {
                        sx = 0;
                    } else if (sx >= static_cast<i32>(w)) {
                        sx = static_cast<i32>(w) - 1;
                    }
                    const f32 wt = weight[dx + static_cast<i32>(radius)] *
                                   weight[dy + static_cast<i32>(radius)];
                    sum += job.ao[static_cast<usize>(sy) * w + static_cast<usize>(sx)] * wt;
                    total += wt;
                }
            }
            job.aoBlur[static_cast<usize>(y) * w + x] = total > 1e-6f ? sum / total : 1.0f;
        }
    }
}

void CpuRaster::bloomDownQuarterBand(const Job &job, u32 top, u32 bottom) noexcept
{
    if (job.color == nullptr || job.bloomQ0 == nullptr || job.qWidth == 0u ||
        job.qHeight == 0u) {
        return;
    }
    const u32 w = job.width;
    const u32 h = job.height;
    const usize plane = static_cast<usize>(w) * h;
    const f32 threshold = job.bloomThreshold;
    for (u32 y = top; y < bottom; ++y) {
        const i32 sy0 = static_cast<i32>(y * 4u);
        for (u32 x = 0; x < job.qWidth; ++x) {
            const i32 sx0 = static_cast<i32>(x * 4u);
            f32 r = 0.0f;
            f32 g = 0.0f;
            f32 b = 0.0f;
            u32 count = 0u;
            for (u32 dy = 0; dy < 4u; ++dy) {
                i32 sy = sy0 + static_cast<i32>(dy);
                if (sy >= static_cast<i32>(h)) {
                    sy = static_cast<i32>(h) - 1;
                }
                const usize row = static_cast<usize>(sy) * w;
                for (u32 dx = 0; dx < 4u; ++dx) {
                    i32 sx = sx0 + static_cast<i32>(dx);
                    if (sx >= static_cast<i32>(w)) {
                        sx = static_cast<i32>(w) - 1;
                    }
                    const usize idx = row + static_cast<usize>(sx);
                    r += job.color[idx];
                    g += job.color[plane + idx];
                    b += job.color[plane * 2u + idx];
                    ++count;
                }
            }
            const f32 inv = count > 0u ? 1.0f / static_cast<f32>(count) : 0.0f;
            r *= inv;
            g *= inv;
            b *= inv;
            const f32 lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            const f32 t = clampf((lum - threshold * 0.80f) /
                                     (threshold * 0.40f + 1e-4f),
                                 0.0f, 1.0f);
            const f32 wt = t * t * (3.0f - 2.0f * t);
            const usize out = (static_cast<usize>(y) * job.qWidth + x) * 3u;
            job.bloomQ0[out + 0u] = r * wt;
            job.bloomQ0[out + 1u] = g * wt;
            job.bloomQ0[out + 2u] = b * wt;
        }
    }
}

void CpuRaster::bloomDownEighthBand(const Job &job, u32 top, u32 bottom) noexcept
{
    if (job.bloomQ0 == nullptr || job.bloomE0 == nullptr || job.qWidth == 0u ||
        job.qHeight == 0u || job.eWidth == 0u || job.eHeight == 0u) {
        return;
    }
    const u32 qw = job.qWidth;
    const u32 qh = job.qHeight;
    for (u32 y = top; y < bottom; ++y) {
        const i32 sy0 = static_cast<i32>(y * 2u);
        for (u32 x = 0; x < job.eWidth; ++x) {
            const i32 sx0 = static_cast<i32>(x * 2u);
            f32 r = 0.0f;
            f32 g = 0.0f;
            f32 b = 0.0f;
            for (u32 dy = 0; dy < 2u; ++dy) {
                i32 sy = sy0 + static_cast<i32>(dy);
                if (sy >= static_cast<i32>(qh)) {
                    sy = static_cast<i32>(qh) - 1;
                }
                for (u32 dx = 0; dx < 2u; ++dx) {
                    i32 sx = sx0 + static_cast<i32>(dx);
                    if (sx >= static_cast<i32>(qw)) {
                        sx = static_cast<i32>(qw) - 1;
                    }
                    const usize idx = (static_cast<usize>(sy) * qw + static_cast<usize>(sx)) * 3u;
                    r += job.bloomQ0[idx + 0u];
                    g += job.bloomQ0[idx + 1u];
                    b += job.bloomQ0[idx + 2u];
                }
            }
            const usize out = (static_cast<usize>(y) * job.eWidth + x) * 3u;
            job.bloomE0[out + 0u] = r * 0.25f;
            job.bloomE0[out + 1u] = g * 0.25f;
            job.bloomE0[out + 2u] = b * 0.25f;
        }
    }
}

void CpuRaster::bloomBlurBand(const Job &job, const f32 *src, f32 *dst, u32 w, u32 h,
                              u32 top, u32 bottom, bool horizontal, u32 radius) noexcept
{
    (void)job;
    if (src == nullptr || dst == nullptr || w == 0u || h == 0u) {
        return;
    }
    static const f32 kWeight1[3] = {0.25f, 0.5f, 0.25f};
    static const f32 kWeight2[5] = {0.0625f, 0.25f, 0.375f, 0.25f, 0.0625f};
    static const f32 kWeight3[7] = {0.015625f, 0.09375f, 0.234375f, 0.3125f,
                                    0.234375f, 0.09375f, 0.015625f};
    const f32 *weights = radius >= 3u ? kWeight3 : (radius == 2u ? kWeight2 : kWeight1);
    const u32 r = radius >= 3u ? 3u : (radius == 2u ? 2u : 1u);
    for (u32 y = top; y < bottom; ++y) {
        for (u32 x = 0; x < w; ++x) {
            f32 r0 = 0.0f;
            f32 g0 = 0.0f;
            f32 b0 = 0.0f;
            for (u32 k = 0; k < r * 2u + 1u; ++k) {
                i32 sx = static_cast<i32>(x);
                i32 sy = static_cast<i32>(y);
                if (horizontal) {
                    sx += static_cast<i32>(k) - static_cast<i32>(r);
                    if (sx < 0) {
                        sx = 0;
                    } else if (sx >= static_cast<i32>(w)) {
                        sx = static_cast<i32>(w) - 1;
                    }
                } else {
                    sy += static_cast<i32>(k) - static_cast<i32>(r);
                    if (sy < 0) {
                        sy = 0;
                    } else if (sy >= static_cast<i32>(h)) {
                        sy = static_cast<i32>(h) - 1;
                    }
                }
                const usize idx = (static_cast<usize>(sy) * w + static_cast<usize>(sx)) * 3u;
                const f32 wt = weights[k];
                r0 += src[idx + 0u] * wt;
                g0 += src[idx + 1u] * wt;
                b0 += src[idx + 2u] * wt;
            }
            const usize out = (static_cast<usize>(y) * w + x) * 3u;
            dst[out + 0u] = r0;
            dst[out + 1u] = g0;
            dst[out + 2u] = b0;
        }
    }
}

void CpuRaster::runPass(const Job &job, u32 band, u32 bands) noexcept
{
    if (job.pass == 14u) {
        renderBinChunk(job, band, bands);
        return;
    }
    if (job.pass == 0u && job.tileMode) {
        renderTiles(job, band);
        return;
    }
    renderBand(job, band, bands);
}

// Clears a rectangle already clipped to the scissor and the screen: sky in the
// target (or MSAA samples), untouched depth, bloom sky and the overdraw map.
void CpuRaster::clearRect(const Job &job, i32 x0, i32 x1, i32 y0, i32 y1) noexcept
{
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    // The clear colour arrives in linear light (Job::sky). Its 4x4 ordered-dither
    // variants are tone mapped once, then written straight into the 8-bit
    // target. The 0xFFFF (u16) or FLT_MAX (f32) depth marks the pixel as
    // untouched, so the resolve pass skips it.
    const bool debugLinear = debugEncodeView(job.debugView);
    u32 skyPixel[16];
    for (u32 i = 0; i < 16u; ++i) {
        const f32 d = bayerOffset(i & 3u, i >> 2);
        u32 R;
        u32 G;
        u32 B;
        if (debugLinear) {
            R = encodeSrgb(job.sky.x * job.exposure, d);
            G = encodeSrgb(job.sky.y * job.exposure, d);
            B = encodeSrgb(job.sky.z * job.exposure, d);
        } else {
            R = quantizeByte(toneLookup(job.toneLut, job.sky.x, job.exposure), d);
            G = quantizeByte(toneLookup(job.toneLut, job.sky.y, job.exposure), d);
            B = quantizeByte(toneLookup(job.toneLut, job.sky.z, job.exposure), d);
        }
        skyPixel[i] = (R << 16) | (G << 8) | B;
    }
    const u32 ux0 = static_cast<u32>(x0);
    const u32 ux1 = static_cast<u32>(x1);
    for (i32 y = y0; y < y1; ++y) {
        const usize rowBase = static_cast<usize>(y) * job.width;
        const u32 tileRow = (static_cast<u32>(y) & 3u) << 2;
        if (job.samples > 1u) {
            // MSAA: sky and untouched depth in every sample slot.
            u32 *colorSamples = job.msaaColor + rowBase * job.samples;
            u16 *d16 = job.depth16 ? job.msaaDepthU16 + rowBase * job.samples : nullptr;
            f32 *d32 = job.depth16 ? nullptr : job.msaaDepthF32 + rowBase * job.samples;
            for (u32 x = ux0; x < ux1; ++x) {
                const u32 px = skyPixel[tileRow | (x & 3u)];
                const usize base = static_cast<usize>(x) * job.samples;
                for (u32 si = 0; si < job.samples; ++si) {
                    colorSamples[base + si] = px;
                    if (d16 != nullptr) {
                        d16[base + si] = 0xFFFFu;
                    } else {
                        d32[base + si] = kDepthClear;
                    }
                }
            }
        } else {
            u32 *row = job.colorTarget + rowBase;
            u16 *depthRow16 = job.depth16 ? job.depthU16 + rowBase : nullptr;
            f32 *depthRow32 = job.depth16 ? nullptr : job.depthF32 + rowBase;
            auto clearDepth = [&](u32 xx) noexcept {
                if (depthRow16 != nullptr) {
                    depthRow16[xx] = 0xFFFFu;
                } else {
                    depthRow32[xx] = kDepthClear;
                }
            };
            u32 x = ux0;
            // Reach a multiple of 4 first, then write four pixels per step: the
            // 4x4 Bayer tile repeats every four columns.
            while (x < ux1 && (x & 3u) != 0u) {
                row[x] = skyPixel[tileRow | (x & 3u)];
                clearDepth(x);
                ++x;
            }
            const u32 p0 = skyPixel[tileRow | 0u];
            const u32 p1 = skyPixel[tileRow | 1u];
            const u32 p2 = skyPixel[tileRow | 2u];
            const u32 p3 = skyPixel[tileRow | 3u];
            for (; x + 4u <= ux1; x += 4u) {
                row[x + 0u] = p0;
                row[x + 1u] = p1;
                row[x + 2u] = p2;
                row[x + 3u] = p3;
                clearDepth(x + 0u);
                clearDepth(x + 1u);
                clearDepth(x + 2u);
                clearDepth(x + 3u);
            }
            for (; x < ux1; ++x) {
                row[x] = skyPixel[tileRow | (x & 3u)];
                clearDepth(x);
            }
        }
        // The HDR colour buffer starts at the clear colour for every pixel:
        // bloom reads it and alpha blending composites over it.
        if (job.samples == 1u && job.color != nullptr) {
            const usize plane = static_cast<usize>(job.width) * job.height;
            f32 *cr = job.color + rowBase;
            f32 *cg = cr + plane;
            f32 *cb = cg + plane;
            for (u32 x = ux0; x < ux1; ++x) {
                cr[x] = job.sky.x;
                cg[x] = job.sky.y;
                cb[x] = job.sky.z;
            }
        }
        if (job.debugView == static_cast<u32>(DebugView::Overdraw) && job.overdraw != nullptr) {
            std::memset(job.overdraw + rowBase + ux0, 0,
                        static_cast<usize>(ux1 - ux0) * sizeof(u16));
        }
    }
}

// Tile workers pull tiles from one shared counter until the grid is empty. A
// tile is owned by a single thread, so its pixels and row bounds need no lock;
// the order in which tiles are pulled does not change any pixel.
void CpuRaster::renderTiles(const Job &job, u32 slot) noexcept
{
    for (;;) {
        const u32 next = tileCursor_.fetch_add(1u, std::memory_order_relaxed);
        if (next >= job.tileCount) {
            return;
        }
        renderTile(job, job.tileOrder[next], slot);
    }
}

void CpuRaster::renderTile(const Job &job, u32 tile, u32 slot) noexcept
{
    const u32 tx = tile % job.tileCols;
    const u32 ty = tile / job.tileCols;
    const i32 tx0 = static_cast<i32>(tx * kTileSize);
    const i32 ty0 = static_cast<i32>(ty * kTileSize);
    const i32 tx1 = static_cast<i32>(std::min(tx0 + static_cast<i32>(kTileSize),
                                             static_cast<i32>(job.width)));
    const i32 ty1 = static_cast<i32>(std::min(ty0 + static_cast<i32>(kTileSize),
                                             static_cast<i32>(job.height)));
    i32 *tileMin = tileRowMinX_ + static_cast<usize>(tile) * kTileSize;
    i32 *tileMax = tileRowMaxX_ + static_cast<usize>(tile) * kTileSize;
    for (u32 r = 0; r < kTileSize; ++r) {
        tileMin[r] = static_cast<i32>(job.width);
        tileMax[r] = -1;
    }
    const i32 sx0 = scissorX_ > tx0 ? scissorX_ : tx0;
    const i32 sx1 = scissorX_ + scissorWidth_ < tx1 ? scissorX_ + scissorWidth_ : tx1;
    const i32 sy0 = scissorY_ > ty0 ? scissorY_ : ty0;
    const i32 sy1 = scissorY_ + scissorHeight_ < ty1 ? scissorY_ + scissorHeight_ : ty1;
    if (sx0 >= sx1 || sy0 >= sy1) {
        return;
    }
    if (job.tileClear) {
        clearRect(job, sx0, sx1, sy0, sy1);
    }
    const u32 start = job.binOffsets[tile];
    const u32 end = job.binOffsets[tile + 1u];
    u64 shaded = 0u;
    for (u32 e = start; e < end; ++e) {
        const u32 entry = job.binEntries[e];
        const PreparedTriangle &pt = job.slotTris[entry >> 28][entry & 0x0FFFFFFFu];
        const PreparedDraw &draw = job.draws[pt.draw];
        shaded += rasterizeTriangle(pt.v, draw, job, tx0, tx1 - 1, ty0, ty1 - 1,
                                    tileMin, tileMax, ty0);
    }
    bandPixels_[slot] += shaded;
}

// Copies the material state of one draw command and builds the mip-level
// pointers once per command instead of once per triangle and per band.
void CpuRaster::prepareDraw(const Job &job, const renderer::RenderCommand &command,
                            PreparedDraw &draw) noexcept
{
    Surface &surface = draw.surface;
    // Material tints are 8-bit sRGB colours: decode them to linear light.
    surface.base = Vec3(decodeSrgb((command.color >> 16) & 0xFFu),
                        decodeSrgb((command.color >> 8) & 0xFFu),
                        decodeSrgb(command.color & 0xFFu));
    surface.camera = job.camera;
    const f32 emissiveScale = command.emissiveIntensity > 0.0f ? command.emissiveIntensity : 0.0f;
    surface.emissive = Vec3(command.emissiveR, command.emissiveG, command.emissiveB) * emissiveScale;
    surface.roughness = command.roughness;
    surface.metallic = command.metallic;
    surface.alphaMode = command.alphaMode;
    surface.alphaCutoff = command.alphaCutoff;
    surface.opacity = command.opacity;
    surface.preset = command.preset;
    surface.animTime = command.animTime;
    surface.doubleSided = (command.flags & renderer::kRenderDoubleSided) != 0u;
    draw.blend = command.alphaMode == static_cast<u32>(renderer::AlphaMode::Blend);
    draw.mask = command.alphaMode == static_cast<u32>(renderer::AlphaMode::Mask);
    const bool imported = (command.flags & renderer::kRenderImportedMesh) != 0u;
    const bool runtimeRequested = (command.flags & renderer::kRenderRuntimeTexture) != 0u;
    const u32 builtinTex = command.texture < renderer::kTextureCount ? command.texture : 0u;
    const renderer::TextureId texId = static_cast<renderer::TextureId>(builtinTex);
    // APEX_NORMALMAP=0 turns tangent-space normal mapping off for comparison.
    static const bool normalMapsEnabled = [] {
        const char *value = std::getenv("APEX_NORMALMAP");
        return value == nullptr || std::atoi(value) != 0;
    }();
    surface.normalStrength =
        (!imported && normalMapsEnabled) ? renderer::materialNormalStrength(texId) : 0.0f;
    if (command.preset == static_cast<u32>(renderer::MaterialPreset::Water) && normalMapsEnabled) {
        surface.normalStrength = 1.0f;
    }
    surface.uvMeters = command.uvMeters > 0.01f ? command.uvMeters : 1.0f;
    surface.mipBias = imported ? 0.0f : renderer::materialMipBias(texId);
    // Per-material polygon offset, carried by the command. APEX_NOBIAS=1 turns
    // it off to compare a coplanar test scene with and without the offset.
    static const bool offsetEnabled = std::getenv("APEX_NOBIAS") == nullptr;
    surface.polygonOffsetFactor = offsetEnabled ? command.polygonOffsetFactor : 0.0f;
    surface.polygonOffsetUnits = offsetEnabled ? command.polygonOffsetUnits : 0.0f;

    // A baked closed mesh starts at vertex 0; a cached patch or an imported
    // primitive points at its own slice. Imported single-sided materials cull
    // back faces, imported double-sided materials keep both sides. APEX_NOCULL
    // turns the cull off: a scene that loses faces with it on has a winding
    // problem, not a culling problem.
    static const bool cullEnabled = std::getenv("APEX_NOCULL") == nullptr;
    if (imported) {
        draw.cull = cullEnabled && (command.flags & renderer::kRenderDoubleSided) == 0u;
    } else {
        draw.cull = cullEnabled && (command.flags & renderer::kRenderDoubleSided) == 0u &&
                    command.firstVertex == 0u &&
                    closedSolid(static_cast<renderer::MeshId>(command.mesh));
    }
    const Mat4 &model = *reinterpret_cast<const Mat4 *>(command.model);
    draw.affine = model.m[3] == 0.0f && model.m[7] == 0.0f && model.m[11] == 0.0f &&
                  model.m[15] == 1.0f;
    {
        const f32 dx = model.m[12] - job.camera.x;
        const f32 dy = model.m[13] - job.camera.y;
        const f32 dz = model.m[14] - job.camera.z;
        draw.sortDepth = dx * dx + dy * dy + dz * dz;
    }
    draw.texture = command.texture;
    draw.mipCount = renderer::kAtlasMipCount;
    draw.texelSize = 64.0f;
    draw.lodOffsetBits = 115 << 23;
    draw.normalMap = false;

    bool runtimeResolved = false;
    if (runtimeRequested && command.texture >= renderer::kRuntimeTextureBase &&
        job.textures != nullptr) {
        const u32 slot = command.texture - renderer::kRuntimeTextureBase;
        if (slot < job.textures->count && job.textures->items != nullptr) {
            const renderer::RuntimeTexture &rt = job.textures->items[slot];
            if (rt.pixels != nullptr && rt.mipCount > 0u) {
                const u32 count = rt.mipCount < renderer::kMaxRuntimeMips
                                      ? rt.mipCount
                                      : renderer::kMaxRuntimeMips;
                for (u32 level = 0; level < count; ++level) {
                    MipLevel &mip = draw.mips[level];
                    mip.base = rt.pixels + static_cast<usize>(rt.mipOffset[level]) * 4u;
                    mip.rowStride = rt.mipSize[level] * 4u;
                    mip.mask = rt.mipSize[level] - 1u;
                    mip.ts = static_cast<f32>(rt.mipSize[level]);
                }
                draw.mipCount = count;
                draw.texelSize = rt.texelSize;
                draw.lodOffsetBits = rt.lodOffsetBits;
                if (rt.normalPixels != nullptr && normalMapsEnabled) {
                    draw.normalMap = true;
                    surface.normalStrength = 1.0f;
                    for (u32 level = 0; level < count; ++level) {
                        MipLevel &nmip = draw.normalMips[level];
                        nmip.base = rt.normalPixels +
                                    static_cast<usize>(rt.mipOffset[level]) * 4u;
                        nmip.rowStride = rt.mipSize[level] * 4u;
                        nmip.mask = rt.mipSize[level] - 1u;
                        nmip.ts = static_cast<f32>(rt.mipSize[level]);
                    }
                }
                runtimeResolved = true;
            }
        }
    }

    if (!runtimeResolved && job.atlas != nullptr) {
        draw.normalMap = surface.normalStrength > 0.0f && job.atlas->normalPixels != nullptr;
        for (u32 level = 0; level < renderer::kAtlasMipCount; ++level) {
            const u32 levelAtlasSize = renderer::kAtlasSize >> level;
            const u32 levelTileSize = renderer::kTileSize >> level;
            const usize tileBase = static_cast<usize>((builtinTex / 4u) * levelTileSize) *
                                       levelAtlasSize +
                                   (builtinTex % 4u) * levelTileSize;
            MipLevel &mip = draw.mips[level];
            mip.base = job.atlas->pixels +
                       (static_cast<usize>(job.atlas->levelOffset[level]) + tileBase) * 4u;
            mip.rowStride = levelAtlasSize * 4u;
            mip.mask = levelTileSize - 1u;
            mip.ts = static_cast<f32>(levelTileSize);
            if (draw.normalMap) {
                MipLevel &nmip = draw.normalMips[level];
                nmip.base = job.atlas->normalPixels +
                            (static_cast<usize>(job.atlas->levelOffset[level]) + tileBase) * 4u;
                nmip.rowStride = levelAtlasSize * 4u;
                nmip.mask = levelTileSize - 1u;
                nmip.ts = static_cast<f32>(levelTileSize);
            }
        }
    }
}

// Shared geometry stage for one draw command: culling, vertex transform,
// six-plane clipping, projection and fan triangulation. The binning pass and
// the band fallback both call it, so they produce the same ScreenVertex values.
template <typename EmitFn>
void CpuRaster::emitCommandTriangles(const Job &job, const renderer::RenderCommand &command,
                                     const PreparedDraw &draw, u32 triBegin, u32 triEnd,
                                     EmitFn &&emit) noexcept
{
    const u32 base = command.firstVertex;
    const Mat4 mvp = *reinterpret_cast<const Mat4 *>(command.mvp);
    const Mat4 model = *reinterpret_cast<const Mat4 *>(command.model);
    const f32 nearClip = job.nearPlane > kNearW ? job.nearPlane : kNearW;
    const f32 farClip = job.farPlane;
    constexpr f32 kGuardBand = 8.0f;
    struct Plane {
        f32 x, y, z, w;
        f32 offset;
    };
    const Plane planes[6] = {
        {0.0f, 0.0f, 0.0f, 1.0f, -nearClip},  // near: w >= near
        {0.0f, 0.0f, 0.0f, -1.0f, farClip},   // far: w <= far
        {1.0f, 0.0f, 0.0f, kGuardBand, 0.0f},  // left
        {-1.0f, 0.0f, 0.0f, kGuardBand, 0.0f}, // right
        {0.0f, 1.0f, 0.0f, kGuardBand, 0.0f},  // bottom
        {0.0f, -1.0f, 0.0f, kGuardBand, 0.0f}, // top
    };
    auto planeDistance = [](const Plane &plane, const ClipVertex &v) noexcept {
        return plane.x * v.clip.x + plane.y * v.clip.y + plane.z * v.clip.z +
               plane.w * v.clip.w + plane.offset;
    };
    for (u32 t = triBegin; t < triEnd; ++t) {
        const u32 i = t * 3u;
        const u32 i0 = job.geometry->indices[command.firstIndex + i + 0] + base;
        const u32 i1 = job.geometry->indices[command.firstIndex + i + 1] + base;
        const u32 i2 = job.geometry->indices[command.firstIndex + i + 2] + base;
        const renderer::Vertex *v[3] = {&job.geometry->vertices[i0],
                                        &job.geometry->vertices[i1],
                                        &job.geometry->vertices[i2]};
        // World positions serve both the back-face test and the vertex stage.
        Vec3 worldPos[3];
        if (draw.affine) {
            for (u32 k = 0; k < 3; ++k) {
                worldPos[k] = xformPointAffine(model, v[k]->position);
            }
        } else {
            for (u32 k = 0; k < 3; ++k) {
                worldPos[k] = xformPoint(model, v[k]->position);
            }
        }
        if (draw.cull) {
            const Vec3 &p0 = worldPos[0];
            const Vec3 &p1 = worldPos[1];
            const Vec3 &p2 = worldPos[2];
            const Vec3 e1 = p1 - p0;
            const Vec3 e2 = p2 - p0;
            const Vec3 fn = cross(e1, e2);
            const f32 cx = (p0.x + p1.x + p2.x) * (1.0f / 3.0f);
            const f32 cy = (p0.y + p1.y + p2.y) * (1.0f / 3.0f);
            const f32 cz = (p0.z + p1.z + p2.z) * (1.0f / 3.0f);
            if (fn.x * (draw.surface.camera.x - cx) + fn.y * (draw.surface.camera.y - cy) +
                fn.z * (draw.surface.camera.z - cz) <= 0.0f) {
                continue;
            }
        }

        // ---- Vertex stage: transform and fog. Lighting waits for the pixel.
        ClipVertex input[3];
        for (u32 k = 0; k < 3; ++k) {
            const Vec4 clip = xform4(mvp, Vec4(v[k]->position.x, v[k]->position.y,
                                               v[k]->position.z, 1.0f));
            const Vec3 &worldPosition = worldPos[k];
            const Vec3 worldNormal = normalizeFast(xformVector(model, v[k]->normal));
            Vec3 worldTangent = xformVector(model, v[k]->tangent);
            const f32 tangentLen = fastSqrt(dot(worldTangent, worldTangent));
            if (tangentLen > 1e-6f) {
                worldTangent = worldTangent * (1.0f / tangentLen);
            } else {
                worldTangent = Vec3(1.0f, 0.0f, 0.0f);
            }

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
            out.tx = worldTangent.x;
            out.ty = worldTangent.y;
            out.tz = worldTangent.z;
            out.tangentSign = v[k]->tangentSign >= 0.0f ? 1.0f : -1.0f;
        }

        // Flat faces keep the triplanar object-space UVs.
        const f32 same01 = input[0].nx * input[1].nx + input[0].ny * input[1].ny +
                           input[0].nz * input[1].nz;
        const f32 same02 = input[0].nx * input[2].nx + input[0].ny * input[2].ny +
                           input[0].nz * input[2].nz;
        if ((command.flags & renderer::kRenderKeepUv) == 0u && same01 > 0.9999f &&
            same02 > 0.9999f) {
            const f32 meters = command.uvMeters > 0.01f ? command.uvMeters : 1.0f;
            const f32 invMeters = 1.0f / meters;
            const f32 ax = std::fabs(input[0].nx);
            const f32 ay = std::fabs(input[0].ny);
            const f32 az = std::fabs(input[0].nz);
            for (u32 k = 0; k < 3; ++k) {
                const Vec3 local = xformVector(model, v[k]->position);
                if (ax >= ay && ax >= az) {
                    input[k].u = local.z * invMeters;
                    input[k].v = local.y * invMeters;
                } else if (ay >= az) {
                    input[k].u = local.x * invMeters;
                    input[k].v = local.z * invMeters;
                } else {
                    input[k].u = local.x * invMeters;
                    input[k].v = local.y * invMeters;
                }
            }
        }

        // ---- Clip against the six planes of the view volume, with a guard band.
        ClipVertex polygon[16];
        polygon[0] = input[0];
        polygon[1] = input[1];
        polygon[2] = input[2];
        u32 polygonCount = 3;
        bool fullyInside = true;
        for (u32 k = 0; k < 3; ++k) {
            const Vec4 &c = input[k].clip;
            if (c.w < nearClip || c.w > farClip || c.x < -kGuardBand * c.w ||
                c.x > kGuardBand * c.w || c.y < -kGuardBand * c.w ||
                c.y > kGuardBand * c.w) {
                fullyInside = false;
                break;
            }
        }
        for (const Plane &plane : planes) {
            if (fullyInside) {
                break;
            }
            bool allInside = true;
            for (u32 k = 0; k < polygonCount; ++k) {
                if (planeDistance(plane, polygon[k]) < 0.0f) {
                    allInside = false;
                    break;
                }
            }
            if (allInside) {
                continue;
            }
            ClipVertex clipped[16];
            u32 clippedCount = 0;
            for (u32 k = 0; k < polygonCount; ++k) {
                const ClipVertex &a = polygon[k];
                const ClipVertex &b = polygon[(k + 1u) % polygonCount];
                const f32 da = planeDistance(plane, a);
                const f32 db = planeDistance(plane, b);
                const bool insideA = da >= 0.0f;
                const bool insideB = db >= 0.0f;
                if (insideA) {
                    clipped[clippedCount++] = a;
                }
                if (insideA != insideB) {
                    const f32 t = da / (da - db);
                    clipped[clippedCount++] = mixClip(a, b, t);
                }
            }
            polygonCount = clippedCount;
            if (polygonCount < 3) {
                break;
            }
            for (u32 k = 0; k < polygonCount; ++k) {
                polygon[k] = clipped[k];
            }
        }
        if (polygonCount < 3) {
            continue;
        }

        // ---- Project the resulting fan into screen space.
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
                // Snap to the 28.4 grid before the barycentric setup: coverage
                // and interpolation use the same coordinates, so a shared edge
                // is neither cracked nor shaded twice.
                out.x = std::floor(out.x * static_cast<f32>(kSubPixelScale)) /
                        static_cast<f32>(kSubPixelScale);
                out.y = std::floor(out.y * static_cast<f32>(kSubPixelScale)) /
                        static_cast<f32>(kSubPixelScale);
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
                out.tx = src[k]->tx * invW;
                out.ty = src[k]->ty * invW;
                out.tz = src[k]->tz * invW;
                out.tangentSign = src[k]->tangentSign;
            }
            emit(sv);
        }
    }
}

// Builds the whole frame's bin lists: one pass over the commands clips and
// projects each triangle, stores it once, and counts its tile coverage; a
// second pass fills the per-tile lists in submission order. Returns false when
// the command layout cannot be split (a Clear after a DrawIndexed) or an
// allocation fails, so the caller can fall back to the band path.
// Serial part of the tile binning: prepare each draw command's material state
// and record the command's triangle range in the submission-order stream. The
// triangle transform, clipping and binning themselves run in renderBinChunk on
// every worker.
bool CpuRaster::buildTileBins(Job &job) noexcept
{
    job.tileClear = false;
    const u32 drawCount = job.count;
    if (drawCount > preparedDrawCap_) {
        const u32 newCap = drawCount < 64u ? 64u : drawCount;
        PreparedDraw *grown = static_cast<PreparedDraw *>(
            std::realloc(preparedDraws_, static_cast<usize>(newCap) * sizeof(PreparedDraw)));
        if (grown == nullptr) {
            return false;
        }
        preparedDraws_ = grown;
        preparedDrawCap_ = newCap;
    }
    bool hasDraw = false;
    u32 totalTris = 0u;
    for (u32 ci = 0; ci < drawCount; ++ci) {
        const renderer::RenderCommand &command = job.commands[ci];
        switch (static_cast<renderer::CommandType>(command.type)) {
        case renderer::CommandType::Clear:
            if (hasDraw) {
                return false;
            }
            job.tileClear = true;
            break;
        case renderer::CommandType::DrawIndexed: {
            hasDraw = true;
            PreparedDraw &draw = preparedDraws_[ci];
            if (job.culledDraws != nullptr && job.culledDraws[ci] != 0u) {
                draw.triStart = totalTris;
                draw.triEnd = totalTris;
                break;
            }
            if (command.mesh >= renderer::kMeshCount) {
                draw.triStart = totalTris;
                draw.triEnd = totalTris;
                break;
            }
            const renderer::MeshRange &range = job.geometry->meshes[command.mesh];
            if (range.indexCount == 0u) {
                draw.triStart = totalTris;
                draw.triEnd = totalTris;
                break;
            }
            prepareDraw(job, command, draw);
            draw.drawIndex = ci;
            const u32 tris = command.indexCount / 3u;
            draw.triStart = totalTris;
            draw.triEnd = totalTris + tris;
            totalTris += tris;
            break;
        }
        case renderer::CommandType::SetPipeline:
        case renderer::CommandType::Present:
            break;
        }
    }
    job.binTotalTris = totalTris;
    job.tileCols = tileCols_;
    job.tileRows = tileRows_;
    job.tileCount = tileCount_;
    return true;
}

// One worker's slice of the binning pass: it transforms, clips and projects the
// triangles in its contiguous input range, stores them in its own prepared
// array and builds its local per-tile lists. No lock is taken and the result
// depends only on the slot boundaries, which are fixed functions of the input
// count and the band count.
void CpuRaster::renderBinChunk(const Job &job, u32 slot, u32 bands) noexcept
{
    if (slot > kMaxWorkers) {
        return;
    }
    const u32 total = job.binTotalTris;
    const u32 beginTri = static_cast<u32>((static_cast<u64>(total) * slot) / bands);
    const u32 endTri = static_cast<u32>((static_cast<u64>(total) * (slot + 1u)) / bands);
    u32 *localOffsets = slotBinOffsets_[slot];
    for (u32 t = 0; t < tileCount_; ++t) {
        localOffsets[t] = 0u;
    }
    PreparedTriangle *slotBuf = slotTris_[slot];
    u32 cap = slotTriCap_[slot];
    u32 triCount = 0u;
    u64 submitted = 0u;
    bool ok = true;
    auto pushTriangle = [&](u32 drawIndex, const ScreenVertex *sv) noexcept {
        ++submitted;
        const i32 x0 = static_cast<i32>(sv[0].x * static_cast<f32>(kSubPixelScale));
        const i32 y0 = static_cast<i32>(sv[0].y * static_cast<f32>(kSubPixelScale));
        const i32 x1 = static_cast<i32>(sv[1].x * static_cast<f32>(kSubPixelScale));
        const i32 y1 = static_cast<i32>(sv[1].y * static_cast<f32>(kSubPixelScale));
        const i32 x2 = static_cast<i32>(sv[2].x * static_cast<f32>(kSubPixelScale));
        const i32 y2 = static_cast<i32>(sv[2].y * static_cast<f32>(kSubPixelScale));
        if (edgeFunction(x0, y0, x1, y1, x2, y2) == 0) {
            return;
        }
        const i32 minX = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
        const i32 maxX = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
        const i32 minY = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
        const i32 maxY = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
        i32 pxMin = (minX >> kSubPixelBits) < 0 ? 0 : (minX >> kSubPixelBits);
        i32 pxMax = (maxX >> kSubPixelBits) >= static_cast<i32>(job.width)
                        ? static_cast<i32>(job.width) - 1
                        : (maxX >> kSubPixelBits);
        i32 pyMin = (minY >> kSubPixelBits) < 0 ? 0 : (minY >> kSubPixelBits);
        i32 pyMax = (maxY >> kSubPixelBits) >= static_cast<i32>(job.height)
                        ? static_cast<i32>(job.height) - 1
                        : (maxY >> kSubPixelBits);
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
        if (pxMin > pxMax || pyMin > pyMax) {
            return;
        }
        if (triCount >= cap) {
            const u32 newCap = cap == 0u ? 1024u : cap * 2u;
            PreparedTriangle *grown = static_cast<PreparedTriangle *>(
                std::realloc(slotBuf, static_cast<usize>(newCap) * sizeof(PreparedTriangle)));
            if (grown == nullptr) {
                ok = false;
                return;
            }
            slotBuf = grown;
            slotTris_[slot] = grown;
            slotTriCap_[slot] = newCap;
            cap = newCap;
        }
        PreparedTriangle &pt = slotBuf[triCount++];
        pt.v[0] = sv[0];
        pt.v[1] = sv[1];
        pt.v[2] = sv[2];
        pt.draw = drawIndex;
        pt.tileX0 = static_cast<u16>(pxMin / static_cast<i32>(kTileSize));
        pt.tileX1 = static_cast<u16>(pxMax / static_cast<i32>(kTileSize));
        pt.tileY0 = static_cast<u16>(pyMin / static_cast<i32>(kTileSize));
        pt.tileY1 = static_cast<u16>(pyMax / static_cast<i32>(kTileSize));
        for (u32 ty = pt.tileY0; ty <= pt.tileY1; ++ty) {
            for (u32 tx = pt.tileX0; tx <= pt.tileX1; ++tx) {
                ++localOffsets[ty * tileCols_ + tx];
            }
        }
    };
    if (beginTri < endTri) {
        for (u32 ci = 0; ci < job.count; ++ci) {
            const renderer::RenderCommand &command = job.commands[ci];
            if (static_cast<renderer::CommandType>(command.type) !=
                renderer::CommandType::DrawIndexed) {
                continue;
            }
            const PreparedDraw &draw = job.draws[ci];
            if (draw.triEnd <= beginTri || draw.triStart >= endTri ||
                draw.triEnd <= draw.triStart) {
                continue;
            }
            const u32 lo = draw.triStart > beginTri ? draw.triStart : beginTri;
            const u32 hi = draw.triEnd < endTri ? draw.triEnd : endTri;
            emitCommandTriangles(job, command, draw, lo - draw.triStart, hi - draw.triStart,
                                 [&](const ScreenVertex *sv) { pushTriangle(ci, sv); });
            if (!ok) {
                break;
            }
        }
    }
    bandTriangles_[slot] += submitted;
    if (!ok) {
        binOk_.store(false, std::memory_order_relaxed);
        return;
    }
    u32 totalEntries = 0u;
    for (u32 t = 0; t < tileCount_; ++t) {
        const u32 count = localOffsets[t];
        localOffsets[t] = totalEntries;
        totalEntries += count;
    }
    localOffsets[tileCount_] = totalEntries;
    if (totalEntries > slotBinEntryCap_[slot]) {
        u32 newCap = slotBinEntryCap_[slot] == 0u ? 4096u : slotBinEntryCap_[slot];
        while (newCap < totalEntries) {
            newCap *= 2u;
        }
        u32 *grown = static_cast<u32 *>(
            std::realloc(slotBinEntries_[slot], static_cast<usize>(newCap) * sizeof(u32)));
        if (grown == nullptr) {
            binOk_.store(false, std::memory_order_relaxed);
            return;
        }
        slotBinEntries_[slot] = grown;
        slotBinEntryCap_[slot] = newCap;
    }
    u32 *cursor = slotBinCursor_[slot];
    for (u32 t = 0; t < tileCount_; ++t) {
        cursor[t] = localOffsets[t];
    }
    const u32 encodedSlot = slot << 28;
    for (u32 i = 0; i < triCount; ++i) {
        const PreparedTriangle &pt = slotBuf[i];
        for (u32 ty = pt.tileY0; ty <= pt.tileY1; ++ty) {
            for (u32 tx = pt.tileX0; tx <= pt.tileX1; ++tx) {
                const u32 tile = ty * tileCols_ + tx;
                slotBinEntries_[slot][cursor[tile]++] = encodedSlot | i;
            }
        }
    }
}

// Merges the per-slot bin lists into the global tile lists in slot order. Since
// each slot owns a contiguous input range, the merged list of every tile is in
// submission order whatever the number of threads.
bool CpuRaster::finalizeTileBins(Job &job) noexcept
{
    if (!binOk_.load(std::memory_order_relaxed)) {
        return false;
    }
    const u32 bands = workerCount_ + 1u;
    for (u32 t = 0; t < tileCount_; ++t) {
        u32 total = 0u;
        for (u32 s = 0; s < bands; ++s) {
            const u32 *offs = slotBinOffsets_[s];
            total += offs[t + 1u] - offs[t];
        }
        binOffsets_[t] = total;
    }
    u32 totalEntries = 0u;
    for (u32 t = 0; t < tileCount_; ++t) {
        const u32 count = binOffsets_[t];
        binOffsets_[t] = totalEntries;
        totalEntries += count;
    }
    binOffsets_[tileCount_] = totalEntries;
    if (totalEntries > binEntryCap_) {
        u32 newCap = binEntryCap_ == 0u ? 16384u : binEntryCap_;
        while (newCap < totalEntries) {
            newCap *= 2u;
        }
        u32 *grown = static_cast<u32 *>(
            std::realloc(binEntries_, static_cast<usize>(newCap) * sizeof(u32)));
        if (grown == nullptr) {
            return false;
        }
        binEntries_ = grown;
        binEntryCap_ = newCap;
    }
    for (u32 t = 0; t < tileCount_; ++t) {
        binCursor_[t] = binOffsets_[t];
    }
    for (u32 s = 0; s < bands; ++s) {
        const u32 *offs = slotBinOffsets_[s];
        const u32 *entries = slotBinEntries_[s];
        for (u32 t = 0; t < tileCount_; ++t) {
            const u32 a = offs[t];
            const u32 b = offs[t + 1u];
            if (a < b) {
                std::memcpy(binEntries_ + binCursor_[t], entries + a,
                            static_cast<usize>(b - a) * sizeof(u32));
                binCursor_[t] += b - a;
            }
        }
    }
    // Deterministic blend order per tile: opaque draws keep submission order,
    // then alpha-blended draws run back-to-front by model distance, with the
    // command index and entry id as stable tie-breakers. std::sort allocates
    // nothing, so the frame stays allocation-free.
    for (u32 t = 0; t < tileCount_; ++t) {
        const u32 a = binOffsets_[t];
        const u32 b = binOffsets_[t + 1u];
        if (b - a < 2u) {
            continue;
        }
        std::sort(binEntries_ + a, binEntries_ + b, [&](u32 ea, u32 eb) noexcept {
            const PreparedTriangle &pa = slotTris_[ea >> 28][ea & 0x0FFFFFFFu];
            const PreparedTriangle &pb = slotTris_[eb >> 28][eb & 0x0FFFFFFFu];
            const PreparedDraw &da = job.draws[pa.draw];
            const PreparedDraw &db = job.draws[pb.draw];
            if (da.blend != db.blend) {
                return !da.blend;
            }
            if (da.blend) {
                if (da.sortDepth != db.sortDepth) {
                    return da.sortDepth > db.sortDepth;
                }
                if (da.drawIndex != db.drawIndex) {
                    return da.drawIndex < db.drawIndex;
                }
            } else if (da.drawIndex != db.drawIndex) {
                return da.drawIndex < db.drawIndex;
            }
            return ea < eb;
        });
    }
    // Heaviest tiles first: the dynamic queue then hands the long tiles out at
    // the start and keeps the tail small. The processing order does not change
    // any pixel, only the load balance between threads.
    for (u32 t = 0; t < tileCount_; ++t) {
        tileOrder_[t] = t;
    }
    std::sort(tileOrder_, tileOrder_ + tileCount_, [this](u32 a, u32 b) noexcept {
        const u32 ca = binOffsets_[a + 1u] - binOffsets_[a];
        const u32 cb = binOffsets_[b + 1u] - binOffsets_[b];
        return ca != cb ? ca > cb : a < b;
    });
    for (u32 s = 0; s < bands; ++s) {
        job.slotTris[s] = slotTris_[s];
    }
    job.binEntries = binEntries_;
    job.binOffsets = binOffsets_;
    job.tileOrder = tileOrder_;
    job.tileCols = tileCols_;
    job.tileRows = tileRows_;
    job.tileCount = tileCount_;
    return true;
}

void CpuRaster::renderBand(const Job &job, u32 band, u32 bands) noexcept
{
    if (job.pass == 3u) {
        if (job.shadow != nullptr) {
            for (u32 cascade = band; cascade < job.shadow->count; cascade += bands) {
                renderShadowMap(job, cascade);
            }
        }
        return;
    }
    u32 rows = job.height;
    if (job.pass == 4u || job.pass == 5u) {
        rows = job.aoHeight;
    } else if (job.pass >= 6u && job.pass <= 8u) {
        rows = job.qHeight;
    } else if (job.pass >= 9u && job.pass <= 11u) {
        rows = job.eHeight;
    }
    const u32 top = static_cast<u32>((static_cast<u64>(rows) * band) / bands);
    const u32 bottom = static_cast<u32>((static_cast<u64>(rows) * (band + 1u)) / bands);
    if (top >= bottom) {
        return;
    }
    if (job.pass == 2u) {
        msaaResolveBand(job, top, bottom);
        return;
    }
    const u32 blurRadius = job.bloomQuality <= 1u ? 1u : (job.bloomQuality == 2u ? 2u : 3u);
    switch (job.pass) {
    case 4u:
        ssaoComputeBand(job, top, bottom);
        return;
    case 5u:
        ssaoBlurBand(job, top, bottom);
        return;
    case 6u:
        bloomDownQuarterBand(job, top, bottom);
        return;
    case 7u:
        bloomBlurBand(job, job.bloomQ0, job.bloomQ1, job.qWidth, job.qHeight, top, bottom,
                      true, blurRadius);
        return;
    case 8u:
        bloomBlurBand(job, job.bloomQ1, job.bloomQ0, job.qWidth, job.qHeight, top, bottom,
                      false, blurRadius);
        return;
    case 9u:
        bloomDownEighthBand(job, top, bottom);
        return;
    case 10u:
        bloomBlurBand(job, job.bloomE0, job.bloomE1, job.eWidth, job.eHeight, top, bottom,
                      true, blurRadius);
        return;
    case 11u:
        bloomBlurBand(job, job.bloomE1, job.bloomE0, job.eWidth, job.eHeight, top, bottom,
                      false, blurRadius);
        return;
    case 12u:
        resolveBand(job, top, bottom);
        if (aa_ == AntiAliasing::Fxaa && job.debugView <= 2u) {
            fxaaInBand(job, band, static_cast<i32>(top), static_cast<i32>(bottom));
        }
        return;
    default:
        break;
    }

    for (u32 i = 0; i < job.count; ++i) {
        const renderer::RenderCommand &command = job.commands[i];
        switch (static_cast<renderer::CommandType>(command.type)) {
        case renderer::CommandType::Clear: {
            const i32 clearX0 = scissorX_;
            const i32 clearX1 = scissorX_ + scissorWidth_;
            const i32 clearTop = static_cast<i32>(top) < scissorY_ ? scissorY_
                                                                  : static_cast<i32>(top);
            const i32 clearBottom = static_cast<i32>(bottom) > scissorY_ + scissorHeight_
                                        ? scissorY_ + scissorHeight_
                                        : static_cast<i32>(bottom);
            clearRect(job, clearX0, clearX1, clearTop, clearBottom);
            for (i32 y = clearTop; y < clearBottom; ++y) {
                // No drawn span on this row yet.
                rowMinX_[static_cast<usize>(y)] = clearX1;
                rowMaxX_[static_cast<usize>(y)] = -1;
            }
            break;
        }
        case renderer::CommandType::DrawIndexed:
            if (job.culledDraws != nullptr && job.culledDraws[i] != 0u) {
                break;
            }
            drawIndexed(job, command, top, bottom, band);
            break;
        case renderer::CommandType::SetPipeline:
        case renderer::CommandType::Present:
            break;
        }
    }

    // Geometry only: the resolve/FXAA pass (12) runs after the optional
    // SSAO and bloom passes and the bands have finished drawing.
}

// Builds the tone table whenever the exposure changes: 1024 entries of ACES
// (Narkowicz) then the exact sRGB table, indexed by u = sqrt(y/(1+y)) where y
// is the exposed linear value. It runs outside the frame loop.
void CpuRaster::buildToneLut() noexcept
{
    for (u32 i = 0; i < 1024u; ++i) {
        if (i == 1023u) {
            toneLut_[i] = 255.0f;
            continue;
        }
        const f32 u = static_cast<f32>(i) * (1.0f / 1023.0f);
        const f32 u2 = u * u;
        const f32 y = u2 / (1.0f - u2);
        const f32 mapped = acesToneMap(y);
        const f32 scaled = clampf(mapped, 0.0f, 1.0f) * 1023.0f + 0.5f;
        toneLut_[i] = g_srgb.value[static_cast<u32>(scaled)];
    }
}

// Tone map and quantize one strip. Pixels still at the depth sentinel (0xFFFF
// for u16, FLT_MAX for f32) were never drawn: the clear already wrote their sky
// colour in the target.
// Each band resolves its own rows, so the work scales with the threads.
void CpuRaster::resolveBand(const Job &job, u32 top, u32 bottom) noexcept
{
    if (job.colorTarget == nullptr || job.color == nullptr || job.toneLut == nullptr) {
        return;
    }
    const i32 x0 = scissorX_;
    const i32 x1 = scissorX_ + scissorWidth_;
    i32 y0 = static_cast<i32>(top);
    i32 y1 = static_cast<i32>(bottom);
    if (y0 < scissorY_) {
        y0 = scissorY_;
    }
    if (y1 > scissorY_ + scissorHeight_) {
        y1 = scissorY_ + scissorHeight_;
    }
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    const f32 exposure = job.exposure;
    const f32 *lut = job.toneLut;
    const u32 debugView = job.debugView;
    const bool debugLinear = debugEncodeView(debugView);
    const bool mire = debugView == static_cast<u32>(DebugView::GradientMire);
    const bool debugDepth = debugView == static_cast<u32>(DebugView::Depth);
    const bool debugOverdraw = debugView == static_cast<u32>(DebugView::Overdraw);
    const bool ssao = job.ssaoActive && job.aoBlur != nullptr && job.aoWidth > 0u &&
                      job.aoHeight > 0u;
    const bool bloom = job.bloomActive && job.bloomQ0 != nullptr &&
                       job.bloomE0 != nullptr && job.qWidth > 0u && job.qHeight > 0u &&
                       job.eWidth > 0u && job.eHeight > 0u;
    const f32 invWidth = 1.0f / static_cast<f32>(job.width > 1u ? job.width - 1u : 1u);

    const usize plane = static_cast<usize>(job.width) * job.height;
    if (debugDepth || debugOverdraw) {
        const f32 nearD = job.nearPlane;
        const f32 depthMax = std::fmin(job.farPlane, 64.0f);
        const f32 depthDenom = depthMax > nearD + 1e-4f ? depthMax - nearD : 1.0f;
        for (i32 y = y0; y < y1; ++y) {
            const usize rowBase = static_cast<usize>(y) * job.width;
            const u16 *d16 = job.depth16 ? job.depthU16 + rowBase : nullptr;
            const f32 *d32 = job.depth16 ? nullptr : job.depthF32 + rowBase;
            const u16 *od = job.overdraw != nullptr ? job.overdraw + rowBase : nullptr;
            u32 *dst = job.colorTarget + rowBase;
            for (i32 x = x0; x < x1; ++x) {
                u32 R;
                u32 G;
                u32 B;
                if (debugDepth) {
                    bool valid = false;
                    f32 depth = 0.0f;
                    if (d16 != nullptr) {
                        const u16 raw = d16[x];
                        if (raw != 0xFFFFu) {
                            depth = nearD + (static_cast<f32>(raw) / kDepth16Max) *
                                                (job.farPlane - nearD);
                            valid = true;
                        }
                    } else if (d32[x] < kDepthClear) {
                        depth = d32[x];
                        valid = true;
                    }
                    const f32 t = valid ? clampf((depth - nearD) / depthDenom, 0.0f, 1.0f) : 0.0f;
                    const f32 dither = bayerOffset(static_cast<u32>(x), static_cast<u32>(y));
                    const u32 v = encodeSrgb(t, dither);
                    R = v;
                    G = v;
                    B = v;
                } else {
                    const u16 count = od != nullptr ? od[x] : 0u;
                    if (count == 0u) {
                        R = 12u;
                        G = 14u;
                        B = 22u;
                    } else if (count == 1u) {
                        R = 24u;
                        G = 70u;
                        B = 140u;
                    } else if (count == 2u) {
                        R = 24u;
                        G = 150u;
                        B = 180u;
                    } else if (count == 3u) {
                        R = 70u;
                        G = 190u;
                        B = 90u;
                    } else if (count == 4u) {
                        R = 225u;
                        G = 195u;
                        B = 60u;
                    } else if (count == 5u) {
                        R = 235u;
                        G = 95u;
                        B = 50u;
                    } else {
                        R = 240u;
                        G = 235u;
                        B = 235u;
                    }
                }
                dst[x] = (R << 16) | (G << 8) | B;
            }
        }
        return;
    }
    auto sampleAoAt = [&](i32 px, i32 py) noexcept -> f32 {
        if (!ssao) {
            return 1.0f;
        }
        const f32 aow = static_cast<f32>(job.aoWidth);
        const f32 aoh = static_cast<f32>(job.aoHeight);
        f32 u = (static_cast<f32>(px) + 0.5f) * aow / static_cast<f32>(job.width) - 0.5f;
        f32 v = (static_cast<f32>(py) + 0.5f) * aoh / static_cast<f32>(job.height) - 0.5f;
        u = clampf(u, 0.0f, aow > 1.0f ? aow - 1.0f : 0.0f);
        v = clampf(v, 0.0f, aoh > 1.0f ? aoh - 1.0f : 0.0f);
        const i32 x0i = static_cast<i32>(std::floor(u));
        const i32 y0i = static_cast<i32>(std::floor(v));
        const f32 fx = u - static_cast<f32>(x0i);
        const f32 fy = v - static_cast<f32>(y0i);
        const i32 x1i = x0i + 1 < static_cast<i32>(job.aoWidth) ? x0i + 1 : static_cast<i32>(job.aoWidth) - 1;
        const i32 y1i = y0i + 1 < static_cast<i32>(job.aoHeight) ? y0i + 1 : static_cast<i32>(job.aoHeight) - 1;
        const f32 a00 = job.aoBlur[static_cast<usize>(y0i) * job.aoWidth + static_cast<usize>(x0i)];
        const f32 a10 = job.aoBlur[static_cast<usize>(y0i) * job.aoWidth + static_cast<usize>(x1i)];
        const f32 a01 = job.aoBlur[static_cast<usize>(y1i) * job.aoWidth + static_cast<usize>(x0i)];
        const f32 a11 = job.aoBlur[static_cast<usize>(y1i) * job.aoWidth + static_cast<usize>(x1i)];
        const f32 top = a00 + (a10 - a00) * fx;
        const f32 bottom = a01 + (a11 - a01) * fx;
        return clampf(top + (bottom - top) * fy, 0.0f, 1.0f);
    };
    auto sampleBloomAt = [&](const f32 *buf, u32 bw, u32 bh, i32 px, i32 py,
                             f32 &rr, f32 &gg, f32 &bb) noexcept {
        rr = 0.0f;
        gg = 0.0f;
        bb = 0.0f;
        if (buf == nullptr || bw == 0u || bh == 0u) {
            return;
        }
        f32 u = (static_cast<f32>(px) + 0.5f) * static_cast<f32>(bw) /
                    static_cast<f32>(job.width) - 0.5f;
        f32 v = (static_cast<f32>(py) + 0.5f) * static_cast<f32>(bh) /
                    static_cast<f32>(job.height) - 0.5f;
        u = clampf(u, 0.0f, bw > 1u ? static_cast<f32>(bw - 1u) : 0.0f);
        v = clampf(v, 0.0f, bh > 1u ? static_cast<f32>(bh - 1u) : 0.0f);
        const i32 x0i = static_cast<i32>(std::floor(u));
        const i32 y0i = static_cast<i32>(std::floor(v));
        const f32 fx = u - static_cast<f32>(x0i);
        const f32 fy = v - static_cast<f32>(y0i);
        const i32 x1i = x0i + 1 < static_cast<i32>(bw) ? x0i + 1 : static_cast<i32>(bw) - 1;
        const i32 y1i = y0i + 1 < static_cast<i32>(bh) ? y0i + 1 : static_cast<i32>(bh) - 1;
        const usize i00 = (static_cast<usize>(y0i) * bw + static_cast<usize>(x0i)) * 3u;
        const usize i10 = (static_cast<usize>(y0i) * bw + static_cast<usize>(x1i)) * 3u;
        const usize i01 = (static_cast<usize>(y1i) * bw + static_cast<usize>(x0i)) * 3u;
        const usize i11 = (static_cast<usize>(y1i) * bw + static_cast<usize>(x1i)) * 3u;
        for (u32 c = 0; c < 3u; ++c) {
            const f32 top = buf[i00 + c] + (buf[i10 + c] - buf[i00 + c]) * fx;
            const f32 bottom = buf[i01 + c] + (buf[i11 + c] - buf[i01 + c]) * fx;
            const f32 value = top + (bottom - top) * fy;
            if (c == 0u) {
                rr = value;
            } else if (c == 1u) {
                gg = value;
            } else {
                bb = value;
            }
        }
    };
    for (i32 y = y0; y < y1; ++y) {
        const usize rowBase = static_cast<usize>(y) * job.width;
        const f32 *rowR = job.color + rowBase;
        const f32 *rowG = rowR + plane;
        const f32 *rowB = rowG + plane;
        const u16 *depthRow16 = job.depth16 ? job.depthU16 + rowBase : nullptr;
        const f32 *depthRow32 = job.depth16 ? nullptr : job.depthF32 + rowBase;
        auto untouched = [&](i32 x) noexcept {
            return depthRow16 != nullptr ? depthRow16[x] == 0xFFFFu
                                         : depthRow32[x] >= kDepthClear;
        };
        u32 *dst = job.colorTarget + rowBase;
        const bool darkRow = mire && y >= static_cast<i32>(job.height / 2u);
        i32 xa = x0;
        i32 xb = x1;
        if (!mire && !bloom) {
            const i32 rowMin = rowMinX_[static_cast<usize>(y)];
            const i32 rowMax = rowMaxX_[static_cast<usize>(y)];
            if (rowMax < rowMin) {
                continue;
            }
            if (rowMin > xa) {
                xa = rowMin;
            }
            if (rowMax + 1 < xb) {
                xb = rowMax + 1;
            }
            if (xa >= xb) {
                continue;
            }
        }
        if (mire || debugLinear) {
            for (i32 x = xa; x < xb; ++x) {
                if (!mire && untouched(x)) {
                    continue;
                }
                f32 r;
                f32 g;
                f32 b;
                if (mire) {
                    // Gradient mire: top half a full linear ramp, bottom half a
                    // very dark ramp (0 to 0.05) where banding shows first.
                    const f32 t = static_cast<f32>(x) * invWidth;
                    const f32 v = darkRow ? t * 0.05f : t;
                    r = v;
                    g = v;
                    b = v;
                } else {
                    r = rowR[x];
                    g = rowG[x];
                    b = rowB[x];
                }
                const f32 d = bayerOffset(static_cast<u32>(x), static_cast<u32>(y));
                if (debugLinear) {
                    // Raw HDR buffer through the exact sRGB table only: no
                    // tone map, so values above 1 clip visibly.
                    const u32 R = encodeSrgb(r * exposure, d);
                    const u32 G = encodeSrgb(g * exposure, d);
                    const u32 B = encodeSrgb(b * exposure, d);
                    dst[x] = (R << 16) | (G << 8) | B;
                } else {
                    dst[x] = resolvePixel(lut, r, g, b, exposure, d);
                }
            }
            continue;
        }
        if (ssao || bloom) {
            for (i32 x = xa; x < xb; ++x) {
                const bool undrawn = untouched(x);
                if (undrawn && !bloom) {
                    continue;
                }
                f32 r;
                f32 g;
                f32 b;
                if (undrawn) {
                    r = job.sky.x;
                    g = job.sky.y;
                    b = job.sky.z;
                } else {
                    r = rowR[x];
                    g = rowG[x];
                    b = rowB[x];
                    if (ssao) {
                        const f32 ao = sampleAoAt(x, y);
                        r *= ao;
                        g *= ao;
                        b *= ao;
                    }
                }
                if (bloom) {
                    f32 qr;
                    f32 qg;
                    f32 qb;
                    f32 er;
                    f32 eg;
                    f32 eb;
                    sampleBloomAt(job.bloomQ0, job.qWidth, job.qHeight, x, y, qr, qg, qb);
                    sampleBloomAt(job.bloomE0, job.eWidth, job.eHeight, x, y, er, eg, eb);
                    const f32 intensity = job.bloomIntensity;
                    r += (qr * 0.6f + er * 0.4f) * intensity;
                    g += (qg * 0.6f + eg * 0.4f) * intensity;
                    b += (qb * 0.6f + eb * 0.4f) * intensity;
                }
                dst[x] = resolvePixel(lut, r, g, b, exposure,
                                      bayerOffset(static_cast<u32>(x), static_cast<u32>(y)));
            }
            continue;
        }
#if defined(__SSE2__)
        // Four drawn pixels per iteration: tone map each channel plane four
        // lanes wide, quantize with the 4-pixel dither vector, pack, store.
        i32 x = xa;
        const __m128 zero = _mm_setzero_ps();
        const __m128 c255 = _mm_set1_ps(255.0f);
        while (x + 4 <= xb) {
            if (untouched(x) || untouched(x + 1) || untouched(x + 2) ||
                untouched(x + 3)) {
                break;
            }
            const __m128 er = toneEncode4(lut, _mm_loadu_ps(rowR + x), exposure);
            const __m128 eg = toneEncode4(lut, _mm_loadu_ps(rowG + x), exposure);
            const __m128 eb = toneEncode4(lut, _mm_loadu_ps(rowB + x), exposure);
            const __m128 d = _mm_set_ps(bayerOffset(static_cast<u32>(x + 3), static_cast<u32>(y)),
                                        bayerOffset(static_cast<u32>(x + 2), static_cast<u32>(y)),
                                        bayerOffset(static_cast<u32>(x + 1), static_cast<u32>(y)),
                                        bayerOffset(static_cast<u32>(x), static_cast<u32>(y)));
            const __m128 bias = _mm_add_ps(_mm_set1_ps(0.5f), d);
            const __m128i R = _mm_cvttps_epi32(
                _mm_max_ps(_mm_min_ps(_mm_add_ps(er, bias), c255), zero));
            const __m128i G = _mm_cvttps_epi32(
                _mm_max_ps(_mm_min_ps(_mm_add_ps(eg, bias), c255), zero));
            const __m128i B = _mm_cvttps_epi32(
                _mm_max_ps(_mm_min_ps(_mm_add_ps(eb, bias), c255), zero));
            const __m128i pixel = _mm_or_si128(
                _mm_or_si128(_mm_slli_epi32(R, 16), _mm_slli_epi32(G, 8)), B);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + x), pixel);
            x += 4;
        }
        for (; x < xb; ++x) {
            if (untouched(x)) {
                continue;
            }
            dst[x] = resolvePixel(lut, rowR[x], rowG[x], rowB[x], exposure,
                                  bayerOffset(static_cast<u32>(x), static_cast<u32>(y)));
        }
#else
        for (i32 x = xa; x < xb; ++x) {
            if (untouched(x)) {
                continue;
            }
            dst[x] = resolvePixel(lut, rowR[x], rowG[x], rowB[x], exposure,
                                  bayerOffset(static_cast<u32>(x), static_cast<u32>(y)));
        }
#endif
    }
}

namespace {

// Fast luma proxy: the green channel carries most of the perceived contrast
// and costs one shift and one mask per tap, which keeps the pass cheap.
[[maybe_unused]] inline i32 lumaInt(u32 pixel) noexcept
{
    return static_cast<i32>((pixel >> 8) & 0xFFu);
}

// Half blend of two packed RGB pixels, one byte per channel, no carry.
inline u32 avg2Swar(u32 a, u32 b) noexcept
{
    return (a & b) + (((a ^ b) & 0x00FEFEFEu) >> 1);
}

// One FXAA pixel from cached corner lumas: early out on flat blocks, else a
// three-tap blend along the edge tangent.
inline u32 fxaaPixel(const u16 *rowU, const u16 *rowD, const u32 *srcRow,
                     const u32 *pixU, const u32 *pixD, i32 x, i32 x0, i32 x1) noexcept
{
    const i32 xm = x > x0 ? x - 1 : x0;
    const i32 xp = x + 1 < x1 ? x + 1 : x1 - 1;
    const i32 lumaNW = rowU[xm];
    const i32 lumaNE = rowU[xp];
    const i32 lumaSW = rowD[xm];
    const i32 lumaSE = rowD[xp];
    const i32 d1 = lumaNW > lumaSE ? lumaNW - lumaSE : lumaSE - lumaNW;
    const i32 d2 = lumaNE > lumaSW ? lumaNE - lumaSW : lumaSW - lumaNE;
    if (d1 + d2 < 52) {
        return srcRow[x];
    }
    const i32 dirX = (lumaSW + lumaSE) - (lumaNW + lumaNE);
    const i32 dirY = (lumaNW + lumaSW) - (lumaNE + lumaSE);
    const i32 absX = dirX < 0 ? -dirX : dirX;
    const i32 absY = dirY < 0 ? -dirY : dirY;
    if (absX >= absY) {
        return avg2Swar(srcRow[x], avg2Swar(srcRow[xm], srcRow[xp]));
    }
    return avg2Swar(srcRow[x], avg2Swar(pixU[x], pixD[x]));
}

// Green channel of 8 pixels at once into the 16-bit luma row.
inline void fillLumaRow(u16 *dst, const u32 *src, i32 x0, i32 x1) noexcept
{
    i32 x = x0;
#if defined(__SSE2__)
    const __m128i mask = _mm_set1_epi32(0xFF);
    for (; x + 8 <= x1; x += 8) {
        const __m128i a = _mm_and_si128(
            _mm_srli_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(src + x)), 8),
            mask);
        const __m128i b = _mm_and_si128(
            _mm_srli_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(src + x + 4)), 8),
            mask);
        _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + x), _mm_packs_epi32(a, b));
    }
#endif
    for (; x < x1; ++x) {
        dst[x] = static_cast<u16>((src[x] >> 8) & 0xFFu);
    }
}

} // namespace

// Finishes FXAA for one band right after its resolve, inside the same parallel
// dispatch: every row whose two neighbours belong to the band reads the source
// frame safely. Rows on a band boundary wait for the main thread once all bands
// are complete.
void CpuRaster::fxaaInBand(const Job &job, u32 band, i32 bandTop, i32 bandBottom) noexcept
{
    if (job.target == nullptr || job.fxaaRows == nullptr || job.fxaaPix == nullptr ||
        job.fxaaStash == nullptr) {
        return;
    }
    const i32 x0 = scissorX_;
    const i32 x1 = x0 + scissorWidth_;
    const i32 sy0 = scissorY_;
    const i32 sy1 = sy0 + scissorHeight_;
    if (x0 >= x1) {
        return;
    }
    const u32 width = job.width;
    const usize rowBytes = static_cast<usize>(width) * sizeof(u32);
    // Stash the interior rows next to the band boundaries before this band
    // rewrites them: the main thread needs the originals for the boundary rows.
    if (bandTop > sy0 && bandTop < sy1 && bandTop + 1 < sy1) {
        std::memcpy(job.fxaaStash + (static_cast<usize>(band) * 2u + 0u) * width,
                    job.target + static_cast<usize>(bandTop + 1) * width, rowBytes);
    }
    if (bandBottom > sy0 && bandBottom < sy1 && bandBottom - 2 >= bandTop &&
        bandBottom - 2 >= sy0) {
        std::memcpy(job.fxaaStash + (static_cast<usize>(band) * 2u + 1u) * width,
                    job.target + static_cast<usize>(bandBottom - 2) * width, rowBytes);
    }
    const i32 yStart = bandTop > sy0 ? bandTop : sy0;
    const i32 yEnd = bandBottom < sy1 ? bandBottom : sy1;
    if (yStart >= yEnd) {
        return;
    }
    i32 safeStart = yStart;
    i32 safeEnd = yEnd;
    if (bandTop > sy0 && safeStart == bandTop) {
        ++safeStart;
    }
    if (bandBottom < sy1 && safeEnd == bandBottom) {
        --safeEnd;
    }
    if (safeStart >= safeEnd) {
        return;
    }
    bool anyDrawn = false;
    for (i32 y = safeStart; y < safeEnd; ++y) {
        if (rowMaxX_[static_cast<usize>(y)] >= rowMinX_[static_cast<usize>(y)]) {
            anyDrawn = true;
            break;
        }
    }
    if (!anyDrawn) {
        return;
    }
    fxaaBand(job, band, static_cast<u32>(safeStart), static_cast<u32>(safeEnd));
}

// FXAA on one drawn row, reading originals from the caller's row buffers and
// writing the blended span back to the target in place.
void CpuRaster::fxaaProcessRow(i32 y, const u32 *srcRow, u32 *dstRow, const u32 *pixU,
                               const u32 *pixD, u16 *rowU, u16 *rowD) noexcept
{
    const i32 x0 = scissorX_;
    const i32 x1 = x0 + scissorWidth_;
    const i32 rowLo = rowMinX_[static_cast<usize>(y)];
    const i32 rowHi = rowMaxX_[static_cast<usize>(y)];
    if (x0 >= x1 || rowHi < rowLo) {
        return;
    }
    i32 px0 = rowLo - 1 < x0 ? x0 : rowLo - 1;
    i32 px1 = rowHi + 1 >= x1 ? x1 : rowHi + 1;
    if (px0 >= px1) {
        return;
    }
    fillLumaRow(rowU, pixU, x0, x1);
    fillLumaRow(rowD, pixD, x0, x1);
    i32 x = px0;
    while (x < px1 && x < x0 + 1) {
        dstRow[x] = fxaaPixel(rowU, rowD, srcRow, pixU, pixD, x, x0, x1);
        ++x;
    }
#if defined(__SSE2__)
    // Eight pixels at a time: flat blocks are copied as-is, edge pixels are
    // blended along the edge tangent with byte averages.
    const __m128i threshold = _mm_set1_epi16(51);
    const __m128i zero = _mm_setzero_si128();
    const __m128i one = _mm_set1_epi16(1);
    while (x + 8 <= px1 && x + 9 <= x1) {
        const __m128i nw =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(rowU + x - 1));
        const __m128i ne =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(rowU + x + 1));
        const __m128i sw =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(rowD + x - 1));
        const __m128i se =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(rowD + x + 1));
        const __m128i df1 =
            _mm_sub_epi16(_mm_max_epi16(nw, se), _mm_min_epi16(nw, se));
        const __m128i df2 =
            _mm_sub_epi16(_mm_max_epi16(ne, sw), _mm_min_epi16(ne, sw));
        const __m128i edge = _mm_cmpgt_epi16(_mm_add_epi16(df1, df2), threshold);
        const __m128i c0 =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(srcRow + x));
        const __m128i c1 =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(srcRow + x + 4));
        if (_mm_movemask_epi8(edge) == 0) {
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dstRow + x), c0);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dstRow + x + 4), c1);
            x += 8;
            continue;
        }
        const __m128i dirX =
            _mm_sub_epi16(_mm_add_epi16(sw, se), _mm_add_epi16(nw, ne));
        const __m128i dirY =
            _mm_sub_epi16(_mm_add_epi16(nw, sw), _mm_add_epi16(ne, se));
        const __m128i absX = _mm_max_epi16(dirX, _mm_sub_epi16(zero, dirX));
        const __m128i absY = _mm_max_epi16(dirY, _mm_sub_epi16(zero, dirY));
        const __m128i horiz = _mm_cmpgt_epi16(_mm_add_epi16(absX, one), absY);
        const __m128i l0 =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(srcRow + x - 1));
        const __m128i l1 =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(srcRow + x + 3));
        const __m128i r0 =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(srcRow + x + 1));
        const __m128i r1 =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(srcRow + x + 5));
        const __m128i u0 =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(pixU + x));
        const __m128i u1 =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(pixU + x + 4));
        const __m128i dn0 =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(pixD + x));
        const __m128i dn1 =
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(pixD + x + 4));
        const __m128i h0 = _mm_avg_epu8(c0, _mm_avg_epu8(l0, r0));
        const __m128i h1 = _mm_avg_epu8(c1, _mm_avg_epu8(l1, r1));
        const __m128i v0 = _mm_avg_epu8(c0, _mm_avg_epu8(u0, dn0));
        const __m128i v1 = _mm_avg_epu8(c1, _mm_avg_epu8(u1, dn1));
        const __m128i hLo = _mm_unpacklo_epi16(horiz, horiz);
        const __m128i hHi = _mm_unpackhi_epi16(horiz, horiz);
        const __m128i b0 =
            _mm_or_si128(_mm_and_si128(hLo, h0), _mm_andnot_si128(hLo, v0));
        const __m128i b1 =
            _mm_or_si128(_mm_and_si128(hHi, h1), _mm_andnot_si128(hHi, v1));
        const __m128i eLo = _mm_unpacklo_epi16(edge, edge);
        const __m128i eHi = _mm_unpackhi_epi16(edge, edge);
        const __m128i out0 =
            _mm_or_si128(_mm_and_si128(eLo, b0), _mm_andnot_si128(eLo, c0));
        const __m128i out1 =
            _mm_or_si128(_mm_and_si128(eHi, b1), _mm_andnot_si128(eHi, c1));
        _mm_storeu_si128(reinterpret_cast<__m128i *>(dstRow + x), out0);
        _mm_storeu_si128(reinterpret_cast<__m128i *>(dstRow + x + 4), out1);
        x += 8;
    }
#endif
    for (; x < px1; ++x) {
        dstRow[x] = fxaaPixel(rowU, rowD, srcRow, pixU, pixD, x, x0, x1);
    }
}

// FXAA 3.11 style post-process on the tone-mapped 8-bit frame, in place: the
// band's own rows are copied into ring buffers so a row can be blended and
// written back without losing the original pixels its neighbours still need.
void CpuRaster::fxaaBand(const Job &job, u32 band, u32 top, u32 bottom) noexcept
{
    if (job.target == nullptr || job.fxaaRows == nullptr || job.fxaaPix == nullptr) {
        return;
    }
    const i32 x0 = scissorX_;
    const i32 x1 = x0 + scissorWidth_;
    const i32 sy0 = scissorY_;
    const i32 sy1 = sy0 + scissorHeight_;
    i32 y0 = static_cast<i32>(top) < sy0 ? sy0 : static_cast<i32>(top);
    i32 y1 = static_cast<i32>(bottom) > sy1 ? sy1 : static_cast<i32>(bottom);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    // Trim to the drawn rows plus one neighbour on each side: the sky rows
    // above and below need neither a row copy nor a luma read.
    i32 firstDrawn = y1;
    i32 lastDrawn = y0 - 1;
    for (i32 y = y0; y < y1; ++y) {
        if (rowMaxX_[static_cast<usize>(y)] >= rowMinX_[static_cast<usize>(y)]) {
            if (y < firstDrawn) {
                firstDrawn = y;
            }
            lastDrawn = y;
        }
    }
    if (firstDrawn > lastDrawn) {
        return;
    }
    if (firstDrawn - 1 > y0) {
        y0 = firstDrawn - 1;
    }
    if (lastDrawn + 1 < y1) {
        y1 = lastDrawn + 1;
    }
    const u32 width = job.width;
    const usize rowBytes = static_cast<usize>(width) * sizeof(u32);
    u32 *bufU = job.fxaaPix + static_cast<usize>(band) * 3u * width;
    u32 *bufC = bufU + width;
    u32 *bufD = bufC + width;
    auto loadOrig = [&](u32 *dst, i32 row) noexcept {
        if (row < sy0) {
            row = sy0;
        } else if (row >= sy1) {
            row = sy1 - 1;
        }
        std::memcpy(dst, job.target + static_cast<usize>(row) * width, rowBytes);
    };
    loadOrig(bufU, y0 - 1);
    loadOrig(bufC, y0);
    loadOrig(bufD, y0 + 1);
    u16 *rowU = job.fxaaRows + static_cast<usize>(band) * 2u * width;
    u16 *rowD = rowU + width;
    for (i32 y = y0; y < y1; ++y) {
        fxaaProcessRow(y, bufC, job.target + static_cast<usize>(y) * width, bufU, bufD,
                       rowU, rowD);
        if (y + 1 < y1) {
            u32 *reuse = bufU;
            bufU = bufC;
            bufC = bufD;
            bufD = reuse;
            loadOrig(bufD, y + 2);
        }
    }
}

// Resolves the MSAA samples of one band: average the tone-mapped colour of the
// 2 or 4 sub-pixel samples into the final target.
void CpuRaster::msaaResolveBand(const Job &job, u32 top, u32 bottom) noexcept
{
    if (job.msaaColor == nullptr || job.target == nullptr || job.samples < 2u) {
        return;
    }
    const i32 x0 = scissorX_;
    const i32 x1 = scissorX_ + scissorWidth_;
    const i32 sy0 = scissorY_;
    const i32 sy1 = scissorY_ + scissorHeight_;
    i32 y0 = static_cast<i32>(top) < sy0 ? sy0 : static_cast<i32>(top);
    i32 y1 = static_cast<i32>(bottom) > sy1 ? sy1 : static_cast<i32>(bottom);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    const u32 debugView = job.debugView;
    if (debugView == static_cast<u32>(DebugView::Depth) ||
        debugView == static_cast<u32>(DebugView::Overdraw)) {
        const bool debugDepth = debugView == static_cast<u32>(DebugView::Depth);
        const f32 nearD = job.nearPlane;
        const f32 depthMax = std::fmin(job.farPlane, 64.0f);
        const f32 depthDenom = depthMax > nearD + 1e-4f ? depthMax - nearD : 1.0f;
        for (i32 y = y0; y < y1; ++y) {
            const usize rowBase = static_cast<usize>(y) * job.width;
            const u16 *d16 = job.depth16 ? job.msaaDepthU16 + rowBase * job.samples : nullptr;
            const f32 *d32 = job.depth16 ? nullptr : job.msaaDepthF32 + rowBase * job.samples;
            const u16 *od = job.overdraw != nullptr ? job.overdraw + rowBase : nullptr;
            u32 *dst = job.target + rowBase;
            for (i32 x = x0; x < x1; ++x) {
                u32 R;
                u32 G;
                u32 B;
                if (debugDepth) {
                    bool valid = false;
                    f32 depth = 0.0f;
                    const usize idx = static_cast<usize>(x) * job.samples;
                    if (d16 != nullptr) {
                        const u16 raw = d16[idx];
                        if (raw != 0xFFFFu) {
                            depth = nearD + (static_cast<f32>(raw) / kDepth16Max) *
                                                (job.farPlane - nearD);
                            valid = true;
                        }
                    } else if (d32[idx] < kDepthClear) {
                        depth = d32[idx];
                        valid = true;
                    }
                    const f32 t = valid ? clampf((depth - nearD) / depthDenom, 0.0f, 1.0f) : 0.0f;
                    const f32 dither = bayerOffset(static_cast<u32>(x), static_cast<u32>(y));
                    const u32 v = encodeSrgb(t, dither);
                    R = v;
                    G = v;
                    B = v;
                } else {
                    const u16 count = od != nullptr ? od[x] : 0u;
                    if (count == 0u) {
                        R = 12u;
                        G = 14u;
                        B = 22u;
                    } else if (count == 1u) {
                        R = 24u;
                        G = 70u;
                        B = 140u;
                    } else if (count == 2u) {
                        R = 24u;
                        G = 150u;
                        B = 180u;
                    } else if (count == 3u) {
                        R = 70u;
                        G = 190u;
                        B = 90u;
                    } else if (count == 4u) {
                        R = 225u;
                        G = 195u;
                        B = 60u;
                    } else if (count == 5u) {
                        R = 235u;
                        G = 95u;
                        B = 50u;
                    } else {
                        R = 240u;
                        G = 235u;
                        B = 235u;
                    }
                }
                dst[x] = (R << 16) | (G << 8) | B;
            }
        }
        return;
    }
    const u32 shift = job.samples == 4u ? 2u : 1u;
    const u32 half = 1u << (shift - 1u);
    for (i32 y = y0; y < y1; ++y) {
        const usize rowBase = static_cast<usize>(y) * job.width;
        const u32 *src = job.msaaColor + rowBase * job.samples;
        u32 *dst = job.target + rowBase;
        for (i32 x = x0; x < x1; ++x) {
            const u32 *slot = src + static_cast<usize>(x) * job.samples;
            u32 r = 0;
            u32 g = 0;
            u32 b = 0;
            for (u32 si = 0; si < job.samples; ++si) {
                r += (slot[si] >> 16) & 0xFFu;
                g += (slot[si] >> 8) & 0xFFu;
                b += slot[si] & 0xFFu;
            }
            dst[x] = (((r + half) >> shift) << 16) | (((g + half) >> shift) << 8) |
                     ((b + half) >> shift);
        }
    }
}

void CpuRaster::drawIndexed(const Job &job, const renderer::RenderCommand &command,
                            u32 bandTop, u32 bandBottom, u32 band) noexcept
{
    if (command.mesh >= renderer::kMeshCount) {
        return;
    }
    const renderer::MeshRange &range = job.geometry->meshes[command.mesh];
    if (range.indexCount == 0) {
        return;
    }

    const Mat4 mvp = *reinterpret_cast<const Mat4 *>(command.mvp);
    const Mat4 model = *reinterpret_cast<const Mat4 *>(command.model);

    PreparedDraw draw;
    prepareDraw(job, command, draw);
    const Surface &surface = draw.surface;
    const bool cull = draw.cull;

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
        // never scanned. Use the geometric face normal, not one smooth vertex
        // normal: near a sphere silhouette the three vertex normals can differ
        // enough that testing only the first one eats visible triangles.
        if (cull) {
            const Vec3 p0 = transformPoint(model, v[0]->position);
            const Vec3 p1 = transformPoint(model, v[1]->position);
            const Vec3 p2 = transformPoint(model, v[2]->position);
            const Vec3 e1 = p1 - p0;
            const Vec3 e2 = p2 - p0;
            const Vec3 fn = cross(e1, e2);
            const f32 cx = (p0.x + p1.x + p2.x) * (1.0f / 3.0f);
            const f32 cy = (p0.y + p1.y + p2.y) * (1.0f / 3.0f);
            const f32 cz = (p0.z + p1.z + p2.z) * (1.0f / 3.0f);
            if (fn.x * (surface.camera.x - cx) + fn.y * (surface.camera.y - cy) +
                fn.z * (surface.camera.z - cz) <= 0.0f) {
                continue;
            }
        }

        // ---- Vertex stage: transform and fog. Lighting waits for the pixel.
        ClipVertex input[3];
        for (u32 k = 0; k < 3; ++k) {
            const Vec4 clip = transform(mvp, Vec4(v[k]->position.x, v[k]->position.y,
                                                  v[k]->position.z, 1.0f));
            const Vec3 worldPosition = transformPoint(model, v[k]->position);
            const Vec3 worldNormal = normalizeFast(transformVector(model, v[k]->normal));
            Vec3 worldTangent = transformVector(model, v[k]->tangent);
            const f32 tangentLen = fastSqrt(dot(worldTangent, worldTangent));
            if (tangentLen > 1e-6f) {
                worldTangent = worldTangent * (1.0f / tangentLen);
            } else {
                worldTangent = Vec3(1.0f, 0.0f, 0.0f);
            }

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
            out.tx = worldTangent.x;
            out.ty = worldTangent.y;
            out.tz = worldTangent.z;
            out.tangentSign = v[k]->tangentSign >= 0.0f ? 1.0f : -1.0f;
        }

        // Flat faces keep the triplanar object-space UVs. Lighting is still
        // evaluated per pixel: view direction, normal mapping and the GGX
        // highlight vary across even a flat face.
        const f32 same01 = input[0].nx * input[1].nx + input[0].ny * input[1].ny +
                           input[0].nz * input[1].nz;
        const f32 same02 = input[0].nx * input[2].nx + input[0].ny * input[2].ny +
                           input[0].nz * input[2].nz;
        if ((command.flags & renderer::kRenderKeepUv) == 0u && same01 > 0.9999f &&
            same02 > 0.9999f) {
            // Texture coordinates from the object position (rotated and scaled
            // to metres, without the translation): the texture stays glued to
            // the surface when the object drives or turns. Triplanar, per vertex.
            const f32 meters = command.uvMeters > 0.01f ? command.uvMeters : 1.0f;
            const f32 invMeters = 1.0f / meters;
            const f32 ax = std::fabs(input[0].nx);
            const f32 ay = std::fabs(input[0].ny);
            const f32 az = std::fabs(input[0].nz);
            for (u32 k = 0; k < 3; ++k) {
                const Vec3 local = transformVector(model, v[k]->position);
                if (ax >= ay && ax >= az) {
                    input[k].u = local.z * invMeters;
                    input[k].v = local.y * invMeters;
                } else if (ay >= az) {
                    input[k].u = local.x * invMeters;
                    input[k].v = local.z * invMeters;
                } else {
                    input[k].u = local.x * invMeters;
                    input[k].v = local.y * invMeters;
                }
            }
        }

        // ---- Clip against the six planes of the view volume, with a guard
        // band on the sides. A vertex far outside the screen would otherwise
        // overflow the 28.4 fixed-point coordinates, and a face beyond the far
        // plane would be rasterized only to be clamped in depth.
        struct Plane {
            f32 x, y, z, w;
            f32 offset;
        };
        constexpr f32 kGuardBand = 8.0f;
        // Near and far come from the camera, never from a fixed distance.
        const f32 nearClip = job.nearPlane > kNearW ? job.nearPlane : kNearW;
        const f32 farClip = job.farPlane;
        const Plane planes[6] = {
            {0.0f, 0.0f, 0.0f, 1.0f, -nearClip},  // near: w >= near
            {0.0f, 0.0f, 0.0f, -1.0f, farClip},   // far: w <= far
            {1.0f, 0.0f, 0.0f, kGuardBand, 0.0f},  // left
            {-1.0f, 0.0f, 0.0f, kGuardBand, 0.0f}, // right
            {0.0f, 1.0f, 0.0f, kGuardBand, 0.0f},  // bottom
            {0.0f, -1.0f, 0.0f, kGuardBand, 0.0f}, // top
        };
        auto planeDistance = [](const Plane &plane, const ClipVertex &v) noexcept {
            return plane.x * v.clip.x + plane.y * v.clip.y + plane.z * v.clip.z +
                   plane.w * v.clip.w + plane.offset;
        };

        ClipVertex polygon[16];
        polygon[0] = input[0];
        polygon[1] = input[1];
        polygon[2] = input[2];
        u32 polygonCount = 3;
        // Cheap inside test first: six compares per vertex instead of six dot
        // products per plane. Almost every triangle takes this path.
        bool fullyInside = true;
        for (u32 k = 0; k < 3; ++k) {
            const Vec4 &c = input[k].clip;
            if (c.w < nearClip || c.w > farClip || c.x < -kGuardBand * c.w ||
                c.x > kGuardBand * c.w || c.y < -kGuardBand * c.w ||
                c.y > kGuardBand * c.w) {
                fullyInside = false;
                break;
            }
        }
        for (const Plane &plane : planes) {
            if (fullyInside) {
                break;
            }
            // Fast path: almost every triangle is fully inside every plane, and
            // then the clip costs six dot products and no copy at all.
            bool allInside = true;
            for (u32 k = 0; k < polygonCount; ++k) {
                if (planeDistance(plane, polygon[k]) < 0.0f) {
                    allInside = false;
                    break;
                }
            }
            if (allInside) {
                continue;
            }
            ClipVertex clipped[16];
            u32 clippedCount = 0;
            for (u32 k = 0; k < polygonCount; ++k) {
                const ClipVertex &a = polygon[k];
                const ClipVertex &b = polygon[(k + 1u) % polygonCount];
                const f32 da = planeDistance(plane, a);
                const f32 db = planeDistance(plane, b);
                const bool insideA = da >= 0.0f;
                const bool insideB = db >= 0.0f;
                if (insideA) {
                    clipped[clippedCount++] = a;
                }
                if (insideA != insideB) {
                    const f32 t = da / (da - db);
                    clipped[clippedCount++] = mixClip(a, b, t);
                }
            }
            polygonCount = clippedCount;
            if (polygonCount < 3) {
                break;
            }
            for (u32 k = 0; k < polygonCount; ++k) {
                polygon[k] = clipped[k];
            }
        }
        if (polygonCount < 3) {
            continue;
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
                // Snap to the 28.4 grid before the barycentric setup: coverage
                // and interpolation then use the same coordinates, so a shared
                // edge is neither cracked nor shaded twice.
                out.x = std::floor(out.x * static_cast<f32>(kSubPixelScale)) /
                        static_cast<f32>(kSubPixelScale);
                out.y = std::floor(out.y * static_cast<f32>(kSubPixelScale)) /
                        static_cast<f32>(kSubPixelScale);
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
                out.tx = src[k]->tx * invW;
                out.ty = src[k]->ty * invW;
                out.tz = src[k]->tz * invW;
                out.tangentSign = src[k]->tangentSign;
            }
            bandPixels_[band] += rasterizeTriangle(sv, draw, job, std::numeric_limits<i32>::min(),
                                                   std::numeric_limits<i32>::max(),
                                                   static_cast<i32>(bandTop),
                                                   static_cast<i32>(bandBottom) - 1,
                                                   rowMinX_, rowMaxX_, 0);
            if (band == 0u) {
                ++bandTriangles_[0]; // the scene, counted once, not once per band
            }
        }
    }
}

u64 CpuRaster::rasterizeTriangle(const ScreenVertex in[3], const PreparedDraw &draw,
                                 const Job &job, i32 clipPxMin, i32 clipPxMax, i32 clipPyMin,
                                 i32 clipPyMax, i32 *rowMinBase, i32 *rowMaxBase,
                                 i32 rowYBase) noexcept
{
    const Vec3 skyColor = job.sky;
    const Surface &surface = draw.surface;
    const ScreenVertex *v[3] = {&in[0], &in[1], &in[2]};
    i32 x0 = static_cast<i32>(in[0].x * static_cast<f32>(kSubPixelScale));
    i32 y0 = static_cast<i32>(in[0].y * static_cast<f32>(kSubPixelScale));
    i32 x1 = static_cast<i32>(in[1].x * static_cast<f32>(kSubPixelScale));
    i32 y1 = static_cast<i32>(in[1].y * static_cast<f32>(kSubPixelScale));
    i32 x2 = static_cast<i32>(in[2].x * static_cast<f32>(kSubPixelScale));
    i32 y2 = static_cast<i32>(in[2].y * static_cast<f32>(kSubPixelScale));

    i64 area = edgeFunction(x0, y0, x1, y1, x2, y2);
    if (area == 0) {
        return 0u;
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
        const ScreenVertex *tv = v[1];
        v[1] = v[2];
        v[2] = tv;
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
    // Keep the scan inside the tile (or band) owned by this thread.
    if (pxMin < clipPxMin) {
        pxMin = clipPxMin;
    }
    if (pxMax > clipPxMax) {
        pxMax = clipPxMax;
    }
    if (pyMin < clipPyMin) {
        pyMin = clipPyMin;
    }
    if (pyMax > clipPyMax) {
        pyMax = clipPyMax;
    }
    if (pxMin > pxMax || pyMin > pyMax) {
        return 0u;
    }
    // Widen the drawn bounds of every row this triangle can touch. The row
    // range belongs to this tile (or band), so no lock is needed.
    for (i32 y = pyMin; y <= pyMax; ++y) {
        i32 &lo = rowMinBase[static_cast<usize>(y - rowYBase)];
        i32 &hi = rowMaxBase[static_cast<usize>(y - rowYBase)];
        if (pxMin < lo) {
            lo = pxMin;
        }
        if (pxMax > hi) {
            hi = pxMax;
        }
    }

    // Edge stepping: constant increment per pixel step, integers only.
    const i64 stepX0 = -static_cast<i64>(y2 - y1) * kSubPixelScale;
    const i64 stepX1 = -static_cast<i64>(y0 - y2) * kSubPixelScale;
    const i64 stepX2 = -static_cast<i64>(y1 - y0) * kSubPixelScale;

    const i32 sampleOffset = kSubPixelScale / 2;

    // ---- Scan setup. Flat faces (ground, walls, boxes, quads) take the integer
    // shade and carry most of the screen; curved faces pay for per-pixel Phong.
    // Both walk plane equations, so the pixel loop only adds.
    const f32 areaF = (v[1]->x - v[0]->x) * (v[2]->y - v[0]->y) -
                      (v[2]->x - v[0]->x) * (v[1]->y - v[0]->y);
    if (std::fabs(areaF) < 1e-6f) {
        return 0u;
    }
    const f32 invAreaF = fastRecip(areaF);
    // Gradient of each barycentric weight over one step of x and of y.
    const f32 kx0 = (v[1]->y - v[2]->y) * invAreaF;
    const f32 kx1 = (v[2]->y - v[0]->y) * invAreaF;
    const f32 kx2 = -(kx0 + kx1);
    const f32 ky0 = (v[2]->x - v[1]->x) * invAreaF;
    const f32 ky1 = (v[0]->x - v[2]->x) * invAreaF;
    const f32 ky2 = -(ky0 + ky1);

    // Barycentric weights at the centre of the first pixel of the span.
    const f32 firstX = static_cast<f32>(pxMin) + 0.5f;
    const f32 firstY = static_cast<f32>(pyMin) + 0.5f;
    const f32 l0 = ((v[1]->x - firstX) * (v[2]->y - firstY) -
                    (v[2]->x - firstX) * (v[1]->y - firstY)) * invAreaF;
    const f32 l1 = ((v[2]->x - firstX) * (v[0]->y - firstY) -
                    (v[0]->x - firstX) * (v[2]->y - firstY)) * invAreaF;
    const f32 l2 = 1.0f - l0 - l1;

    Span span;
    span.depthF32 = job.depthF32;
    span.depthU16 = job.depthU16;
    span.msaaColor = job.msaaColor;
    span.msaaDepthF32 = job.msaaDepthF32;
    span.msaaDepthU16 = job.msaaDepthU16;
    span.samples = job.samples;
    span.toneLut = job.toneLut;
    span.exposure = job.exposure;
    const u32 debugView = job.debugView;
    span.debugView = debugView;
    span.debugLinear = debugView == static_cast<u32>(DebugView::Linear);
    span.debugEncode = debugEncodeView(debugView);
    span.debugWire = debugView == static_cast<u32>(DebugView::Wireframe);
    span.debugOverdraw = debugView == static_cast<u32>(DebugView::Overdraw);
    span.overdraw = job.overdraw;
    span.simd = simdQuads_ && surface.alphaMode == 0u && surface.preset == 0u &&
                !surface.doubleSided;
    const usize plane = static_cast<usize>(job.width) * job.height;
    span.colorR = job.color;
    span.colorG = job.color + plane;
    span.colorB = job.color + plane * 2u;
    span.width = job.width;
    span.base = surface.base;
    span.camera = surface.camera;
    span.emissive = surface.emissive;
    span.roughness = surface.roughness;
    span.metallic = surface.metallic;
    span.normalStrength = surface.normalStrength;
    span.alphaMode = surface.alphaMode;
    span.alphaCutoff = surface.alphaCutoff;
    span.opacity = surface.opacity;
    span.preset = surface.preset;
    span.animTime = surface.animTime;
    span.doubleSided = surface.doubleSided;
    if (surface.preset == static_cast<u32>(renderer::MaterialPreset::Water)) {
        span.uvOffsetX = surface.animTime * 0.05f;
        span.uvOffsetY = surface.animTime * 0.08f;
        span.normalOffsetX = -surface.animTime * 0.11f;
        span.normalOffsetY = surface.animTime * 0.04f;
    }
    span.tangentSign = v[0]->tangentSign;
    span.lights = job.lights;
    span.shadow = job.shadow;
    span.skyLinear = skyColor;
    span.polyFactor = surface.polygonOffsetFactor;
    span.polyUnits = surface.polygonOffsetUnits;
    span.polyActive = span.polyFactor != 0.0f || span.polyUnits != 0.0f;
    span.diwAbsMax = std::fmax(std::fabs(span.diwX), std::fabs(span.diwY));
    span.depthUnitMeters = (job.farPlane - job.nearPlane) * (1.0f / 65535.0f);
    span.nearPlane = job.nearPlane;
    span.depth16Scale = (job.farPlane > job.nearPlane + 0.001f)
                            ? kDepth16Max / (job.farPlane - job.nearPlane)
                            : 1.0f;
    span.mipBias = surface.mipBias;
    span.mipBiasFix = static_cast<i32>(surface.mipBias * 65536.0f);
    span.maxAniso = job.maxAniso;

    // Fog follows the view depth, which is 1/(1/w): the two ends of the triangle
    // bound it. A face near the eye pays nothing for fog.
    // 1/w >= 1/70 means no fog at all, 1/w <= 1/200 means the 0.85 cap: the
    // two tests avoid a division for the near and far faces, most of them.
    auto fogAt = [](f32 invW) -> f32 {
        if (invW >= 0.0142857f) {
            return 0.0f;
        }
        if (invW <= 0.005f) {
            return 0.85f;
        }
        return (1.0f / invW - 70.0f) * (0.85f / 130.0f);
    };
    span.fogT = fogAt(v[0]->invW);
    span.fogVaries = span.fogT != fogAt(v[1]->invW) || span.fogT != fogAt(v[2]->invW);

    span.iw = l0 * v[0]->invW + l1 * v[1]->invW + l2 * v[2]->invW;
    span.u = l0 * v[0]->u + l1 * v[1]->u + l2 * v[2]->u;
    span.v = l0 * v[0]->v + l1 * v[1]->v + l2 * v[2]->v;
    span.nx = l0 * v[0]->nx + l1 * v[1]->nx + l2 * v[2]->nx;
    span.ny = l0 * v[0]->ny + l1 * v[1]->ny + l2 * v[2]->ny;
    span.nz = l0 * v[0]->nz + l1 * v[1]->nz + l2 * v[2]->nz;
    span.wx = l0 * v[0]->wx + l1 * v[1]->wx + l2 * v[2]->wx;
    span.wy = l0 * v[0]->wy + l1 * v[1]->wy + l2 * v[2]->wy;
    span.wz = l0 * v[0]->wz + l1 * v[1]->wz + l2 * v[2]->wz;
    span.tx = l0 * v[0]->tx + l1 * v[1]->tx + l2 * v[2]->tx;
    span.ty = l0 * v[0]->ty + l1 * v[1]->ty + l2 * v[2]->ty;
    span.tz = l0 * v[0]->tz + l1 * v[1]->tz + l2 * v[2]->tz;

    span.diwX = v[0]->invW * kx0 + v[1]->invW * kx1 + v[2]->invW * kx2;
    span.diwY = v[0]->invW * ky0 + v[1]->invW * ky1 + v[2]->invW * ky2;
    span.duX = v[0]->u * kx0 + v[1]->u * kx1 + v[2]->u * kx2;
    span.duY = v[0]->u * ky0 + v[1]->u * ky1 + v[2]->u * ky2;
    span.dvX = v[0]->v * kx0 + v[1]->v * kx1 + v[2]->v * kx2;
    span.dvY = v[0]->v * ky0 + v[1]->v * ky1 + v[2]->v * ky2;
    span.dnxX = v[0]->nx * kx0 + v[1]->nx * kx1 + v[2]->nx * kx2;
    span.dnxY = v[0]->nx * ky0 + v[1]->nx * ky1 + v[2]->nx * ky2;
    span.dnyX = v[0]->ny * kx0 + v[1]->ny * kx1 + v[2]->ny * kx2;
    span.dnyY = v[0]->ny * ky0 + v[1]->ny * ky1 + v[2]->ny * ky2;
    span.dnzX = v[0]->nz * kx0 + v[1]->nz * kx1 + v[2]->nz * kx2;
    span.dnzY = v[0]->nz * ky0 + v[1]->nz * ky1 + v[2]->nz * ky2;
    span.dwxX = v[0]->wx * kx0 + v[1]->wx * kx1 + v[2]->wx * kx2;
    span.dwxY = v[0]->wx * ky0 + v[1]->wx * ky1 + v[2]->wx * ky2;
    span.dwyX = v[0]->wy * kx0 + v[1]->wy * kx1 + v[2]->wy * kx2;
    span.dwyY = v[0]->wy * ky0 + v[1]->wy * ky1 + v[2]->wy * ky2;
    span.dwzX = v[0]->wz * kx0 + v[1]->wz * kx1 + v[2]->wz * kx2;
    span.dwzY = v[0]->wz * ky0 + v[1]->wz * ky1 + v[2]->wz * ky2;
    span.dtxX = v[0]->tx * kx0 + v[1]->tx * kx1 + v[2]->tx * kx2;
    span.dtxY = v[0]->tx * ky0 + v[1]->tx * ky1 + v[2]->tx * ky2;
    span.dtyX = v[0]->ty * kx0 + v[1]->ty * kx1 + v[2]->ty * kx2;
    span.dtyY = v[0]->ty * ky0 + v[1]->ty * ky1 + v[2]->ty * ky2;
    span.dtzX = v[0]->tz * kx0 + v[1]->tz * kx1 + v[2]->tz * kx2;
    span.dtzY = v[0]->tz * ky0 + v[1]->tz * ky1 + v[2]->tz * ky2;
    span.duv4[0] = span.duX;
    span.duv4[1] = span.dvX;
    span.duv4[2] = span.duY;
    span.duv4[3] = span.dvY;
    span.diw4[0] = span.diwX;
    span.diw4[1] = span.diwX;
    span.diw4[2] = span.diwY;
    span.diw4[3] = span.diwY;

    // The mip levels were prepared once per command by prepareDraw.
    span.mips = draw.mips;
    span.normalMips = draw.normalMips;
    span.normalMap = draw.normalMap;
    span.mipCount = draw.mipCount;
    span.texelSize = draw.texelSize;
    span.lodOffsetBits = draw.lodOffsetBits;

    const i32 sampleX = pxMin * kSubPixelScale + sampleOffset;
    const i32 sampleY = pyMin * kSubPixelScale + sampleOffset;
    span.w0 = edgeFunction(x1, y1, x2, y2, sampleX, sampleY);
    span.w1 = edgeFunction(x2, y2, x0, y0, sampleX, sampleY);
    span.w2 = edgeFunction(x0, y0, x1, y1, sampleX, sampleY);
    // Top-left fill rule: a pixel exactly on a shared edge belongs to one
    // triangle only. An edge that is neither top nor left rejects its boundary,
    // so two triangles of a mesh never shade the same pixel twice.
    auto topLeft = [](i32 ax, i32 ay, i32 bx, i32 by) noexcept {
        return by > ay || (by == ay && bx > ax);
    };
    if (!topLeft(x1, y1, x2, y2)) {
        span.w0 -= 1;
    }
    if (!topLeft(x2, y2, x0, y0)) {
        span.w1 -= 1;
    }
    if (!topLeft(x0, y0, x1, y1)) {
        span.w2 -= 1;
    }
    span.sx0 = stepX0;
    span.sx1 = stepX1;
    span.sx2 = stepX2;
    span.sy0 = static_cast<i64>(x2 - x1) * kSubPixelScale;
    span.sy1 = static_cast<i64>(x0 - x2) * kSubPixelScale;
    span.sy2 = static_cast<i64>(x1 - x0) * kSubPixelScale;
    auto invEdgeScale = [](i64 sx, i64 sy) noexcept -> f32 {
        const f32 fx = static_cast<f32>(sx);
        const f32 fy = static_cast<f32>(sy);
        const f32 denom = std::sqrt(fx * fx + fy * fy);
        return denom > 1e-6f ? 1.0f / denom : 0.0f;
    };
    span.invEdge0 = invEdgeScale(span.sx0, span.sy0);
    span.invEdge1 = invEdgeScale(span.sx1, span.sy1);
    span.invEdge2 = invEdgeScale(span.sx2, span.sy2);
    span.pxMin = pxMin;
    span.pxMax = pxMax;
    span.pyMin = pyMin;
    span.pyMax = pyMax;

    if (job.samples > 1u) {
        return job.depth16 ? rasterizeSpan<true, true>(span)
                           : rasterizeSpan<false, true>(span);
    }
    return job.depth16 ? rasterizeSpan<true, false>(span)
                       : rasterizeSpan<false, false>(span);
}

// ---- Portable 2D overlay ----------------------------------------------------
// Straight-alpha 0x00RRGGBB compositing into the back buffer. The UI and the
// legacy HUD helpers share these routines, so no overlay path depends on GDI
// or on the window layer.
namespace overlay {

// Straight alpha: dst and src are 0x00RRGGBB, alpha is 0..255.
u32 blendRgb(u32 dst, u32 src, u32 alpha) noexcept
{
    if (alpha == 0u) {
        return dst;
    }
    if (alpha >= 255u) {
        return src & 0x00FFFFFFu;
    }
    const u32 inv = 255u - alpha;
    const u32 dr = (dst >> 16) & 0xFFu;
    const u32 dg = (dst >> 8) & 0xFFu;
    const u32 db = dst & 0xFFu;
    const u32 sr = (src >> 16) & 0xFFu;
    const u32 sg = (src >> 8) & 0xFFu;
    const u32 sb = src & 0xFFu;
    const u32 r = (sr * alpha + dr * inv + 127u) / 255u;
    const u32 g = (sg * alpha + dg * inv + 127u) / 255u;
    const u32 b = (sb * alpha + db * inv + 127u) / 255u;
    return (r << 16) | (g << 8) | b;
}

void fillRect(u32 *target, u32 width, u32 height, const Clip &clip, f32 x, f32 y, f32 w,
              f32 h, u32 rgb, u32 alpha) noexcept
{
    if (target == nullptr || w <= 0.0f || h <= 0.0f || alpha == 0u) {
        return;
    }
    i32 x0 = static_cast<i32>(std::floor(x));
    i32 y0 = static_cast<i32>(std::floor(y));
    i32 x1 = static_cast<i32>(std::ceil(x + w));
    i32 y1 = static_cast<i32>(std::ceil(y + h));
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > static_cast<i32>(width)) {
        x1 = static_cast<i32>(width);
    }
    if (y1 > static_cast<i32>(height)) {
        y1 = static_cast<i32>(height);
    }
    const i32 cx0 = clip.x > x0 ? clip.x : x0;
    const i32 cy0 = clip.y > y0 ? clip.y : y0;
    const i32 cx1 = clip.x + clip.w < x1 ? clip.x + clip.w : x1;
    const i32 cy1 = clip.y + clip.h < y1 ? clip.y + clip.h : y1;
    if (cx0 >= cx1 || cy0 >= cy1) {
        return;
    }
    const u32 color = rgb & 0x00FFFFFFu;
    for (i32 py = cy0; py < cy1; ++py) {
        u32 *row = target + static_cast<usize>(py) * width;
        if (alpha >= 255u) {
            for (i32 px = cx0; px < cx1; ++px) {
                row[px] = color;
            }
        } else {
            for (i32 px = cx0; px < cx1; ++px) {
                row[px] = blendRgb(row[px], color, alpha);
            }
        }
    }
}

void fillRoundedRect(u32 *target, u32 width, u32 height, const Clip &clip, f32 x, f32 y,
                     f32 w, f32 h, f32 radius, u32 fillRgb, u32 fillAlpha, u32 borderRgb,
                     u32 borderAlpha, f32 borderWidth) noexcept
{
    if (target == nullptr || w <= 0.0f || h <= 0.0f ||
        ((fillAlpha == 0u) && (borderAlpha == 0u || borderWidth <= 0.0f))) {
        return;
    }
    if (radius < 0.0f) {
        radius = 0.0f;
    }
    const f32 maxRadius = (w < h ? w : h) * 0.5f;
    if (radius > maxRadius) {
        radius = maxRadius;
    }
    const f32 cx = x + w * 0.5f;
    const f32 cy = y + h * 0.5f;
    const f32 hx = w * 0.5f - radius;
    const f32 hy = h * 0.5f - radius;
    i32 px0 = static_cast<i32>(std::floor(x));
    i32 py0 = static_cast<i32>(std::floor(y));
    i32 px1 = static_cast<i32>(std::ceil(x + w));
    i32 py1 = static_cast<i32>(std::ceil(y + h));
    if (px0 < 0) {
        px0 = 0;
    }
    if (py0 < 0) {
        py0 = 0;
    }
    if (px1 > static_cast<i32>(width)) {
        px1 = static_cast<i32>(width);
    }
    if (py1 > static_cast<i32>(height)) {
        py1 = static_cast<i32>(height);
    }
    const i32 cx0 = clip.x > px0 ? clip.x : px0;
    const i32 cy0 = clip.y > py0 ? clip.y : py0;
    const i32 cx1 = clip.x + clip.w < px1 ? clip.x + clip.w : px1;
    const i32 cy1 = clip.y + clip.h < py1 ? clip.y + clip.h : py1;
    if (cx0 >= cx1 || cy0 >= cy1) {
        return;
    }
    const u32 fill = fillRgb & 0x00FFFFFFu;
    const u32 border = borderRgb & 0x00FFFFFFu;
    const bool hasFill = fillAlpha != 0u;
    const bool hasBorder = borderAlpha != 0u && borderWidth > 0.0f;
    for (i32 py = cy0; py < cy1; ++py) {
        u32 *row = target + static_cast<usize>(py) * width;
        const f32 ly = (static_cast<f32>(py) + 0.5f) - cy;
        for (i32 px = cx0; px < cx1; ++px) {
            const f32 lx = (static_cast<f32>(px) + 0.5f) - cx;
            const f32 qx = std::fabs(lx) - hx;
            const f32 qy = std::fabs(ly) - hy;
            const f32 ox = qx > 0.0f ? qx : 0.0f;
            const f32 oy = qy > 0.0f ? qy : 0.0f;
            const f32 outside = std::sqrt(ox * ox + oy * oy);
            const f32 inner = qx > qy ? qx : qy;
            const f32 d = outside + (inner < 0.0f ? inner : 0.0f) - radius;
            const f32 outerCov = clampf(0.5f - d, 0.0f, 1.0f);
            if (outerCov <= 0.0f) {
                continue;
            }
            u32 dst = row[px];
            if (hasFill) {
                const u32 a = static_cast<u32>(outerCov * static_cast<f32>(fillAlpha) + 0.5f);
                if (a >= 255u) {
                    dst = fill;
                } else if (a > 0u) {
                    dst = blendRgb(dst, fill, a);
                }
            }
            if (hasBorder) {
                const f32 innerD = d + borderWidth;
                const f32 innerCov = clampf(0.5f - innerD, 0.0f, 1.0f);
                const f32 ringCov = outerCov - innerCov;
                if (ringCov > 0.0f) {
                    const u32 a = static_cast<u32>(ringCov * static_cast<f32>(borderAlpha) + 0.5f);
                    if (a >= 255u) {
                        dst = border;
                    } else if (a > 0u) {
                        dst = blendRgb(dst, border, a);
                    }
                }
            }
            row[px] = dst;
        }
    }
}

void fillCircle(u32 *target, u32 width, u32 height, const Clip &clip, f32 cx, f32 cy,
                f32 radius, u32 rgb, u32 alpha) noexcept
{
    if (target == nullptr || radius <= 0.0f || alpha == 0u) {
        return;
    }
    const f32 x0f = cx - radius;
    const f32 y0f = cy - radius;
    i32 x0 = static_cast<i32>(std::floor(x0f));
    i32 y0 = static_cast<i32>(std::floor(y0f));
    i32 x1 = static_cast<i32>(std::ceil(cx + radius));
    i32 y1 = static_cast<i32>(std::ceil(cy + radius));
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > static_cast<i32>(width)) {
        x1 = static_cast<i32>(width);
    }
    if (y1 > static_cast<i32>(height)) {
        y1 = static_cast<i32>(height);
    }
    if (clip.x > x0) {
        x0 = clip.x;
    }
    if (clip.y > y0) {
        y0 = clip.y;
    }
    if (clip.x + clip.w < x1) {
        x1 = clip.x + clip.w;
    }
    if (clip.y + clip.h < y1) {
        y1 = clip.y + clip.h;
    }
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    const u32 color = rgb & 0x00FFFFFFu;
    for (i32 py = y0; py < y1; ++py) {
        u32 *row = target + static_cast<usize>(py) * width;
        const f32 dy = (static_cast<f32>(py) + 0.5f) - cy;
        for (i32 px = x0; px < x1; ++px) {
            const f32 dx = (static_cast<f32>(px) + 0.5f) - cx;
            const f32 dist = std::sqrt(dx * dx + dy * dy);
            const f32 cov = clampf(0.5f + (radius - dist), 0.0f, 1.0f);
            if (cov <= 0.0f) {
                continue;
            }
            const u32 a = static_cast<u32>(cov * static_cast<f32>(alpha) + 0.5f);
            if (a >= 255u) {
                row[px] = color;
            } else if (a > 0u) {
                row[px] = blendRgb(row[px], color, a);
            }
        }
    }
}

void fillSegment(u32 *target, u32 width, u32 height, const Clip &clip, f32 x0, f32 y0,
                 f32 x1, f32 y1, f32 thickness, u32 rgb, u32 alpha) noexcept
{
    if (target == nullptr || thickness <= 0.0f || alpha == 0u) {
        return;
    }
    const f32 half = thickness * 0.5f;
    i32 px0 = static_cast<i32>(std::floor((x0 < x1 ? x0 : x1) - half));
    i32 py0 = static_cast<i32>(std::floor((y0 < y1 ? y0 : y1) - half));
    i32 px1 = static_cast<i32>(std::ceil((x0 > x1 ? x0 : x1) + half));
    i32 py1 = static_cast<i32>(std::ceil((y0 > y1 ? y0 : y1) + half));
    if (px0 < 0) {
        px0 = 0;
    }
    if (py0 < 0) {
        py0 = 0;
    }
    if (px1 > static_cast<i32>(width)) {
        px1 = static_cast<i32>(width);
    }
    if (py1 > static_cast<i32>(height)) {
        py1 = static_cast<i32>(height);
    }
    if (clip.x > px0) {
        px0 = clip.x;
    }
    if (clip.y > py0) {
        py0 = clip.y;
    }
    if (clip.x + clip.w < px1) {
        px1 = clip.x + clip.w;
    }
    if (clip.y + clip.h < py1) {
        py1 = clip.y + clip.h;
    }
    if (px0 >= px1 || py0 >= py1) {
        return;
    }
    const f32 dx = x1 - x0;
    const f32 dy = y1 - y0;
    const f32 lenSq = dx * dx + dy * dy;
    const u32 color = rgb & 0x00FFFFFFu;
    for (i32 py = py0; py < py1; ++py) {
        u32 *row = target + static_cast<usize>(py) * width;
        for (i32 px = px0; px < px1; ++px) {
            const f32 fx = (static_cast<f32>(px) + 0.5f) - x0;
            const f32 fy = (static_cast<f32>(py) + 0.5f) - y0;
            f32 t = lenSq > 1e-6f ? (fx * dx + fy * dy) / lenSq : 0.0f;
            t = clampf(t, 0.0f, 1.0f);
            const f32 qx = fx - dx * t;
            const f32 qy = fy - dy * t;
            const f32 dist = std::sqrt(qx * qx + qy * qy);
            const f32 cov = clampf(0.5f + (half - dist), 0.0f, 1.0f);
            if (cov <= 0.0f) {
                continue;
            }
            const u32 a = static_cast<u32>(cov * static_cast<f32>(alpha) + 0.5f);
            if (a >= 255u) {
                row[px] = color;
            } else if (a > 0u) {
                row[px] = blendRgb(row[px], color, a);
            }
        }
    }
}

void drawSdfGlyph(u32 *target, u32 width, u32 height, const Clip &clip, f32 x0, f32 y0,
                  f32 x1, f32 y1, const u8 *atlas, u32 atlasWidth, u32 atlasHeight,
                  u32 cellX, u32 cellY, u32 cellW, u32 cellH, f32 spread, f32 scale,
                  u32 rgb, u32 alpha, bool bold) noexcept
{
    if (target == nullptr || atlas == nullptr || atlasWidth == 0u || atlasHeight == 0u ||
        cellW == 0u || cellH == 0u || alpha == 0u || x1 <= x0 || y1 <= y0) {
        return;
    }
    if (cellX + cellW > atlasWidth || cellY + cellH > atlasHeight) {
        return;
    }
    i32 px0 = static_cast<i32>(std::floor(x0));
    i32 py0 = static_cast<i32>(std::floor(y0));
    i32 px1 = static_cast<i32>(std::ceil(x1));
    i32 py1 = static_cast<i32>(std::ceil(y1));
    if (px0 < 0) {
        px0 = 0;
    }
    if (py0 < 0) {
        py0 = 0;
    }
    if (px1 > static_cast<i32>(width)) {
        px1 = static_cast<i32>(width);
    }
    if (py1 > static_cast<i32>(height)) {
        py1 = static_cast<i32>(height);
    }
    if (clip.x > px0) {
        px0 = clip.x;
    }
    if (clip.y > py0) {
        py0 = clip.y;
    }
    if (clip.x + clip.w < px1) {
        px1 = clip.x + clip.w;
    }
    if (clip.y + clip.h < py1) {
        py1 = clip.y + clip.h;
    }
    if (px0 >= px1 || py0 >= py1) {
        return;
    }
    const f32 invW = static_cast<f32>(cellW) / (x1 - x0);
    const f32 invH = static_cast<f32>(cellH) / (y1 - y0);
    const u32 color = rgb & 0x00FFFFFFu;
    const f32 bias = bold ? 0.55f : 0.0f;
    for (i32 py = py0; py < py1; ++py) {
        u32 *row = target + static_cast<usize>(py) * width;
        const f32 v = ((static_cast<f32>(py) + 0.5f) - y0) * invH - 0.5f;
        i32 iy = static_cast<i32>(std::floor(v));
        f32 fy = v - static_cast<f32>(iy);
        if (iy < 0) {
            iy = 0;
            fy = 0.0f;
        }
        i32 iy1 = iy + 1;
        if (iy1 >= static_cast<i32>(cellH)) {
            iy1 = static_cast<i32>(cellH) - 1;
        }
        const u8 *atlasRow0 = atlas + static_cast<usize>(cellY + static_cast<u32>(iy)) * atlasWidth + cellX;
        const u8 *atlasRow1 = atlas + static_cast<usize>(cellY + static_cast<u32>(iy1)) * atlasWidth + cellX;
        for (i32 px = px0; px < px1; ++px) {
            const f32 u = ((static_cast<f32>(px) + 0.5f) - x0) * invW - 0.5f;
            i32 ix = static_cast<i32>(std::floor(u));
            f32 fx = u - static_cast<f32>(ix);
            if (ix < 0) {
                ix = 0;
                fx = 0.0f;
            }
            i32 ix1 = ix + 1;
            if (ix1 >= static_cast<i32>(cellW)) {
                ix1 = static_cast<i32>(cellW) - 1;
            }
            const f32 v00 = static_cast<f32>(atlasRow0[ix]);
            const f32 v10 = static_cast<f32>(atlasRow0[ix1]);
            const f32 v01 = static_cast<f32>(atlasRow1[ix]);
            const f32 v11 = static_cast<f32>(atlasRow1[ix1]);
            const f32 sample = (v00 + (v10 - v00) * fx) * (1.0f - fy) +
                               (v01 + (v11 - v01) * fx) * fy;
            if (sample <= 1.0f) {
                continue;
            }
            const f32 normalized = sample * (1.0f / 255.0f);
            const f32 distAtlas = (normalized - 0.5f) * 2.0f * spread;
            const f32 distPx = distAtlas * scale;
            const f32 cov = clampf(0.5f + distPx + bias, 0.0f, 1.0f);
            if (cov <= 0.0f) {
                continue;
            }
            const u32 a = static_cast<u32>(cov * static_cast<f32>(alpha) + 0.5f);
            if (a >= 255u) {
                row[px] = color;
            } else if (a > 0u) {
                row[px] = blendRgb(row[px], color, a);
            }
        }
    }
}

} // namespace overlay

} // namespace apex::backend
