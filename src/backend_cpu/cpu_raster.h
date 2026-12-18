#pragma once

// CPU rasterizer: the mode that runs on every machine, with no GPU driver and
// no graphics API. It consumes the same command buffer as a GPU backend.
//
// The geometry pass cuts the screen into 64x64 tiles. Each triangle is
// clipped and projected once, then binned into every tile its bounding box
// covers, in submission order. Tiles own disjoint pixels, so no lock is needed
// in the pixel loop and the result is identical whatever the thread count.

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "core/camera.h"
#include "core/math.h"
#include "core/types.h"
#include "renderer/mesh.h"
#include "renderer/renderer.h"

namespace apex::memory {
class ArenaAllocator;
}

namespace apex::backend {

// ---- Portable 2D overlay ----------------------------------------------------
// Software primitives for the HUD and the immediate UI. They write 0x00RRGGBB
// pixels straight into the frame buffer with alpha blending, so the overlay is
// identical on every platform and never calls GDI, X11 or Cocoa. Coordinates
// are in back-buffer pixels; the clip rectangle limits every write.
namespace overlay {

struct Clip {
    i32 x = 0;
    i32 y = 0;
    i32 w = 0;
    i32 h = 0;
};

[[nodiscard]] u32 blendRgb(u32 dst, u32 src, u32 alpha) noexcept;

void fillRect(u32 *target, u32 width, u32 height, const Clip &clip, f32 x, f32 y, f32 w,
              f32 h, u32 rgb, u32 alpha) noexcept;

// Rounded rectangle with optional border. radius <= 0 gives sharp corners.
void fillRoundedRect(u32 *target, u32 width, u32 height, const Clip &clip, f32 x, f32 y,
                     f32 w, f32 h, f32 radius, u32 fillRgb, u32 fillAlpha, u32 borderRgb,
                     u32 borderAlpha, f32 borderWidth) noexcept;

void fillCircle(u32 *target, u32 width, u32 height, const Clip &clip, f32 cx, f32 cy,
                f32 radius, u32 rgb, u32 alpha) noexcept;

// Thick line with round caps, used for check marks and separators.
void fillSegment(u32 *target, u32 width, u32 height, const Clip &clip, f32 x0, f32 y0,
                 f32 x1, f32 y1, f32 thickness, u32 rgb, u32 alpha) noexcept;

// Signed-distance-field glyph. The destination quad (x0,y0)-(x1,y1) maps the
// full atlas cell, whose texels store: 0.5 + signedDistance / (2 * spread),
// with signedDistance in atlas texels (positive inside the glyph).
void drawSdfGlyph(u32 *target, u32 width, u32 height, const Clip &clip, f32 x0, f32 y0,
                  f32 x1, f32 y1, const u8 *atlas, u32 atlasWidth, u32 atlasHeight,
                  u32 cellX, u32 cellY, u32 cellW, u32 cellH, f32 spread, f32 scale,
                  u32 rgb, u32 alpha, bool bold) noexcept;

} // namespace overlay

// ---- Portable 4-lane float vector -------------------------------------------
// The quad path of rasterizeSpan shades the four pixels of a 2x2 block at once:
// lane 0 = (x, y), lane 1 = (x + 1, y), lane 2 = (x, y + 1),
// lane 3 = (x + 1, y + 1). An SSE2 or AVX2 build keeps it in one 128-bit xmm
// register (AVX2 uses the VEX-encoded form of the same operations), a NEON
// build uses float32x4_t, and every other target uses four plain floats. Only
// compiler intrinsics are used: no third-party SIMD library.
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define APEX_VEC_SSE 1
#include <emmintrin.h>
#elif defined(__ARM_NEON) && defined(__aarch64__)
#define APEX_VEC_NEON 1
#include <arm_neon.h>
#endif

struct Vec4f;

// Four-lane predicate, one bit per lane for the scalar fallback and a native
// all-ones / all-zeros mask for SSE and NEON.
struct Vec4Mask {
#if defined(APEX_VEC_SSE)
    __m128 m;

    [[nodiscard]] static Vec4Mask fromBits(u32 bits) noexcept
    {
        alignas(16) i32 lanes[4] = {(bits & 1u) != 0u ? -1 : 0, (bits & 2u) != 0u ? -1 : 0,
                                    (bits & 4u) != 0u ? -1 : 0, (bits & 8u) != 0u ? -1 : 0};
        Vec4Mask out;
        out.m = _mm_castsi128_ps(_mm_load_si128(reinterpret_cast<const __m128i *>(lanes)));
        return out;
    }
    [[nodiscard]] bool any() const noexcept { return _mm_movemask_ps(m) != 0; }
    [[nodiscard]] bool all() const noexcept { return _mm_movemask_ps(m) == 0xF; }
    [[nodiscard]] u32 bits() const noexcept { return static_cast<u32>(_mm_movemask_ps(m)); }
#elif defined(APEX_VEC_NEON)
    uint32x4_t m;

    [[nodiscard]] static Vec4Mask fromBits(u32 bits) noexcept
    {
        alignas(16) u32 lanes[4] = {(bits & 1u) != 0u ? 0xFFFFFFFFu : 0u,
                                    (bits & 2u) != 0u ? 0xFFFFFFFFu : 0u,
                                    (bits & 4u) != 0u ? 0xFFFFFFFFu : 0u,
                                    (bits & 8u) != 0u ? 0xFFFFFFFFu : 0u};
        Vec4Mask out;
        out.m = vld1q_u32(lanes);
        return out;
    }
    [[nodiscard]] u32 bits() const noexcept
    {
        alignas(16) u32 lanes[4];
        vst1q_u32(lanes, m);
        return (lanes[0] != 0u ? 1u : 0u) | (lanes[1] != 0u ? 2u : 0u) |
               (lanes[2] != 0u ? 4u : 0u) | (lanes[3] != 0u ? 8u : 0u);
    }
    [[nodiscard]] bool any() const noexcept { return vmaxvq_u32(m) != 0u; }
    [[nodiscard]] bool all() const noexcept { return vminvq_u32(m) != 0u; }
#else
    u32 m = 0;

    [[nodiscard]] static Vec4Mask fromBits(u32 bits) noexcept
    {
        Vec4Mask out;
        out.m = bits & 0xFu;
        return out;
    }
    [[nodiscard]] bool any() const noexcept { return m != 0u; }
    [[nodiscard]] bool all() const noexcept { return m == 0xFu; }
    [[nodiscard]] u32 bits() const noexcept { return m; }
#endif

    [[nodiscard]] Vec4Mask operator&(const Vec4Mask &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        Vec4Mask r;
        r.m = _mm_and_ps(m, o.m);
        return r;
#elif defined(APEX_VEC_NEON)
        Vec4Mask r;
        r.m = vandq_u32(m, o.m);
        return r;
#else
        return fromBits(m & o.m);
#endif
    }
    [[nodiscard]] Vec4Mask operator|(const Vec4Mask &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        Vec4Mask r;
        r.m = _mm_or_ps(m, o.m);
        return r;
#elif defined(APEX_VEC_NEON)
        Vec4Mask r;
        r.m = vorrq_u32(m, o.m);
        return r;
#else
        return fromBits(m | o.m);
#endif
    }
};

// Four floats in one register. Arithmetic follows the scalar expression order
// so a lane stays within 1 ULP of the scalar pixel loop.
struct Vec4f {
#if defined(APEX_VEC_SSE)
    __m128 m;
    explicit Vec4f(__m128 v) noexcept : m(v) {}
#elif defined(APEX_VEC_NEON)
    float32x4_t m;
    explicit Vec4f(float32x4_t v) noexcept : m(v) {}
#else
    f32 v[4] = {0.0f, 0.0f, 0.0f, 0.0f};
#endif
    Vec4f() noexcept = default;

    [[nodiscard]] static Vec4f zero() noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_setzero_ps());
#elif defined(APEX_VEC_NEON)
        return Vec4f(vdupq_n_f32(0.0f));
#else
        return Vec4f();
#endif
    }

    [[nodiscard]] static Vec4f set1(f32 x) noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_set1_ps(x));
#elif defined(APEX_VEC_NEON)
        return Vec4f(vdupq_n_f32(x));
#else
        Vec4f r;
        r.v[0] = x;
        r.v[1] = x;
        r.v[2] = x;
        r.v[3] = x;
        return r;
#endif
    }

    [[nodiscard]] static Vec4f set(f32 a0, f32 a1, f32 a2, f32 a3) noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_set_ps(a3, a2, a1, a0));
#elif defined(APEX_VEC_NEON)
        alignas(16) f32 lanes[4] = {a0, a1, a2, a3};
        return Vec4f(vld1q_f32(lanes));
#else
        Vec4f r;
        r.v[0] = a0;
        r.v[1] = a1;
        r.v[2] = a2;
        r.v[3] = a3;
        return r;
#endif
    }

    [[nodiscard]] static Vec4f loadu(const f32 *p) noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_loadu_ps(p));
#elif defined(APEX_VEC_NEON)
        return Vec4f(vld1q_f32(p));
#else
        return set(p[0], p[1], p[2], p[3]);
#endif
    }

    // Two adjacent pixels from one row (lanes 0, 1) and the next row (2, 3).
    [[nodiscard]] static Vec4f loadPair(const f32 *r0, const f32 *r1, u32 x) noexcept
    {
        return set(r0[x], r0[x + 1u], r1[x], r1[x + 1u]);
    }

    void store(f32 *p) const noexcept
    {
#if defined(APEX_VEC_SSE)
        _mm_storeu_ps(p, m);
#elif defined(APEX_VEC_NEON)
        vst1q_f32(p, m);
#else
        p[0] = v[0];
        p[1] = v[1];
        p[2] = v[2];
        p[3] = v[3];
#endif
    }

    [[nodiscard]] Vec4f operator+(const Vec4f &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_add_ps(m, o.m));
#elif defined(APEX_VEC_NEON)
        return Vec4f(vaddq_f32(m, o.m));
#else
        return set(v[0] + o.v[0], v[1] + o.v[1], v[2] + o.v[2], v[3] + o.v[3]);
#endif
    }
    [[nodiscard]] Vec4f operator-(const Vec4f &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_sub_ps(m, o.m));
#elif defined(APEX_VEC_NEON)
        return Vec4f(vsubq_f32(m, o.m));
#else
        return set(v[0] - o.v[0], v[1] - o.v[1], v[2] - o.v[2], v[3] - o.v[3]);
#endif
    }
    [[nodiscard]] Vec4f operator*(const Vec4f &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_mul_ps(m, o.m));
#elif defined(APEX_VEC_NEON)
        return Vec4f(vmulq_f32(m, o.m));
#else
        return set(v[0] * o.v[0], v[1] * o.v[1], v[2] * o.v[2], v[3] * o.v[3]);
#endif
    }
    [[nodiscard]] Vec4f operator/(const Vec4f &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_div_ps(m, o.m));
#elif defined(APEX_VEC_NEON)
        return Vec4f(vdivq_f32(m, o.m));
#else
        return set(v[0] / o.v[0], v[1] / o.v[1], v[2] / o.v[2], v[3] / o.v[3]);
#endif
    }
    [[nodiscard]] Vec4f operator-() const noexcept { return zero() - *this; }

    [[nodiscard]] Vec4f operator+(f32 s) const noexcept { return *this + set1(s); }
    [[nodiscard]] Vec4f operator-(f32 s) const noexcept { return *this - set1(s); }
    [[nodiscard]] Vec4f operator*(f32 s) const noexcept { return *this * set1(s); }
    [[nodiscard]] Vec4f operator/(f32 s) const noexcept { return *this / set1(s); }

    Vec4f &operator+=(const Vec4f &o) noexcept
    {
        *this = *this + o;
        return *this;
    }
    Vec4f &operator-=(const Vec4f &o) noexcept
    {
        *this = *this - o;
        return *this;
    }
    Vec4f &operator*=(const Vec4f &o) noexcept
    {
        *this = *this * o;
        return *this;
    }

    [[nodiscard]] Vec4f sqrt() const noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_sqrt_ps(m));
#elif defined(APEX_VEC_NEON)
        return Vec4f(vsqrtq_f32(m));
#else
        return set(std::sqrt(v[0]), std::sqrt(v[1]), std::sqrt(v[2]), std::sqrt(v[3]));
#endif
    }

    // Same one-estimate plus one-Newton step as fastRecip(), one lane each.
    [[nodiscard]] Vec4f rcpNewton() const noexcept
    {
#if defined(APEX_VEC_SSE)
        const __m128 r = _mm_rcp_ps(m);
        return Vec4f(_mm_mul_ps(r, _mm_sub_ps(_mm_set1_ps(2.0f), _mm_mul_ps(m, r))));
#elif defined(APEX_VEC_NEON)
        float32x4_t r = vrecpeq_f32(m);
        r = vmulq_f32(r, vrecpsq_f32(m, r));
        return Vec4f(r);
#else
        return set(1.0f / v[0], 1.0f / v[1], 1.0f / v[2], 1.0f / v[3]);
#endif
    }

    [[nodiscard]] Vec4f abs() const noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_and_ps(m, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))));
#elif defined(APEX_VEC_NEON)
        return Vec4f(vabsq_f32(m));
#else
        return set(std::fabs(v[0]), std::fabs(v[1]), std::fabs(v[2]), std::fabs(v[3]));
#endif
    }

    [[nodiscard]] Vec4f maxWith(const Vec4f &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_max_ps(m, o.m));
#elif defined(APEX_VEC_NEON)
        return Vec4f(vmaxq_f32(m, o.m));
#else
        return set(v[0] > o.v[0] ? v[0] : o.v[0], v[1] > o.v[1] ? v[1] : o.v[1],
                   v[2] > o.v[2] ? v[2] : o.v[2], v[3] > o.v[3] ? v[3] : o.v[3]);
#endif
    }

    [[nodiscard]] Vec4f minWith(const Vec4f &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        return Vec4f(_mm_min_ps(m, o.m));
#elif defined(APEX_VEC_NEON)
        return Vec4f(vminq_f32(m, o.m));
#else
        return set(v[0] < o.v[0] ? v[0] : o.v[0], v[1] < o.v[1] ? v[1] : o.v[1],
                   v[2] < o.v[2] ? v[2] : o.v[2], v[3] < o.v[3] ? v[3] : o.v[3]);
#endif
    }

    [[nodiscard]] Vec4f clamped(f32 lo, f32 hi) const noexcept
    {
        return minWith(set1(hi)).maxWith(set1(lo));
    }

    [[nodiscard]] Vec4Mask cmpLt(const Vec4f &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        Vec4Mask r;
        r.m = _mm_cmplt_ps(m, o.m);
        return r;
#elif defined(APEX_VEC_NEON)
        Vec4Mask r;
        r.m = vcltq_f32(m, o.m);
        return r;
#else
        u32 bits = 0;
        for (u32 k = 0; k < 4u; ++k) {
            if (v[k] < o.v[k]) {
                bits |= 1u << k;
            }
        }
        return Vec4Mask::fromBits(bits);
#endif
    }

    [[nodiscard]] Vec4Mask cmpGt(const Vec4f &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        Vec4Mask r;
        r.m = _mm_cmpgt_ps(m, o.m);
        return r;
#elif defined(APEX_VEC_NEON)
        Vec4Mask r;
        r.m = vcgtq_f32(m, o.m);
        return r;
#else
        u32 bits = 0;
        for (u32 k = 0; k < 4u; ++k) {
            if (v[k] > o.v[k]) {
                bits |= 1u << k;
            }
        }
        return Vec4Mask::fromBits(bits);
#endif
    }

    [[nodiscard]] Vec4Mask cmpGe(const Vec4f &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        Vec4Mask r;
        r.m = _mm_cmpge_ps(m, o.m);
        return r;
#elif defined(APEX_VEC_NEON)
        Vec4Mask r;
        r.m = vcgeq_f32(m, o.m);
        return r;
#else
        u32 bits = 0;
        for (u32 k = 0; k < 4u; ++k) {
            if (v[k] >= o.v[k]) {
                bits |= 1u << k;
            }
        }
        return Vec4Mask::fromBits(bits);
#endif
    }

    [[nodiscard]] Vec4Mask cmpLe(const Vec4f &o) const noexcept
    {
#if defined(APEX_VEC_SSE)
        Vec4Mask r;
        r.m = _mm_cmple_ps(m, o.m);
        return r;
#elif defined(APEX_VEC_NEON)
        Vec4Mask r;
        r.m = vcleq_f32(m, o.m);
        return r;
#else
        u32 bits = 0;
        for (u32 k = 0; k < 4u; ++k) {
            if (v[k] <= o.v[k]) {
                bits |= 1u << k;
            }
        }
        return Vec4Mask::fromBits(bits);
#endif
    }
};

// Bitwise lane select: mask ? a : b.
[[nodiscard]] inline Vec4f vecSelect(const Vec4Mask &mask, const Vec4f &a,
                                     const Vec4f &b) noexcept
{
#if defined(APEX_VEC_SSE)
    return Vec4f(_mm_or_ps(_mm_and_ps(mask.m, a.m), _mm_andnot_ps(mask.m, b.m)));
#elif defined(APEX_VEC_NEON)
    return Vec4f(vbslq_f32(mask.m, a.m, b.m));
#else
    return Vec4f::set((mask.m & 1u) != 0u ? a.v[0] : b.v[0],
                      (mask.m & 2u) != 0u ? a.v[1] : b.v[1],
                      (mask.m & 4u) != 0u ? a.v[2] : b.v[2],
                      (mask.m & 8u) != 0u ? a.v[3] : b.v[3]);
#endif
}

// 64x64 pixels per tile: the colour and depth of a tile stay in cache while
// its triangle list is drawn, and tiles are the unit of work for the workers.
inline constexpr u32 kTileSize = 64;

// Worker threads beside the main one. Each thread owns a horizontal strip, so
// the drawing scales with the cores; the cap only bounds the thread array.
inline constexpr u32 kMaxWorkers = 15;

// One mip level of a texture tile inside the shared linear atlas.
struct MipLevel {
    const f32 *base = nullptr;  // tile texel (0, 0) in this level
    u32 rowStride = 0;          // floats between two atlas rows
    u32 mask = 0;               // tileSize - 1, wraps inside the tile
    f32 ts = 0.0f;              // tileSize as float for coordinate scaling
};

// A vertex after projection, ready for the scan loop. Normal, tangent frame and
// world position travel to the pixel: PBR shading and normal mapping are
// evaluated per pixel for every surface, flat or curved.
struct ScreenVertex {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
    f32 u = 0.0f;
    f32 v = 0.0f;
    f32 invW = 1.0f;
    f32 nx = 0.0f;
    f32 ny = 0.0f;
    f32 nz = 0.0f;
    f32 wx = 0.0f;
    f32 wy = 0.0f;
    f32 wz = 0.0f;
    // Tangent frame of the vertex, for normal mapping (sign = bitangent handedness).
    f32 tx = 1.0f;
    f32 ty = 0.0f;
    f32 tz = 0.0f;
    f32 tangentSign = 1.0f;
};

// Uniform surface data of one draw call: albedo tint, PBR parameters, the eye
// and the world size of one texture repeat.
struct Surface {
    Vec3 base{1.0f, 1.0f, 1.0f};
    Vec3 camera{0.0f, 0.0f, 0.0f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    f32 roughness = 0.65f;
    f32 metallic = 0.0f;
    f32 normalStrength = 0.0f;
    f32 uvMeters = 1.0f;
    // Per-material mip bias in levels (negative = sharper).
    f32 mipBias = 0.0f;
    // Polygon offset of the material: depth offset = factor * depth slope +
    // units * depth step, in metres. Negative pulls toward the eye.
    f32 polygonOffsetFactor = 0.0f;
    f32 polygonOffsetUnits = 0.0f;
    // Extended material state.
    u32 alphaMode = 0;
    f32 alphaCutoff = 0.5f;
    f32 opacity = 1.0f;
    u32 preset = 0;
    f32 animTime = 0.0f;
    bool doubleSided = false;
};

// Per-command material state prepared once per frame by the binning pass: the
// pixel loop no longer rebuilds textures or decodes material colours per tile.
struct PreparedDraw {
    Surface surface;
    u32 texture = 0;
    u32 triStart = 0;
    u32 triEnd = 0;
    bool normalMap = false;
    bool cull = false;
    bool affine = false;
    bool blend = false;
    bool mask = false;
    f32 sortDepth = 0.0f;
    u32 drawIndex = 0;
    u32 mipCount = renderer::kAtlasMipCount;
    f32 texelSize = 64.0f;
    i32 lodOffsetBits = 115 << 23;
    MipLevel mips[renderer::kMaxRuntimeMips]{};
    MipLevel normalMips[renderer::kMaxRuntimeMips]{};
};

// One clipped, projected triangle stored once for the whole frame. Tile bins
// hold indices into this array, so the triangle data stays shared and read-only
// while every worker draws its tiles.
struct PreparedTriangle {
    ScreenVertex v[3];
    u32 draw = 0;
    u16 tileX0 = 0;
    u16 tileX1 = 0;
    u16 tileY0 = 0;
    u16 tileY1 = 0;
};

// One cascade of the directional shadow map: world -> light clip (orthographic,
// xy in [-1,1], z in [-1,1]), world size of one shadow texel and world depth
// range covered by the map's z axis.
struct ShadowCascade {
    Mat4 lightClip;
    f32 texelWorld = 0.0f;
    f32 zRange = 1.0f;
    f32 splitEnd = 0.0f;  // camera-space view depth where this cascade stops
};

// Per-frame shadow state shared read-only by every worker during the main pass.
struct ShadowFrame {
    const f32 *maps = nullptr;
    const ShadowCascade *cascades = nullptr;
    u32 count = 0;
    u32 resolution = 0;
    u32 pcfTaps = 3;
    u32 lightIndex = 0;
    Vec3 cameraPosition{0.0f, 0.0f, 0.0f};
    Vec3 cameraForward{0.0f, 0.0f, -1.0f};
    bool active = false;
};

// Post-process settings: bloom and SSAO quality (0 off, 1 low, 2 medium,
// 3 high), bloom threshold/intensity and SSAO radius/strength. Disabled by
// default; a scene enables them through Config or the APEX_BLOOM/APEX_SSAO
// environment variables.
struct PostConfig {
    u32 bloomQuality = 0;
    u32 ssaoQuality = 0;
    f32 bloomThreshold = 0.5f;
    f32 bloomIntensity = 0.75f;
    f32 ssaoRadius = 0.6f;
    f32 ssaoStrength = 0.7f;
};

// Counters of the Hi-Z occlusion culling pass of one frame.
struct OcclusionStats {
    u32 occluderDraws = 0;
    u32 occluderTriangles = 0;
    u32 testedDraws = 0;
    u32 culledDraws = 0;
    u32 keptDraws = 0;
    u64 testedTriangles = 0;
    u64 culledTriangles = 0;
    u32 hiZWidth = 0;
    u32 hiZHeight = 0;
    u32 hiZLevels = 0;
};

// One culling box in full-resolution screen coordinates, for the debug view.
struct OcclusionBox {
    i32 x0 = 0;
    i32 y0 = 0;
    i32 x1 = -1;
    i32 y1 = -1;
    u8 state = 0;  // 1 = occluder, 2 = kept occludee, 3 = culled occludee
};

// Software occlusion culling with a low-resolution depth buffer and a Hi-Z
// pyramid. The implementation lives in src/renderer/renderer.cpp; the CPU
// rasterizer feeds it the frame commands and skips the culled draws.
class OcclusionCuller {
public:
    OcclusionCuller() = default;
    ~OcclusionCuller();
    OcclusionCuller(const OcclusionCuller &) = delete;
    OcclusionCuller &operator=(const OcclusionCuller &) = delete;

    void cull(const renderer::RenderCommand *commands, u32 count,
              const renderer::Geometry &geometry, const ViewInfo &view, u32 width,
              u32 height) noexcept;
    void reset() noexcept;

    [[nodiscard]] const u8 *culled() const noexcept { return culled_; }
    [[nodiscard]] const OcclusionBox *boxes() const noexcept { return boxes_; }
    [[nodiscard]] u32 boxCount() const noexcept { return count_; }
    [[nodiscard]] OcclusionStats stats() const noexcept { return stats_; }

private:
    static constexpr u32 kMaxLevels = 16;
    static constexpr u32 kMaxOccluders = 32;

    [[nodiscard]] bool rectOccluded(u32 x0, u32 x1, u32 y0, u32 y1,
                                    f32 limit) const noexcept;
    [[nodiscard]] bool localBounds(const renderer::RenderCommand &command,
                                   const renderer::Geometry &geometry, Vec3 &outMin,
                                   Vec3 &outMax) noexcept;

    u8 *culled_ = nullptr;
    u32 culledCap_ = 0;
    OcclusionBox *boxes_ = nullptr;
    u32 boxCap_ = 0;
    u32 count_ = 0;
    f32 *hiZ_ = nullptr;
    usize hiZCap_ = 0;
    u32 hiZWidth_ = 0;
    u32 hiZHeight_ = 0;
    u32 hiZLevels_ = 0;
    u32 levelOffset_[kMaxLevels]{};
    u32 levelWidth_[kMaxLevels]{};
    u32 levelHeight_[kMaxLevels]{};
    u32 occluderIndex_[kMaxOccluders]{};
    f32 occluderArea_[kMaxOccluders]{};
    u32 occluderCount_ = 0;
    struct CullInfo {
        f32 x0 = 0.0f;
        f32 x1 = -1.0f;
        f32 y0 = 0.0f;
        f32 y1 = -1.0f;
        f32 zNear = 0.0f;
        u8 valid = 0;
        u8 fullyInside = 0;
    };
    CullInfo *info_ = nullptr;
    u32 infoCap_ = 0;
    f32 meshMin_[renderer::kMeshCount][3]{};
    f32 meshMax_[renderer::kMeshCount][3]{};
    u64 meshKey_[renderer::kMeshCount]{};
    bool meshValid_[renderer::kMeshCount]{};
    OcclusionStats stats_{};
};

class CpuRaster {
public:
    CpuRaster() = default;
    ~CpuRaster();

    CpuRaster(const CpuRaster &) = delete;
    CpuRaster &operator=(const CpuRaster &) = delete;

    // Quality setting: no anti-aliasing, FXAA post-process (default), or MSAA
    // with 2 or 4 sub-pixel samples per pixel. APEX_AA selects it at start-up.
    enum class AntiAliasing : u32 {
        Off = 0,
        Fxaa = 1,
        Msaa2 = 2,
        Msaa4 = 3,
    };

    // Allocates the buffers of the selected mode once, then starts the worker
    // threads: linear HDR colour + depth (f32 metres by default, u16 with
    // APEX_DEPTH16=1), plus the small FXAA row scratch or the MSAA sample
    // buffers.
    [[nodiscard]] bool init(memory::ArenaAllocator &arena, u32 width, u32 height,
                            AntiAliasing aa = AntiAliasing::Fxaa,
                            const renderer::ShadowConfig &shadows = {},
                            const PostConfig &post = {}) noexcept;

    // Stops the worker threads. Safe to call twice.
    void shutdown() noexcept;

    // Restricts drawing to one rectangle: an editor viewport must not shade the
    // pixels its panels will cover anyway.
    void setScissor(i32 x, i32 y, i32 width, i32 height) noexcept;

    // Exposure of the linear HDR pipeline, applied before tone mapping. The
    // ACES + sRGB lookup table is rebuilt once, not per frame.
    void setExposure(f32 exposure) noexcept
    {
        exposure_ = exposure > 0.0f ? exposure : 1.0f;
        lutDirty_ = true;
    }

    // Debug views. Off is the normal ACES + sRGB path. Linear shows the
    // linear buffer with the sRGB curve only (no tone map). GradientMire draws
    // a test ramp through the same tone map, table and dither path, to check
    // for banding. Albedo, Normals, Roughness and Wireframe bypass lighting and
    // post-process; Depth shows the linear depth buffer, Overdraw a heat map of
    // fragment coverage.
    enum class DebugView : u32 {
        Off = 0,
        Linear = 1,
        GradientMire = 2,
        Albedo = 3,
        Normals = 4,
        Depth = 5,
        Roughness = 6,
        Overdraw = 7,
        Wireframe = 8,
        // Scene with the occlusion culling bounding boxes drawn on top:
        // blue = occluder, green = tested and kept, red = culled.
        Occlusion = 9,
    };
    void setDebugView(DebugView view) noexcept { debugView_ = view; }

    // Post-process controls. Bloom and SSAO are skipped while a debug view is
    // active. Quality is clamped to 0..3; all buffers are allocated in init().
    void setBloomQuality(u32 quality) noexcept;
    void setSsaoQuality(u32 quality) noexcept;
    // Toggles FXAA at run time when the engine was initialised without MSAA
    // (the row scratch is allocated in init for the FXAA mode).
    void setFxaaEnabled(bool enabled) noexcept
    {
        if (samples_ == 1u) {
            aa_ = (enabled && fxaaPix_ != nullptr) ? AntiAliasing::Fxaa : AntiAliasing::Off;
        }
    }
    void setBloomSettings(f32 threshold, f32 intensity) noexcept;
    void setSsaoSettings(f32 radius, f32 strength) noexcept;
    [[nodiscard]] PostConfig postConfig() const noexcept;

    // Shadow controls. Resolution is clamped to the capacity allocated by
    // init(); lowering it at run time is allowed, raising above init fails
    // silently. Quality selects the cascade count and PCF kernel. Static bake
    // keeps the last shadow maps while camera, light and commands do not change.
    void setShadowResolution(u32 resolution) noexcept;
    void setShadowQuality(renderer::ShadowQuality quality) noexcept;
    void setShadowStaticBake(bool enabled) noexcept;
    [[nodiscard]] renderer::ShadowConfig shadowConfig() const noexcept;
    [[nodiscard]] u32 shadowMapCount() const noexcept { return shadowMapCount_; }

    // Software occlusion culling with a Hi-Z hierarchy. Enabled by default;
    // APEX_OCCLUSION=0 turns it off for comparisons and APEX_DEBUG_VIEW=occlusion
    // selects the debug view without touching the engine front-end.
    void setOcclusionEnabled(bool enabled) noexcept { occlusionEnabled_ = enabled; }
    [[nodiscard]] bool occlusionEnabled() const noexcept { return occlusionEnabled_; }

    // Runs the whole command buffer into the linear buffer, then resolves it
    // into target (0x00RRGGBB pixels, top-down): exposure, ACES tone mapping,
    // exact sRGB table and ordered dithering. Runs the directional shadow pass
    // first when shadows are enabled and a directional light is present.
    void execute(const renderer::RenderCommand *commands, u32 count, u32 *target,
                 const renderer::Geometry &geometry, const renderer::LinearAtlas *atlas,
                 const renderer::LightBuffer &lights, Vec3 skyColor,
                 const ViewInfo &view,
                 const renderer::RuntimeTextureTable *textures = nullptr) noexcept;

    [[nodiscard]] u32 width() const noexcept { return width_; }
    [[nodiscard]] u32 height() const noexcept { return height_; }
    [[nodiscard]] u32 workerCount() const noexcept { return workerCount_; }
    [[nodiscard]] AntiAliasing antiAliasing() const noexcept { return aa_; }

    // Work of the last frame: triangles submitted and pixels actually shaded.
    // The ratio of the two is the fill per triangle; a lot of triangles and few
    // pixels means the frame is setup bound, not fill bound.
    struct FrameStats {
        u64 triangles = 0;
        u64 pixels = 0;
        u64 culledTriangles = 0;
        u32 culledDraws = 0;
    };
    [[nodiscard]] FrameStats frameStats() const noexcept;
    [[nodiscard]] OcclusionStats occlusionStats() const noexcept { return occlusionStats_; }

private:
    // Everything one frame needs, copied into the workers so the main thread
    // can start drawing its own strip at once.
    struct Job {
        const renderer::RenderCommand *commands = nullptr;
        u32 count = 0;
        u32 *target = nullptr;
        // Where clear and tone-map write: target, or null in MSAA modes.
        u32 *colorTarget = nullptr;
        // FXAA scratch: original pixel rows (3 per band), boundary-row stash
        // (2 per band) and luma rows (2 per band).
        u32 *fxaaPix = nullptr;
        u32 *fxaaStash = nullptr;
        u16 *fxaaRows = nullptr;
        f32 *color = nullptr;
        f32 *depthF32 = nullptr;
        u16 *depthU16 = nullptr;
        // MSAA sample buffers (null outside MSAA modes).
        u32 *msaaColor = nullptr;
        f32 *msaaDepthF32 = nullptr;
        u16 *msaaDepthU16 = nullptr;
        u32 samples = 1;
        // 0 = geometry/clear, 2 = MSAA sample resolve, 3 = shadow maps,
        // 4 = SSAO estimate, 5 = SSAO blur, 6/9 = bloom downsample quarter/eighth,
        // 7/8 = quarter blur horizontal/vertical, 10/11 = eighth blur
        // horizontal/vertical, 12 = composite + resolve (+ in-band FXAA).
        u32 pass = 0;
        bool depth16 = false;
        f32 nearPlane = 0.1f;
        f32 farPlane = 1200.0f;
        const renderer::Geometry *geometry = nullptr;
        const renderer::LinearAtlas *atlas = nullptr;
        const renderer::RuntimeTextureTable *textures = nullptr;
        const renderer::LightBuffer *lights = nullptr;
        const ShadowFrame *shadow = nullptr;
        Vec3 sky{0.0f, 0.0f, 0.0f};
        Vec3 camera{0.0f, 0.0f, 0.0f};
        u32 width = 0;
        u32 height = 0;
        u32 maxAniso = 16;
        f32 exposure = 1.0f;
        u32 debugView = 0;
        const f32 *toneLut = nullptr;
        // Post-process state shared by the bands.
        const ViewInfo *view = nullptr;
        f32 *ao = nullptr;
        f32 *aoBlur = nullptr;
        u32 aoWidth = 0;
        u32 aoHeight = 0;
        f32 *bloomQ0 = nullptr;
        f32 *bloomQ1 = nullptr;
        f32 *bloomE0 = nullptr;
        f32 *bloomE1 = nullptr;
        u32 qWidth = 0;
        u32 qHeight = 0;
        u32 eWidth = 0;
        u32 eHeight = 0;
        u16 *overdraw = nullptr;
        u32 bloomQuality = 0;
        u32 ssaoQuality = 0;
        f32 bloomThreshold = 0.5f;
        f32 bloomIntensity = 0.75f;
        f32 ssaoRadius = 0.6f;
        f32 ssaoStrength = 0.7f;
        bool bloomActive = false;
        bool ssaoActive = false;
        // Tile binning of the geometry pass: prepared draws/triangles and the
        // per-tile index lists, all built once before the workers start.
        bool tileMode = false;
        bool tileClear = false;
        const u8 *culledDraws = nullptr;
        const PreparedDraw *draws = nullptr;
        const PreparedTriangle *slotTris[kMaxWorkers + 1]{};
        u32 binTotalTris = 0;
        const u32 *binEntries = nullptr;
        const u32 *binOffsets = nullptr;
        const u32 *tileOrder = nullptr;
        u32 tileCols = 0;
        u32 tileRows = 0;
        u32 tileCount = 0;
    };

    void runPass(const Job &job, u32 band, u32 bands) noexcept;
    void renderBand(const Job &job, u32 band, u32 bands) noexcept;
    void renderTiles(const Job &job, u32 slot) noexcept;
    void renderTile(const Job &job, u32 tile, u32 slot) noexcept;
    void renderBinChunk(const Job &job, u32 slot, u32 bands) noexcept;
    [[nodiscard]] bool finalizeTileBins(Job &job) noexcept;
    void clearRect(const Job &job, i32 x0, i32 x1, i32 y0, i32 y1) noexcept;
    [[nodiscard]] bool buildTileBins(Job &job) noexcept;
    void prepareDraw(const Job &job, const renderer::RenderCommand &command,
                     PreparedDraw &draw) noexcept;
    template <typename EmitFn>
    void emitCommandTriangles(const Job &job, const renderer::RenderCommand &command,
                              const PreparedDraw &draw, u32 triBegin, u32 triEnd,
                              EmitFn &&emit) noexcept;
    void ssaoComputeBand(const Job &job, u32 top, u32 bottom) noexcept;
    void ssaoBlurBand(const Job &job, u32 top, u32 bottom) noexcept;
    void bloomDownQuarterBand(const Job &job, u32 top, u32 bottom) noexcept;
    void bloomDownEighthBand(const Job &job, u32 top, u32 bottom) noexcept;
    void bloomBlurBand(const Job &job, const f32 *src, f32 *dst, u32 w, u32 h, u32 top,
                       u32 bottom, bool horizontal, u32 radius) noexcept;
    void renderShadowMap(const Job &job, u32 cascade) noexcept;
    void buildShadowCascades(const ViewInfo &view, const renderer::Light &light) noexcept;
    [[nodiscard]] u64 shadowSceneHash(const Job &job) const noexcept;
    void resolveBand(const Job &job, u32 top, u32 bottom) noexcept;
    void fxaaBand(const Job &job, u32 band, u32 top, u32 bottom) noexcept;
    void fxaaInBand(const Job &job, u32 band, i32 bandTop, i32 bandBottom) noexcept;
    void fxaaProcessRow(i32 y, const u32 *srcRow, u32 *dstRow, const u32 *pixU,
                        const u32 *pixD, u16 *rowU, u16 *rowD) noexcept;
    void msaaResolveBand(const Job &job, u32 top, u32 bottom) noexcept;
    void buildToneLut() noexcept;
    void drawIndexed(const Job &job, const renderer::RenderCommand &command, u32 bandTop,
                     u32 bandBottom, u32 band) noexcept;
    [[nodiscard]] u64 rasterizeTriangle(const ScreenVertex in[3], const PreparedDraw &draw,
                                        const Job &job, i32 clipPxMin, i32 clipPxMax,
                                        i32 clipPyMin, i32 clipPyMax, i32 *rowMinBase,
                                        i32 *rowMaxBase, i32 rowYBase) noexcept;
    void worker(u32 index) noexcept;

    // Depth buffer: f32 linear metres (default) or u16 low-memory option. Only
    // the selected one is allocated in the arena.
    f32 *depthF32_ = nullptr;
    u16 *depthU16_ = nullptr;
    bool depth16_ = false;
    // Linear HDR colour buffer: one f32 plane per channel (R, G, B), in the
    // arena, so the resolve pass works four pixels wide in SSE. Not allocated
    // in MSAA modes, which store tone-mapped colours per sample.
    f32 *color_ = nullptr;
    // FXAA scratch: per band three pixel rows and two luma rows, plus two
    // stashed original rows per band for the band-boundary pass.
    u32 *fxaaPix_ = nullptr;
    u32 *fxaaStash_ = nullptr;
    u16 *fxaaRows_ = nullptr;
    // MSAA samples, pixel-major (pixel * samples + sample).
    u32 *msaaColor_ = nullptr;
    f32 *msaaDepthF32_ = nullptr;
    u16 *msaaDepthU16_ = nullptr;
    AntiAliasing aa_ = AntiAliasing::Fxaa;
    u32 samples_ = 1;
    // Cascaded shadow maps: one f32 depth plane per cascade, allocated once.
    f32 *shadowMaps_ = nullptr;
    u32 shadowMapCount_ = 0;
    u32 shadowResolution_ = 0;
    u32 shadowAllocatedResolution_ = 0;
    u32 shadowCascadeCount_ = 0;
    u32 shadowPcfTaps_ = 3;
    renderer::ShadowQuality shadowQuality_ = renderer::ShadowQuality::Medium;
    bool shadowStaticBake_ = false;
    bool shadowMapsValid_ = false;
    u64 shadowHash_ = 0;
    ShadowCascade shadowCascades_[renderer::kMaxShadowCascades]{};
    ShadowFrame shadowFrame_{};
    // Post-process buffers, allocated once in init(): half-resolution SSAO
    // planes, 1/4 and 1/8 bloom pyramids (interleaved RGB f32) and a u16
    // per-pixel overdraw counter for the debug view.
    f32 *ao_ = nullptr;
    f32 *aoBlur_ = nullptr;
    u32 aoWidth_ = 0;
    u32 aoHeight_ = 0;
    f32 *bloomQ0_ = nullptr;
    f32 *bloomQ1_ = nullptr;
    f32 *bloomE0_ = nullptr;
    f32 *bloomE1_ = nullptr;
    u32 qWidth_ = 0;
    u32 qHeight_ = 0;
    u32 eWidth_ = 0;
    u32 eHeight_ = 0;
    u16 *overdraw_ = nullptr;
    u32 bloomQuality_ = 0;
    u32 ssaoQuality_ = 0;
    f32 bloomThreshold_ = 1.0f;
    f32 bloomIntensity_ = 0.75f;
    f32 ssaoRadius_ = 0.6f;
    f32 ssaoStrength_ = 0.7f;
    // Maximum anisotropic taps per pixel: 1, 2, 4, 8 or 16 (APEX_ANISO).
    u32 maxAniso_ = 16;
    // 2x2 quad path with Vec4f. APEX_SIMD=0 forces the scalar pixel loop, for
    // comparisons and as a fallback when a quad is not aligned.
    bool simdQuads_ = true;
    // Horizontal bounds of the drawn pixels of each row, so the resolve pass
    // only visits the spans the rasterizer actually touched. Each band owns
    // its rows, so no lock is needed.
    i32 *rowMinX_ = nullptr;
    i32 *rowMaxX_ = nullptr;
    // ACES (Narkowicz) + exact sRGB table, indexed by sqrt(y/(1+y)) so the
    // shadows keep sub-level precision. Rebuilt when exposure changes.
    f32 toneLut_[1024]{};
    bool lutDirty_ = true;
    f32 exposure_ = 1.0f;
    DebugView debugView_ = DebugView::Off;
    u32 width_ = 0;
    u32 height_ = 0;
    // Scissor rectangle, in pixels. Defaults to the whole frame.
    i32 scissorX_ = 0;
    i32 scissorY_ = 0;
    i32 scissorWidth_ = 0;
    i32 scissorHeight_ = 0;

    // Tile geometry: 64x64 grid and per-tile triangle lists. The grid and its
    // small metadata come from the arena once; the growable triangle and bin
    // arrays live on the heap and only grow when a frame needs more room.
    u32 tileCols_ = 0;
    u32 tileRows_ = 0;
    u32 tileCount_ = 0;
    u32 *binOffsets_ = nullptr;
    u32 *binCursor_ = nullptr;
    i32 *tileRowMinX_ = nullptr;
    i32 *tileRowMaxX_ = nullptr;
    u32 *tileOrder_ = nullptr;
    PreparedDraw *preparedDraws_ = nullptr;
    u32 preparedDrawCap_ = 0;
    // Instanced GPU-style commands are expanded once per frame into ordinary
    // draw commands so every pass (shadows, occlusion, tiles) sees one draw per
    // instance with its own model matrix.
    renderer::RenderCommand *expandedCommands_ = nullptr;
    u32 expandedCap_ = 0;
    // Per-thread partial results of the parallel binning pass. Slot i owns a
    // contiguous range of input triangles; merging slots in order restores the
    // submission order in every tile whatever the thread count.
    PreparedTriangle *slotTris_[kMaxWorkers + 1]{};
    u32 slotTriCap_[kMaxWorkers + 1]{};
    u32 *slotBinEntries_[kMaxWorkers + 1]{};
    u32 slotBinEntryCap_[kMaxWorkers + 1]{};
    u32 *slotBinOffsets_[kMaxWorkers + 1]{};
    u32 *slotBinCursor_[kMaxWorkers + 1]{};
    u32 *binEntries_ = nullptr;
    u32 binEntryCap_ = 0;
    bool occlusionEnabled_ = true;
    OcclusionStats occlusionStats_{};
    OcclusionCuller occlusionCuller_;
    std::atomic<u32> tileCursor_{0};
    std::atomic<bool> binOk_{true};

    // One counter slot per band or thread: no atomic and no lock in the draw
    // path. Tile workers use their thread slot for the pixel counter.
    u64 bandTriangles_[kMaxWorkers + 1]{};
    u64 bandPixels_[kMaxWorkers + 1]{};
    u32 bandCount_ = 0;

    std::thread workers_[kMaxWorkers];
    u32 workerCount_ = 0;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable done_;
    Job job_{};
    u32 bands_ = 1;
    u32 generation_ = 0;
    u32 pending_ = 0;
    bool stop_ = false;
};

} // namespace apex::backend
