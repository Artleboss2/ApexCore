// Direct3D 11 (Windows), Vulkan (Windows/Linux) and Metal (macOS) backends.
//
// All backends consume the same command buffer as the CPU rasterizer. They
// upload the shared geometry and the linear atlas once per frame, render the
// cascaded shadow maps, draw the indexed commands with a PBR shader and
// resolve the result into the engine DIB (0x00RRGGBB, top-down). A windowed
// run blits the DIB to the swap chain or drawable; a headless run stays
// offscreen.
//
// Only the system API is used: d3d11.dll, d3dcompiler_47.dll and vulkan-1.dll
// (libvulkan.so.1 on Linux) are loaded at run time, so no import library is
// needed, and on macOS the Metal and QuartzCore frameworks are linked direct-
// ly. A machine without them simply falls back to the CPU rasterizer.

#include "backend_gpu/gpu_backend.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32) || defined(__linux__)
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#else
#include <dlfcn.h>
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#endif

#if defined(__APPLE__)
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#endif

#if defined(_WIN32)
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#endif

#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
namespace apex::backend {
namespace {

f32 decodeSrgbByte(u32 byte) noexcept
{
    const f32 c = static_cast<f32>(byte & 0xFFu) * (1.0f / 255.0f);
    return c <= 0.04045f ? c * (1.0f / 12.92f)
                         : std::pow((c + 0.055f) * (1.0f / 1.055f), 2.4f);
}

f32 acesToneMap(f32 x) noexcept
{
    if (x <= 0.0f) {
        return 0.0f;
    }
    const f32 mapped = (x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f);
    return mapped < 0.0f ? 0.0f : (mapped > 1.0f ? 1.0f : mapped);
}

f32 encodeSrgb(f32 linear) noexcept
{
    const f32 c = linear < 0.0f ? 0.0f : (linear > 1.0f ? 1.0f : linear);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

void clearColorFor(Vec3 sky, f32 exposure, u32 debugView, f32 out[4]) noexcept
{
    const bool linearDebug =
        debugView == 1u || debugView == 3u || debugView == 4u || debugView == 6u || debugView == 8u;
    auto channel = [&](f32 v) noexcept {
        const f32 exposed = v * exposure;
        return encodeSrgb(linearDebug ? exposed : acesToneMap(exposed));
    };
    out[0] = channel(sky.x);
    out[1] = channel(sky.y);
    out[2] = channel(sky.z);
    out[3] = 1.0f;
}

Mat4 multiply(const Mat4 &a, const Mat4 &b) noexcept
{
    Mat4 r{};
    for (u32 col = 0; col < 4u; ++col) {
        for (u32 row = 0; row < 4u; ++row) {
            f32 sum = 0.0f;
            for (u32 k = 0; k < 4u; ++k) {
                sum += a.m[k * 4u + row] * b.m[col * 4u + k];
            }
            r.m[col * 4u + row] = sum;
        }
    }
    return r;
}

struct alignas(16) DrawConstants {
    f32 mvp[16];
    f32 model[16];
    f32 baseColor[4];
    f32 material[4]; // roughness, metallic, normalStrength, mipScale
    f32 emissive[4]; // rgb, normalMapEnabled
    f32 uv[4];       // uvScaleX, uvScaleY, uvMeters, textureSlice
    f32 misc[4];     // debugView, exposure, 0, 0
    f32 alpha[4];    // alphaMode, cutoff, opacity, doubleSided
    f32 preset[4];   // preset, animTime, 0, 0
};

struct alignas(16) GpuLightData {
    f32 typePos[4];        // type, position xyz
    f32 dirRange[4];       // direction xyz, range
    f32 colorIntensity[4]; // rgb, intensity
    f32 spot[4];           // innerCos, outerCos, 0, 0
};

struct alignas(16) FrameConstants {
    f32 cameraPos[4];
    f32 cameraFwd[4]; // xyz, orthographic flag
    f32 sky[4];       // rgb, 0
    f32 shadow[4];    // resolution, pcfTaps, lightIndex, cascadeCount
    f32 cascade[4][16];
    f32 cascadeParams[4][4]; // texelWorld, zRange, splitEnd, 0
    GpuLightData lights[16];
    f32 lightCount[4];
};

} // namespace
} // namespace apex::backend
#endif

#if defined(_WIN32)

namespace apex::platform {
void *win32ActiveWindowHandle() noexcept;
}

namespace apex::backend {

namespace {

using PFN_D3D11CreateDeviceAndSwapChain = HRESULT(WINAPI *)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT,
    const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **, ID3D11Device **, D3D_FEATURE_LEVEL *,
    ID3D11DeviceContext **);
using PFN_D3D11CreateDevice = HRESULT(WINAPI *)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
using PFN_D3DCompile = HRESULT(WINAPI *)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *,
                                         ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **,
                                         ID3DBlob **);

template <typename T> void releaseCom(T *&ptr) noexcept
{
    if (ptr != nullptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

const char *kMainShader = R"HLSL(
cbuffer DrawCB : register(b0)
{
    float4x4 gMvp;
    float4x4 gModel;
    float4 gBaseColor;
    float4 gMaterial;
    float4 gEmissive;
    float4 gUv;
    float4 gMisc;
    float4 gAlpha;
    float4 gPreset;
};

struct GpuLight
{
    float4 typePos;
    float4 dirRange;
    float4 colorIntensity;
    float4 spot;
};

cbuffer FrameCB : register(b1)
{
    float4 gCameraPos;
    float4 gCameraFwd;
    float4 gSky;
    float4 gShadow;
    float4x4 gCascade[4];
    float4 gCascadeParams[4];
    GpuLight gLights[16];
    float4 gLightCount;
};

Texture2DArray gAtlas : register(t0);
Texture2DArray gShadowMap : register(t1);
Texture2DArray gNormalAtlas : register(t2);
SamplerState gSampler : register(s0);

struct VSIn
{
    float3 pos : POSITION;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    float3 tangent : TANGENT;
    float tangentSign : TANGENTSIGN;
};

struct VSOut
{
    float4 pos : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float3 tangent : TEXCOORD2;
    float3 localRot : TEXCOORD3;
    float2 uv : TEXCOORD4;
    float tangentSign : TEXCOORD5;
};

VSOut vsMain(VSIn i)
{
    VSOut o;
    float4 clip = mul(gMvp, float4(i.pos, 1.0));
    o.pos = float4(clip.x, clip.y, clip.z * 0.5 + clip.w * 0.5, clip.w);
    o.worldPos = mul(gModel, float4(i.pos, 1.0)).xyz;
    float3 wn = mul((float3x3)gModel, i.normal);
    float nl = length(wn);
    o.normal = nl > 1e-6 ? wn / nl : float3(0.0, 1.0, 0.0);
    float3 wt = mul((float3x3)gModel, i.tangent);
    float tl = length(wt);
    o.tangent = tl > 1e-6 ? wt / tl : float3(1.0, 0.0, 0.0);
    o.localRot = mul((float3x3)gModel, i.pos);
    o.uv = i.uv * float2(gUv.x, gUv.y);
    o.tangentSign = i.tangentSign;
    return o;
}

struct ShadowVSIn
{
    float3 pos : POSITION;
};

struct ShadowVSOut
{
    float4 pos : SV_Position;
};

ShadowVSOut vsShadow(ShadowVSIn i)
{
    ShadowVSOut o;
    float4 clip = mul(gMvp, float4(i.pos, 1.0));
    o.pos = float4(clip.x, clip.y, clip.z * 0.5 + 0.5, 1.0);
    return o;
}

float distributionGGX(float nDotH, float alpha2)
{
    float d = nDotH * nDotH * (alpha2 - 1.0) + 1.0;
    return alpha2 / (3.14159265 * d * d + 1e-7);
}

float geometrySmith(float nDotV, float nDotL, float alpha)
{
    float a2 = alpha * alpha;
    float gv = 2.0 * nDotV / (nDotV + sqrt(a2 + (1.0 - a2) * nDotV * nDotV) + 1e-7);
    float gl = 2.0 * nDotL / (nDotL + sqrt(a2 + (1.0 - a2) * nDotL * nDotL) + 1e-7);
    return gv * gl;
}

float fresnelSchlick(float cosTheta, float f0)
{
    float c = 1.0 - clamp(cosTheta, 0.0, 1.0);
    float c2 = c * c;
    return f0 + (1.0 - f0) * c2 * c2 * c;
}

float shadowVisibility(float3 p, float3 gn, float3 l)
{
    int count = (int)(gShadow.w + 0.5);
    if (count <= 0)
    {
        return 1.0;
    }
    float nDotL = dot(gn, l);
    if (nDotL <= 0.0)
    {
        return 1.0;
    }
    float viewDepth = dot(p - gCameraPos.xyz, gCameraFwd.xyz);
    if (viewDepth < 0.0)
    {
        return 1.0;
    }
    int ci = 0;
    while (ci + 1 < count && viewDepth > gCascadeParams[ci].z)
    {
        ++ci;
    }
    if (viewDepth > gCascadeParams[ci].z)
    {
        return 1.0;
    }
    float ndl = clamp(nDotL, 0.05, 1.0);
    float sinTheta = sqrt(max(0.0, 1.0 - ndl * ndl));
    float tanTheta = sinTheta / ndl;
    float texel = gCascadeParams[ci].x;
    float zRange = gCascadeParams[ci].y;
    float normalOffset = texel * (1.0 + 0.5 * (1.0 - ndl));
    float biasWorld = texel * clamp(0.35 + 0.75 * tanTheta, 0.35, 3.0);
    float4 clip = mul(gCascade[ci], float4(p + gn * normalOffset, 1.0));
    float u = clip.x * 0.5 + 0.5;
    float v = 0.5 - clip.y * 0.5;
    if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0)
    {
        return 1.0;
    }
    float receiver = clip.z * 0.5 + 0.5 - biasWorld / zRange;
    if (receiver <= 0.0)
    {
        return 1.0;
    }
    int res = (int)(gShadow.x + 0.5);
    int cx = (int)(u * (float)res);
    int cy = (int)(v * (float)res);
    int radius = gShadow.y >= 4.5 ? 2 : 1;
    int x0 = max(cx - radius, 0);
    int y0 = max(cy - radius, 0);
    int x1 = min(cx + radius, res - 1);
    int y1 = min(cy + radius, res - 1);
    if (x0 > x1 || y0 > y1)
    {
        return 1.0;
    }
    uint lit = 0;
    uint total = 0;
    for (int yy = y0; yy <= y1; ++yy)
    {
        for (int xx = x0; xx <= x1; ++xx)
        {
            float d = gShadowMap.Load(int4(xx, yy, ci, 0)).r;
            lit += receiver <= d ? 1u : 0u;
            ++total;
        }
    }
    return (float)lit / (float)total;
}

void addLight(inout float3 Lo, float3 n, float3 V, float nDotV, float alpha, float alpha2,
              float3 f0, float3 diffuse, float3 l, float3 lc)
{
    float nDotL = dot(n, l);
    if (nDotL <= 0.0)
    {
        return;
    }
    float3 h = l + V;
    float hLen2 = dot(h, h);
    if (hLen2 < 1e-8)
    {
        return;
    }
    h *= rsqrt(hLen2);
    float nDotH = clamp(dot(n, h), 0.0, 1.0);
    float vDotH = clamp(dot(V, h), 0.0, 1.0);
    float D = distributionGGX(nDotH, alpha2);
    float G = geometrySmith(nDotV, nDotL, alpha);
    float k = D * G / (4.0 * nDotV * nDotL + 1e-6);
    float3 f = float3(fresnelSchlick(vDotH, f0.x), fresnelSchlick(vDotH, f0.y),
                      fresnelSchlick(vDotH, f0.z));
    Lo += (diffuse * (1.0 / 3.14159265) + f * k) * lc * nDotL;
}

float3 encodeSrgb(float3 c)
{
    c = clamp(c, 0.0, 1.0);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, 1.0 / 2.4) - 0.055;
    return lerp(lo, hi, step(0.0031308, c));
}

float3 acesToneMap(float3 x)
{
    x = max(x, 0.0);
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

float4 psMain(VSOut i, bool frontFace : SV_IsFrontFace) : SV_Target
{
    float3 gn = normalize(i.normal);
    if (gAlpha.w > 0.5 && !frontFace)
    {
        gn = -gn;
    }
    float3 dnx = ddx(i.normal);
    float3 dny = ddy(i.normal);
    bool flat = max(length(dnx), length(dny)) < 1e-3;
    float2 uv;
    bool keepUv = (((int)(gMisc.z + 0.5)) & 2) != 0;
    if (flat && !keepUv)
    {
        float3 an = abs(gn);
        float invMeters = 1.0 / max(gUv.z, 0.01);
        if (an.x >= an.y && an.x >= an.z)
        {
            uv = float2(i.localRot.z, i.localRot.y) * invMeters;
        }
        else if (an.y >= an.z)
        {
            uv = float2(i.localRot.x, i.localRot.z) * invMeters;
        }
        else
        {
            uv = float2(i.localRot.x, i.localRot.y) * invMeters;
        }
    }
    else
    {
        uv = i.uv;
    }

    float mipScale = gMaterial.w;
    float2 dx = ddx(uv) * mipScale;
    float2 dy = ddy(uv) * mipScale;
    float slice = gUv.w;
    float2 uvSample = uv;
    float2 uvNormal = uv;
    if (gPreset.x > 1.5 && gPreset.x < 2.5)
    {
        uvSample += float2(gPreset.y * 0.05, gPreset.y * 0.08);
        uvNormal += float2(-gPreset.y * 0.11, gPreset.y * 0.04);
    }
    float4 tex = gAtlas.SampleGrad(gSampler, float3(uvSample, slice), dx, dy);
    float3 albedo = gBaseColor.rgb * tex.rgb;
    if (gPreset.x > 0.5 && gPreset.x < 1.5)
    {
        float variation = 0.85 + 0.30 * (0.5 + 0.5 * sin(i.worldPos.x * 3.1 + i.worldPos.y * 2.3 + i.worldPos.z * 1.7));
        albedo *= variation;
    }
    float texAlpha = tex.a * gAlpha.z;
    if (gAlpha.x > 0.5 && gAlpha.x < 1.5 && texAlpha < gAlpha.y)
    {
        discard;
    }
    float outAlpha = gAlpha.x > 1.5 ? texAlpha : 1.0;
    float metallic = clamp(gMaterial.y, 0.0, 1.0);
    float rough = clamp(gMaterial.x, 0.045, 1.0);
    int debugView = (int)(gMisc.x + 0.5);
    float exposure = gMisc.y;

    if (debugView == 3)
    {
        return float4(encodeSrgb(albedo * exposure), 1.0);
    }
    if (debugView == 6)
    {
        return float4(encodeSrgb(float3(rough, rough, rough) * exposure), 1.0);
    }

    float3 n = gn;
    if (gEmissive.w > 0.5)
    {
        float4 nm = gNormalAtlas.SampleGrad(gSampler, float3(uvNormal, slice), dx, dy);
        float3 mrgb = nm.rgb;
        float3 t = normalize(i.tangent);
        t = t - n * dot(t, n);
        float tl = length(t);
        if (tl < 1e-5)
        {
            float ax = abs(n.y) < 0.9 ? 0.0 : 1.0;
            float ay = abs(n.y) < 0.9 ? 1.0 : 0.0;
            t = float3(ay * n.z, -ax * n.z, ax * n.y - ay * n.x);
            tl = length(t);
        }
        t = tl > 1e-6 ? t / tl : float3(0.0, 0.0, 0.0);
        float sign = i.tangentSign >= 0.0 ? 1.0 : -1.0;
        float3 b = cross(n, t) * sign;
        mrgb.x *= gMaterial.z;
        mrgb.y *= gMaterial.z;
        float3 mn = t * mrgb.x + b * mrgb.y + n * mrgb.z;
        float ml = length(mn);
        if (ml > 1e-6)
        {
            n = mn / ml;
        }
    }

    if (debugView == 4)
    {
        return float4(encodeSrgb((n * 0.5 + 0.5) * exposure), 1.0);
    }

    float alpha = rough * rough;
    float alpha2 = alpha * alpha;
    float3 f0 = 0.04 + (albedo - 0.04) * metallic;
    float3 diffuse = albedo * (1.0 - metallic);
    float3 V = normalize(gCameraPos.xyz - i.worldPos);
    float nDotV = max(dot(n, V), 1e-4);
    float3 Lo = float3(0.0, 0.0, 0.0);

    int lightCount = (int)(gLightCount.x + 0.5);
    if (lightCount > 0)
    {
        int shadowLight = (int)(gShadow.z + 0.5);
        for (int li = 0; li < lightCount && li < 16; ++li)
        {
            GpuLight L = gLights[li];
            int type = (int)(L.typePos.x + 0.5);
            float3 lc = L.colorIntensity.rgb * L.colorIntensity.w;
            float3 l;
            if (type == 0)
            {
                l = -L.dirRange.xyz;
                if (li == shadowLight && gShadow.w > 0.5)
                {
                    float vis = shadowVisibility(i.worldPos, gn, l);
                    if (vis <= 0.0)
                    {
                        continue;
                    }
                    lc *= vis;
                }
            }
            else
            {
                float3 to = L.typePos.yzw - i.worldPos;
                float d2 = dot(to, to);
                if (d2 < 1e-8)
                {
                    continue;
                }
                float dist = sqrt(d2);
                float range = L.dirRange.w;
                if (dist >= range)
                {
                    continue;
                }
                float ratio = dist / range;
                float r2 = ratio * ratio;
                float win = 1.0 - r2 * r2;
                float att = (win > 0.0 ? win * win : 0.0) / (d2 > 0.01 ? d2 : 0.01);
                l = to / dist;
                if (type == 2)
                {
                    float cosA = -dot(L.dirRange.xyz, l);
                    float denom = L.spot.x - L.spot.y;
                    float t = denom > 1e-5 ? clamp((cosA - L.spot.y) / denom, 0.0, 1.0)
                                           : (cosA >= L.spot.x ? 1.0 : 0.0);
                    float cone = t * t * (3.0 - 2.0 * t);
                    if (cone <= 0.0)
                    {
                        continue;
                    }
                    lc *= att * cone;
                }
                else
                {
                    lc *= att;
                }
            }
            addLight(Lo, n, V, nDotV, alpha, alpha2, f0, diffuse, l, lc);
        }
    }
    else
    {
        float3 l = normalize(float3(0.40, 0.82, 0.41));
        addLight(Lo, n, V, nDotV, alpha, alpha2, f0, diffuse, l, float3(2.2, 2.134, 2.046));
    }

    float3 skyAmb = float3(0.30, 0.33, 0.38);
    float3 groundAmb = float3(0.09, 0.08, 0.07);
    float up = clamp(0.5 + 0.5 * n.y, 0.0, 1.0);
    float3 hemi = groundAmb + (skyAmb - groundAmb) * up;
    float ao = 0.55 + 0.45 * up;
    float ambSpec = (1.0 - 0.55 * rough) * ao;
    float3 color = Lo + diffuse * hemi * ao + f0 * hemi * ambSpec + gEmissive.rgb;

    if (debugView <= 2)
    {
        float viewDepth = dot(i.worldPos - gCameraPos.xyz, gCameraFwd.xyz);
        float fog = gCameraFwd.w > 0.5 ? 0.0 : clamp((viewDepth - 70.0) * (1.0 / 130.0), 0.0, 0.85);
        color = lerp(color, gSky.rgb, fog);
    }
    if (debugView == 1)
    {
        return float4(encodeSrgb(color * exposure), outAlpha);
    }
    return float4(encodeSrgb(acesToneMap(color * exposure)), outAlpha);
}
)HLSL";

const char *kBlitShader = R"HLSL(
Texture2D gPresent : register(t0);
SamplerState gBlitSampler : register(s0);

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOut vsBlit(uint id : SV_VertexID)
{
    float2 p = float2(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0);
    VSOut o;
    o.pos = float4(p, 0.0, 1.0);
    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}

float4 psBlit(VSOut i) : SV_Target
{
    float3 c = gPresent.Sample(gBlitSampler, i.uv).rgb;
    return float4(c, 1.0);
}
)HLSL";

class D3D11Backend {
public:
    bool create(void *nativeWindow, u32 width, u32 height) noexcept;
    bool execute(const GpuFrame &frame) noexcept;
    bool present() noexcept;
    bool resize(u32 width, u32 height) noexcept;
    void destroy() noexcept;
    void stats(GpuStats &out) const noexcept;

private:
    bool loadLibraries() noexcept;
    bool createDeviceResources() noexcept;
    bool createSizeResources(u32 width, u32 height) noexcept;
    bool uploadAtlas(const renderer::LinearAtlas *atlas) noexcept;
    bool ensureGeometryBuffers(const renderer::Geometry &geometry) noexcept;
    bool ensureShadowMap(u32 resolution) noexcept;
    bool recreateDevice() noexcept;
    void releaseDeviceResources() noexcept;
    void releaseSizeResources() noexcept;
    void releaseShadowMap() noexcept;
    void releaseAtlas() noexcept;
    void releaseGeometryBuffers() noexcept;
    bool compileShader(const char *source, const char *entry, const char *target,
                       ID3D11VertexShader **vs, ID3D11PixelShader **ps,
                       ID3DBlob **outBlob) noexcept;
    void buildCascades(const GpuFrame &frame, u32 &outCount, u32 &outPcf,
                       u32 &outLightIndex) noexcept;
    void renderShadowPass(const GpuFrame &frame, u32 cascadeCount, u32 pcfTaps,
                          u32 lightIndex) noexcept;
    void renderMainPass(const GpuFrame &frame, u32 cascadeCount, u32 pcfTaps,
                        u32 lightIndex) noexcept;
    bool copyTarget(const GpuFrame &frame) noexcept;

    HMODULE d3d11Module_ = nullptr;
    HMODULE compilerModule_ = nullptr;
    PFN_D3D11CreateDeviceAndSwapChain createDeviceAndSwapChain_ = nullptr;
    PFN_D3D11CreateDevice createDevice_ = nullptr;
    PFN_D3DCompile compile_ = nullptr;

    ID3D11Device *device_ = nullptr;
    ID3D11DeviceContext *context_ = nullptr;
    IDXGISwapChain *swapChain_ = nullptr;
    void *hwnd_ = nullptr;
    bool offscreen_ = false;

    ID3D11VertexShader *mainVS_ = nullptr;
    ID3D11PixelShader *mainPS_ = nullptr;
    ID3D11VertexShader *shadowVS_ = nullptr;
    ID3D11VertexShader *blitVS_ = nullptr;
    ID3D11PixelShader *blitPS_ = nullptr;
    ID3D11InputLayout *mainLayout_ = nullptr;
    ID3D11InputLayout *shadowLayout_ = nullptr;
    ID3D11Buffer *drawCB_ = nullptr;
    ID3D11Buffer *frameCB_ = nullptr;
    ID3D11RasterizerState *rasterState_ = nullptr;
    ID3D11DepthStencilState *depthState_ = nullptr;
    ID3D11BlendState *blendState_ = nullptr;
    ID3D11BlendState *blendStateBlend_ = nullptr;
    ID3D11DepthStencilState *depthStateBlend_ = nullptr;
    ID3D11SamplerState *samplerState_ = nullptr;
    ID3D11SamplerState *blitSampler_ = nullptr;

    ID3D11Texture2D *sceneColor_ = nullptr;
    ID3D11RenderTargetView *sceneRTV_ = nullptr;
    ID3D11Texture2D *sceneDepth_ = nullptr;
    ID3D11DepthStencilView *sceneDSV_ = nullptr;
    ID3D11Texture2D *staging_ = nullptr;
    ID3D11Texture2D *presentTex_ = nullptr;
    ID3D11ShaderResourceView *presentSRV_ = nullptr;

    ID3D11Texture2D *shadowTex_ = nullptr;
    ID3D11DepthStencilView *shadowDSV_[4]{};
    ID3D11ShaderResourceView *shadowSRV_ = nullptr;
    u32 shadowRes_ = 0;

    ID3D11Texture2D *atlasTex_ = nullptr;
    ID3D11ShaderResourceView *atlasSRV_ = nullptr;
    ID3D11Texture2D *normalTex_ = nullptr;
    ID3D11ShaderResourceView *normalSRV_ = nullptr;
    const renderer::LinearAtlas *lastAtlas_ = nullptr;
    bool atlasDirty_ = true;

    ID3D11Buffer *vertexBuffer_ = nullptr;
    ID3D11Buffer *indexBuffer_ = nullptr;
    u32 vertexCapacity_ = 0;
    u32 indexCapacity_ = 0;

    u32 renderWidth_ = 0;
    u32 renderHeight_ = 0;
    u32 clientWidth_ = 0;
    u32 clientHeight_ = 0;
    u32 *lastTarget_ = nullptr;
    bool initialized_ = false;

    u32 frameCounter_ = 0;
    u32 lostFrame_ = 0;
    bool lostFail_ = false;
    u32 resizeFrame_ = 0;
    u32 resizeBackFrame_ = 0;
    u32 resizeRestoreW_ = 0;
    u32 resizeRestoreH_ = 0;
    Mat4 cascadeMat_[4]{};
    f32 cascadeParams_[4][4]{};
    GpuStats stats_{};
};

bool D3D11Backend::loadLibraries() noexcept
{
    if (d3d11Module_ == nullptr) {
        d3d11Module_ = LoadLibraryW(L"d3d11.dll");
    }
    if (d3d11Module_ == nullptr) {
        return false;
    }
    if (createDeviceAndSwapChain_ == nullptr) {
        createDeviceAndSwapChain_ = reinterpret_cast<PFN_D3D11CreateDeviceAndSwapChain>(
            reinterpret_cast<void *>(GetProcAddress(d3d11Module_, "D3D11CreateDeviceAndSwapChain")));
    }
    if (createDevice_ == nullptr) {
        createDevice_ = reinterpret_cast<PFN_D3D11CreateDevice>(
            reinterpret_cast<void *>(GetProcAddress(d3d11Module_, "D3D11CreateDevice")));
    }
    if (createDeviceAndSwapChain_ == nullptr || createDevice_ == nullptr) {
        return false;
    }
    if (compilerModule_ == nullptr) {
        compilerModule_ = LoadLibraryW(L"d3dcompiler_47.dll");
        if (compilerModule_ == nullptr) {
            compilerModule_ = LoadLibraryW(L"d3dcompiler_46.dll");
        }
        if (compilerModule_ == nullptr) {
            compilerModule_ = LoadLibraryW(L"d3dcompiler_43.dll");
        }
    }
    if (compilerModule_ == nullptr) {
        return false;
    }
    if (compile_ == nullptr) {
        compile_ = reinterpret_cast<PFN_D3DCompile>(
            reinterpret_cast<void *>(GetProcAddress(compilerModule_, "D3DCompile")));
    }
    return compile_ != nullptr;
}

bool D3D11Backend::compileShader(const char *source, const char *entry, const char *target,
                                 ID3D11VertexShader **vs, ID3D11PixelShader **ps,
                                 ID3DBlob **outBlob) noexcept
{
    ID3DBlob *blob = nullptr;
    ID3DBlob *errors = nullptr;
    const HRESULT hr = compile_(source, std::strlen(source), "apex_shader", nullptr, nullptr,
                                entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob,
                                &errors);
    if (FAILED(hr) || blob == nullptr) {
        if (errors != nullptr) {
            std::fprintf(stderr, "[Renderbud] shader %s failed: %s\n", entry,
                         static_cast<const char *>(errors->GetBufferPointer()));
            errors->Release();
        }
        releaseCom(blob);
        return false;
    }
    releaseCom(errors);
    HRESULT created = E_FAIL;
    if (vs != nullptr) {
        created = device_->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                              nullptr, vs);
    } else if (ps != nullptr) {
        created = device_->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                             nullptr, ps);
    }
    if (FAILED(created)) {
        releaseCom(blob);
        return false;
    }
    if (outBlob != nullptr) {
        *outBlob = blob;
    } else {
        releaseCom(blob);
    }
    return true;
}

bool D3D11Backend::createDeviceResources() noexcept
{
    if (!loadLibraries()) {
        return false;
    }

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL obtained = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = E_FAIL;

    if (!offscreen_) {
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferCount = 1;
        desc.BufferDesc.Width = clientWidth_ > 0 ? clientWidth_ : 1;
        desc.BufferDesc.Height = clientHeight_ > 0 ? clientHeight_ : 1;
        desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.BufferDesc.RefreshRate.Numerator = 60;
        desc.BufferDesc.RefreshRate.Denominator = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.OutputWindow = static_cast<HWND>(hwnd_);
        desc.SampleDesc.Count = 1;
        desc.Windowed = TRUE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

        hr = createDeviceAndSwapChain_(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels,
                                       static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
                                       D3D11_SDK_VERSION, &desc, &swapChain_, &device_, &obtained,
                                       &context_);
        if (FAILED(hr)) {
            releaseCom(swapChain_);
            releaseCom(context_);
            releaseCom(device_);
            hr = createDeviceAndSwapChain_(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels,
                                           static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
                                           D3D11_SDK_VERSION, &desc, &swapChain_, &device_,
                                           &obtained, &context_);
        }
    } else {
        hr = createDevice_(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels,
                           static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
                           D3D11_SDK_VERSION, &device_, &obtained, &context_);
        if (FAILED(hr)) {
            releaseCom(context_);
            releaseCom(device_);
            hr = createDevice_(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels,
                               static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
                               D3D11_SDK_VERSION, &device_, &obtained, &context_);
        }
    }
    if (FAILED(hr) || device_ == nullptr || context_ == nullptr) {
        return false;
    }

    ID3DBlob *mainVSBlob = nullptr;
    ID3DBlob *shadowVSBlob = nullptr;
    if (!compileShader(kMainShader, "vsMain", "vs_4_0", &mainVS_, nullptr, &mainVSBlob) ||
        !compileShader(kMainShader, "psMain", "ps_4_0", nullptr, &mainPS_, nullptr) ||
        !compileShader(kMainShader, "vsShadow", "vs_4_0", &shadowVS_, nullptr, &shadowVSBlob) ||
        !compileShader(kBlitShader, "vsBlit", "vs_4_0", &blitVS_, nullptr, nullptr) ||
        !compileShader(kBlitShader, "psBlit", "ps_4_0", nullptr, &blitPS_, nullptr)) {
        releaseCom(mainVSBlob);
        releaseCom(shadowVSBlob);
        return false;
    }

    const D3D11_INPUT_ELEMENT_DESC mainElements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TANGENT", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TANGENTSIGN", 0, DXGI_FORMAT_R32_FLOAT, 0, 44, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    hr = device_->CreateInputLayout(mainElements, 5, mainVSBlob->GetBufferPointer(),
                                    mainVSBlob->GetBufferSize(), &mainLayout_);
    if (FAILED(hr)) {
        releaseCom(mainVSBlob);
        releaseCom(shadowVSBlob);
        return false;
    }
    const D3D11_INPUT_ELEMENT_DESC shadowElements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    hr = device_->CreateInputLayout(shadowElements, 1, shadowVSBlob->GetBufferPointer(),
                                    shadowVSBlob->GetBufferSize(), &shadowLayout_);
    releaseCom(mainVSBlob);
    releaseCom(shadowVSBlob);
    if (FAILED(hr)) {
        return false;
    }

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(DrawConstants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&cb, nullptr, &drawCB_))) {
        return false;
    }
    cb.ByteWidth = sizeof(FrameConstants);
    if (FAILED(device_->CreateBuffer(&cb, nullptr, &frameCB_))) {
        return false;
    }

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.FrontCounterClockwise = FALSE;
    rd.DepthBias = 0;
    rd.DepthBiasClamp = 0.0f;
    rd.SlopeScaledDepthBias = 0.0f;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = FALSE;
    rd.MultisampleEnable = FALSE;
    rd.AntialiasedLineEnable = FALSE;
    if (FAILED(device_->CreateRasterizerState(&rd, &rasterState_))) {
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS;
    ds.StencilEnable = FALSE;
    if (FAILED(device_->CreateDepthStencilState(&ds, &depthState_))) {
        return false;
    }

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = FALSE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&bd, &blendState_))) {
        return false;
    }
    D3D11_BLEND_DESC bdB{};
    bdB.RenderTarget[0].BlendEnable = TRUE;
    bdB.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bdB.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bdB.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bdB.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bdB.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bdB.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bdB.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&bdB, &blendStateBlend_))) {
        return false;
    }
    D3D11_DEPTH_STENCIL_DESC dsB{};
    dsB.DepthEnable = TRUE;
    dsB.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsB.DepthFunc = D3D11_COMPARISON_LESS;
    dsB.StencilEnable = FALSE;
    if (FAILED(device_->CreateDepthStencilState(&dsB, &depthStateBlend_))) {
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_ANISOTROPIC;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MinLOD = 0.0f;
    sd.MaxLOD = 6.0f;
    sd.MaxAnisotropy = 16;
    if (FAILED(device_->CreateSamplerState(&sd, &samplerState_))) {
        return false;
    }
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxAnisotropy = 1;
    if (FAILED(device_->CreateSamplerState(&sd, &blitSampler_))) {
        return false;
    }
    return true;
}

bool D3D11Backend::createSizeResources(u32 width, u32 height) noexcept
{
    releaseSizeResources();
    renderWidth_ = width > 0 ? width : 1;
    renderHeight_ = height > 0 ? height : 1;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = renderWidth_;
    td.Height = renderHeight_;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &sceneColor_))) {
        return false;
    }
    if (FAILED(device_->CreateRenderTargetView(sceneColor_, nullptr, &sceneRTV_))) {
        return false;
    }

    td.Format = DXGI_FORMAT_D32_FLOAT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &sceneDepth_))) {
        return false;
    }
    if (FAILED(device_->CreateDepthStencilView(sceneDepth_, nullptr, &sceneDSV_))) {
        return false;
    }

    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &staging_))) {
        return false;
    }

    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = 0;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &presentTex_))) {
        return false;
    }
    if (FAILED(device_->CreateShaderResourceView(presentTex_, nullptr, &presentSRV_))) {
        return false;
    }
    return true;
}

void D3D11Backend::releaseSizeResources() noexcept
{
    releaseCom(presentSRV_);
    releaseCom(presentTex_);
    releaseCom(staging_);
    releaseCom(sceneDSV_);
    releaseCom(sceneDepth_);
    releaseCom(sceneRTV_);
    releaseCom(sceneColor_);
}

void D3D11Backend::releaseShadowMap() noexcept
{
    for (u32 i = 0; i < 4u; ++i) {
        releaseCom(shadowDSV_[i]);
    }
    releaseCom(shadowSRV_);
    releaseCom(shadowTex_);
    shadowRes_ = 0;
}

bool D3D11Backend::ensureShadowMap(u32 resolution) noexcept
{
    if (resolution < 256u) {
        resolution = 256u;
    }
    if (resolution > 2048u) {
        resolution = 2048u;
    }
    if (shadowTex_ != nullptr && shadowRes_ == resolution) {
        return true;
    }
    releaseShadowMap();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = resolution;
    td.Height = resolution;
    td.MipLevels = 1;
    td.ArraySize = 4;
    td.Format = DXGI_FORMAT_R32_TYPELESS;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &shadowTex_))) {
        return false;
    }
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format = DXGI_FORMAT_D32_FLOAT;
    dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
    dsv.Texture2DArray.MipSlice = 0;
    dsv.Texture2DArray.ArraySize = 1;
    for (u32 i = 0; i < 4u; ++i) {
        dsv.Texture2DArray.FirstArraySlice = i;
        if (FAILED(device_->CreateDepthStencilView(shadowTex_, &dsv, &shadowDSV_[i]))) {
            releaseShadowMap();
            return false;
        }
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    srv.Texture2DArray.MostDetailedMip = 0;
    srv.Texture2DArray.MipLevels = 1;
    srv.Texture2DArray.FirstArraySlice = 0;
    srv.Texture2DArray.ArraySize = 4;
    if (FAILED(device_->CreateShaderResourceView(shadowTex_, &srv, &shadowSRV_))) {
        releaseShadowMap();
        return false;
    }
    shadowRes_ = resolution;
    return true;
}

void D3D11Backend::releaseAtlas() noexcept
{
    releaseCom(normalSRV_);
    releaseCom(normalTex_);
    releaseCom(atlasSRV_);
    releaseCom(atlasTex_);
    lastAtlas_ = nullptr;
    atlasDirty_ = true;
}

bool D3D11Backend::uploadAtlas(const renderer::LinearAtlas *atlas) noexcept
{
    if (atlas == nullptr || atlas->pixels == nullptr) {
        return false;
    }
    if (!atlasDirty_ && lastAtlas_ == atlas && atlasTex_ != nullptr) {
        return true;
    }
    releaseAtlas();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = renderer::kTileSize;
    td.Height = renderer::kTileSize;
    td.MipLevels = renderer::kAtlasMipCount;
    td.ArraySize = renderer::kTextureCount;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &atlasTex_))) {
        return false;
    }
    if (FAILED(device_->CreateShaderResourceView(atlasTex_, nullptr, &atlasSRV_))) {
        return false;
    }
    const bool hasNormal = atlas->normalPixels != nullptr;
    if (hasNormal) {
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &normalTex_))) {
            return false;
        }
        if (FAILED(device_->CreateShaderResourceView(normalTex_, nullptr, &normalSRV_))) {
            return false;
        }
    }

    f32 *temp = static_cast<f32 *>(std::malloc(static_cast<usize>(renderer::kTileSize) *
                                               renderer::kTileSize * 4u * sizeof(f32)));
    if (temp == nullptr) {
        return false;
    }
    bool ok = true;
    for (u32 slice = 0; slice < renderer::kTextureCount && ok; ++slice) {
        for (u32 level = 0; level < renderer::kAtlasMipCount && ok; ++level) {
            const u32 levelSize = renderer::kTileSize >> level;
            const u32 atlasSize = renderer::kAtlasSize >> level;
            const usize tileBase = static_cast<usize>((slice / 4u) * levelSize) * atlasSize +
                                   static_cast<usize>(slice % 4u) * levelSize;
            const usize srcOffset = (static_cast<usize>(atlas->levelOffset[level]) + tileBase) * 4u;
            const f32 *src = atlas->pixels + srcOffset;
            for (u32 y = 0; y < levelSize; ++y) {
                std::memcpy(temp + static_cast<usize>(y) * levelSize * 4u,
                            src + static_cast<usize>(y) * atlasSize * 4u,
                            static_cast<usize>(levelSize) * 4u * sizeof(f32));
            }
            const UINT sub = D3D11CalcSubresource(level, slice, renderer::kAtlasMipCount);
            context_->UpdateSubresource(atlasTex_, sub, nullptr, temp,
                                        levelSize * 4u * static_cast<u32>(sizeof(f32)), 0);
            if (hasNormal) {
                const f32 *nsrc = atlas->normalPixels + srcOffset;
                for (u32 y = 0; y < levelSize; ++y) {
                    std::memcpy(temp + static_cast<usize>(y) * levelSize * 4u,
                                nsrc + static_cast<usize>(y) * atlasSize * 4u,
                                static_cast<usize>(levelSize) * 4u * sizeof(f32));
                }
                context_->UpdateSubresource(normalTex_, sub, nullptr, temp,
                                            levelSize * 4u * static_cast<u32>(sizeof(f32)), 0);
            }
        }
    }
    std::free(temp);
    if (!ok) {
        return false;
    }
    lastAtlas_ = atlas;
    atlasDirty_ = false;
    return true;
}

void D3D11Backend::releaseGeometryBuffers() noexcept
{
    releaseCom(vertexBuffer_);
    releaseCom(indexBuffer_);
    vertexCapacity_ = 0;
    indexCapacity_ = 0;
}

bool D3D11Backend::ensureGeometryBuffers(const renderer::Geometry &geometry) noexcept
{
    if (geometry.vertices == nullptr || geometry.indices == nullptr ||
        geometry.vertexCapacity == 0 || geometry.indexCapacity == 0) {
        return false;
    }
    if (vertexBuffer_ != nullptr && vertexCapacity_ == geometry.vertexCapacity &&
        indexBuffer_ != nullptr && indexCapacity_ == geometry.indexCapacity) {
        return true;
    }
    releaseGeometryBuffers();
    D3D11_BUFFER_DESC bd{};
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.ByteWidth = geometry.vertexCapacity * static_cast<u32>(sizeof(renderer::Vertex));
    if (FAILED(device_->CreateBuffer(&bd, nullptr, &vertexBuffer_))) {
        return false;
    }
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    bd.ByteWidth = geometry.indexCapacity * static_cast<u32>(sizeof(u32));
    if (FAILED(device_->CreateBuffer(&bd, nullptr, &indexBuffer_))) {
        releaseGeometryBuffers();
        return false;
    }
    vertexCapacity_ = geometry.vertexCapacity;
    indexCapacity_ = geometry.indexCapacity;
    return true;
}

void D3D11Backend::buildCascades(const GpuFrame &frame, u32 &outCount, u32 &outPcf,
                                 u32 &outLightIndex) noexcept
{
    outCount = 0;
    outPcf = 3;
    outLightIndex = 0;
    if (frame.shadowQuality == 0u || frame.shadowResolution == 0u || frame.lights == nullptr ||
        frame.lights->count == 0u) {
        return;
    }
    u32 count = 0;
    switch (frame.shadowQuality) {
    case 1u:
        count = 2u;
        break;
    case 2u:
        count = 3u;
        break;
    case 3u:
        count = 4u;
        break;
    default:
        return;
    }
    u32 lightIndex = 0;
    bool found = false;
    for (u32 i = 0; i < frame.lights->count && i < renderer::kMaxLights; ++i) {
        if (frame.lights->lights[i].type == renderer::LightType::Directional) {
            lightIndex = i;
            found = true;
            break;
        }
    }
    if (!found) {
        return;
    }
    const renderer::Light &light = frame.lights->lights[lightIndex];
    const ViewInfo &view = frame.view;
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
    auto sliceCorners = [&](f32 n, f32 farDist, Vec3 out[8]) noexcept {
        const f32 hhN = view.orthographic ? view.orthoHalfHeight : tanHalf * n;
        const f32 hhF = view.orthographic ? view.orthoHalfHeight : tanHalf * farDist;
        const f32 hwN = hhN * view.aspect;
        const f32 hwF = hhF * view.aspect;
        const Vec3 cN = view.position + fwd * n;
        const Vec3 cF = view.position + fwd * farDist;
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
    const f32 resF = static_cast<f32>(frame.shadowResolution);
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
            radius = std::fmax(radius, std::sqrt(dot(d, d)));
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
        cascadeMat_[i] = m;
        cascadeParams_[i][0] = texel;
        cascadeParams_[i][1] = zRange;
        cascadeParams_[i][2] = split;
        cascadeParams_[i][3] = 0.0f;
        previous = split;
    }
    outCount = count;
    outPcf = frame.shadowQuality == 3u ? 5u : 3u;
    outLightIndex = lightIndex;
}

void D3D11Backend::renderShadowPass(const GpuFrame &frame, u32 cascadeCount, u32 pcfTaps,
                                    u32 lightIndex) noexcept
{
    (void)pcfTaps;
    (void)lightIndex;
    if (cascadeCount == 0u || shadowTex_ == nullptr || frame.geometry == nullptr ||
        frame.commands == nullptr) {
        return;
    }
    const renderer::Geometry &geometry = *frame.geometry;
    const u32 res = shadowRes_;
    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<f32>(res);
    vp.Height = static_cast<f32>(res);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    context_->RSSetViewports(1, &vp);
    context_->RSSetState(rasterState_);
    context_->OMSetDepthStencilState(depthState_, 0);
    context_->OMSetBlendState(blendState_, nullptr, 0xFFFFFFFFu);
    context_->IASetInputLayout(shadowLayout_);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT stride = static_cast<UINT>(sizeof(renderer::Vertex));
    const UINT offset = 0;
    ID3D11Buffer *vb = vertexBuffer_;
    ID3D11Buffer *ib = indexBuffer_;
    context_->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    context_->IASetIndexBuffer(ib, DXGI_FORMAT_R32_UINT, 0);
    context_->VSSetShader(shadowVS_, nullptr, 0);
    context_->PSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer *cb = drawCB_;
    context_->VSSetConstantBuffers(0, 1, &cb);

    for (u32 cascade = 0; cascade < cascadeCount && cascade < 4u; ++cascade) {
        ID3D11DepthStencilView *dsv = shadowDSV_[cascade];
        context_->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        context_->OMSetRenderTargets(0, nullptr, dsv);
        for (u32 ci = 0; ci < frame.count; ++ci) {
            const renderer::RenderCommand &command = frame.commands[ci];
            if (static_cast<renderer::CommandType>(command.type) !=
                renderer::CommandType::DrawIndexed) {
                continue;
            }
            if (command.mesh >= renderer::kMeshCount || command.indexCount == 0u) {
                continue;
            }
            if (geometry.meshes[command.mesh].indexCount == 0u) {
                continue;
            }
            const u32 instanceCount =
                (command.instanceCount > 1u && command.instances != nullptr)
                    ? command.instanceCount
                    : 1u;
            for (u32 inst = 0u; inst < instanceCount; ++inst) {
                const f32 *srcModel = instanceCount > 1u ? command.instances[inst].model
                                                        : command.model;
                Mat4 model{};
                std::memcpy(model.m, srcModel, sizeof(model.m));
                const Mat4 mvp = multiply(cascadeMat_[cascade], model);
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(context_->Map(drawCB_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    return;
                }
                DrawConstants *c = static_cast<DrawConstants *>(mapped.pData);
                std::memset(c, 0, sizeof(DrawConstants));
                std::memcpy(c->mvp, mvp.m, sizeof(c->mvp));
                std::memcpy(c->model, model.m, sizeof(c->model));
                context_->Unmap(drawCB_, 0);
                context_->DrawIndexed(command.indexCount, command.firstIndex,
                                      command.firstVertex);
            }
        }
    }
    ID3D11RenderTargetView *rtv = sceneRTV_;
    ID3D11DepthStencilView *dsv = sceneDSV_;
    context_->OMSetRenderTargets(1, &rtv, dsv);
}

void D3D11Backend::renderMainPass(const GpuFrame &frame, u32 cascadeCount, u32 pcfTaps,
                                  u32 lightIndex) noexcept
{
    f32 sky[4];
    clearColorFor(frame.skyColor, frame.exposure, frame.debugView, sky);
    context_->ClearRenderTargetView(sceneRTV_, sky);
    context_->ClearDepthStencilView(sceneDSV_, D3D11_CLEAR_DEPTH, 1.0f, 0);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<f32>(renderWidth_);
    vp.Height = static_cast<f32>(renderHeight_);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    context_->RSSetViewports(1, &vp);
    context_->RSSetState(rasterState_);
    context_->OMSetDepthStencilState(depthState_, 0);
    context_->OMSetBlendState(blendState_, nullptr, 0xFFFFFFFFu);
    ID3D11RenderTargetView *rtv = sceneRTV_;
    ID3D11DepthStencilView *dsv = sceneDSV_;
    context_->OMSetRenderTargets(1, &rtv, dsv);
    context_->IASetInputLayout(mainLayout_);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT stride = static_cast<UINT>(sizeof(renderer::Vertex));
    const UINT offset = 0;
    ID3D11Buffer *vb = vertexBuffer_;
    ID3D11Buffer *ib = indexBuffer_;
    context_->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    context_->IASetIndexBuffer(ib, DXGI_FORMAT_R32_UINT, 0);
    context_->VSSetShader(mainVS_, nullptr, 0);
    context_->PSSetShader(mainPS_, nullptr, 0);
    ID3D11Buffer *cbs[2] = {drawCB_, frameCB_};
    context_->VSSetConstantBuffers(0, 1, &cbs[0]);
    context_->PSSetConstantBuffers(0, 2, cbs);

    ID3D11ShaderResourceView *srvs[3] = {atlasSRV_, shadowSRV_, normalSRV_};
    context_->PSSetShaderResources(0, 3, srvs);
    ID3D11SamplerState *samplers[1] = {samplerState_};
    context_->PSSetSamplers(0, 1, samplers);

    FrameConstants fc{};
    fc.cameraPos[0] = frame.view.position.x;
    fc.cameraPos[1] = frame.view.position.y;
    fc.cameraPos[2] = frame.view.position.z;
    fc.cameraPos[3] = 0.0f;
    fc.cameraFwd[0] = frame.view.forward.x;
    fc.cameraFwd[1] = frame.view.forward.y;
    fc.cameraFwd[2] = frame.view.forward.z;
    fc.cameraFwd[3] = frame.view.orthographic ? 1.0f : 0.0f;
    fc.sky[0] = frame.skyColor.x;
    fc.sky[1] = frame.skyColor.y;
    fc.sky[2] = frame.skyColor.z;
    fc.sky[3] = 0.0f;
    fc.shadow[0] = static_cast<f32>(shadowRes_);
    fc.shadow[1] = static_cast<f32>(pcfTaps);
    fc.shadow[2] = static_cast<f32>(lightIndex);
    fc.shadow[3] = static_cast<f32>(cascadeCount);
    for (u32 i = 0; i < 4u; ++i) {
        std::memcpy(fc.cascade[i], cascadeMat_[i].m, sizeof(fc.cascade[i]));
        std::memcpy(fc.cascadeParams[i], cascadeParams_[i], sizeof(fc.cascadeParams[i]));
    }
    u32 lightCount = 0;
    if (frame.lights != nullptr) {
        lightCount = frame.lights->count < renderer::kMaxLights ? frame.lights->count
                                                               : renderer::kMaxLights;
        for (u32 i = 0; i < lightCount; ++i) {
            const renderer::Light &l = frame.lights->lights[i];
            GpuLightData &dst = fc.lights[i];
            dst.typePos[0] = static_cast<f32>(static_cast<u32>(l.type));
            dst.typePos[1] = l.position.x;
            dst.typePos[2] = l.position.y;
            dst.typePos[3] = l.position.z;
            dst.dirRange[0] = l.direction.x;
            dst.dirRange[1] = l.direction.y;
            dst.dirRange[2] = l.direction.z;
            dst.dirRange[3] = l.range;
            dst.colorIntensity[0] = l.color.x;
            dst.colorIntensity[1] = l.color.y;
            dst.colorIntensity[2] = l.color.z;
            dst.colorIntensity[3] = l.intensity;
            dst.spot[0] = l.innerCos;
            dst.spot[1] = l.outerCos;
            dst.spot[2] = 0.0f;
            dst.spot[3] = 0.0f;
        }
    }
    fc.lightCount[0] = static_cast<f32>(lightCount);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(context_->Map(frameCB_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, &fc, sizeof(fc));
        context_->Unmap(frameCB_, 0);
    }

    const bool normalMapsEnabled = [] {
        const char *value = std::getenv("APEX_NORMALMAP");
        return value == nullptr || std::atoi(value) != 0;
    }();

    for (u32 ci = 0; ci < frame.count; ++ci) {
        const renderer::RenderCommand &command = frame.commands[ci];
        if (static_cast<renderer::CommandType>(command.type) !=
            renderer::CommandType::DrawIndexed) {
            continue;
        }
        if (command.indexCount == 0u) {
            continue;
        }
        const u32 instanceCount =
            (command.instanceCount > 1u && command.instances != nullptr)
                ? command.instanceCount
                : 1u;
        const bool blend = command.alphaMode == static_cast<u32>(renderer::AlphaMode::Blend);
        context_->OMSetBlendState(blend ? blendStateBlend_ : blendState_, nullptr, 0xFFFFFFFFu);
        context_->OMSetDepthStencilState(blend ? depthStateBlend_ : depthState_, 0);
        for (u32 inst = 0u; inst < instanceCount; ++inst) {
            const f32 *srcMvp = instanceCount > 1u ? command.instances[inst].mvp : command.mvp;
            const f32 *srcModel =
                instanceCount > 1u ? command.instances[inst].model : command.model;
            D3D11_MAPPED_SUBRESOURCE map{};
            if (FAILED(context_->Map(drawCB_, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
                return;
            }
            DrawConstants *c = static_cast<DrawConstants *>(map.pData);
            std::memset(c, 0, sizeof(DrawConstants));
            std::memcpy(c->mvp, srcMvp, sizeof(c->mvp));
            std::memcpy(c->model, srcModel, sizeof(c->model));
            c->baseColor[0] = decodeSrgbByte((command.color >> 16) & 0xFFu);
            c->baseColor[1] = decodeSrgbByte((command.color >> 8) & 0xFFu);
            c->baseColor[2] = decodeSrgbByte(command.color & 0xFFu);
            c->baseColor[3] = 1.0f;
            const renderer::TextureId texId = static_cast<renderer::TextureId>(command.texture);
            const f32 normalStrength =
                normalMapsEnabled ? renderer::materialNormalStrength(texId) : 0.0f;
            c->material[0] = command.roughness;
            c->material[1] = command.metallic;
            c->material[2] = normalStrength;
            c->material[3] = std::pow(2.0f, renderer::materialMipBias(texId));
            c->emissive[0] = command.emissiveR;
            c->emissive[1] = command.emissiveG;
            c->emissive[2] = command.emissiveB;
            c->emissive[3] = (normalStrength > 0.0f && normalSRV_ != nullptr) ? 1.0f : 0.0f;
            c->uv[0] = command.uvScaleX;
            c->uv[1] = command.uvScaleY;
            c->uv[2] = command.uvMeters > 0.01f ? command.uvMeters : 1.0f;
            c->uv[3] = static_cast<f32>(command.texture);
            c->misc[0] = static_cast<f32>(frame.debugView);
            c->misc[1] = frame.exposure;
            c->misc[2] = static_cast<f32>(command.flags);
            c->misc[3] = 0.0f;
            c->alpha[0] = static_cast<f32>(command.alphaMode);
            c->alpha[1] = command.alphaCutoff;
            c->alpha[2] = command.opacity;
            c->alpha[3] = (command.flags & renderer::kRenderDoubleSided) != 0u ? 1.0f : 0.0f;
            c->preset[0] = static_cast<f32>(command.preset);
            c->preset[1] = command.animTime;
            c->emissive[0] *= command.emissiveIntensity;
            c->emissive[1] *= command.emissiveIntensity;
            c->emissive[2] *= command.emissiveIntensity;
            context_->Unmap(drawCB_, 0);
            context_->DrawIndexed(command.indexCount, command.firstIndex, command.firstVertex);
            ++stats_.drawCalls;
            stats_.triangles += command.indexCount / 3u;
        }
    }
    context_->OMSetBlendState(blendState_, nullptr, 0xFFFFFFFFu);
    context_->OMSetDepthStencilState(depthState_, 0);
}

bool D3D11Backend::copyTarget(const GpuFrame &frame) noexcept
{
    if (frame.target == nullptr || staging_ == nullptr || sceneColor_ == nullptr) {
        return false;
    }
    context_->CopyResource(staging_, sceneColor_);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(context_->Map(staging_, 0, D3D11_MAP_READ, 0, &map))) {
        return false;
    }
    const u32 width = renderWidth_;
    const u32 height = renderHeight_;
    for (u32 y = 0; y < height; ++y) {
        const u32 *src = reinterpret_cast<const u32 *>(
            static_cast<const u8 *>(map.pData) + static_cast<usize>(y) * map.RowPitch);
        u32 *dst = frame.target + static_cast<usize>(y) * width;
        for (u32 x = 0; x < width; ++x) {
            dst[x] = src[x] & 0x00FFFFFFu;
        }
    }
    context_->Unmap(staging_, 0);
    return true;
}

bool D3D11Backend::execute(const GpuFrame &frame) noexcept
{
    if (!initialized_ || device_ == nullptr || context_ == nullptr) {
        return false;
    }
    if (frame.commands == nullptr || frame.geometry == nullptr || frame.atlas == nullptr ||
        frame.target == nullptr || frame.width == 0 || frame.height == 0) {
        return false;
    }
    ++frameCounter_;
    if (lostFrame_ > 0u && frameCounter_ == lostFrame_) {
        if (lostFail_) {
            destroy();
            return false;
        }
        if (!recreateDevice()) {
            destroy();
            return false;
        }
    }
    if (resizeFrame_ > 0u && frameCounter_ == resizeFrame_) {
        resizeRestoreW_ = clientWidth_;
        resizeRestoreH_ = clientHeight_;
        if (!resize(clientWidth_ + 64u, clientHeight_ + 36u)) {
            destroy();
            return false;
        }
        resizeBackFrame_ = frameCounter_ + 1u;
    } else if (resizeBackFrame_ > 0u && frameCounter_ == resizeBackFrame_) {
        resizeBackFrame_ = 0u;
        if (!resize(resizeRestoreW_, resizeRestoreH_)) {
            destroy();
            return false;
        }
    }
    const HRESULT removed = device_->GetDeviceRemovedReason();
    if (FAILED(removed)) {
        if (!recreateDevice()) {
            destroy();
            return false;
        }
    }
    if (frame.width != renderWidth_ || frame.height != renderHeight_) {
        if (!createSizeResources(frame.width, frame.height)) {
            return false;
        }
    }
    if (!ensureGeometryBuffers(*frame.geometry)) {
        return false;
    }
    if (!uploadAtlas(frame.atlas)) {
        return false;
    }
    if (frame.shadowQuality != 0u && frame.shadowResolution != 0u) {
        if (!ensureShadowMap(frame.shadowResolution)) {
            return false;
        }
    }

    D3D11_MAPPED_SUBRESOURCE vbMap{};
    if (FAILED(context_->Map(vertexBuffer_, 0, D3D11_MAP_WRITE_DISCARD, 0, &vbMap))) {
        return false;
    }
    std::memcpy(vbMap.pData, frame.geometry->vertices,
                static_cast<usize>(vertexCapacity_) * sizeof(renderer::Vertex));
    context_->Unmap(vertexBuffer_, 0);
    D3D11_MAPPED_SUBRESOURCE ibMap{};
    if (FAILED(context_->Map(indexBuffer_, 0, D3D11_MAP_WRITE_DISCARD, 0, &ibMap))) {
        return false;
    }
    std::memcpy(ibMap.pData, frame.geometry->indices,
                static_cast<usize>(indexCapacity_) * sizeof(u32));
    context_->Unmap(indexBuffer_, 0);

    u32 cascadeCount = 0;
    u32 pcfTaps = 3;
    u32 lightIndex = 0;
    buildCascades(frame, cascadeCount, pcfTaps, lightIndex);
    if (cascadeCount > 0u) {
        renderShadowPass(frame, cascadeCount, pcfTaps, lightIndex);
    }
    renderMainPass(frame, cascadeCount, pcfTaps, lightIndex);
    if (!copyTarget(frame)) {
        return false;
    }
    lastTarget_ = frame.target;
    ++stats_.frames;
    stats_.pixels += static_cast<u64>(renderWidth_) * renderHeight_;
    stats_.width = renderWidth_;
    stats_.height = renderHeight_;
    return true;
}

bool D3D11Backend::present() noexcept
{
    if (!initialized_ || offscreen_ || swapChain_ == nullptr || context_ == nullptr) {
        return true;
    }
    if (lastTarget_ == nullptr || presentTex_ == nullptr || presentSRV_ == nullptr) {
        return true;
    }
    context_->UpdateSubresource(presentTex_, 0, nullptr, lastTarget_, renderWidth_ * 4u, 0);

    ID3D11Texture2D *back = nullptr;
    if (FAILED(swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                     reinterpret_cast<void **>(&back))) ||
        back == nullptr) {
        return false;
    }
    ID3D11RenderTargetView *backRTV = nullptr;
    const HRESULT rtvHr = device_->CreateRenderTargetView(back, nullptr, &backRTV);
    if (FAILED(rtvHr) || backRTV == nullptr) {
        releaseCom(back);
        return false;
    }
    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<f32>(clientWidth_ > 0 ? clientWidth_ : 1);
    vp.Height = static_cast<f32>(clientHeight_ > 0 ? clientHeight_ : 1);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    context_->RSSetViewports(1, &vp);
    context_->RSSetState(rasterState_);
    context_->OMSetDepthStencilState(nullptr, 0);
    context_->OMSetBlendState(blendState_, nullptr, 0xFFFFFFFFu);
    context_->OMSetRenderTargets(1, &backRTV, nullptr);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(blitVS_, nullptr, 0);
    context_->PSSetShader(blitPS_, nullptr, 0);
    ID3D11ShaderResourceView *srv = presentSRV_;
    context_->PSSetShaderResources(0, 1, &srv);
    ID3D11SamplerState *smp = blitSampler_;
    context_->PSSetSamplers(0, 1, &smp);
    context_->Draw(3, 0);
    ID3D11ShaderResourceView *nullSrv = nullptr;
    context_->PSSetShaderResources(0, 1, &nullSrv);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    releaseCom(backRTV);
    releaseCom(back);

    const HRESULT hr = swapChain_->Present(1, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        if (!recreateDevice()) {
            destroy();
            return false;
        }
        return true;
    }
    if (FAILED(hr)) {
        return false;
    }
    return true;
}

bool D3D11Backend::resize(u32 width, u32 height) noexcept
{
    if (!initialized_) {
        return false;
    }
    if (width == 0 || height == 0) {
        return true;
    }
    if (offscreen_ || swapChain_ == nullptr) {
        clientWidth_ = width;
        clientHeight_ = height;
        return true;
    }
    if (width == clientWidth_ && height == clientHeight_) {
        return true;
    }
    const HRESULT hr = swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        clientWidth_ = width;
        clientHeight_ = height;
        if (!recreateDevice()) {
            destroy();
            return false;
        }
        ++stats_.resizes;
        return true;
    }
    if (FAILED(hr)) {
        return false;
    }
    clientWidth_ = width;
    clientHeight_ = height;
    ++stats_.resizes;
    return true;
}

bool D3D11Backend::recreateDevice() noexcept
{
    releaseDeviceResources();
    if (!createDeviceResources()) {
        releaseDeviceResources();
        return false;
    }
    if (!createSizeResources(renderWidth_, renderHeight_)) {
        releaseDeviceResources();
        return false;
    }
    atlasDirty_ = true;
    lastAtlas_ = nullptr;
    ++stats_.resets;
    return true;
}

void D3D11Backend::releaseDeviceResources() noexcept
{
    releaseGeometryBuffers();
    releaseAtlas();
    releaseShadowMap();
    releaseSizeResources();
    releaseCom(blitSampler_);
    releaseCom(samplerState_);
    releaseCom(blendState_);
    releaseCom(blendStateBlend_);
    releaseCom(depthStateBlend_);
    releaseCom(depthState_);
    releaseCom(rasterState_);
    releaseCom(frameCB_);
    releaseCom(drawCB_);
    releaseCom(shadowLayout_);
    releaseCom(mainLayout_);
    releaseCom(blitPS_);
    releaseCom(blitVS_);
    releaseCom(shadowVS_);
    releaseCom(mainPS_);
    releaseCom(mainVS_);
    releaseCom(swapChain_);
    releaseCom(context_);
    releaseCom(device_);
    lastTarget_ = nullptr;
}

bool D3D11Backend::create(void *nativeWindow, u32 width, u32 height) noexcept
{
    (void)nativeWindow;
    if (initialized_) {
        return true;
    }
    if (const char *fail = std::getenv("APEX_GPU_FAIL")) {
        if (std::atoi(fail) != 0) {
            return false;
        }
    }
    if (const char *gpu = std::getenv("APEX_GPU")) {
        if (std::atoi(gpu) == 0) {
            return false;
        }
    }
    if (const char *renderer = std::getenv("APEX_RENDERER")) {
        if (std::strcmp(renderer, "cpu") == 0) {
            return false;
        }
    }
    hwnd_ = platform::win32ActiveWindowHandle();
    offscreen_ = hwnd_ == nullptr;
    renderWidth_ = width > 0 ? width : 1;
    renderHeight_ = height > 0 ? height : 1;
    if (offscreen_) {
        clientWidth_ = renderWidth_;
        clientHeight_ = renderHeight_;
    } else {
        RECT rect{};
        GetClientRect(static_cast<HWND>(hwnd_), &rect);
        clientWidth_ = static_cast<u32>(rect.right - rect.left);
        clientHeight_ = static_cast<u32>(rect.bottom - rect.top);
        if (clientWidth_ == 0) {
            clientWidth_ = 1;
        }
        if (clientHeight_ == 0) {
            clientHeight_ = 1;
        }
    }
    if (const char *lost = std::getenv("APEX_GPU_LOST")) {
        const int parsed = std::atoi(lost);
        if (parsed > 0) {
            lostFrame_ = static_cast<u32>(parsed);
        }
    }
    if (const char *lostFail = std::getenv("APEX_GPU_LOST_FAIL")) {
        lostFail_ = std::atoi(lostFail) != 0;
    }
    if (const char *resizeAt = std::getenv("APEX_GPU_RESIZE_AT")) {
        const int parsed = std::atoi(resizeAt);
        if (parsed > 0) {
            resizeFrame_ = static_cast<u32>(parsed);
        }
    }
    if (!createDeviceResources()) {
        releaseDeviceResources();
        return false;
    }
    if (!createSizeResources(renderWidth_, renderHeight_)) {
        releaseDeviceResources();
        return false;
    }
    initialized_ = true;
    stats_ = GpuStats{};
    stats_.width = renderWidth_;
    stats_.height = renderHeight_;
    return true;
}

void D3D11Backend::destroy() noexcept
{
    releaseDeviceResources();
    initialized_ = false;
    hwnd_ = nullptr;
    offscreen_ = false;
    lastTarget_ = nullptr;
    frameCounter_ = 0;
    lostFrame_ = 0;
    lostFail_ = false;
    resizeFrame_ = 0;
    resizeBackFrame_ = 0;
}

void D3D11Backend::stats(GpuStats &out) const noexcept
{
    out = stats_;
}

D3D11Backend g_backend;

bool backendCreate(void *nativeWindow, u32 width, u32 height) noexcept
{
    return g_backend.create(nativeWindow, width, height);
}

bool backendExecute(const GpuFrame &frame) noexcept
{
    return g_backend.execute(frame);
}

bool backendPresent() noexcept
{
    return g_backend.present();
}

bool backendResize(u32 width, u32 height) noexcept
{
    return g_backend.resize(width, height);
}

void backendDestroy() noexcept
{
    g_backend.destroy();
}

void backendStats(GpuStats &out) noexcept
{
    g_backend.stats(out);
}

} // namespace

const GpuBackend *d3d11Backend() noexcept
{
    static const GpuBackend backend{"Direct3D 11", backendCreate, backendExecute,
                                    backendPresent, backendResize, backendDestroy,
                                    backendStats, true};
    return &backend;
}

} // namespace apex::backend

#endif

#if defined(_WIN32) || defined(__linux__)

// Vulkan backend (Windows and Linux).
//
// The backend consumes the same command buffer as the CPU rasterizer and the
// Direct3D 11 backend. Geometry and the linear atlas are uploaded once, the
// cascaded shadow maps are rendered into a depth array, the scene is drawn
// into an offscreen BGRA8 target with an embedded GLSL PBR shader, and the
// result is read back into the engine DIB (0x00RRGGBB, top-down). A windowed
// run blits the DIB to the swap chain; a headless run stays offscreen.
//
// The Vulkan loader is opened at run time (vulkan-1.dll on Windows,
// libvulkan.so.1 on Linux), so the build needs no Vulkan import library and a
// machine without Vulkan simply falls back to the CPU rasterizer.

#if defined(_WIN32)
namespace apex::platform {
void *win32ActiveWindowHandle() noexcept;
}
#else
namespace apex::platform {
bool x11CreateWindow(const char *title, u32 width, u32 height) noexcept;
void x11DestroyWindow() noexcept;
void *x11ActiveWindowHandle() noexcept;
void *x11ActiveDisplay() noexcept;
bool x11Pump() noexcept;
bool waylandActive() noexcept;
void presentNativeWindow(void *window) noexcept;
}
#endif

namespace apex::backend {

namespace {

constexpr u32 kMaxDraws = 16384u;
constexpr u32 kMaxSwapImages = 8u;
constexpr u32 kShadowLayers = 4u;

using ApexPFN_vkCreateSurfaceKHR = VkResult(VKAPI_PTR *)(VkInstance, const void *,
                                                        const VkAllocationCallbacks *,
                                                        VkSurfaceKHR *);

struct VkApi {
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr = nullptr;
    PFN_vkGetDeviceProcAddr GetDeviceProcAddr = nullptr;
    PFN_vkCreateInstance CreateInstance = nullptr;
    PFN_vkDestroyInstance DestroyInstance = nullptr;
    PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties = nullptr;
    PFN_vkEnumerateInstanceLayerProperties EnumerateInstanceLayerProperties = nullptr;
    PFN_vkEnumeratePhysicalDevices EnumeratePhysicalDevices = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties EnumerateDeviceExtensionProperties = nullptr;
    PFN_vkCreateDebugUtilsMessengerEXT CreateDebugUtilsMessengerEXT = nullptr;
    PFN_vkDestroyDebugUtilsMessengerEXT DestroyDebugUtilsMessengerEXT = nullptr;
    PFN_vkCreateDevice CreateDevice = nullptr;
    PFN_vkDestroyDevice DestroyDevice = nullptr;
    PFN_vkGetDeviceQueue GetDeviceQueue = nullptr;
    PFN_vkGetPhysicalDeviceFeatures GetPhysicalDeviceFeatures = nullptr;
    PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR GetPhysicalDeviceSurfaceSupportKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR GetPhysicalDeviceSurfaceCapabilitiesKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR GetPhysicalDeviceSurfaceFormatsKHR = nullptr;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR GetPhysicalDeviceSurfacePresentModesKHR = nullptr;
    ApexPFN_vkCreateSurfaceKHR CreateSurfaceKHR = nullptr;
    PFN_vkDestroySurfaceKHR DestroySurfaceKHR = nullptr;
    PFN_vkCreateSwapchainKHR CreateSwapchainKHR = nullptr;
    PFN_vkDestroySwapchainKHR DestroySwapchainKHR = nullptr;
    PFN_vkGetSwapchainImagesKHR GetSwapchainImagesKHR = nullptr;
    PFN_vkAcquireNextImageKHR AcquireNextImageKHR = nullptr;
    PFN_vkQueuePresentKHR QueuePresentKHR = nullptr;
    PFN_vkDeviceWaitIdle DeviceWaitIdle = nullptr;
    PFN_vkQueueWaitIdle QueueWaitIdle = nullptr;
    PFN_vkQueueSubmit QueueSubmit = nullptr;
    PFN_vkCreateCommandPool CreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool DestroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers = nullptr;
    PFN_vkFreeCommandBuffers FreeCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer BeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer EndCommandBuffer = nullptr;
    PFN_vkResetCommandPool ResetCommandPool = nullptr;
    PFN_vkCreateBuffer CreateBuffer = nullptr;
    PFN_vkDestroyBuffer DestroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements = nullptr;
    PFN_vkBindBufferMemory BindBufferMemory = nullptr;
    PFN_vkCreateImage CreateImage = nullptr;
    PFN_vkDestroyImage DestroyImage = nullptr;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements = nullptr;
    PFN_vkBindImageMemory BindImageMemory = nullptr;
    PFN_vkCreateImageView CreateImageView = nullptr;
    PFN_vkDestroyImageView DestroyImageView = nullptr;
    PFN_vkAllocateMemory AllocateMemory = nullptr;
    PFN_vkFreeMemory FreeMemory = nullptr;
    PFN_vkMapMemory MapMemory = nullptr;
    PFN_vkUnmapMemory UnmapMemory = nullptr;
    PFN_vkCreateRenderPass CreateRenderPass = nullptr;
    PFN_vkDestroyRenderPass DestroyRenderPass = nullptr;
    PFN_vkCreateFramebuffer CreateFramebuffer = nullptr;
    PFN_vkDestroyFramebuffer DestroyFramebuffer = nullptr;
    PFN_vkCreateShaderModule CreateShaderModule = nullptr;
    PFN_vkDestroyShaderModule DestroyShaderModule = nullptr;
    PFN_vkCreatePipelineLayout CreatePipelineLayout = nullptr;
    PFN_vkDestroyPipelineLayout DestroyPipelineLayout = nullptr;
    PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines = nullptr;
    PFN_vkDestroyPipeline DestroyPipeline = nullptr;
    PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout = nullptr;
    PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout = nullptr;
    PFN_vkCreateDescriptorPool CreateDescriptorPool = nullptr;
    PFN_vkDestroyDescriptorPool DestroyDescriptorPool = nullptr;
    PFN_vkAllocateDescriptorSets AllocateDescriptorSets = nullptr;
    PFN_vkUpdateDescriptorSets UpdateDescriptorSets = nullptr;
    PFN_vkCreateSampler CreateSampler = nullptr;
    PFN_vkDestroySampler DestroySampler = nullptr;
    PFN_vkCmdBeginRenderPass CmdBeginRenderPass = nullptr;
    PFN_vkCmdEndRenderPass CmdEndRenderPass = nullptr;
    PFN_vkCmdBindPipeline CmdBindPipeline = nullptr;
    PFN_vkCmdBindVertexBuffers CmdBindVertexBuffers = nullptr;
    PFN_vkCmdBindIndexBuffer CmdBindIndexBuffer = nullptr;
    PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets = nullptr;
    PFN_vkCmdDrawIndexed CmdDrawIndexed = nullptr;
    PFN_vkCmdSetViewport CmdSetViewport = nullptr;
    PFN_vkCmdSetScissor CmdSetScissor = nullptr;
    PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage = nullptr;
    PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer = nullptr;
    PFN_vkCmdBlitImage CmdBlitImage = nullptr;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier = nullptr;
    PFN_vkCmdPushConstants CmdPushConstants = nullptr;
    PFN_vkCreateFence CreateFence = nullptr;
    PFN_vkDestroyFence DestroyFence = nullptr;
    PFN_vkWaitForFences WaitForFences = nullptr;
    PFN_vkResetFences ResetFences = nullptr;
    PFN_vkCreateSemaphore CreateSemaphore = nullptr;
    PFN_vkDestroySemaphore DestroySemaphore = nullptr;
};

VKAPI_ATTR VkBool32 VKAPI_CALL vkDebugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT type,
    const VkDebugUtilsMessengerCallbackDataEXT *data, void *userData) noexcept
{
    (void)type;
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        const char *level =
            severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning";
        std::fprintf(stderr, "[Vulkan] %s: %s\n", level,
                     data != nullptr && data->pMessage != nullptr ? data->pMessage
                                                                  : "(no message)");
        if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT && userData != nullptr) {
            *static_cast<u32 *>(userData) += 1u;
        }
    }
    return VK_FALSE;
}

class VulkanBackend {
public:
    bool create(void *nativeWindow, u32 width, u32 height) noexcept;
    bool execute(const GpuFrame &frame) noexcept;
    bool present() noexcept;
    bool resize(u32 width, u32 height) noexcept;
    void destroy() noexcept;
    void stats(GpuStats &out) const noexcept;

private:
    bool loadLoader() noexcept;
    void unloadLoader() noexcept;
    bool createInstance() noexcept;
    bool createSurface() noexcept;
    bool pickPhysicalDevice() noexcept;
    bool createDevice() noexcept;
    bool loadInstanceFunctions() noexcept;
    bool loadDeviceFunctions() noexcept;
    bool createCommandsAndSync() noexcept;
    bool createSamplers() noexcept;
    bool createDescriptors() noexcept;
    bool createRenderPasses() noexcept;
    bool createPipelines() noexcept;
    bool createUniformBuffers() noexcept;
    bool createSizeResources(u32 width, u32 height) noexcept;
    void destroySizeResources() noexcept;
    bool ensureShadowMap(u32 resolution) noexcept;
    void destroyShadowMap() noexcept;
    bool uploadAtlas(const renderer::LinearAtlas *atlas) noexcept;
    void destroyAtlas() noexcept;
    bool ensureGeometryBuffers(const renderer::Geometry &geometry) noexcept;
    void destroyGeometryBuffers() noexcept;
    bool createSwapchain() noexcept;
    void destroySwapchain() noexcept;
    bool recreateSwapchain() noexcept;
    bool transitionImage(VkImage image, VkImageAspectFlags aspect, u32 layers,
                         VkImageLayout oldLayout, VkImageLayout newLayout) noexcept;
    bool createImage(u32 width, u32 height, VkFormat format, VkImageUsageFlags usage,
                     u32 arrayLayers, u32 mipLevels, VkImageAspectFlags aspect,
                     VkImageViewType viewType, VkImage *image, VkDeviceMemory *memory,
                     VkImageView *view) noexcept;
    bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props,
                      VkBuffer *buffer, VkDeviceMemory *memory, void **mapped) noexcept;
    u32 findMemoryType(u32 typeBits, VkMemoryPropertyFlags props) const noexcept;
    void destroyImage(VkImage &image, VkDeviceMemory &memory, VkImageView &view) noexcept;
    void destroyBuffer(VkBuffer &buffer, VkDeviceMemory &memory, void *&mapped) noexcept;
    void buildCascades(const GpuFrame &frame, u32 &outCount, u32 &outPcf,
                       u32 &outLightIndex) noexcept;
    void updateDescriptors() noexcept;
    bool initDevice(u32 width, u32 height) noexcept;
    bool recreateDevice() noexcept;
    void releaseAll() noexcept;

    VkApi api_;
    void *loader_ = nullptr;
    bool initialized_ = false;
    bool offscreen_ = false;
    bool ownsX11Window_ = false;
    void *nativeWindow_ = nullptr;
    bool validation_ = false;
    bool anisotropy_ = false;
    f32 maxAnisotropy_ = 1.0f;
    u32 validationErrors_ = 0;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props_{};
    VkPhysicalDeviceMemoryProperties memProps_{};
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    u32 queueFamily_ = 0;
    void *hwnd_ = nullptr;

    VkCommandPool cmdPool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkFence frameFence_ = VK_NULL_HANDLE;
    VkSemaphore imageAvailable_ = VK_NULL_HANDLE;
    VkSemaphore renderFinished_ = VK_NULL_HANDLE;

    VkSampler sampler_ = VK_NULL_HANDLE;
    VkSampler shadowSampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout shadowPipelineLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet_ = VK_NULL_HANDLE;

    VkRenderPass sceneRP_ = VK_NULL_HANDLE;
    VkRenderPass shadowRP_ = VK_NULL_HANDLE;
    VkPipeline mainPipeline_ = VK_NULL_HANDLE;
    VkPipeline shadowPipeline_ = VK_NULL_HANDLE;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D swapExtent_{};
    VkImage swapImages_[kMaxSwapImages]{};
    VkImageLayout swapLayouts_[kMaxSwapImages]{};
    u32 swapImageCount_ = 0;

    VkImage colorImage_ = VK_NULL_HANDLE;
    VkDeviceMemory colorMemory_ = VK_NULL_HANDLE;
    VkImageView colorView_ = VK_NULL_HANDLE;
    VkImage depthImage_ = VK_NULL_HANDLE;
    VkDeviceMemory depthMemory_ = VK_NULL_HANDLE;
    VkImageView depthView_ = VK_NULL_HANDLE;
    VkFramebuffer sceneFB_ = VK_NULL_HANDLE;
    VkBuffer readbackBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory readbackMemory_ = VK_NULL_HANDLE;
    void *readbackMapped_ = nullptr;

    VkImage presentImage_ = VK_NULL_HANDLE;
    VkDeviceMemory presentMemory_ = VK_NULL_HANDLE;
    VkImageView presentView_ = VK_NULL_HANDLE;
    VkBuffer presentStaging_ = VK_NULL_HANDLE;
    VkDeviceMemory presentStagingMemory_ = VK_NULL_HANDLE;
    void *presentStagingMapped_ = nullptr;

    VkImage shadowImage_ = VK_NULL_HANDLE;
    VkDeviceMemory shadowMemory_ = VK_NULL_HANDLE;
    VkImageView shadowView_ = VK_NULL_HANDLE;
    VkImageView shadowLayerViews_[kShadowLayers]{};
    VkFramebuffer shadowFB_[kShadowLayers]{};
    u32 shadowRes_ = 0;

    VkImage atlasImage_ = VK_NULL_HANDLE;
    VkDeviceMemory atlasMemory_ = VK_NULL_HANDLE;
    VkImageView atlasView_ = VK_NULL_HANDLE;
    VkImage normalImage_ = VK_NULL_HANDLE;
    VkDeviceMemory normalMemory_ = VK_NULL_HANDLE;
    VkImageView normalView_ = VK_NULL_HANDLE;
    VkBuffer atlasStaging_ = VK_NULL_HANDLE;
    VkDeviceMemory atlasStagingMemory_ = VK_NULL_HANDLE;
    void *atlasStagingMapped_ = nullptr;
    const renderer::LinearAtlas *lastAtlas_ = nullptr;
    bool atlasDirty_ = true;

    VkBuffer vertexBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory vertexMemory_ = VK_NULL_HANDLE;
    void *vertexMapped_ = nullptr;
    VkBuffer indexBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory indexMemory_ = VK_NULL_HANDLE;
    void *indexMapped_ = nullptr;
    u32 vertexCapacity_ = 0;
    u32 indexCapacity_ = 0;

    VkBuffer drawUBO_ = VK_NULL_HANDLE;
    VkDeviceMemory drawUBOMemory_ = VK_NULL_HANDLE;
    void *drawUBOMapped_ = nullptr;
    VkBuffer frameUBO_ = VK_NULL_HANDLE;
    VkDeviceMemory frameUBOMemory_ = VK_NULL_HANDLE;
    void *frameUBOMapped_ = nullptr;
    VkDeviceSize uboAlignment_ = 256;
    VkDeviceSize drawStride_ = 256;

    u32 renderWidth_ = 0;
    u32 renderHeight_ = 0;
    u32 clientWidth_ = 0;
    u32 clientHeight_ = 0;
    u32 *lastTarget_ = nullptr;

    u32 frameCounter_ = 0;
    u32 lostFrame_ = 0;
    bool lostFail_ = false;
    u32 resizeFrame_ = 0;
    u32 resizeBackFrame_ = 0;
    u32 resizeRestoreW_ = 0;
    u32 resizeRestoreH_ = 0;
    Mat4 cascadeMat_[4]{};
    f32 cascadeParams_[4][4]{};
    GpuStats stats_{};
};

const u32 kMainVertSpv[1134] = {
    0x07230203u, 0x00010000u, 0x0008000bu, 0x000000a3u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0011000fu, 0x00000000u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000015u, 0x00000022u, 0x0000003au,
    0x00000051u, 0x00000057u, 0x00000071u, 0x00000077u, 0x00000084u, 0x00000092u, 0x00000094u, 0x0000009fu,
    0x000000a1u, 0x00030003u, 0x00000002u, 0x000001c2u, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u,
    0x00040005u, 0x00000009u, 0x70696c63u, 0x00000000u, 0x00040005u, 0x0000000bu, 0x77617244u, 0x00004243u,
    0x00040006u, 0x0000000bu, 0x00000000u, 0x0070766du, 0x00050006u, 0x0000000bu, 0x00000001u, 0x65646f6du,
    0x0000006cu, 0x00060006u, 0x0000000bu, 0x00000002u, 0x65736162u, 0x6f6c6f43u, 0x00000072u, 0x00060006u,
    0x0000000bu, 0x00000003u, 0x6574616du, 0x6c616972u, 0x00000000u, 0x00060006u, 0x0000000bu, 0x00000004u,
    0x73696d65u, 0x65766973u, 0x00000000u, 0x00040006u, 0x0000000bu, 0x00000005u, 0x00007675u, 0x00050006u,
    0x0000000bu, 0x00000006u, 0x6373696du, 0x00000000u, 0x00040005u, 0x0000000du, 0x77617244u, 0x00000000u,
    0x00040005u, 0x00000015u, 0x6f506e69u, 0x00000073u, 0x00060005u, 0x00000020u, 0x505f6c67u, 0x65567265u,
    0x78657472u, 0x00000000u, 0x00060006u, 0x00000020u, 0x00000000u, 0x505f6c67u, 0x7469736fu, 0x006e6f69u,
    0x00070006u, 0x00000020u, 0x00000001u, 0x505f6c67u, 0x746e696fu, 0x657a6953u, 0x00000000u, 0x00070006u,
    0x00000020u, 0x00000002u, 0x435f6c67u, 0x4470696cu, 0x61747369u, 0x0065636eu, 0x00070006u, 0x00000020u,
    0x00000003u, 0x435f6c67u, 0x446c6c75u, 0x61747369u, 0x0065636eu, 0x00030005u, 0x00000022u, 0x00000000u,
    0x00050005u, 0x0000003au, 0x726f5776u, 0x6f50646cu, 0x00000073u, 0x00030005u, 0x00000046u, 0x00006e77u,
    0x00050005u, 0x00000051u, 0x6f4e6e69u, 0x6c616d72u, 0x00000000u, 0x00030005u, 0x00000054u, 0x00006c6eu,
    0x00040005u, 0x00000057u, 0x726f4e76u, 0x006c616du, 0x00030005u, 0x00000067u, 0x00007477u, 0x00050005u,
    0x00000071u, 0x61546e69u, 0x6e65676eu, 0x00000074u, 0x00030005u, 0x00000074u, 0x00006c74u, 0x00050005u,
    0x00000077u, 0x6e615476u, 0x746e6567u, 0x00000000u, 0x00050005u, 0x00000084u, 0x636f4c76u, 0x6f526c61u,
    0x00000074u, 0x00030005u, 0x00000092u, 0x00765576u, 0x00040005u, 0x00000094u, 0x76556e69u, 0x00000000u,
    0x00060005u, 0x0000009fu, 0x6e615476u, 0x746e6567u, 0x6e676953u, 0x00000000u, 0x00060005u, 0x000000a1u,
    0x61546e69u, 0x6e65676eu, 0x67695374u, 0x0000006eu, 0x00030047u, 0x0000000bu, 0x00000002u, 0x00040048u,
    0x0000000bu, 0x00000000u, 0x00000005u, 0x00050048u, 0x0000000bu, 0x00000000u, 0x00000007u, 0x00000010u,
    0x00050048u, 0x0000000bu, 0x00000000u, 0x00000023u, 0x00000000u, 0x00040048u, 0x0000000bu, 0x00000001u,
    0x00000005u, 0x00050048u, 0x0000000bu, 0x00000001u, 0x00000007u, 0x00000010u, 0x00050048u, 0x0000000bu,
    0x00000001u, 0x00000023u, 0x00000040u, 0x00050048u, 0x0000000bu, 0x00000002u, 0x00000023u, 0x00000080u,
    0x00050048u, 0x0000000bu, 0x00000003u, 0x00000023u, 0x00000090u, 0x00050048u, 0x0000000bu, 0x00000004u,
    0x00000023u, 0x000000a0u, 0x00050048u, 0x0000000bu, 0x00000005u, 0x00000023u, 0x000000b0u, 0x00050048u,
    0x0000000bu, 0x00000006u, 0x00000023u, 0x000000c0u, 0x00040047u, 0x0000000du, 0x00000021u, 0x00000000u,
    0x00040047u, 0x0000000du, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000015u, 0x0000001eu, 0x00000000u,
    0x00030047u, 0x00000020u, 0x00000002u, 0x00050048u, 0x00000020u, 0x00000000u, 0x0000000bu, 0x00000000u,
    0x00050048u, 0x00000020u, 0x00000001u, 0x0000000bu, 0x00000001u, 0x00050048u, 0x00000020u, 0x00000002u,
    0x0000000bu, 0x00000003u, 0x00050048u, 0x00000020u, 0x00000003u, 0x0000000bu, 0x00000004u, 0x00040047u,
    0x0000003au, 0x0000001eu, 0x00000000u, 0x00040047u, 0x00000051u, 0x0000001eu, 0x00000001u, 0x00040047u,
    0x00000057u, 0x0000001eu, 0x00000001u, 0x00040047u, 0x00000071u, 0x0000001eu, 0x00000003u, 0x00040047u,
    0x00000077u, 0x0000001eu, 0x00000002u, 0x00040047u, 0x00000084u, 0x0000001eu, 0x00000003u, 0x00040047u,
    0x00000092u, 0x0000001eu, 0x00000004u, 0x00040047u, 0x00000094u, 0x0000001eu, 0x00000002u, 0x00040047u,
    0x0000009fu, 0x0000001eu, 0x00000005u, 0x00040047u, 0x000000a1u, 0x0000001eu, 0x00000004u, 0x00020013u,
    0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u,
    0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000007u, 0x00000007u, 0x00040018u,
    0x0000000au, 0x00000007u, 0x00000004u, 0x0009001eu, 0x0000000bu, 0x0000000au, 0x0000000au, 0x00000007u,
    0x00000007u, 0x00000007u, 0x00000007u, 0x00000007u, 0x00040020u, 0x0000000cu, 0x00000002u, 0x0000000bu,
    0x0004003bu, 0x0000000cu, 0x0000000du, 0x00000002u, 0x00040015u, 0x0000000eu, 0x00000020u, 0x00000001u,
    0x0004002bu, 0x0000000eu, 0x0000000fu, 0x00000000u, 0x00040020u, 0x00000010u, 0x00000002u, 0x0000000au,
    0x00040017u, 0x00000013u, 0x00000006u, 0x00000003u, 0x00040020u, 0x00000014u, 0x00000001u, 0x00000013u,
    0x0004003bu, 0x00000014u, 0x00000015u, 0x00000001u, 0x0004002bu, 0x00000006u, 0x00000017u, 0x3f800000u,
    0x00040015u, 0x0000001du, 0x00000020u, 0x00000000u, 0x0004002bu, 0x0000001du, 0x0000001eu, 0x00000001u,
    0x0004001cu, 0x0000001fu, 0x00000006u, 0x0000001eu, 0x0006001eu, 0x00000020u, 0x00000007u, 0x00000006u,
    0x0000001fu, 0x0000001fu, 0x00040020u, 0x00000021u, 0x00000003u, 0x00000020u, 0x0004003bu, 0x00000021u,
    0x00000022u, 0x00000003u, 0x0004002bu, 0x0000001du, 0x00000023u, 0x00000000u, 0x00040020u, 0x00000024u,
    0x00000007u, 0x00000006u, 0x0004002bu, 0x0000001du, 0x0000002au, 0x00000002u, 0x0004002bu, 0x00000006u,
    0x0000002du, 0x3f000000u, 0x0004002bu, 0x0000001du, 0x0000002fu, 0x00000003u, 0x00040020u, 0x00000037u,
    0x00000003u, 0x00000007u, 0x00040020u, 0x00000039u, 0x00000003u, 0x00000013u, 0x0004003bu, 0x00000039u,
    0x0000003au, 0x00000003u, 0x0004002bu, 0x0000000eu, 0x0000003bu, 0x00000001u, 0x00040020u, 0x00000045u,
    0x00000007u, 0x00000013u, 0x00040018u, 0x00000049u, 0x00000013u, 0x00000003u, 0x0004003bu, 0x00000014u,
    0x00000051u, 0x00000001u, 0x0004003bu, 0x00000039u, 0x00000057u, 0x00000003u, 0x0004002bu, 0x00000006u,
    0x00000059u, 0x358637bdu, 0x00020014u, 0x0000005au, 0x0004002bu, 0x00000006u, 0x00000064u, 0x00000000u,
    0x0006002cu, 0x00000013u, 0x00000065u, 0x00000064u, 0x00000017u, 0x00000064u, 0x0004003bu, 0x00000014u,
    0x00000071u, 0x00000001u, 0x0004003bu, 0x00000039u, 0x00000077u, 0x00000003u, 0x0006002cu, 0x00000013u,
    0x00000082u, 0x00000017u, 0x00000064u, 0x00000064u, 0x0004003bu, 0x00000039u, 0x00000084u, 0x00000003u,
    0x00040017u, 0x00000090u, 0x00000006u, 0x00000002u, 0x00040020u, 0x00000091u, 0x00000003u, 0x00000090u,
    0x0004003bu, 0x00000091u, 0x00000092u, 0x00000003u, 0x00040020u, 0x00000093u, 0x00000001u, 0x00000090u,
    0x0004003bu, 0x00000093u, 0x00000094u, 0x00000001u, 0x0004002bu, 0x0000000eu, 0x00000096u, 0x00000005u,
    0x00040020u, 0x00000097u, 0x00000002u, 0x00000006u, 0x00040020u, 0x0000009eu, 0x00000003u, 0x00000006u,
    0x0004003bu, 0x0000009eu, 0x0000009fu, 0x00000003u, 0x00040020u, 0x000000a0u, 0x00000001u, 0x00000006u,
    0x0004003bu, 0x000000a0u, 0x000000a1u, 0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
    0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003bu, 0x00000008u, 0x00000009u, 0x00000007u, 0x0004003bu,
    0x00000045u, 0x00000046u, 0x00000007u, 0x0004003bu, 0x00000024u, 0x00000054u, 0x00000007u, 0x0004003bu,
    0x00000045u, 0x0000005cu, 0x00000007u, 0x0004003bu, 0x00000045u, 0x00000067u, 0x00000007u, 0x0004003bu,
    0x00000024u, 0x00000074u, 0x00000007u, 0x0004003bu, 0x00000045u, 0x0000007au, 0x00000007u, 0x00050041u,
    0x00000010u, 0x00000011u, 0x0000000du, 0x0000000fu, 0x0004003du, 0x0000000au, 0x00000012u, 0x00000011u,
    0x0004003du, 0x00000013u, 0x00000016u, 0x00000015u, 0x00050051u, 0x00000006u, 0x00000018u, 0x00000016u,
    0x00000000u, 0x00050051u, 0x00000006u, 0x00000019u, 0x00000016u, 0x00000001u, 0x00050051u, 0x00000006u,
    0x0000001au, 0x00000016u, 0x00000002u, 0x00070050u, 0x00000007u, 0x0000001bu, 0x00000018u, 0x00000019u,
    0x0000001au, 0x00000017u, 0x00050091u, 0x00000007u, 0x0000001cu, 0x00000012u, 0x0000001bu, 0x0003003eu,
    0x00000009u, 0x0000001cu, 0x00050041u, 0x00000024u, 0x00000025u, 0x00000009u, 0x00000023u, 0x0004003du,
    0x00000006u, 0x00000026u, 0x00000025u, 0x00050041u, 0x00000024u, 0x00000027u, 0x00000009u, 0x0000001eu,
    0x0004003du, 0x00000006u, 0x00000028u, 0x00000027u, 0x0004007fu, 0x00000006u, 0x00000029u, 0x00000028u,
    0x00050041u, 0x00000024u, 0x0000002bu, 0x00000009u, 0x0000002au, 0x0004003du, 0x00000006u, 0x0000002cu,
    0x0000002bu, 0x00050085u, 0x00000006u, 0x0000002eu, 0x0000002cu, 0x0000002du, 0x00050041u, 0x00000024u,
    0x00000030u, 0x00000009u, 0x0000002fu, 0x0004003du, 0x00000006u, 0x00000031u, 0x00000030u, 0x00050085u,
    0x00000006u, 0x00000032u, 0x00000031u, 0x0000002du, 0x00050081u, 0x00000006u, 0x00000033u, 0x0000002eu,
    0x00000032u, 0x00050041u, 0x00000024u, 0x00000034u, 0x00000009u, 0x0000002fu, 0x0004003du, 0x00000006u,
    0x00000035u, 0x00000034u, 0x00070050u, 0x00000007u, 0x00000036u, 0x00000026u, 0x00000029u, 0x00000033u,
    0x00000035u, 0x00050041u, 0x00000037u, 0x00000038u, 0x00000022u, 0x0000000fu, 0x0003003eu, 0x00000038u,
    0x00000036u, 0x00050041u, 0x00000010u, 0x0000003cu, 0x0000000du, 0x0000003bu, 0x0004003du, 0x0000000au,
    0x0000003du, 0x0000003cu, 0x0004003du, 0x00000013u, 0x0000003eu, 0x00000015u, 0x00050051u, 0x00000006u,
    0x0000003fu, 0x0000003eu, 0x00000000u, 0x00050051u, 0x00000006u, 0x00000040u, 0x0000003eu, 0x00000001u,
    0x00050051u, 0x00000006u, 0x00000041u, 0x0000003eu, 0x00000002u, 0x00070050u, 0x00000007u, 0x00000042u,
    0x0000003fu, 0x00000040u, 0x00000041u, 0x00000017u, 0x00050091u, 0x00000007u, 0x00000043u, 0x0000003du,
    0x00000042u, 0x0008004fu, 0x00000013u, 0x00000044u, 0x00000043u, 0x00000043u, 0x00000000u, 0x00000001u,
    0x00000002u, 0x0003003eu, 0x0000003au, 0x00000044u, 0x00050041u, 0x00000010u, 0x00000047u, 0x0000000du,
    0x0000003bu, 0x0004003du, 0x0000000au, 0x00000048u, 0x00000047u, 0x00050051u, 0x00000007u, 0x0000004au,
    0x00000048u, 0x00000000u, 0x0008004fu, 0x00000013u, 0x0000004bu, 0x0000004au, 0x0000004au, 0x00000000u,
    0x00000001u, 0x00000002u, 0x00050051u, 0x00000007u, 0x0000004cu, 0x00000048u, 0x00000001u, 0x0008004fu,
    0x00000013u, 0x0000004du, 0x0000004cu, 0x0000004cu, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u,
    0x00000007u, 0x0000004eu, 0x00000048u, 0x00000002u, 0x0008004fu, 0x00000013u, 0x0000004fu, 0x0000004eu,
    0x0000004eu, 0x00000000u, 0x00000001u, 0x00000002u, 0x00060050u, 0x00000049u, 0x00000050u, 0x0000004bu,
    0x0000004du, 0x0000004fu, 0x0004003du, 0x00000013u, 0x00000052u, 0x00000051u, 0x00050091u, 0x00000013u,
    0x00000053u, 0x00000050u, 0x00000052u, 0x0003003eu, 0x00000046u, 0x00000053u, 0x0004003du, 0x00000013u,
    0x00000055u, 0x00000046u, 0x0006000cu, 0x00000006u, 0x00000056u, 0x00000001u, 0x00000042u, 0x00000055u,
    0x0003003eu, 0x00000054u, 0x00000056u, 0x0004003du, 0x00000006u, 0x00000058u, 0x00000054u, 0x000500bau,
    0x0000005au, 0x0000005bu, 0x00000058u, 0x00000059u, 0x000300f7u, 0x0000005eu, 0x00000000u, 0x000400fau,
    0x0000005bu, 0x0000005du, 0x00000063u, 0x000200f8u, 0x0000005du, 0x0004003du, 0x00000013u, 0x0000005fu,
    0x00000046u, 0x0004003du, 0x00000006u, 0x00000060u, 0x00000054u, 0x00060050u, 0x00000013u, 0x00000061u,
    0x00000060u, 0x00000060u, 0x00000060u, 0x00050088u, 0x00000013u, 0x00000062u, 0x0000005fu, 0x00000061u,
    0x0003003eu, 0x0000005cu, 0x00000062u, 0x000200f9u, 0x0000005eu, 0x000200f8u, 0x00000063u, 0x0003003eu,
    0x0000005cu, 0x00000065u, 0x000200f9u, 0x0000005eu, 0x000200f8u, 0x0000005eu, 0x0004003du, 0x00000013u,
    0x00000066u, 0x0000005cu, 0x0003003eu, 0x00000057u, 0x00000066u, 0x00050041u, 0x00000010u, 0x00000068u,
    0x0000000du, 0x0000003bu, 0x0004003du, 0x0000000au, 0x00000069u, 0x00000068u, 0x00050051u, 0x00000007u,
    0x0000006au, 0x00000069u, 0x00000000u, 0x0008004fu, 0x00000013u, 0x0000006bu, 0x0000006au, 0x0000006au,
    0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u, 0x00000007u, 0x0000006cu, 0x00000069u, 0x00000001u,
    0x0008004fu, 0x00000013u, 0x0000006du, 0x0000006cu, 0x0000006cu, 0x00000000u, 0x00000001u, 0x00000002u,
    0x00050051u, 0x00000007u, 0x0000006eu, 0x00000069u, 0x00000002u, 0x0008004fu, 0x00000013u, 0x0000006fu,
    0x0000006eu, 0x0000006eu, 0x00000000u, 0x00000001u, 0x00000002u, 0x00060050u, 0x00000049u, 0x00000070u,
    0x0000006bu, 0x0000006du, 0x0000006fu, 0x0004003du, 0x00000013u, 0x00000072u, 0x00000071u, 0x00050091u,
    0x00000013u, 0x00000073u, 0x00000070u, 0x00000072u, 0x0003003eu, 0x00000067u, 0x00000073u, 0x0004003du,
    0x00000013u, 0x00000075u, 0x00000067u, 0x0006000cu, 0x00000006u, 0x00000076u, 0x00000001u, 0x00000042u,
    0x00000075u, 0x0003003eu, 0x00000074u, 0x00000076u, 0x0004003du, 0x00000006u, 0x00000078u, 0x00000074u,
    0x000500bau, 0x0000005au, 0x00000079u, 0x00000078u, 0x00000059u, 0x000300f7u, 0x0000007cu, 0x00000000u,
    0x000400fau, 0x00000079u, 0x0000007bu, 0x00000081u, 0x000200f8u, 0x0000007bu, 0x0004003du, 0x00000013u,
    0x0000007du, 0x00000067u, 0x0004003du, 0x00000006u, 0x0000007eu, 0x00000074u, 0x00060050u, 0x00000013u,
    0x0000007fu, 0x0000007eu, 0x0000007eu, 0x0000007eu, 0x00050088u, 0x00000013u, 0x00000080u, 0x0000007du,
    0x0000007fu, 0x0003003eu, 0x0000007au, 0x00000080u, 0x000200f9u, 0x0000007cu, 0x000200f8u, 0x00000081u,
    0x0003003eu, 0x0000007au, 0x00000082u, 0x000200f9u, 0x0000007cu, 0x000200f8u, 0x0000007cu, 0x0004003du,
    0x00000013u, 0x00000083u, 0x0000007au, 0x0003003eu, 0x00000077u, 0x00000083u, 0x00050041u, 0x00000010u,
    0x00000085u, 0x0000000du, 0x0000003bu, 0x0004003du, 0x0000000au, 0x00000086u, 0x00000085u, 0x00050051u,
    0x00000007u, 0x00000087u, 0x00000086u, 0x00000000u, 0x0008004fu, 0x00000013u, 0x00000088u, 0x00000087u,
    0x00000087u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050051u, 0x00000007u, 0x00000089u, 0x00000086u,
    0x00000001u, 0x0008004fu, 0x00000013u, 0x0000008au, 0x00000089u, 0x00000089u, 0x00000000u, 0x00000001u,
    0x00000002u, 0x00050051u, 0x00000007u, 0x0000008bu, 0x00000086u, 0x00000002u, 0x0008004fu, 0x00000013u,
    0x0000008cu, 0x0000008bu, 0x0000008bu, 0x00000000u, 0x00000001u, 0x00000002u, 0x00060050u, 0x00000049u,
    0x0000008du, 0x00000088u, 0x0000008au, 0x0000008cu, 0x0004003du, 0x00000013u, 0x0000008eu, 0x00000015u,
    0x00050091u, 0x00000013u, 0x0000008fu, 0x0000008du, 0x0000008eu, 0x0003003eu, 0x00000084u, 0x0000008fu,
    0x0004003du, 0x00000090u, 0x00000095u, 0x00000094u, 0x00060041u, 0x00000097u, 0x00000098u, 0x0000000du,
    0x00000096u, 0x00000023u, 0x0004003du, 0x00000006u, 0x00000099u, 0x00000098u, 0x00060041u, 0x00000097u,
    0x0000009au, 0x0000000du, 0x00000096u, 0x0000001eu, 0x0004003du, 0x00000006u, 0x0000009bu, 0x0000009au,
    0x00050050u, 0x00000090u, 0x0000009cu, 0x00000099u, 0x0000009bu, 0x00050085u, 0x00000090u, 0x0000009du,
    0x00000095u, 0x0000009cu, 0x0003003eu, 0x00000092u, 0x0000009du, 0x0004003du, 0x00000006u, 0x000000a2u,
    0x000000a1u, 0x0003003eu, 0x0000009fu, 0x000000a2u, 0x000100fdu, 0x00010038u,
};
const u32 kMainFragSpv[7827] = {
    0x07230203u, 0x00010000u, 0x0008000bu, 0x0000052eu, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x000c000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000248u, 0x0000027bu, 0x0000029du,
    0x000002d8u, 0x00000308u, 0x00000349u, 0x000003a5u, 0x00030010u, 0x00000004u, 0x00000007u, 0x00030003u,
    0x00000002u, 0x000001c2u, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00080005u, 0x0000000bu,
    0x74736964u, 0x75626972u, 0x6e6f6974u, 0x28584747u, 0x663b3166u, 0x00003b31u, 0x00040005u, 0x00000009u,
    0x746f446eu, 0x00000048u, 0x00040005u, 0x0000000au, 0x68706c61u, 0x00003261u, 0x00080005u, 0x00000011u,
    0x6d6f6567u, 0x79727465u, 0x74696d53u, 0x31662868u, 0x3b31663bu, 0x003b3166u, 0x00040005u, 0x0000000eu,
    0x746f446eu, 0x00000056u, 0x00040005u, 0x0000000fu, 0x746f446eu, 0x0000004cu, 0x00040005u, 0x00000010u,
    0x68706c61u, 0x00000061u, 0x00080005u, 0x00000015u, 0x73657266u, 0x536c656eu, 0x696c6863u, 0x66286b63u,
    0x31663b31u, 0x0000003bu, 0x00050005u, 0x00000013u, 0x54736f63u, 0x61746568u, 0x00000000u, 0x00030005u,
    0x00000014u, 0x00003066u, 0x000a0005u, 0x0000001du, 0x64616873u, 0x6956776fu, 0x69626973u, 0x7974696cu,
    0x33667628u, 0x3366763bu, 0x3366763bu, 0x0000003bu, 0x00030005u, 0x0000001au, 0x00000070u, 0x00030005u,
    0x0000001bu, 0x00006e67u, 0x00030005u, 0x0000001cu, 0x0000006cu, 0x000e0005u, 0x0000002au, 0x4c646461u,
    0x74686769u, 0x33667628u, 0x3366763bu, 0x3366763bu, 0x3b31663bu, 0x663b3166u, 0x66763b31u, 0x66763b33u,
    0x66763b33u, 0x66763b33u, 0x00003b33u, 0x00030005u, 0x00000020u, 0x00006f4cu, 0x00030005u, 0x00000021u,
    0x0000006eu, 0x00030005u, 0x00000022u, 0x00000056u, 0x00040005u, 0x00000023u, 0x746f446eu, 0x00000056u,
    0x00040005u, 0x00000024u, 0x68706c61u, 0x00000061u, 0x00040005u, 0x00000025u, 0x68706c61u, 0x00003261u,
    0x00030005u, 0x00000026u, 0x00003066u, 0x00040005u, 0x00000027u, 0x66666964u, 0x00657375u, 0x00030005u,
    0x00000028u, 0x0000006cu, 0x00030005u, 0x00000029u, 0x0000636cu, 0x00060005u, 0x0000002eu, 0x6f636e65u,
    0x72536564u, 0x76286267u, 0x003b3366u, 0x00030005u, 0x0000002du, 0x00000063u, 0x00070005u, 0x00000031u,
    0x73656361u, 0x656e6f54u, 0x2870614du, 0x3b336676u, 0x00000000u, 0x00030005u, 0x00000030u, 0x00000078u,
    0x00030005u, 0x00000033u, 0x00000064u, 0x00030005u, 0x00000047u, 0x00003261u, 0x00030005u, 0x0000004bu,
    0x00007667u, 0x00030005u, 0x0000005cu, 0x00006c67u, 0x00030005u, 0x00000071u, 0x00000063u, 0x00030005u,
    0x00000076u, 0x00003263u, 0x00040005u, 0x00000088u, 0x6e756f63u, 0x00000074u, 0x00050005u, 0x0000008fu,
    0x4c757047u, 0x74686769u, 0x00000000u, 0x00050006u, 0x0000008fu, 0x00000000u, 0x65707974u, 0x00736f50u,
    0x00060006u, 0x0000008fu, 0x00000001u, 0x52726964u, 0x65676e61u, 0x00000000u, 0x00070006u, 0x0000008fu,
    0x00000002u, 0x6f6c6f63u, 0x746e4972u, 0x69736e65u, 0x00007974u, 0x00050006u, 0x0000008fu, 0x00000003u,
    0x746f7073u, 0x00000000u, 0x00040005u, 0x00000092u, 0x6d617246u, 0x00424365u, 0x00060006u, 0x00000092u,
    0x00000000u, 0x656d6163u, 0x6f506172u, 0x00000073u, 0x00060006u, 0x00000092u, 0x00000001u, 0x656d6163u,
    0x77466172u, 0x00000064u, 0x00040006u, 0x00000092u, 0x00000002u, 0x00796b73u, 0x00050006u, 0x00000092u,
    0x00000003u, 0x64616873u, 0x0000776fu, 0x00050006u, 0x00000092u, 0x00000004u, 0x63736163u, 0x00656461u,
    0x00070006u, 0x00000092u, 0x00000005u, 0x63736163u, 0x50656461u, 0x6d617261u, 0x00000073u, 0x00050006u,
    0x00000092u, 0x00000006u, 0x6867696cu, 0x00007374u, 0x00060006u, 0x00000092u, 0x00000007u, 0x6867696cu,
    0x756f4374u, 0x0000746eu, 0x00040005u, 0x00000094u, 0x6d617246u, 0x00000065u, 0x00040005u, 0x000000a4u,
    0x746f446eu, 0x0000004cu, 0x00050005u, 0x000000adu, 0x77656976u, 0x74706544u, 0x00000068u, 0x00030005u,
    0x000000beu, 0x00006963u, 0x00030005u, 0x000000dcu, 0x006c646eu, 0x00050005u, 0x000000e0u, 0x546e6973u,
    0x61746568u, 0x00000000u, 0x00050005u, 0x000000e7u, 0x546e6174u, 0x61746568u, 0x00000000u, 0x00040005u,
    0x000000ebu, 0x65786574u, 0x0000006cu, 0x00040005u, 0x000000f0u, 0x6e61527au, 0x00006567u, 0x00060005u,
    0x000000f5u, 0x6d726f6eu, 0x664f6c61u, 0x74657366u, 0x00000000u, 0x00050005u, 0x000000fcu, 0x73616962u,
    0x6c726f57u, 0x00000064u, 0x00040005u, 0x00000107u, 0x70696c63u, 0x00000000u, 0x00030005u, 0x00000117u,
    0x00000075u, 0x00030005u, 0x0000011cu, 0x00000076u, 0x00050005u, 0x0000012fu, 0x65636572u, 0x72657669u,
    0x00000000u, 0x00030005u, 0x0000013du, 0x00736572u, 0x00030005u, 0x00000142u, 0x00007863u, 0x00030005u,
    0x00000148u, 0x00007963u, 0x00040005u, 0x0000014eu, 0x69646172u, 0x00007375u, 0x00030005u, 0x00000155u,
    0x00003078u, 0x00030005u, 0x0000015au, 0x00003079u, 0x00030005u, 0x0000015fu, 0x00003178u, 0x00030005u,
    0x00000166u, 0x00003179u, 0x00030005u, 0x00000178u, 0x0074696cu, 0x00040005u, 0x00000179u, 0x61746f74u,
    0x0000006cu, 0x00030005u, 0x0000017au, 0x00007979u, 0x00030005u, 0x00000184u, 0x00007878u, 0x00030005u,
    0x0000018eu, 0x00000064u, 0x00050005u, 0x00000192u, 0x64616873u, 0x614d776fu, 0x00000070u, 0x00040005u,
    0x000001afu, 0x746f446eu, 0x0000004cu, 0x00030005u, 0x000001b8u, 0x00000068u, 0x00040005u, 0x000001bcu,
    0x6e654c68u, 0x00000032u, 0x00040005u, 0x000001cau, 0x746f446eu, 0x00000048u, 0x00040005u, 0x000001cfu,
    0x746f4476u, 0x00000048u, 0x00030005u, 0x000001d4u, 0x00000044u, 0x00040005u, 0x000001d5u, 0x61726170u,
    0x0000006du, 0x00040005u, 0x000001d7u, 0x61726170u, 0x0000006du, 0x00030005u, 0x000001dau, 0x00000047u,
    0x00040005u, 0x000001dbu, 0x61726170u, 0x0000006du, 0x00040005u, 0x000001ddu, 0x61726170u, 0x0000006du,
    0x00040005u, 0x000001dfu, 0x61726170u, 0x0000006du, 0x00030005u, 0x000001e2u, 0x0000006bu, 0x00030005u,
    0x000001eeu, 0x00000066u, 0x00040005u, 0x000001efu, 0x61726170u, 0x0000006du, 0x00040005u, 0x000001f1u,
    0x61726170u, 0x0000006du, 0x00040005u, 0x000001f5u, 0x61726170u, 0x0000006du, 0x00040005u, 0x000001f7u,
    0x61726170u, 0x0000006du, 0x00040005u, 0x000001fbu, 0x61726170u, 0x0000006du, 0x00040005u, 0x000001fdu,
    0x61726170u, 0x0000006du, 0x00030005u, 0x00000213u, 0x00006f6cu, 0x00030005u, 0x00000217u, 0x00006968u,
    0x00030005u, 0x00000246u, 0x00006e67u, 0x00040005u, 0x00000248u, 0x726f4e76u, 0x006c616du, 0x00030005u,
    0x0000024bu, 0x00786e64u, 0x00030005u, 0x0000024eu, 0x00796e64u, 0x00040005u, 0x00000252u, 0x6c467369u,
    0x00007461u, 0x00030005u, 0x0000025du, 0x00006e61u, 0x00050005u, 0x00000260u, 0x4d766e69u, 0x72657465u,
    0x00000073u, 0x00040005u, 0x00000261u, 0x77617244u, 0x00004243u, 0x00040006u, 0x00000261u, 0x00000000u,
    0x0070766du, 0x00050006u, 0x00000261u, 0x00000001u, 0x65646f6du, 0x0000006cu, 0x00060006u, 0x00000261u,
    0x00000002u, 0x65736162u, 0x6f6c6f43u, 0x00000072u, 0x00060006u, 0x00000261u, 0x00000003u, 0x6574616du,
    0x6c616972u, 0x00000000u, 0x00060006u, 0x00000261u, 0x00000004u, 0x73696d65u, 0x65766973u, 0x00000000u,
    0x00040006u, 0x00000261u, 0x00000005u, 0x00007675u, 0x00050006u, 0x00000261u, 0x00000006u, 0x6373696du,
    0x00000000u, 0x00040005u, 0x00000263u, 0x77617244u, 0x00000000u, 0x00030005u, 0x0000027au, 0x00007675u,
    0x00050005u, 0x0000027bu, 0x636f4c76u, 0x6f526c61u, 0x00000074u, 0x00030005u, 0x0000029du, 0x00765576u,
    0x00050005u, 0x0000029fu, 0x5370696du, 0x656c6163u, 0x00000000u, 0x00030005u, 0x000002a2u, 0x00007864u,
    0x00030005u, 0x000002a7u, 0x00007964u, 0x00040005u, 0x000002acu, 0x63696c73u, 0x00000065u, 0x00030005u,
    0x000002afu, 0x00786574u, 0x00050005u, 0x000002b0u, 0x616c7461u, 0x78655473u, 0x00000000u, 0x00040005u,
    0x000002bau, 0x65626c61u, 0x00006f64u, 0x00050005u, 0x000002c1u, 0x6174656du, 0x63696c6cu, 0x00000000u,
    0x00040005u, 0x000002c5u, 0x67756f72u, 0x00000068u, 0x00050005u, 0x000002cau, 0x75626564u, 0x65695667u,
    0x00000077u, 0x00050005u, 0x000002d0u, 0x6f707865u, 0x65727573u, 0x00000000u, 0x00050005u, 0x000002d8u,
    0x4374756fu, 0x726f6c6fu, 0x00000000u, 0x00040005u, 0x000002dcu, 0x61726170u, 0x0000006du, 0x00040005u,
    0x000002ebu, 0x61726170u, 0x0000006du, 0x00030005u, 0x000002f2u, 0x0000006eu, 0x00030005u, 0x000002f9u,
    0x00006d6eu, 0x00050005u, 0x000002fau, 0x6d726f6eu, 0x74416c61u, 0x0073616cu, 0x00040005u, 0x00000304u,
    0x6267726du, 0x00000000u, 0x00030005u, 0x00000307u, 0x00000074u, 0x00050005u, 0x00000308u, 0x6e615476u,
    0x746e6567u, 0x00000000u, 0x00030005u, 0x00000312u, 0x00006c74u, 0x00030005u, 0x0000031au, 0x00007861u,
    0x00030005u, 0x00000321u, 0x00007961u, 0x00040005u, 0x00000348u, 0x6e676973u, 0x00000000u, 0x00060005u,
    0x00000349u, 0x6e615476u, 0x746e6567u, 0x6e676953u, 0x00000000u, 0x00030005u, 0x0000034eu, 0x00000062u,
    0x00030005u, 0x00000360u, 0x00006e6du, 0x00030005u, 0x0000036fu, 0x00006c6du, 0x00040005u, 0x00000384u,
    0x61726170u, 0x0000006du, 0x00040005u, 0x0000038bu, 0x68706c61u, 0x00000061u, 0x00040005u, 0x0000038fu,
    0x68706c61u, 0x00003261u, 0x00030005u, 0x00000393u, 0x00003066u, 0x00040005u, 0x0000039cu, 0x66666964u,
    0x00657375u, 0x00030005u, 0x000003a1u, 0x00000056u, 0x00050005u, 0x000003a5u, 0x726f5776u, 0x6f50646cu,
    0x00000073u, 0x00040005u, 0x000003a9u, 0x746f446eu, 0x00000056u, 0x00030005u, 0x000003afu, 0x00006f4cu,
    0x00050005u, 0x000003b0u, 0x6867696cu, 0x756f4374u, 0x0000746eu, 0x00050005u, 0x000003bau, 0x64616873u,
    0x694c776fu, 0x00746867u, 0x00030005u, 0x000003bfu, 0x0000696cu, 0x00050005u, 0x000003ccu, 0x4c757047u,
    0x74686769u, 0x00000000u, 0x00050006u, 0x000003ccu, 0x00000000u, 0x65707974u, 0x00736f50u, 0x00060006u,
    0x000003ccu, 0x00000001u, 0x52726964u, 0x65676e61u, 0x00000000u, 0x00070006u, 0x000003ccu, 0x00000002u,
    0x6f6c6f63u, 0x746e4972u, 0x69736e65u, 0x00007974u, 0x00050006u, 0x000003ccu, 0x00000003u, 0x746f7073u,
    0x00000000u, 0x00030005u, 0x000003ceu, 0x0000004cu, 0x00040005u, 0x000003dbu, 0x65707974u, 0x00000000u,
    0x00030005u, 0x000003e0u, 0x0000636cu, 0x00030005u, 0x000003ebu, 0x0000006cu, 0x00030005u, 0x000003fbu,
    0x00736976u, 0x00040005u, 0x000003fcu, 0x61726170u, 0x0000006du, 0x00040005u, 0x000003feu, 0x61726170u,
    0x0000006du, 0x00040005u, 0x00000400u, 0x61726170u, 0x0000006du, 0x00030005u, 0x0000040cu, 0x00006f74u,
    0x00030005u, 0x00000412u, 0x00003264u, 0x00040005u, 0x0000041bu, 0x74736964u, 0x00000000u, 0x00040005u,
    0x0000041eu, 0x676e6172u, 0x00000065u, 0x00040005u, 0x00000427u, 0x69746172u, 0x0000006fu, 0x00030005u,
    0x0000042bu, 0x00003272u, 0x00030005u, 0x0000042fu, 0x006e6977u, 0x00030005u, 0x00000434u, 0x00747461u,
    0x00040005u, 0x0000044cu, 0x41736f63u, 0x00000000u, 0x00040005u, 0x00000453u, 0x6f6e6564u, 0x0000006du,
    0x00030005u, 0x00000459u, 0x00000074u, 0x00040005u, 0x0000046du, 0x656e6f63u, 0x00000000u, 0x00040005u,
    0x00000483u, 0x61726170u, 0x0000006du, 0x00040005u, 0x00000485u, 0x61726170u, 0x0000006du, 0x00040005u,
    0x00000487u, 0x61726170u, 0x0000006du, 0x00040005u, 0x00000489u, 0x61726170u, 0x0000006du, 0x00040005u,
    0x0000048bu, 0x61726170u, 0x0000006du, 0x00040005u, 0x0000048du, 0x61726170u, 0x0000006du, 0x00040005u,
    0x0000048fu, 0x61726170u, 0x0000006du, 0x00040005u, 0x00000491u, 0x61726170u, 0x0000006du, 0x00040005u,
    0x00000493u, 0x61726170u, 0x0000006du, 0x00040005u, 0x00000495u, 0x61726170u, 0x0000006du, 0x00030005u,
    0x0000049cu, 0x0000006cu, 0x00040005u, 0x000004a5u, 0x61726170u, 0x0000006du, 0x00040005u, 0x000004a7u,
    0x61726170u, 0x0000006du, 0x00040005u, 0x000004a9u, 0x61726170u, 0x0000006du, 0x00040005u, 0x000004abu,
    0x61726170u, 0x0000006du, 0x00040005u, 0x000004adu, 0x61726170u, 0x0000006du, 0x00040005u, 0x000004afu,
    0x61726170u, 0x0000006du, 0x00040005u, 0x000004b1u, 0x61726170u, 0x0000006du, 0x00040005u, 0x000004b3u,
    0x61726170u, 0x0000006du, 0x00040005u, 0x000004b5u, 0x61726170u, 0x0000006du, 0x00040005u, 0x000004b7u,
    0x61726170u, 0x0000006du, 0x00040005u, 0x000004bau, 0x41796b73u, 0x0000626du, 0x00050005u, 0x000004bfu,
    0x756f7267u, 0x6d41646eu, 0x00000062u, 0x00030005u, 0x000004c4u, 0x00007075u, 0x00040005u, 0x000004cau,
    0x696d6568u, 0x00000000u, 0x00030005u, 0x000004d2u, 0x00006f61u, 0x00040005u, 0x000004d8u, 0x53626d61u,
    0x00636570u, 0x00040005u, 0x000004deu, 0x6f6c6f63u, 0x00000072u, 0x00050005u, 0x000004f4u, 0x77656976u,
    0x74706544u, 0x00000068u, 0x00030005u, 0x000004feu, 0x00676f66u, 0x00040005u, 0x0000051cu, 0x61726170u,
    0x0000006du, 0x00040005u, 0x00000526u, 0x61726170u, 0x0000006du, 0x00040005u, 0x00000528u, 0x61726170u,
    0x0000006du, 0x00040047u, 0x0000008du, 0x00000006u, 0x00000040u, 0x00040047u, 0x0000008eu, 0x00000006u,
    0x00000010u, 0x00050048u, 0x0000008fu, 0x00000000u, 0x00000023u, 0x00000000u, 0x00050048u, 0x0000008fu,
    0x00000001u, 0x00000023u, 0x00000010u, 0x00050048u, 0x0000008fu, 0x00000002u, 0x00000023u, 0x00000020u,
    0x00050048u, 0x0000008fu, 0x00000003u, 0x00000023u, 0x00000030u, 0x00040047u, 0x00000091u, 0x00000006u,
    0x00000040u, 0x00030047u, 0x00000092u, 0x00000002u, 0x00050048u, 0x00000092u, 0x00000000u, 0x00000023u,
    0x00000000u, 0x00050048u, 0x00000092u, 0x00000001u, 0x00000023u, 0x00000010u, 0x00050048u, 0x00000092u,
    0x00000002u, 0x00000023u, 0x00000020u, 0x00050048u, 0x00000092u, 0x00000003u, 0x00000023u, 0x00000030u,
    0x00040048u, 0x00000092u, 0x00000004u, 0x00000005u, 0x00050048u, 0x00000092u, 0x00000004u, 0x00000007u,
    0x00000010u, 0x00050048u, 0x00000092u, 0x00000004u, 0x00000023u, 0x00000040u, 0x00050048u, 0x00000092u,
    0x00000005u, 0x00000023u, 0x00000140u, 0x00050048u, 0x00000092u, 0x00000006u, 0x00000023u, 0x00000180u,
    0x00050048u, 0x00000092u, 0x00000007u, 0x00000023u, 0x00000580u, 0x00040047u, 0x00000094u, 0x00000021u,
    0x00000001u, 0x00040047u, 0x00000094u, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000192u, 0x00000021u,
    0x00000003u, 0x00040047u, 0x00000192u, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000248u, 0x0000001eu,
    0x00000001u, 0x00030047u, 0x00000261u, 0x00000002u, 0x00040048u, 0x00000261u, 0x00000000u, 0x00000005u,
    0x00050048u, 0x00000261u, 0x00000000u, 0x00000007u, 0x00000010u, 0x00050048u, 0x00000261u, 0x00000000u,
    0x00000023u, 0x00000000u, 0x00040048u, 0x00000261u, 0x00000001u, 0x00000005u, 0x00050048u, 0x00000261u,
    0x00000001u, 0x00000007u, 0x00000010u, 0x00050048u, 0x00000261u, 0x00000001u, 0x00000023u, 0x00000040u,
    0x00050048u, 0x00000261u, 0x00000002u, 0x00000023u, 0x00000080u, 0x00050048u, 0x00000261u, 0x00000003u,
    0x00000023u, 0x00000090u, 0x00050048u, 0x00000261u, 0x00000004u, 0x00000023u, 0x000000a0u, 0x00050048u,
    0x00000261u, 0x00000005u, 0x00000023u, 0x000000b0u, 0x00050048u, 0x00000261u, 0x00000006u, 0x00000023u,
    0x000000c0u, 0x00040047u, 0x00000263u, 0x00000021u, 0x00000000u, 0x00040047u, 0x00000263u, 0x00000022u,
    0x00000000u, 0x00040047u, 0x0000027bu, 0x0000001eu, 0x00000003u, 0x00040047u, 0x0000029du, 0x0000001eu,
    0x00000004u, 0x00040047u, 0x000002b0u, 0x00000021u, 0x00000002u, 0x00040047u, 0x000002b0u, 0x00000022u,
    0x00000000u, 0x00040047u, 0x000002d8u, 0x0000001eu, 0x00000000u, 0x00040047u, 0x000002fau, 0x00000021u,
    0x00000004u, 0x00040047u, 0x000002fau, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000308u, 0x0000001eu,
    0x00000002u, 0x00040047u, 0x00000349u, 0x0000001eu, 0x00000005u, 0x00040047u, 0x000003a5u, 0x0000001eu,
    0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u,
    0x00000020u, 0x00040020u, 0x00000007u, 0x00000007u, 0x00000006u, 0x00050021u, 0x00000008u, 0x00000006u,
    0x00000007u, 0x00000007u, 0x00060021u, 0x0000000du, 0x00000006u, 0x00000007u, 0x00000007u, 0x00000007u,
    0x00040017u, 0x00000017u, 0x00000006u, 0x00000003u, 0x00040020u, 0x00000018u, 0x00000007u, 0x00000017u,
    0x00060021u, 0x00000019u, 0x00000006u, 0x00000018u, 0x00000018u, 0x00000018u, 0x000d0021u, 0x0000001fu,
    0x00000002u, 0x00000018u, 0x00000018u, 0x00000018u, 0x00000007u, 0x00000007u, 0x00000007u, 0x00000018u,
    0x00000018u, 0x00000018u, 0x00000018u, 0x00040021u, 0x0000002cu, 0x00000017u, 0x00000018u, 0x0004002bu,
    0x00000006u, 0x00000038u, 0x3f800000u, 0x0004002bu, 0x00000006u, 0x0000003du, 0x40490fdbu, 0x0004002bu,
    0x00000006u, 0x00000042u, 0x33d6bf95u, 0x0004002bu, 0x00000006u, 0x0000004cu, 0x40000000u, 0x0004002bu,
    0x00000006u, 0x00000073u, 0x00000000u, 0x00040015u, 0x00000086u, 0x00000020u, 0x00000001u, 0x00040020u,
    0x00000087u, 0x00000007u, 0x00000086u, 0x00040017u, 0x00000089u, 0x00000006u, 0x00000004u, 0x00040018u,
    0x0000008au, 0x00000089u, 0x00000004u, 0x00040015u, 0x0000008bu, 0x00000020u, 0x00000000u, 0x0004002bu,
    0x0000008bu, 0x0000008cu, 0x00000004u, 0x0004001cu, 0x0000008du, 0x0000008au, 0x0000008cu, 0x0004001cu,
    0x0000008eu, 0x00000089u, 0x0000008cu, 0x0006001eu, 0x0000008fu, 0x00000089u, 0x00000089u, 0x00000089u,
    0x00000089u, 0x0004002bu, 0x0000008bu, 0x00000090u, 0x00000010u, 0x0004001cu, 0x00000091u, 0x0000008fu,
    0x00000090u, 0x000a001eu, 0x00000092u, 0x00000089u, 0x00000089u, 0x00000089u, 0x00000089u, 0x0000008du,
    0x0000008eu, 0x00000091u, 0x00000089u, 0x00040020u, 0x00000093u, 0x00000002u, 0x00000092u, 0x0004003bu,
    0x00000093u, 0x00000094u, 0x00000002u, 0x0004002bu, 0x00000086u, 0x00000095u, 0x00000003u, 0x0004002bu,
    0x0000008bu, 0x00000096u, 0x00000003u, 0x00040020u, 0x00000097u, 0x00000002u, 0x00000006u, 0x0004002bu,
    0x00000006u, 0x0000009au, 0x3f000000u, 0x0004002bu, 0x00000086u, 0x0000009eu, 0x00000000u, 0x00020014u,
    0x0000009fu, 0x00040020u, 0x000000afu, 0x00000002u, 0x00000089u, 0x0004002bu, 0x00000086u, 0x000000b4u,
    0x00000001u, 0x0004002bu, 0x00000086u, 0x000000cbu, 0x00000005u, 0x0004002bu, 0x0000008bu, 0x000000cdu,
    0x00000002u, 0x0004002bu, 0x00000006u, 0x000000deu, 0x3d4ccccdu, 0x0004002bu, 0x0000008bu, 0x000000edu,
    0x00000000u, 0x0004002bu, 0x0000008bu, 0x000000f2u, 0x00000001u, 0x0004002bu, 0x00000006u, 0x000000feu,
    0x3eb33333u, 0x0004002bu, 0x00000006u, 0x000000ffu, 0x3f400000u, 0x0004002bu, 0x00000006u, 0x00000103u,
    0x40400000u, 0x00040020u, 0x00000106u, 0x00000007u, 0x00000089u, 0x0004002bu, 0x00000086u, 0x00000108u,
    0x00000004u, 0x00040020u, 0x0000010au, 0x00000002u, 0x0000008au, 0x0004002bu, 0x00000006u, 0x00000151u,
    0x40900000u, 0x0004002bu, 0x00000086u, 0x00000153u, 0x00000002u, 0x00040020u, 0x00000177u, 0x00000007u,
    0x0000008bu, 0x00090019u, 0x0000018fu, 0x00000006u, 0x00000001u, 0x00000000u, 0x00000001u, 0x00000000u,
    0x00000001u, 0x00000000u, 0x0003001bu, 0x00000190u, 0x0000018fu, 0x00040020u, 0x00000191u, 0x00000000u,
    0x00000190u, 0x0004003bu, 0x00000191u, 0x00000192u, 0x00000000u, 0x00040017u, 0x00000197u, 0x00000086u,
    0x00000003u, 0x0004002bu, 0x00000006u, 0x000001c1u, 0x322bcc77u, 0x0004002bu, 0x00000006u, 0x000001e6u,
    0x40800000u, 0x0004002bu, 0x00000006u, 0x000001ebu, 0x358637bdu, 0x0004002bu, 0x00000006u, 0x00000203u,
    0x3ea2f983u, 0x0004002bu, 0x00000006u, 0x00000215u, 0x414eb852u, 0x0004002bu, 0x00000006u, 0x00000218u,
    0x3f870a3du, 0x0004002bu, 0x00000006u, 0x0000021au, 0x3ed55555u, 0x0006002cu, 0x00000017u, 0x0000021bu,
    0x0000021au, 0x0000021au, 0x0000021au, 0x0004002bu, 0x00000006u, 0x0000021eu, 0x3d6147aeu, 0x0004002bu,
    0x00000006u, 0x00000223u, 0x3b4d2e1cu, 0x0006002cu, 0x00000017u, 0x00000224u, 0x00000223u, 0x00000223u,
    0x00000223u, 0x0004002bu, 0x00000006u, 0x0000022eu, 0x4020a3d7u, 0x0004002bu, 0x00000006u, 0x00000231u,
    0x3cf5c28fu, 0x0004002bu, 0x00000006u, 0x00000236u, 0x401b851fu, 0x0004002bu, 0x00000006u, 0x00000239u,
    0x3f170a3du, 0x0004002bu, 0x00000006u, 0x0000023du, 0x3e0f5c29u, 0x00040020u, 0x00000247u, 0x00000001u,
    0x00000017u, 0x0004003bu, 0x00000247u, 0x00000248u, 0x00000001u, 0x00040020u, 0x00000251u, 0x00000007u,
    0x0000009fu, 0x0004002bu, 0x00000006u, 0x00000258u, 0x3a83126fu, 0x0009001eu, 0x00000261u, 0x0000008au,
    0x0000008au, 0x00000089u, 0x00000089u, 0x00000089u, 0x00000089u, 0x00000089u, 0x00040020u, 0x00000262u,
    0x00000002u, 0x00000261u, 0x0004003bu, 0x00000262u, 0x00000263u, 0x00000002u, 0x0004002bu, 0x00000006u,
    0x00000266u, 0x3c23d70au, 0x00040017u, 0x00000278u, 0x00000006u, 0x00000002u, 0x00040020u, 0x00000279u,
    0x00000007u, 0x00000278u, 0x0004003bu, 0x00000247u, 0x0000027bu, 0x00000001u, 0x00040020u, 0x0000027cu,
    0x00000001u, 0x00000006u, 0x00040020u, 0x0000029cu, 0x00000001u, 0x00000278u, 0x0004003bu, 0x0000029cu,
    0x0000029du, 0x00000001u, 0x0004003bu, 0x00000191u, 0x000002b0u, 0x00000000u, 0x0004002bu, 0x00000006u,
    0x000002c8u, 0x3d3851ecu, 0x0004002bu, 0x00000086u, 0x000002cbu, 0x00000006u, 0x00040020u, 0x000002d7u,
    0x00000003u, 0x00000089u, 0x0004003bu, 0x000002d7u, 0x000002d8u, 0x00000003u, 0x0004003bu, 0x00000191u,
    0x000002fau, 0x00000000u, 0x0004003bu, 0x00000247u, 0x00000308u, 0x00000001u, 0x0004002bu, 0x00000006u,
    0x00000316u, 0x3727c5acu, 0x0004002bu, 0x00000006u, 0x0000031eu, 0x3f666666u, 0x0006002cu, 0x00000017u,
    0x00000346u, 0x00000073u, 0x00000073u, 0x00000073u, 0x0004003bu, 0x0000027cu, 0x00000349u, 0x00000001u,
    0x0004002bu, 0x00000006u, 0x0000034cu, 0xbf800000u, 0x0004002bu, 0x00000006u, 0x00000394u, 0x3d23d70au,
    0x0004003bu, 0x00000247u, 0x000003a5u, 0x00000001u, 0x0004002bu, 0x00000006u, 0x000003adu, 0x38d1b717u,
    0x0004002bu, 0x00000086u, 0x000003b1u, 0x00000007u, 0x0004002bu, 0x00000086u, 0x000003c9u, 0x00000010u,
    0x0006001eu, 0x000003ccu, 0x00000089u, 0x00000089u, 0x00000089u, 0x00000089u, 0x00040020u, 0x000003cdu,
    0x00000007u, 0x000003ccu, 0x00040020u, 0x000003d0u, 0x00000002u, 0x0000008fu, 0x0004002bu, 0x00000006u,
    0x0000049du, 0x3eccbfb3u, 0x0004002bu, 0x00000006u, 0x0000049eu, 0x3f51de17u, 0x0004002bu, 0x00000006u,
    0x0000049fu, 0x3ed1de17u, 0x0006002cu, 0x00000017u, 0x000004a0u, 0x0000049du, 0x0000049eu, 0x0000049fu,
    0x0004002bu, 0x00000006u, 0x000004a1u, 0x400ccccdu, 0x0004002bu, 0x00000006u, 0x000004a2u, 0x40089375u,
    0x0004002bu, 0x00000006u, 0x000004a3u, 0x4002f1aau, 0x0006002cu, 0x00000017u, 0x000004a4u, 0x000004a1u,
    0x000004a2u, 0x000004a3u, 0x0004002bu, 0x00000006u, 0x000004bbu, 0x3e99999au, 0x0004002bu, 0x00000006u,
    0x000004bcu, 0x3ea8f5c3u, 0x0004002bu, 0x00000006u, 0x000004bdu, 0x3ec28f5cu, 0x0006002cu, 0x00000017u,
    0x000004beu, 0x000004bbu, 0x000004bcu, 0x000004bdu, 0x0004002bu, 0x00000006u, 0x000004c0u, 0x3db851ecu,
    0x0004002bu, 0x00000006u, 0x000004c1u, 0x3da3d70au, 0x0004002bu, 0x00000006u, 0x000004c2u, 0x3d8f5c29u,
    0x0006002cu, 0x00000017u, 0x000004c3u, 0x000004c0u, 0x000004c1u, 0x000004c2u, 0x0004002bu, 0x00000006u,
    0x000004d3u, 0x3f0ccccdu, 0x0004002bu, 0x00000006u, 0x000004d4u, 0x3ee66666u, 0x0004002bu, 0x00000006u,
    0x00000507u, 0x428c0000u, 0x0004002bu, 0x00000006u, 0x00000509u, 0x3bfc0fc1u, 0x0004002bu, 0x00000006u,
    0x0000050bu, 0x3f59999au, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u,
    0x00000005u, 0x0004003bu, 0x00000018u, 0x00000246u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x0000024bu,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x0000024eu, 0x00000007u, 0x0004003bu, 0x00000251u, 0x00000252u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x0000025du, 0x00000007u, 0x0004003bu, 0x00000007u, 0x00000260u,
    0x00000007u, 0x0004003bu, 0x00000279u, 0x0000027au, 0x00000007u, 0x0004003bu, 0x00000007u, 0x0000029fu,
    0x00000007u, 0x0004003bu, 0x00000279u, 0x000002a2u, 0x00000007u, 0x0004003bu, 0x00000279u, 0x000002a7u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x000002acu, 0x00000007u, 0x0004003bu, 0x00000106u, 0x000002afu,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000002bau, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000002c1u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x000002c5u, 0x00000007u, 0x0004003bu, 0x00000087u, 0x000002cau,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x000002d0u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000002dcu,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000002ebu, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000002f2u,
    0x00000007u, 0x0004003bu, 0x00000106u, 0x000002f9u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x00000304u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x00000307u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x00000312u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x0000031au, 0x00000007u, 0x0004003bu, 0x00000007u, 0x00000321u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x0000033eu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x00000348u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x0000034eu, 0x00000007u, 0x0004003bu, 0x00000018u, 0x00000360u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x0000036fu, 0x00000007u, 0x0004003bu, 0x00000018u, 0x00000384u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x0000038bu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x0000038fu,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x00000393u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x0000039cu,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000003a1u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000003a9u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000003afu, 0x00000007u, 0x0004003bu, 0x00000087u, 0x000003b0u,
    0x00000007u, 0x0004003bu, 0x00000087u, 0x000003bau, 0x00000007u, 0x0004003bu, 0x00000087u, 0x000003bfu,
    0x00000007u, 0x0004003bu, 0x000003cdu, 0x000003ceu, 0x00000007u, 0x0004003bu, 0x00000087u, 0x000003dbu,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000003e0u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000003ebu,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x000003fbu, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000003fcu,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000003feu, 0x00000007u, 0x0004003bu, 0x00000018u, 0x00000400u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x0000040cu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x00000412u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x0000041bu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x0000041eu,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x00000427u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x0000042bu,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x0000042fu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x00000434u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x00000437u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x0000044cu,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x00000453u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x00000459u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x0000045cu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x0000046du,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x00000483u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x00000485u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x00000487u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x00000489u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x0000048bu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x0000048du,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x0000048fu, 0x00000007u, 0x0004003bu, 0x00000018u, 0x00000491u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x00000493u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x00000495u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x0000049cu, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000004a5u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000004a7u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000004a9u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x000004abu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000004adu,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x000004afu, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000004b1u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000004b3u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000004b5u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000004b7u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000004bau,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000004bfu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000004c4u,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x000004cau, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000004d2u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x000004d8u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000004deu,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x000004f4u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000004feu,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x00000502u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x0000051cu,
    0x00000007u, 0x0004003bu, 0x00000018u, 0x00000526u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x00000528u,
    0x00000007u, 0x0004003du, 0x00000017u, 0x00000249u, 0x00000248u, 0x0006000cu, 0x00000017u, 0x0000024au,
    0x00000001u, 0x00000045u, 0x00000249u, 0x0003003eu, 0x00000246u, 0x0000024au, 0x0004003du, 0x00000017u,
    0x0000024cu, 0x00000248u, 0x000400cfu, 0x00000017u, 0x0000024du, 0x0000024cu, 0x0003003eu, 0x0000024bu,
    0x0000024du, 0x0004003du, 0x00000017u, 0x0000024fu, 0x00000248u, 0x000400d0u, 0x00000017u, 0x00000250u,
    0x0000024fu, 0x0003003eu, 0x0000024eu, 0x00000250u, 0x0004003du, 0x00000017u, 0x00000253u, 0x0000024bu,
    0x0006000cu, 0x00000006u, 0x00000254u, 0x00000001u, 0x00000042u, 0x00000253u, 0x0004003du, 0x00000017u,
    0x00000255u, 0x0000024eu, 0x0006000cu, 0x00000006u, 0x00000256u, 0x00000001u, 0x00000042u, 0x00000255u,
    0x0007000cu, 0x00000006u, 0x00000257u, 0x00000001u, 0x00000028u, 0x00000254u, 0x00000256u, 0x000500b8u,
    0x0000009fu, 0x00000259u, 0x00000257u, 0x00000258u, 0x0003003eu, 0x00000252u, 0x00000259u, 0x0004003du,
    0x0000009fu, 0x0000025au, 0x00000252u, 0x000300f7u, 0x0000025cu, 0x00000000u, 0x000400fau, 0x0000025au,
    0x0000025bu, 0x0000029bu, 0x000200f8u, 0x0000025bu, 0x0004003du, 0x00000017u, 0x0000025eu, 0x00000246u,
    0x0006000cu, 0x00000017u, 0x0000025fu, 0x00000001u, 0x00000004u, 0x0000025eu, 0x0003003eu, 0x0000025du,
    0x0000025fu, 0x00060041u, 0x00000097u, 0x00000264u, 0x00000263u, 0x000000cbu, 0x000000cdu, 0x0004003du,
    0x00000006u, 0x00000265u, 0x00000264u, 0x0007000cu, 0x00000006u, 0x00000267u, 0x00000001u, 0x00000028u,
    0x00000265u, 0x00000266u, 0x00050088u, 0x00000006u, 0x00000268u, 0x00000038u, 0x00000267u, 0x0003003eu,
    0x00000260u, 0x00000268u, 0x00050041u, 0x00000007u, 0x00000269u, 0x0000025du, 0x000000edu, 0x0004003du,
    0x00000006u, 0x0000026au, 0x00000269u, 0x00050041u, 0x00000007u, 0x0000026bu, 0x0000025du, 0x000000f2u,
    0x0004003du, 0x00000006u, 0x0000026cu, 0x0000026bu, 0x000500beu, 0x0000009fu, 0x0000026du, 0x0000026au,
    0x0000026cu, 0x000300f7u, 0x0000026fu, 0x00000000u, 0x000400fau, 0x0000026du, 0x0000026eu, 0x0000026fu,
    0x000200f8u, 0x0000026eu, 0x00050041u, 0x00000007u, 0x00000270u, 0x0000025du, 0x000000edu, 0x0004003du,
    0x00000006u, 0x00000271u, 0x00000270u, 0x00050041u, 0x00000007u, 0x00000272u, 0x0000025du, 0x000000cdu,
    0x0004003du, 0x00000006u, 0x00000273u, 0x00000272u, 0x000500beu, 0x0000009fu, 0x00000274u, 0x00000271u,
    0x00000273u, 0x000200f9u, 0x0000026fu, 0x000200f8u, 0x0000026fu, 0x000700f5u, 0x0000009fu, 0x00000275u,
    0x0000026du, 0x0000025bu, 0x00000274u, 0x0000026eu, 0x000300f7u, 0x00000277u, 0x00000000u, 0x000400fau,
    0x00000275u, 0x00000276u, 0x00000284u, 0x000200f8u, 0x00000276u, 0x00050041u, 0x0000027cu, 0x0000027du,
    0x0000027bu, 0x000000cdu, 0x0004003du, 0x00000006u, 0x0000027eu, 0x0000027du, 0x00050041u, 0x0000027cu,
    0x0000027fu, 0x0000027bu, 0x000000f2u, 0x0004003du, 0x00000006u, 0x00000280u, 0x0000027fu, 0x00050050u,
    0x00000278u, 0x00000281u, 0x0000027eu, 0x00000280u, 0x0004003du, 0x00000006u, 0x00000282u, 0x00000260u,
    0x0005008eu, 0x00000278u, 0x00000283u, 0x00000281u, 0x00000282u, 0x0003003eu, 0x0000027au, 0x00000283u,
    0x000200f9u, 0x00000277u, 0x000200f8u, 0x00000284u, 0x00050041u, 0x00000007u, 0x00000285u, 0x0000025du,
    0x000000f2u, 0x0004003du, 0x00000006u, 0x00000286u, 0x00000285u, 0x00050041u, 0x00000007u, 0x00000287u,
    0x0000025du, 0x000000cdu, 0x0004003du, 0x00000006u, 0x00000288u, 0x00000287u, 0x000500beu, 0x0000009fu,
    0x00000289u, 0x00000286u, 0x00000288u, 0x000300f7u, 0x0000028bu, 0x00000000u, 0x000400fau, 0x00000289u,
    0x0000028au, 0x00000293u, 0x000200f8u, 0x0000028au, 0x00050041u, 0x0000027cu, 0x0000028cu, 0x0000027bu,
    0x000000edu, 0x0004003du, 0x00000006u, 0x0000028du, 0x0000028cu, 0x00050041u, 0x0000027cu, 0x0000028eu,
    0x0000027bu, 0x000000cdu, 0x0004003du, 0x00000006u, 0x0000028fu, 0x0000028eu, 0x00050050u, 0x00000278u,
    0x00000290u, 0x0000028du, 0x0000028fu, 0x0004003du, 0x00000006u, 0x00000291u, 0x00000260u, 0x0005008eu,
    0x00000278u, 0x00000292u, 0x00000290u, 0x00000291u, 0x0003003eu, 0x0000027au, 0x00000292u, 0x000200f9u,
    0x0000028bu, 0x000200f8u, 0x00000293u, 0x00050041u, 0x0000027cu, 0x00000294u, 0x0000027bu, 0x000000edu,
    0x0004003du, 0x00000006u, 0x00000295u, 0x00000294u, 0x00050041u, 0x0000027cu, 0x00000296u, 0x0000027bu,
    0x000000f2u, 0x0004003du, 0x00000006u, 0x00000297u, 0x00000296u, 0x00050050u, 0x00000278u, 0x00000298u,
    0x00000295u, 0x00000297u, 0x0004003du, 0x00000006u, 0x00000299u, 0x00000260u, 0x0005008eu, 0x00000278u,
    0x0000029au, 0x00000298u, 0x00000299u, 0x0003003eu, 0x0000027au, 0x0000029au, 0x000200f9u, 0x0000028bu,
    0x000200f8u, 0x0000028bu, 0x000200f9u, 0x00000277u, 0x000200f8u, 0x00000277u, 0x000200f9u, 0x0000025cu,
    0x000200f8u, 0x0000029bu, 0x0004003du, 0x00000278u, 0x0000029eu, 0x0000029du, 0x0003003eu, 0x0000027au,
    0x0000029eu, 0x000200f9u, 0x0000025cu, 0x000200f8u, 0x0000025cu, 0x00060041u, 0x00000097u, 0x000002a0u,
    0x00000263u, 0x00000095u, 0x00000096u, 0x0004003du, 0x00000006u, 0x000002a1u, 0x000002a0u, 0x0003003eu,
    0x0000029fu, 0x000002a1u, 0x0004003du, 0x00000278u, 0x000002a3u, 0x0000027au, 0x000400cfu, 0x00000278u,
    0x000002a4u, 0x000002a3u, 0x0004003du, 0x00000006u, 0x000002a5u, 0x0000029fu, 0x0005008eu, 0x00000278u,
    0x000002a6u, 0x000002a4u, 0x000002a5u, 0x0003003eu, 0x000002a2u, 0x000002a6u, 0x0004003du, 0x00000278u,
    0x000002a8u, 0x0000027au, 0x000400d0u, 0x00000278u, 0x000002a9u, 0x000002a8u, 0x0004003du, 0x00000006u,
    0x000002aau, 0x0000029fu, 0x0005008eu, 0x00000278u, 0x000002abu, 0x000002a9u, 0x000002aau, 0x0003003eu,
    0x000002a7u, 0x000002abu, 0x00060041u, 0x00000097u, 0x000002adu, 0x00000263u, 0x000000cbu, 0x00000096u,
    0x0004003du, 0x00000006u, 0x000002aeu, 0x000002adu, 0x0003003eu, 0x000002acu, 0x000002aeu, 0x0004003du,
    0x00000190u, 0x000002b1u, 0x000002b0u, 0x0004003du, 0x00000278u, 0x000002b2u, 0x0000027au, 0x0004003du,
    0x00000006u, 0x000002b3u, 0x000002acu, 0x00050051u, 0x00000006u, 0x000002b4u, 0x000002b2u, 0x00000000u,
    0x00050051u, 0x00000006u, 0x000002b5u, 0x000002b2u, 0x00000001u, 0x00060050u, 0x00000017u, 0x000002b6u,
    0x000002b4u, 0x000002b5u, 0x000002b3u, 0x0004003du, 0x00000278u, 0x000002b7u, 0x000002a2u, 0x0004003du,
    0x00000278u, 0x000002b8u, 0x000002a7u, 0x00080058u, 0x00000089u, 0x000002b9u, 0x000002b1u, 0x000002b6u,
    0x00000004u, 0x000002b7u, 0x000002b8u, 0x0003003eu, 0x000002afu, 0x000002b9u, 0x00050041u, 0x000000afu,
    0x000002bbu, 0x00000263u, 0x00000153u, 0x0004003du, 0x00000089u, 0x000002bcu, 0x000002bbu, 0x0008004fu,
    0x00000017u, 0x000002bdu, 0x000002bcu, 0x000002bcu, 0x00000000u, 0x00000001u, 0x00000002u, 0x0004003du,
    0x00000089u, 0x000002beu, 0x000002afu, 0x0008004fu, 0x00000017u, 0x000002bfu, 0x000002beu, 0x000002beu,
    0x00000000u, 0x00000001u, 0x00000002u, 0x00050085u, 0x00000017u, 0x000002c0u, 0x000002bdu, 0x000002bfu,
    0x0003003eu, 0x000002bau, 0x000002c0u, 0x00060041u, 0x00000097u, 0x000002c2u, 0x00000263u, 0x00000095u,
    0x000000f2u, 0x0004003du, 0x00000006u, 0x000002c3u, 0x000002c2u, 0x0008000cu, 0x00000006u, 0x000002c4u,
    0x00000001u, 0x0000002bu, 0x000002c3u, 0x00000073u, 0x00000038u, 0x0003003eu, 0x000002c1u, 0x000002c4u,
    0x00060041u, 0x00000097u, 0x000002c6u, 0x00000263u, 0x00000095u, 0x000000edu, 0x0004003du, 0x00000006u,
    0x000002c7u, 0x000002c6u, 0x0008000cu, 0x00000006u, 0x000002c9u, 0x00000001u, 0x0000002bu, 0x000002c7u,
    0x000002c8u, 0x00000038u, 0x0003003eu, 0x000002c5u, 0x000002c9u, 0x00060041u, 0x00000097u, 0x000002ccu,
    0x00000263u, 0x000002cbu, 0x000000edu, 0x0004003du, 0x00000006u, 0x000002cdu, 0x000002ccu, 0x00050081u,
    0x00000006u, 0x000002ceu, 0x000002cdu, 0x0000009au, 0x0004006eu, 0x00000086u, 0x000002cfu, 0x000002ceu,
    0x0003003eu, 0x000002cau, 0x000002cfu, 0x00060041u, 0x00000097u, 0x000002d1u, 0x00000263u, 0x000002cbu,
    0x000000f2u, 0x0004003du, 0x00000006u, 0x000002d2u, 0x000002d1u, 0x0003003eu, 0x000002d0u, 0x000002d2u,
    0x0004003du, 0x00000086u, 0x000002d3u, 0x000002cau, 0x000500aau, 0x0000009fu, 0x000002d4u, 0x000002d3u,
    0x00000095u, 0x000300f7u, 0x000002d6u, 0x00000000u, 0x000400fau, 0x000002d4u, 0x000002d5u, 0x000002d6u,
    0x000200f8u, 0x000002d5u, 0x0004003du, 0x00000017u, 0x000002d9u, 0x000002bau, 0x0004003du, 0x00000006u,
    0x000002dau, 0x000002d0u, 0x0005008eu, 0x00000017u, 0x000002dbu, 0x000002d9u, 0x000002dau, 0x0003003eu,
    0x000002dcu, 0x000002dbu, 0x00050039u, 0x00000017u, 0x000002ddu, 0x0000002eu, 0x000002dcu, 0x00050051u,
    0x00000006u, 0x000002deu, 0x000002ddu, 0x00000000u, 0x00050051u, 0x00000006u, 0x000002dfu, 0x000002ddu,
    0x00000001u, 0x00050051u, 0x00000006u, 0x000002e0u, 0x000002ddu, 0x00000002u, 0x00070050u, 0x00000089u,
    0x000002e1u, 0x000002deu, 0x000002dfu, 0x000002e0u, 0x00000038u, 0x0003003eu, 0x000002d8u, 0x000002e1u,
    0x000100fdu, 0x000200f8u, 0x000002d6u, 0x0004003du, 0x00000086u, 0x000002e3u, 0x000002cau, 0x000500aau,
    0x0000009fu, 0x000002e4u, 0x000002e3u, 0x000002cbu, 0x000300f7u, 0x000002e6u, 0x00000000u, 0x000400fau,
    0x000002e4u, 0x000002e5u, 0x000002e6u, 0x000200f8u, 0x000002e5u, 0x0004003du, 0x00000006u, 0x000002e7u,
    0x000002c5u, 0x00060050u, 0x00000017u, 0x000002e8u, 0x000002e7u, 0x000002e7u, 0x000002e7u, 0x0004003du,
    0x00000006u, 0x000002e9u, 0x000002d0u, 0x0005008eu, 0x00000017u, 0x000002eau, 0x000002e8u, 0x000002e9u,
    0x0003003eu, 0x000002ebu, 0x000002eau, 0x00050039u, 0x00000017u, 0x000002ecu, 0x0000002eu, 0x000002ebu,
    0x00050051u, 0x00000006u, 0x000002edu, 0x000002ecu, 0x00000000u, 0x00050051u, 0x00000006u, 0x000002eeu,
    0x000002ecu, 0x00000001u, 0x00050051u, 0x00000006u, 0x000002efu, 0x000002ecu, 0x00000002u, 0x00070050u,
    0x00000089u, 0x000002f0u, 0x000002edu, 0x000002eeu, 0x000002efu, 0x00000038u, 0x0003003eu, 0x000002d8u,
    0x000002f0u, 0x000100fdu, 0x000200f8u, 0x000002e6u, 0x0004003du, 0x00000017u, 0x000002f3u, 0x00000246u,
    0x0003003eu, 0x000002f2u, 0x000002f3u, 0x00060041u, 0x00000097u, 0x000002f4u, 0x00000263u, 0x00000108u,
    0x00000096u, 0x0004003du, 0x00000006u, 0x000002f5u, 0x000002f4u, 0x000500bau, 0x0000009fu, 0x000002f6u,
    0x000002f5u, 0x0000009au, 0x000300f7u, 0x000002f8u, 0x00000000u, 0x000400fau, 0x000002f6u, 0x000002f7u,
    0x000002f8u, 0x000200f8u, 0x000002f7u, 0x0004003du, 0x00000190u, 0x000002fbu, 0x000002fau, 0x0004003du,
    0x00000278u, 0x000002fcu, 0x0000027au, 0x0004003du, 0x00000006u, 0x000002fdu, 0x000002acu, 0x00050051u,
    0x00000006u, 0x000002feu, 0x000002fcu, 0x00000000u, 0x00050051u, 0x00000006u, 0x000002ffu, 0x000002fcu,
    0x00000001u, 0x00060050u, 0x00000017u, 0x00000300u, 0x000002feu, 0x000002ffu, 0x000002fdu, 0x0004003du,
    0x00000278u, 0x00000301u, 0x000002a2u, 0x0004003du, 0x00000278u, 0x00000302u, 0x000002a7u, 0x00080058u,
    0x00000089u, 0x00000303u, 0x000002fbu, 0x00000300u, 0x00000004u, 0x00000301u, 0x00000302u, 0x0003003eu,
    0x000002f9u, 0x00000303u, 0x0004003du, 0x00000089u, 0x00000305u, 0x000002f9u, 0x0008004fu, 0x00000017u,
    0x00000306u, 0x00000305u, 0x00000305u, 0x00000000u, 0x00000001u, 0x00000002u, 0x0003003eu, 0x00000304u,
    0x00000306u, 0x0004003du, 0x00000017u, 0x00000309u, 0x00000308u, 0x0006000cu, 0x00000017u, 0x0000030au,
    0x00000001u, 0x00000045u, 0x00000309u, 0x0003003eu, 0x00000307u, 0x0000030au, 0x0004003du, 0x00000017u,
    0x0000030bu, 0x00000307u, 0x0004003du, 0x00000017u, 0x0000030cu, 0x000002f2u, 0x0004003du, 0x00000017u,
    0x0000030du, 0x00000307u, 0x0004003du, 0x00000017u, 0x0000030eu, 0x000002f2u, 0x00050094u, 0x00000006u,
    0x0000030fu, 0x0000030du, 0x0000030eu, 0x0005008eu, 0x00000017u, 0x00000310u, 0x0000030cu, 0x0000030fu,
    0x00050083u, 0x00000017u, 0x00000311u, 0x0000030bu, 0x00000310u, 0x0003003eu, 0x00000307u, 0x00000311u,
    0x0004003du, 0x00000017u, 0x00000313u, 0x00000307u, 0x0006000cu, 0x00000006u, 0x00000314u, 0x00000001u,
    0x00000042u, 0x00000313u, 0x0003003eu, 0x00000312u, 0x00000314u, 0x0004003du, 0x00000006u, 0x00000315u,
    0x00000312u, 0x000500b8u, 0x0000009fu, 0x00000317u, 0x00000315u, 0x00000316u, 0x000300f7u, 0x00000319u,
    0x00000000u, 0x000400fau, 0x00000317u, 0x00000318u, 0x00000319u, 0x000200f8u, 0x00000318u, 0x00050041u,
    0x00000007u, 0x0000031bu, 0x000002f2u, 0x000000f2u, 0x0004003du, 0x00000006u, 0x0000031cu, 0x0000031bu,
    0x0006000cu, 0x00000006u, 0x0000031du, 0x00000001u, 0x00000004u, 0x0000031cu, 0x000500b8u, 0x0000009fu,
    0x0000031fu, 0x0000031du, 0x0000031eu, 0x000600a9u, 0x00000006u, 0x00000320u, 0x0000031fu, 0x00000073u,
    0x00000038u, 0x0003003eu, 0x0000031au, 0x00000320u, 0x00050041u, 0x00000007u, 0x00000322u, 0x000002f2u,
    0x000000f2u, 0x0004003du, 0x00000006u, 0x00000323u, 0x00000322u, 0x0006000cu, 0x00000006u, 0x00000324u,
    0x00000001u, 0x00000004u, 0x00000323u, 0x000500b8u, 0x0000009fu, 0x00000325u, 0x00000324u, 0x0000031eu,
    0x000600a9u, 0x00000006u, 0x00000326u, 0x00000325u, 0x00000038u, 0x00000073u, 0x0003003eu, 0x00000321u,
    0x00000326u, 0x0004003du, 0x00000006u, 0x00000327u, 0x00000321u, 0x00050041u, 0x00000007u, 0x00000328u,
    0x000002f2u, 0x000000cdu, 0x0004003du, 0x00000006u, 0x00000329u, 0x00000328u, 0x00050085u, 0x00000006u,
    0x0000032au, 0x00000327u, 0x00000329u, 0x0004003du, 0x00000006u, 0x0000032bu, 0x0000031au, 0x0004007fu,
    0x00000006u, 0x0000032cu, 0x0000032bu, 0x00050041u, 0x00000007u, 0x0000032du, 0x000002f2u, 0x000000cdu,
    0x0004003du, 0x00000006u, 0x0000032eu, 0x0000032du, 0x00050085u, 0x00000006u, 0x0000032fu, 0x0000032cu,
    0x0000032eu, 0x0004003du, 0x00000006u, 0x00000330u, 0x0000031au, 0x00050041u, 0x00000007u, 0x00000331u,
    0x000002f2u, 0x000000f2u, 0x0004003du, 0x00000006u, 0x00000332u, 0x00000331u, 0x00050085u, 0x00000006u,
    0x00000333u, 0x00000330u, 0x00000332u, 0x0004003du, 0x00000006u, 0x00000334u, 0x00000321u, 0x00050041u,
    0x00000007u, 0x00000335u, 0x000002f2u, 0x000000edu, 0x0004003du, 0x00000006u, 0x00000336u, 0x00000335u,
    0x00050085u, 0x00000006u, 0x00000337u, 0x00000334u, 0x00000336u, 0x00050083u, 0x00000006u, 0x00000338u,
    0x00000333u, 0x00000337u, 0x00060050u, 0x00000017u, 0x00000339u, 0x0000032au, 0x0000032fu, 0x00000338u,
    0x0003003eu, 0x00000307u, 0x00000339u, 0x0004003du, 0x00000017u, 0x0000033au, 0x00000307u, 0x0006000cu,
    0x00000006u, 0x0000033bu, 0x00000001u, 0x00000042u, 0x0000033au, 0x0003003eu, 0x00000312u, 0x0000033bu,
    0x000200f9u, 0x00000319u, 0x000200f8u, 0x00000319u, 0x0004003du, 0x00000006u, 0x0000033cu, 0x00000312u,
    0x000500bau, 0x0000009fu, 0x0000033du, 0x0000033cu, 0x000001ebu, 0x000300f7u, 0x00000340u, 0x00000000u,
    0x000400fau, 0x0000033du, 0x0000033fu, 0x00000345u, 0x000200f8u, 0x0000033fu, 0x0004003du, 0x00000017u,
    0x00000341u, 0x00000307u, 0x0004003du, 0x00000006u, 0x00000342u, 0x00000312u, 0x00060050u, 0x00000017u,
    0x00000343u, 0x00000342u, 0x00000342u, 0x00000342u, 0x00050088u, 0x00000017u, 0x00000344u, 0x00000341u,
    0x00000343u, 0x0003003eu, 0x0000033eu, 0x00000344u, 0x000200f9u, 0x00000340u, 0x000200f8u, 0x00000345u,
    0x0003003eu, 0x0000033eu, 0x00000346u, 0x000200f9u, 0x00000340u, 0x000200f8u, 0x00000340u, 0x0004003du,
    0x00000017u, 0x00000347u, 0x0000033eu, 0x0003003eu, 0x00000307u, 0x00000347u, 0x0004003du, 0x00000006u,
    0x0000034au, 0x00000349u, 0x000500beu, 0x0000009fu, 0x0000034bu, 0x0000034au, 0x00000073u, 0x000600a9u,
    0x00000006u, 0x0000034du, 0x0000034bu, 0x00000038u, 0x0000034cu, 0x0003003eu, 0x00000348u, 0x0000034du,
    0x0004003du, 0x00000017u, 0x0000034fu, 0x000002f2u, 0x0004003du, 0x00000017u, 0x00000350u, 0x00000307u,
    0x0007000cu, 0x00000017u, 0x00000351u, 0x00000001u, 0x00000044u, 0x0000034fu, 0x00000350u, 0x0004003du,
    0x00000006u, 0x00000352u, 0x00000348u, 0x0005008eu, 0x00000017u, 0x00000353u, 0x00000351u, 0x00000352u,
    0x0003003eu, 0x0000034eu, 0x00000353u, 0x00060041u, 0x00000097u, 0x00000354u, 0x00000263u, 0x00000095u,
    0x000000cdu, 0x0004003du, 0x00000006u, 0x00000355u, 0x00000354u, 0x00050041u, 0x00000007u, 0x00000356u,
    0x00000304u, 0x000000edu, 0x0004003du, 0x00000006u, 0x00000357u, 0x00000356u, 0x00050085u, 0x00000006u,
    0x00000358u, 0x00000357u, 0x00000355u, 0x00050041u, 0x00000007u, 0x00000359u, 0x00000304u, 0x000000edu,
    0x0003003eu, 0x00000359u, 0x00000358u, 0x00060041u, 0x00000097u, 0x0000035au, 0x00000263u, 0x00000095u,
    0x000000cdu, 0x0004003du, 0x00000006u, 0x0000035bu, 0x0000035au, 0x00050041u, 0x00000007u, 0x0000035cu,
    0x00000304u, 0x000000f2u, 0x0004003du, 0x00000006u, 0x0000035du, 0x0000035cu, 0x00050085u, 0x00000006u,
    0x0000035eu, 0x0000035du, 0x0000035bu, 0x00050041u, 0x00000007u, 0x0000035fu, 0x00000304u, 0x000000f2u,
    0x0003003eu, 0x0000035fu, 0x0000035eu, 0x0004003du, 0x00000017u, 0x00000361u, 0x00000307u, 0x00050041u,
    0x00000007u, 0x00000362u, 0x00000304u, 0x000000edu, 0x0004003du, 0x00000006u, 0x00000363u, 0x00000362u,
    0x0005008eu, 0x00000017u, 0x00000364u, 0x00000361u, 0x00000363u, 0x0004003du, 0x00000017u, 0x00000365u,
    0x0000034eu, 0x00050041u, 0x00000007u, 0x00000366u, 0x00000304u, 0x000000f2u, 0x0004003du, 0x00000006u,
    0x00000367u, 0x00000366u, 0x0005008eu, 0x00000017u, 0x00000368u, 0x00000365u, 0x00000367u, 0x00050081u,
    0x00000017u, 0x00000369u, 0x00000364u, 0x00000368u, 0x0004003du, 0x00000017u, 0x0000036au, 0x000002f2u,
    0x00050041u, 0x00000007u, 0x0000036bu, 0x00000304u, 0x000000cdu, 0x0004003du, 0x00000006u, 0x0000036cu,
    0x0000036bu, 0x0005008eu, 0x00000017u, 0x0000036du, 0x0000036au, 0x0000036cu, 0x00050081u, 0x00000017u,
    0x0000036eu, 0x00000369u, 0x0000036du, 0x0003003eu, 0x00000360u, 0x0000036eu, 0x0004003du, 0x00000017u,
    0x00000370u, 0x00000360u, 0x0006000cu, 0x00000006u, 0x00000371u, 0x00000001u, 0x00000042u, 0x00000370u,
    0x0003003eu, 0x0000036fu, 0x00000371u, 0x0004003du, 0x00000006u, 0x00000372u, 0x0000036fu, 0x000500bau,
    0x0000009fu, 0x00000373u, 0x00000372u, 0x000001ebu, 0x000300f7u, 0x00000375u, 0x00000000u, 0x000400fau,
    0x00000373u, 0x00000374u, 0x00000375u, 0x000200f8u, 0x00000374u, 0x0004003du, 0x00000017u, 0x00000376u,
    0x00000360u, 0x0004003du, 0x00000006u, 0x00000377u, 0x0000036fu, 0x00060050u, 0x00000017u, 0x00000378u,
    0x00000377u, 0x00000377u, 0x00000377u, 0x00050088u, 0x00000017u, 0x00000379u, 0x00000376u, 0x00000378u,
    0x0003003eu, 0x000002f2u, 0x00000379u, 0x000200f9u, 0x00000375u, 0x000200f8u, 0x00000375u, 0x000200f9u,
    0x000002f8u, 0x000200f8u, 0x000002f8u, 0x0004003du, 0x00000086u, 0x0000037au, 0x000002cau, 0x000500aau,
    0x0000009fu, 0x0000037bu, 0x0000037au, 0x00000108u, 0x000300f7u, 0x0000037du, 0x00000000u, 0x000400fau,
    0x0000037bu, 0x0000037cu, 0x0000037du, 0x000200f8u, 0x0000037cu, 0x0004003du, 0x00000017u, 0x0000037eu,
    0x000002f2u, 0x0005008eu, 0x00000017u, 0x0000037fu, 0x0000037eu, 0x0000009au, 0x00060050u, 0x00000017u,
    0x00000380u, 0x0000009au, 0x0000009au, 0x0000009au, 0x00050081u, 0x00000017u, 0x00000381u, 0x0000037fu,
    0x00000380u, 0x0004003du, 0x00000006u, 0x00000382u, 0x000002d0u, 0x0005008eu, 0x00000017u, 0x00000383u,
    0x00000381u, 0x00000382u, 0x0003003eu, 0x00000384u, 0x00000383u, 0x00050039u, 0x00000017u, 0x00000385u,
    0x0000002eu, 0x00000384u, 0x00050051u, 0x00000006u, 0x00000386u, 0x00000385u, 0x00000000u, 0x00050051u,
    0x00000006u, 0x00000387u, 0x00000385u, 0x00000001u, 0x00050051u, 0x00000006u, 0x00000388u, 0x00000385u,
    0x00000002u, 0x00070050u, 0x00000089u, 0x00000389u, 0x00000386u, 0x00000387u, 0x00000388u, 0x00000038u,
    0x0003003eu, 0x000002d8u, 0x00000389u, 0x000100fdu, 0x000200f8u, 0x0000037du, 0x0004003du, 0x00000006u,
    0x0000038cu, 0x000002c5u, 0x0004003du, 0x00000006u, 0x0000038du, 0x000002c5u, 0x00050085u, 0x00000006u,
    0x0000038eu, 0x0000038cu, 0x0000038du, 0x0003003eu, 0x0000038bu, 0x0000038eu, 0x0004003du, 0x00000006u,
    0x00000390u, 0x0000038bu, 0x0004003du, 0x00000006u, 0x00000391u, 0x0000038bu, 0x00050085u, 0x00000006u,
    0x00000392u, 0x00000390u, 0x00000391u, 0x0003003eu, 0x0000038fu, 0x00000392u, 0x0004003du, 0x00000017u,
    0x00000395u, 0x000002bau, 0x00060050u, 0x00000017u, 0x00000396u, 0x00000394u, 0x00000394u, 0x00000394u,
    0x00050083u, 0x00000017u, 0x00000397u, 0x00000395u, 0x00000396u, 0x0004003du, 0x00000006u, 0x00000398u,
    0x000002c1u, 0x0005008eu, 0x00000017u, 0x00000399u, 0x00000397u, 0x00000398u, 0x00060050u, 0x00000017u,
    0x0000039au, 0x00000394u, 0x00000394u, 0x00000394u, 0x00050081u, 0x00000017u, 0x0000039bu, 0x0000039au,
    0x00000399u, 0x0003003eu, 0x00000393u, 0x0000039bu, 0x0004003du, 0x00000017u, 0x0000039du, 0x000002bau,
    0x0004003du, 0x00000006u, 0x0000039eu, 0x000002c1u, 0x00050083u, 0x00000006u, 0x0000039fu, 0x00000038u,
    0x0000039eu, 0x0005008eu, 0x00000017u, 0x000003a0u, 0x0000039du, 0x0000039fu, 0x0003003eu, 0x0000039cu,
    0x000003a0u, 0x00050041u, 0x000000afu, 0x000003a2u, 0x00000094u, 0x0000009eu, 0x0004003du, 0x00000089u,
    0x000003a3u, 0x000003a2u, 0x0008004fu, 0x00000017u, 0x000003a4u, 0x000003a3u, 0x000003a3u, 0x00000000u,
    0x00000001u, 0x00000002u, 0x0004003du, 0x00000017u, 0x000003a6u, 0x000003a5u, 0x00050083u, 0x00000017u,
    0x000003a7u, 0x000003a4u, 0x000003a6u, 0x0006000cu, 0x00000017u, 0x000003a8u, 0x00000001u, 0x00000045u,
    0x000003a7u, 0x0003003eu, 0x000003a1u, 0x000003a8u, 0x0004003du, 0x00000017u, 0x000003aau, 0x000002f2u,
    0x0004003du, 0x00000017u, 0x000003abu, 0x000003a1u, 0x00050094u, 0x00000006u, 0x000003acu, 0x000003aau,
    0x000003abu, 0x0007000cu, 0x00000006u, 0x000003aeu, 0x00000001u, 0x00000028u, 0x000003acu, 0x000003adu,
    0x0003003eu, 0x000003a9u, 0x000003aeu, 0x0003003eu, 0x000003afu, 0x00000346u, 0x00060041u, 0x00000097u,
    0x000003b2u, 0x00000094u, 0x000003b1u, 0x000000edu, 0x0004003du, 0x00000006u, 0x000003b3u, 0x000003b2u,
    0x00050081u, 0x00000006u, 0x000003b4u, 0x000003b3u, 0x0000009au, 0x0004006eu, 0x00000086u, 0x000003b5u,
    0x000003b4u, 0x0003003eu, 0x000003b0u, 0x000003b5u, 0x0004003du, 0x00000086u, 0x000003b6u, 0x000003b0u,
    0x000500adu, 0x0000009fu, 0x000003b7u, 0x000003b6u, 0x0000009eu, 0x000300f7u, 0x000003b9u, 0x00000000u,
    0x000400fau, 0x000003b7u, 0x000003b8u, 0x0000049bu, 0x000200f8u, 0x000003b8u, 0x00060041u, 0x00000097u,
    0x000003bbu, 0x00000094u, 0x00000095u, 0x000000cdu, 0x0004003du, 0x00000006u, 0x000003bcu, 0x000003bbu,
    0x00050081u, 0x00000006u, 0x000003bdu, 0x000003bcu, 0x0000009au, 0x0004006eu, 0x00000086u, 0x000003beu,
    0x000003bdu, 0x0003003eu, 0x000003bau, 0x000003beu, 0x0003003eu, 0x000003bfu, 0x0000009eu, 0x000200f9u,
    0x000003c0u, 0x000200f8u, 0x000003c0u, 0x000400f6u, 0x000003c2u, 0x000003c3u, 0x00000000u, 0x000200f9u,
    0x000003c4u, 0x000200f8u, 0x000003c4u, 0x0004003du, 0x00000086u, 0x000003c5u, 0x000003bfu, 0x0004003du,
    0x00000086u, 0x000003c6u, 0x000003b0u, 0x000500b1u, 0x0000009fu, 0x000003c7u, 0x000003c5u, 0x000003c6u,
    0x0004003du, 0x00000086u, 0x000003c8u, 0x000003bfu, 0x000500b1u, 0x0000009fu, 0x000003cau, 0x000003c8u,
    0x000003c9u, 0x000500a7u, 0x0000009fu, 0x000003cbu, 0x000003c7u, 0x000003cau, 0x000400fau, 0x000003cbu,
    0x000003c1u, 0x000003c2u, 0x000200f8u, 0x000003c1u, 0x0004003du, 0x00000086u, 0x000003cfu, 0x000003bfu,
    0x00060041u, 0x000003d0u, 0x000003d1u, 0x00000094u, 0x000002cbu, 0x000003cfu, 0x0004003du, 0x0000008fu,
    0x000003d2u, 0x000003d1u, 0x00050051u, 0x00000089u, 0x000003d3u, 0x000003d2u, 0x00000000u, 0x00050041u,
    0x00000106u, 0x000003d4u, 0x000003ceu, 0x0000009eu, 0x0003003eu, 0x000003d4u, 0x000003d3u, 0x00050051u,
    0x00000089u, 0x000003d5u, 0x000003d2u, 0x00000001u, 0x00050041u, 0x00000106u, 0x000003d6u, 0x000003ceu,
    0x000000b4u, 0x0003003eu, 0x000003d6u, 0x000003d5u, 0x00050051u, 0x00000089u, 0x000003d7u, 0x000003d2u,
    0x00000002u, 0x00050041u, 0x00000106u, 0x000003d8u, 0x000003ceu, 0x00000153u, 0x0003003eu, 0x000003d8u,
    0x000003d7u, 0x00050051u, 0x00000089u, 0x000003d9u, 0x000003d2u, 0x00000003u, 0x00050041u, 0x00000106u,
    0x000003dau, 0x000003ceu, 0x00000095u, 0x0003003eu, 0x000003dau, 0x000003d9u, 0x00060041u, 0x00000007u,
    0x000003dcu, 0x000003ceu, 0x0000009eu, 0x000000edu, 0x0004003du, 0x00000006u, 0x000003ddu, 0x000003dcu,
    0x00050081u, 0x00000006u, 0x000003deu, 0x000003ddu, 0x0000009au, 0x0004006eu, 0x00000086u, 0x000003dfu,
    0x000003deu, 0x0003003eu, 0x000003dbu, 0x000003dfu, 0x00050041u, 0x00000106u, 0x000003e1u, 0x000003ceu,
    0x00000153u, 0x0004003du, 0x00000089u, 0x000003e2u, 0x000003e1u, 0x0008004fu, 0x00000017u, 0x000003e3u,
    0x000003e2u, 0x000003e2u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00060041u, 0x00000007u, 0x000003e4u,
    0x000003ceu, 0x00000153u, 0x00000096u, 0x0004003du, 0x00000006u, 0x000003e5u, 0x000003e4u, 0x0005008eu,
    0x00000017u, 0x000003e6u, 0x000003e3u, 0x000003e5u, 0x0003003eu, 0x000003e0u, 0x000003e6u, 0x0004003du,
    0x00000086u, 0x000003e7u, 0x000003dbu, 0x000500aau, 0x0000009fu, 0x000003e8u, 0x000003e7u, 0x0000009eu,
    0x000300f7u, 0x000003eau, 0x00000000u, 0x000400fau, 0x000003e8u, 0x000003e9u, 0x0000040bu, 0x000200f8u,
    0x000003e9u, 0x00050041u, 0x00000106u, 0x000003ecu, 0x000003ceu, 0x000000b4u, 0x0004003du, 0x00000089u,
    0x000003edu, 0x000003ecu, 0x0008004fu, 0x00000017u, 0x000003eeu, 0x000003edu, 0x000003edu, 0x00000000u,
    0x00000001u, 0x00000002u, 0x0004007fu, 0x00000017u, 0x000003efu, 0x000003eeu, 0x0003003eu, 0x000003ebu,
    0x000003efu, 0x0004003du, 0x00000086u, 0x000003f0u, 0x000003bfu, 0x0004003du, 0x00000086u, 0x000003f1u,
    0x000003bau, 0x000500aau, 0x0000009fu, 0x000003f2u, 0x000003f0u, 0x000003f1u, 0x000300f7u, 0x000003f4u,
    0x00000000u, 0x000400fau, 0x000003f2u, 0x000003f3u, 0x000003f4u, 0x000200f8u, 0x000003f3u, 0x00060041u,
    0x00000097u, 0x000003f5u, 0x00000094u, 0x00000095u, 0x00000096u, 0x0004003du, 0x00000006u, 0x000003f6u,
    0x000003f5u, 0x000500bau, 0x0000009fu, 0x000003f7u, 0x000003f6u, 0x0000009au, 0x000200f9u, 0x000003f4u,
    0x000200f8u, 0x000003f4u, 0x000700f5u, 0x0000009fu, 0x000003f8u, 0x000003f2u, 0x000003e9u, 0x000003f7u,
    0x000003f3u, 0x000300f7u, 0x000003fau, 0x00000000u, 0x000400fau, 0x000003f8u, 0x000003f9u, 0x000003fau,
    0x000200f8u, 0x000003f9u, 0x0004003du, 0x00000017u, 0x000003fdu, 0x000003a5u, 0x0003003eu, 0x000003fcu,
    0x000003fdu, 0x0004003du, 0x00000017u, 0x000003ffu, 0x00000246u, 0x0003003eu, 0x000003feu, 0x000003ffu,
    0x0004003du, 0x00000017u, 0x00000401u, 0x000003ebu, 0x0003003eu, 0x00000400u, 0x00000401u, 0x00070039u,
    0x00000006u, 0x00000402u, 0x0000001du, 0x000003fcu, 0x000003feu, 0x00000400u, 0x0003003eu, 0x000003fbu,
    0x00000402u, 0x0004003du, 0x00000006u, 0x00000403u, 0x000003fbu, 0x000500bcu, 0x0000009fu, 0x00000404u,
    0x00000403u, 0x00000073u, 0x000300f7u, 0x00000406u, 0x00000000u, 0x000400fau, 0x00000404u, 0x00000405u,
    0x00000406u, 0x000200f8u, 0x00000405u, 0x000200f9u, 0x000003c3u, 0x000200f8u, 0x00000406u, 0x0004003du,
    0x00000006u, 0x00000408u, 0x000003fbu, 0x0004003du, 0x00000017u, 0x00000409u, 0x000003e0u, 0x0005008eu,
    0x00000017u, 0x0000040au, 0x00000409u, 0x00000408u, 0x0003003eu, 0x000003e0u, 0x0000040au, 0x000200f9u,
    0x000003fau, 0x000200f8u, 0x000003fau, 0x000200f9u, 0x000003eau, 0x000200f8u, 0x0000040bu, 0x00050041u,
    0x00000106u, 0x0000040du, 0x000003ceu, 0x0000009eu, 0x0004003du, 0x00000089u, 0x0000040eu, 0x0000040du,
    0x0008004fu, 0x00000017u, 0x0000040fu, 0x0000040eu, 0x0000040eu, 0x00000001u, 0x00000002u, 0x00000003u,
    0x0004003du, 0x00000017u, 0x00000410u, 0x000003a5u, 0x00050083u, 0x00000017u, 0x00000411u, 0x0000040fu,
    0x00000410u, 0x0003003eu, 0x0000040cu, 0x00000411u, 0x0004003du, 0x00000017u, 0x00000413u, 0x0000040cu,
    0x0004003du, 0x00000017u, 0x00000414u, 0x0000040cu, 0x00050094u, 0x00000006u, 0x00000415u, 0x00000413u,
    0x00000414u, 0x0003003eu, 0x00000412u, 0x00000415u, 0x0004003du, 0x00000006u, 0x00000416u, 0x00000412u,
    0x000500b8u, 0x0000009fu, 0x00000417u, 0x00000416u, 0x000001c1u, 0x000300f7u, 0x00000419u, 0x00000000u,
    0x000400fau, 0x00000417u, 0x00000418u, 0x00000419u, 0x000200f8u, 0x00000418u, 0x000200f9u, 0x000003c3u,
    0x000200f8u, 0x00000419u, 0x0004003du, 0x00000006u, 0x0000041cu, 0x00000412u, 0x0006000cu, 0x00000006u,
    0x0000041du, 0x00000001u, 0x0000001fu, 0x0000041cu, 0x0003003eu, 0x0000041bu, 0x0000041du, 0x00060041u,
    0x00000007u, 0x0000041fu, 0x000003ceu, 0x000000b4u, 0x00000096u, 0x0004003du, 0x00000006u, 0x00000420u,
    0x0000041fu, 0x0003003eu, 0x0000041eu, 0x00000420u, 0x0004003du, 0x00000006u, 0x00000421u, 0x0000041bu,
    0x0004003du, 0x00000006u, 0x00000422u, 0x0000041eu, 0x000500beu, 0x0000009fu, 0x00000423u, 0x00000421u,
    0x00000422u, 0x000300f7u, 0x00000425u, 0x00000000u, 0x000400fau, 0x00000423u, 0x00000424u, 0x00000425u,
    0x000200f8u, 0x00000424u, 0x000200f9u, 0x000003c3u, 0x000200f8u, 0x00000425u, 0x0004003du, 0x00000006u,
    0x00000428u, 0x0000041bu, 0x0004003du, 0x00000006u, 0x00000429u, 0x0000041eu, 0x00050088u, 0x00000006u,
    0x0000042au, 0x00000428u, 0x00000429u, 0x0003003eu, 0x00000427u, 0x0000042au, 0x0004003du, 0x00000006u,
    0x0000042cu, 0x00000427u, 0x0004003du, 0x00000006u, 0x0000042du, 0x00000427u, 0x00050085u, 0x00000006u,
    0x0000042eu, 0x0000042cu, 0x0000042du, 0x0003003eu, 0x0000042bu, 0x0000042eu, 0x0004003du, 0x00000006u,
    0x00000430u, 0x0000042bu, 0x0004003du, 0x00000006u, 0x00000431u, 0x0000042bu, 0x00050085u, 0x00000006u,
    0x00000432u, 0x00000430u, 0x00000431u, 0x00050083u, 0x00000006u, 0x00000433u, 0x00000038u, 0x00000432u,
    0x0003003eu, 0x0000042fu, 0x00000433u, 0x0004003du, 0x00000006u, 0x00000435u, 0x0000042fu, 0x000500bau,
    0x0000009fu, 0x00000436u, 0x00000435u, 0x00000073u, 0x000300f7u, 0x00000439u, 0x00000000u, 0x000400fau,
    0x00000436u, 0x00000438u, 0x0000043du, 0x000200f8u, 0x00000438u, 0x0004003du, 0x00000006u, 0x0000043au,
    0x0000042fu, 0x0004003du, 0x00000006u, 0x0000043bu, 0x0000042fu, 0x00050085u, 0x00000006u, 0x0000043cu,
    0x0000043au, 0x0000043bu, 0x0003003eu, 0x00000437u, 0x0000043cu, 0x000200f9u, 0x00000439u, 0x000200f8u,
    0x0000043du, 0x0003003eu, 0x00000437u, 0x00000073u, 0x000200f9u, 0x00000439u, 0x000200f8u, 0x00000439u,
    0x0004003du, 0x00000006u, 0x0000043eu, 0x00000437u, 0x0004003du, 0x00000006u, 0x0000043fu, 0x00000412u,
    0x000500bau, 0x0000009fu, 0x00000440u, 0x0000043fu, 0x00000266u, 0x0004003du, 0x00000006u, 0x00000441u,
    0x00000412u, 0x000600a9u, 0x00000006u, 0x00000442u, 0x00000440u, 0x00000441u, 0x00000266u, 0x00050088u,
    0x00000006u, 0x00000443u, 0x0000043eu, 0x00000442u, 0x0003003eu, 0x00000434u, 0x00000443u, 0x0004003du,
    0x00000017u, 0x00000444u, 0x0000040cu, 0x0004003du, 0x00000006u, 0x00000445u, 0x0000041bu, 0x00060050u,
    0x00000017u, 0x00000446u, 0x00000445u, 0x00000445u, 0x00000445u, 0x00050088u, 0x00000017u, 0x00000447u,
    0x00000444u, 0x00000446u, 0x0003003eu, 0x000003ebu, 0x00000447u, 0x0004003du, 0x00000086u, 0x00000448u,
    0x000003dbu, 0x000500aau, 0x0000009fu, 0x00000449u, 0x00000448u, 0x00000153u, 0x000300f7u, 0x0000044bu,
    0x00000000u, 0x000400fau, 0x00000449u, 0x0000044au, 0x0000047fu, 0x000200f8u, 0x0000044au, 0x00050041u,
    0x00000106u, 0x0000044du, 0x000003ceu, 0x000000b4u, 0x0004003du, 0x00000089u, 0x0000044eu, 0x0000044du,
    0x0008004fu, 0x00000017u, 0x0000044fu, 0x0000044eu, 0x0000044eu, 0x00000000u, 0x00000001u, 0x00000002u,
    0x0004003du, 0x00000017u, 0x00000450u, 0x000003ebu, 0x00050094u, 0x00000006u, 0x00000451u, 0x0000044fu,
    0x00000450u, 0x0004007fu, 0x00000006u, 0x00000452u, 0x00000451u, 0x0003003eu, 0x0000044cu, 0x00000452u,
    0x00060041u, 0x00000007u, 0x00000454u, 0x000003ceu, 0x00000095u, 0x000000edu, 0x0004003du, 0x00000006u,
    0x00000455u, 0x00000454u, 0x00060041u, 0x00000007u, 0x00000456u, 0x000003ceu, 0x00000095u, 0x000000f2u,
    0x0004003du, 0x00000006u, 0x00000457u, 0x00000456u, 0x00050083u, 0x00000006u, 0x00000458u, 0x00000455u,
    0x00000457u, 0x0003003eu, 0x00000453u, 0x00000458u, 0x0004003du, 0x00000006u, 0x0000045au, 0x00000453u,
    0x000500bau, 0x0000009fu, 0x0000045bu, 0x0000045au, 0x00000316u, 0x000300f7u, 0x0000045eu, 0x00000000u,
    0x000400fau, 0x0000045bu, 0x0000045du, 0x00000466u, 0x000200f8u, 0x0000045du, 0x0004003du, 0x00000006u,
    0x0000045fu, 0x0000044cu, 0x00060041u, 0x00000007u, 0x00000460u, 0x000003ceu, 0x00000095u, 0x000000f2u,
    0x0004003du, 0x00000006u, 0x00000461u, 0x00000460u, 0x00050083u, 0x00000006u, 0x00000462u, 0x0000045fu,
    0x00000461u, 0x0004003du, 0x00000006u, 0x00000463u, 0x00000453u, 0x00050088u, 0x00000006u, 0x00000464u,
    0x00000462u, 0x00000463u, 0x0008000cu, 0x00000006u, 0x00000465u, 0x00000001u, 0x0000002bu, 0x00000464u,
    0x00000073u, 0x00000038u, 0x0003003eu, 0x0000045cu, 0x00000465u, 0x000200f9u, 0x0000045eu, 0x000200f8u,
    0x00000466u, 0x0004003du, 0x00000006u, 0x00000467u, 0x0000044cu, 0x00060041u, 0x00000007u, 0x00000468u,
    0x000003ceu, 0x00000095u, 0x000000edu, 0x0004003du, 0x00000006u, 0x00000469u, 0x00000468u, 0x000500beu,
    0x0000009fu, 0x0000046au, 0x00000467u, 0x00000469u, 0x000600a9u, 0x00000006u, 0x0000046bu, 0x0000046au,
    0x00000038u, 0x00000073u, 0x0003003eu, 0x0000045cu, 0x0000046bu, 0x000200f9u, 0x0000045eu, 0x000200f8u,
    0x0000045eu, 0x0004003du, 0x00000006u, 0x0000046cu, 0x0000045cu, 0x0003003eu, 0x00000459u, 0x0000046cu,
    0x0004003du, 0x00000006u, 0x0000046eu, 0x00000459u, 0x0004003du, 0x00000006u, 0x0000046fu, 0x00000459u,
    0x00050085u, 0x00000006u, 0x00000470u, 0x0000046eu, 0x0000046fu, 0x0004003du, 0x00000006u, 0x00000471u,
    0x00000459u, 0x00050085u, 0x00000006u, 0x00000472u, 0x0000004cu, 0x00000471u, 0x00050083u, 0x00000006u,
    0x00000473u, 0x00000103u, 0x00000472u, 0x00050085u, 0x00000006u, 0x00000474u, 0x00000470u, 0x00000473u,
    0x0003003eu, 0x0000046du, 0x00000474u, 0x0004003du, 0x00000006u, 0x00000475u, 0x0000046du, 0x000500bcu,
    0x0000009fu, 0x00000476u, 0x00000475u, 0x00000073u, 0x000300f7u, 0x00000478u, 0x00000000u, 0x000400fau,
    0x00000476u, 0x00000477u, 0x00000478u, 0x000200f8u, 0x00000477u, 0x000200f9u, 0x000003c3u, 0x000200f8u,
    0x00000478u, 0x0004003du, 0x00000006u, 0x0000047au, 0x00000434u, 0x0004003du, 0x00000006u, 0x0000047bu,
    0x0000046du, 0x00050085u, 0x00000006u, 0x0000047cu, 0x0000047au, 0x0000047bu, 0x0004003du, 0x00000017u,
    0x0000047du, 0x000003e0u, 0x0005008eu, 0x00000017u, 0x0000047eu, 0x0000047du, 0x0000047cu, 0x0003003eu,
    0x000003e0u, 0x0000047eu, 0x000200f9u, 0x0000044bu, 0x000200f8u, 0x0000047fu, 0x0004003du, 0x00000006u,
    0x00000480u, 0x00000434u, 0x0004003du, 0x00000017u, 0x00000481u, 0x000003e0u, 0x0005008eu, 0x00000017u,
    0x00000482u, 0x00000481u, 0x00000480u, 0x0003003eu, 0x000003e0u, 0x00000482u, 0x000200f9u, 0x0000044bu,
    0x000200f8u, 0x0000044bu, 0x000200f9u, 0x000003eau, 0x000200f8u, 0x000003eau, 0x0004003du, 0x00000017u,
    0x00000484u, 0x000003afu, 0x0003003eu, 0x00000483u, 0x00000484u, 0x0004003du, 0x00000017u, 0x00000486u,
    0x000002f2u, 0x0003003eu, 0x00000485u, 0x00000486u, 0x0004003du, 0x00000017u, 0x00000488u, 0x000003a1u,
    0x0003003eu, 0x00000487u, 0x00000488u, 0x0004003du, 0x00000006u, 0x0000048au, 0x000003a9u, 0x0003003eu,
    0x00000489u, 0x0000048au, 0x0004003du, 0x00000006u, 0x0000048cu, 0x0000038bu, 0x0003003eu, 0x0000048bu,
    0x0000048cu, 0x0004003du, 0x00000006u, 0x0000048eu, 0x0000038fu, 0x0003003eu, 0x0000048du, 0x0000048eu,
    0x0004003du, 0x00000017u, 0x00000490u, 0x00000393u, 0x0003003eu, 0x0000048fu, 0x00000490u, 0x0004003du,
    0x00000017u, 0x00000492u, 0x0000039cu, 0x0003003eu, 0x00000491u, 0x00000492u, 0x0004003du, 0x00000017u,
    0x00000494u, 0x000003ebu, 0x0003003eu, 0x00000493u, 0x00000494u, 0x0004003du, 0x00000017u, 0x00000496u,
    0x000003e0u, 0x0003003eu, 0x00000495u, 0x00000496u, 0x000e0039u, 0x00000002u, 0x00000497u, 0x0000002au,
    0x00000483u, 0x00000485u, 0x00000487u, 0x00000489u, 0x0000048bu, 0x0000048du, 0x0000048fu, 0x00000491u,
    0x00000493u, 0x00000495u, 0x0004003du, 0x00000017u, 0x00000498u, 0x00000483u, 0x0003003eu, 0x000003afu,
    0x00000498u, 0x000200f9u, 0x000003c3u, 0x000200f8u, 0x000003c3u, 0x0004003du, 0x00000086u, 0x00000499u,
    0x000003bfu, 0x00050080u, 0x00000086u, 0x0000049au, 0x00000499u, 0x000000b4u, 0x0003003eu, 0x000003bfu,
    0x0000049au, 0x000200f9u, 0x000003c0u, 0x000200f8u, 0x000003c2u, 0x000200f9u, 0x000003b9u, 0x000200f8u,
    0x0000049bu, 0x0003003eu, 0x0000049cu, 0x000004a0u, 0x0004003du, 0x00000017u, 0x000004a6u, 0x000003afu,
    0x0003003eu, 0x000004a5u, 0x000004a6u, 0x0004003du, 0x00000017u, 0x000004a8u, 0x000002f2u, 0x0003003eu,
    0x000004a7u, 0x000004a8u, 0x0004003du, 0x00000017u, 0x000004aau, 0x000003a1u, 0x0003003eu, 0x000004a9u,
    0x000004aau, 0x0004003du, 0x00000006u, 0x000004acu, 0x000003a9u, 0x0003003eu, 0x000004abu, 0x000004acu,
    0x0004003du, 0x00000006u, 0x000004aeu, 0x0000038bu, 0x0003003eu, 0x000004adu, 0x000004aeu, 0x0004003du,
    0x00000006u, 0x000004b0u, 0x0000038fu, 0x0003003eu, 0x000004afu, 0x000004b0u, 0x0004003du, 0x00000017u,
    0x000004b2u, 0x00000393u, 0x0003003eu, 0x000004b1u, 0x000004b2u, 0x0004003du, 0x00000017u, 0x000004b4u,
    0x0000039cu, 0x0003003eu, 0x000004b3u, 0x000004b4u, 0x0004003du, 0x00000017u, 0x000004b6u, 0x0000049cu,
    0x0003003eu, 0x000004b5u, 0x000004b6u, 0x0003003eu, 0x000004b7u, 0x000004a4u, 0x000e0039u, 0x00000002u,
    0x000004b8u, 0x0000002au, 0x000004a5u, 0x000004a7u, 0x000004a9u, 0x000004abu, 0x000004adu, 0x000004afu,
    0x000004b1u, 0x000004b3u, 0x000004b5u, 0x000004b7u, 0x0004003du, 0x00000017u, 0x000004b9u, 0x000004a5u,
    0x0003003eu, 0x000003afu, 0x000004b9u, 0x000200f9u, 0x000003b9u, 0x000200f8u, 0x000003b9u, 0x0003003eu,
    0x000004bau, 0x000004beu, 0x0003003eu, 0x000004bfu, 0x000004c3u, 0x00050041u, 0x00000007u, 0x000004c5u,
    0x000002f2u, 0x000000f2u, 0x0004003du, 0x00000006u, 0x000004c6u, 0x000004c5u, 0x00050085u, 0x00000006u,
    0x000004c7u, 0x0000009au, 0x000004c6u, 0x00050081u, 0x00000006u, 0x000004c8u, 0x0000009au, 0x000004c7u,
    0x0008000cu, 0x00000006u, 0x000004c9u, 0x00000001u, 0x0000002bu, 0x000004c8u, 0x00000073u, 0x00000038u,
    0x0003003eu, 0x000004c4u, 0x000004c9u, 0x0004003du, 0x00000017u, 0x000004cbu, 0x000004bfu, 0x0004003du,
    0x00000017u, 0x000004ccu, 0x000004bau, 0x0004003du, 0x00000017u, 0x000004cdu, 0x000004bfu, 0x00050083u,
    0x00000017u, 0x000004ceu, 0x000004ccu, 0x000004cdu, 0x0004003du, 0x00000006u, 0x000004cfu, 0x000004c4u,
    0x0005008eu, 0x00000017u, 0x000004d0u, 0x000004ceu, 0x000004cfu, 0x00050081u, 0x00000017u, 0x000004d1u,
    0x000004cbu, 0x000004d0u, 0x0003003eu, 0x000004cau, 0x000004d1u, 0x0004003du, 0x00000006u, 0x000004d5u,
    0x000004c4u, 0x00050085u, 0x00000006u, 0x000004d6u, 0x000004d4u, 0x000004d5u, 0x00050081u, 0x00000006u,
    0x000004d7u, 0x000004d3u, 0x000004d6u, 0x0003003eu, 0x000004d2u, 0x000004d7u, 0x0004003du, 0x00000006u,
    0x000004d9u, 0x000002c5u, 0x00050085u, 0x00000006u, 0x000004dau, 0x000004d3u, 0x000004d9u, 0x00050083u,
    0x00000006u, 0x000004dbu, 0x00000038u, 0x000004dau, 0x0004003du, 0x00000006u, 0x000004dcu, 0x000004d2u,
    0x00050085u, 0x00000006u, 0x000004ddu, 0x000004dbu, 0x000004dcu, 0x0003003eu, 0x000004d8u, 0x000004ddu,
    0x0004003du, 0x00000017u, 0x000004dfu, 0x000003afu, 0x0004003du, 0x00000017u, 0x000004e0u, 0x0000039cu,
    0x0004003du, 0x00000017u, 0x000004e1u, 0x000004cau, 0x00050085u, 0x00000017u, 0x000004e2u, 0x000004e0u,
    0x000004e1u, 0x0004003du, 0x00000006u, 0x000004e3u, 0x000004d2u, 0x0005008eu, 0x00000017u, 0x000004e4u,
    0x000004e2u, 0x000004e3u, 0x00050081u, 0x00000017u, 0x000004e5u, 0x000004dfu, 0x000004e4u, 0x0004003du,
    0x00000017u, 0x000004e6u, 0x00000393u, 0x0004003du, 0x00000017u, 0x000004e7u, 0x000004cau, 0x00050085u,
    0x00000017u, 0x000004e8u, 0x000004e6u, 0x000004e7u, 0x0004003du, 0x00000006u, 0x000004e9u, 0x000004d8u,
    0x0005008eu, 0x00000017u, 0x000004eau, 0x000004e8u, 0x000004e9u, 0x00050081u, 0x00000017u, 0x000004ebu,
    0x000004e5u, 0x000004eau, 0x00050041u, 0x000000afu, 0x000004ecu, 0x00000263u, 0x00000108u, 0x0004003du,
    0x00000089u, 0x000004edu, 0x000004ecu, 0x0008004fu, 0x00000017u, 0x000004eeu, 0x000004edu, 0x000004edu,
    0x00000000u, 0x00000001u, 0x00000002u, 0x00050081u, 0x00000017u, 0x000004efu, 0x000004ebu, 0x000004eeu,
    0x0003003eu, 0x000004deu, 0x000004efu, 0x0004003du, 0x00000086u, 0x000004f0u, 0x000002cau, 0x000500b3u,
    0x0000009fu, 0x000004f1u, 0x000004f0u, 0x00000153u, 0x000300f7u, 0x000004f3u, 0x00000000u, 0x000400fau,
    0x000004f1u, 0x000004f2u, 0x000004f3u, 0x000200f8u, 0x000004f2u, 0x0004003du, 0x00000017u, 0x000004f5u,
    0x000003a5u, 0x00050041u, 0x000000afu, 0x000004f6u, 0x00000094u, 0x0000009eu, 0x0004003du, 0x00000089u,
    0x000004f7u, 0x000004f6u, 0x0008004fu, 0x00000017u, 0x000004f8u, 0x000004f7u, 0x000004f7u, 0x00000000u,
    0x00000001u, 0x00000002u, 0x00050083u, 0x00000017u, 0x000004f9u, 0x000004f5u, 0x000004f8u, 0x00050041u,
    0x000000afu, 0x000004fau, 0x00000094u, 0x000000b4u, 0x0004003du, 0x00000089u, 0x000004fbu, 0x000004fau,
    0x0008004fu, 0x00000017u, 0x000004fcu, 0x000004fbu, 0x000004fbu, 0x00000000u, 0x00000001u, 0x00000002u,
    0x00050094u, 0x00000006u, 0x000004fdu, 0x000004f9u, 0x000004fcu, 0x0003003eu, 0x000004f4u, 0x000004fdu,
    0x00060041u, 0x00000097u, 0x000004ffu, 0x00000094u, 0x000000b4u, 0x00000096u, 0x0004003du, 0x00000006u,
    0x00000500u, 0x000004ffu, 0x000500bau, 0x0000009fu, 0x00000501u, 0x00000500u, 0x0000009au, 0x000300f7u,
    0x00000504u, 0x00000000u, 0x000400fau, 0x00000501u, 0x00000503u, 0x00000505u, 0x000200f8u, 0x00000503u,
    0x0003003eu, 0x00000502u, 0x00000073u, 0x000200f9u, 0x00000504u, 0x000200f8u, 0x00000505u, 0x0004003du,
    0x00000006u, 0x00000506u, 0x000004f4u, 0x00050083u, 0x00000006u, 0x00000508u, 0x00000506u, 0x00000507u,
    0x00050085u, 0x00000006u, 0x0000050au, 0x00000508u, 0x00000509u, 0x0008000cu, 0x00000006u, 0x0000050cu,
    0x00000001u, 0x0000002bu, 0x0000050au, 0x00000073u, 0x0000050bu, 0x0003003eu, 0x00000502u, 0x0000050cu,
    0x000200f9u, 0x00000504u, 0x000200f8u, 0x00000504u, 0x0004003du, 0x00000006u, 0x0000050du, 0x00000502u,
    0x0003003eu, 0x000004feu, 0x0000050du, 0x0004003du, 0x00000017u, 0x0000050eu, 0x000004deu, 0x00050041u,
    0x000000afu, 0x0000050fu, 0x00000094u, 0x00000153u, 0x0004003du, 0x00000089u, 0x00000510u, 0x0000050fu,
    0x0008004fu, 0x00000017u, 0x00000511u, 0x00000510u, 0x00000510u, 0x00000000u, 0x00000001u, 0x00000002u,
    0x0004003du, 0x00000006u, 0x00000512u, 0x000004feu, 0x00060050u, 0x00000017u, 0x00000513u, 0x00000512u,
    0x00000512u, 0x00000512u, 0x0008000cu, 0x00000017u, 0x00000514u, 0x00000001u, 0x0000002eu, 0x0000050eu,
    0x00000511u, 0x00000513u, 0x0003003eu, 0x000004deu, 0x00000514u, 0x000200f9u, 0x000004f3u, 0x000200f8u,
    0x000004f3u, 0x0004003du, 0x00000086u, 0x00000515u, 0x000002cau, 0x000500aau, 0x0000009fu, 0x00000516u,
    0x00000515u, 0x000000b4u, 0x000300f7u, 0x00000518u, 0x00000000u, 0x000400fau, 0x00000516u, 0x00000517u,
    0x00000518u, 0x000200f8u, 0x00000517u, 0x0004003du, 0x00000017u, 0x00000519u, 0x000004deu, 0x0004003du,
    0x00000006u, 0x0000051au, 0x000002d0u, 0x0005008eu, 0x00000017u, 0x0000051bu, 0x00000519u, 0x0000051au,
    0x0003003eu, 0x0000051cu, 0x0000051bu, 0x00050039u, 0x00000017u, 0x0000051du, 0x0000002eu, 0x0000051cu,
    0x00050051u, 0x00000006u, 0x0000051eu, 0x0000051du, 0x00000000u, 0x00050051u, 0x00000006u, 0x0000051fu,
    0x0000051du, 0x00000001u, 0x00050051u, 0x00000006u, 0x00000520u, 0x0000051du, 0x00000002u, 0x00070050u,
    0x00000089u, 0x00000521u, 0x0000051eu, 0x0000051fu, 0x00000520u, 0x00000038u, 0x0003003eu, 0x000002d8u,
    0x00000521u, 0x000100fdu, 0x000200f8u, 0x00000518u, 0x0004003du, 0x00000017u, 0x00000523u, 0x000004deu,
    0x0004003du, 0x00000006u, 0x00000524u, 0x000002d0u, 0x0005008eu, 0x00000017u, 0x00000525u, 0x00000523u,
    0x00000524u, 0x0003003eu, 0x00000526u, 0x00000525u, 0x00050039u, 0x00000017u, 0x00000527u, 0x00000031u,
    0x00000526u, 0x0003003eu, 0x00000528u, 0x00000527u, 0x00050039u, 0x00000017u, 0x00000529u, 0x0000002eu,
    0x00000528u, 0x00050051u, 0x00000006u, 0x0000052au, 0x00000529u, 0x00000000u, 0x00050051u, 0x00000006u,
    0x0000052bu, 0x00000529u, 0x00000001u, 0x00050051u, 0x00000006u, 0x0000052cu, 0x00000529u, 0x00000002u,
    0x00070050u, 0x00000089u, 0x0000052du, 0x0000052au, 0x0000052bu, 0x0000052cu, 0x00000038u, 0x0003003eu,
    0x000002d8u, 0x0000052du, 0x000100fdu, 0x00010038u, 0x00050036u, 0x00000006u, 0x0000000bu, 0x00000000u,
    0x00000008u, 0x00030037u, 0x00000007u, 0x00000009u, 0x00030037u, 0x00000007u, 0x0000000au, 0x000200f8u,
    0x0000000cu, 0x0004003bu, 0x00000007u, 0x00000033u, 0x00000007u, 0x0004003du, 0x00000006u, 0x00000034u,
    0x00000009u, 0x0004003du, 0x00000006u, 0x00000035u, 0x00000009u, 0x00050085u, 0x00000006u, 0x00000036u,
    0x00000034u, 0x00000035u, 0x0004003du, 0x00000006u, 0x00000037u, 0x0000000au, 0x00050083u, 0x00000006u,
    0x00000039u, 0x00000037u, 0x00000038u, 0x00050085u, 0x00000006u, 0x0000003au, 0x00000036u, 0x00000039u,
    0x00050081u, 0x00000006u, 0x0000003bu, 0x0000003au, 0x00000038u, 0x0003003eu, 0x00000033u, 0x0000003bu,
    0x0004003du, 0x00000006u, 0x0000003cu, 0x0000000au, 0x0004003du, 0x00000006u, 0x0000003eu, 0x00000033u,
    0x00050085u, 0x00000006u, 0x0000003fu, 0x0000003du, 0x0000003eu, 0x0004003du, 0x00000006u, 0x00000040u,
    0x00000033u, 0x00050085u, 0x00000006u, 0x00000041u, 0x0000003fu, 0x00000040u, 0x00050081u, 0x00000006u,
    0x00000043u, 0x00000041u, 0x00000042u, 0x00050088u, 0x00000006u, 0x00000044u, 0x0000003cu, 0x00000043u,
    0x000200feu, 0x00000044u, 0x00010038u, 0x00050036u, 0x00000006u, 0x00000011u, 0x00000000u, 0x0000000du,
    0x00030037u, 0x00000007u, 0x0000000eu, 0x00030037u, 0x00000007u, 0x0000000fu, 0x00030037u, 0x00000007u,
    0x00000010u, 0x000200f8u, 0x00000012u, 0x0004003bu, 0x00000007u, 0x00000047u, 0x00000007u, 0x0004003bu,
    0x00000007u, 0x0000004bu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x0000005cu, 0x00000007u, 0x0004003du,
    0x00000006u, 0x00000048u, 0x00000010u, 0x0004003du, 0x00000006u, 0x00000049u, 0x00000010u, 0x00050085u,
    0x00000006u, 0x0000004au, 0x00000048u, 0x00000049u, 0x0003003eu, 0x00000047u, 0x0000004au, 0x0004003du,
    0x00000006u, 0x0000004du, 0x0000000eu, 0x00050085u, 0x00000006u, 0x0000004eu, 0x0000004cu, 0x0000004du,
    0x0004003du, 0x00000006u, 0x0000004fu, 0x0000000eu, 0x0004003du, 0x00000006u, 0x00000050u, 0x00000047u,
    0x0004003du, 0x00000006u, 0x00000051u, 0x00000047u, 0x00050083u, 0x00000006u, 0x00000052u, 0x00000038u,
    0x00000051u, 0x0004003du, 0x00000006u, 0x00000053u, 0x0000000eu, 0x00050085u, 0x00000006u, 0x00000054u,
    0x00000052u, 0x00000053u, 0x0004003du, 0x00000006u, 0x00000055u, 0x0000000eu, 0x00050085u, 0x00000006u,
    0x00000056u, 0x00000054u, 0x00000055u, 0x00050081u, 0x00000006u, 0x00000057u, 0x00000050u, 0x00000056u,
    0x0006000cu, 0x00000006u, 0x00000058u, 0x00000001u, 0x0000001fu, 0x00000057u, 0x00050081u, 0x00000006u,
    0x00000059u, 0x0000004fu, 0x00000058u, 0x00050081u, 0x00000006u, 0x0000005au, 0x00000059u, 0x00000042u,
    0x00050088u, 0x00000006u, 0x0000005bu, 0x0000004eu, 0x0000005au, 0x0003003eu, 0x0000004bu, 0x0000005bu,
    0x0004003du, 0x00000006u, 0x0000005du, 0x0000000fu, 0x00050085u, 0x00000006u, 0x0000005eu, 0x0000004cu,
    0x0000005du, 0x0004003du, 0x00000006u, 0x0000005fu, 0x0000000fu, 0x0004003du, 0x00000006u, 0x00000060u,
    0x00000047u, 0x0004003du, 0x00000006u, 0x00000061u, 0x00000047u, 0x00050083u, 0x00000006u, 0x00000062u,
    0x00000038u, 0x00000061u, 0x0004003du, 0x00000006u, 0x00000063u, 0x0000000fu, 0x00050085u, 0x00000006u,
    0x00000064u, 0x00000062u, 0x00000063u, 0x0004003du, 0x00000006u, 0x00000065u, 0x0000000fu, 0x00050085u,
    0x00000006u, 0x00000066u, 0x00000064u, 0x00000065u, 0x00050081u, 0x00000006u, 0x00000067u, 0x00000060u,
    0x00000066u, 0x0006000cu, 0x00000006u, 0x00000068u, 0x00000001u, 0x0000001fu, 0x00000067u, 0x00050081u,
    0x00000006u, 0x00000069u, 0x0000005fu, 0x00000068u, 0x00050081u, 0x00000006u, 0x0000006au, 0x00000069u,
    0x00000042u, 0x00050088u, 0x00000006u, 0x0000006bu, 0x0000005eu, 0x0000006au, 0x0003003eu, 0x0000005cu,
    0x0000006bu, 0x0004003du, 0x00000006u, 0x0000006cu, 0x0000004bu, 0x0004003du, 0x00000006u, 0x0000006du,
    0x0000005cu, 0x00050085u, 0x00000006u, 0x0000006eu, 0x0000006cu, 0x0000006du, 0x000200feu, 0x0000006eu,
    0x00010038u, 0x00050036u, 0x00000006u, 0x00000015u, 0x00000000u, 0x00000008u, 0x00030037u, 0x00000007u,
    0x00000013u, 0x00030037u, 0x00000007u, 0x00000014u, 0x000200f8u, 0x00000016u, 0x0004003bu, 0x00000007u,
    0x00000071u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x00000076u, 0x00000007u, 0x0004003du, 0x00000006u,
    0x00000072u, 0x00000013u, 0x0008000cu, 0x00000006u, 0x00000074u, 0x00000001u, 0x0000002bu, 0x00000072u,
    0x00000073u, 0x00000038u, 0x00050083u, 0x00000006u, 0x00000075u, 0x00000038u, 0x00000074u, 0x0003003eu,
    0x00000071u, 0x00000075u, 0x0004003du, 0x00000006u, 0x00000077u, 0x00000071u, 0x0004003du, 0x00000006u,
    0x00000078u, 0x00000071u, 0x00050085u, 0x00000006u, 0x00000079u, 0x00000077u, 0x00000078u, 0x0003003eu,
    0x00000076u, 0x00000079u, 0x0004003du, 0x00000006u, 0x0000007au, 0x00000014u, 0x0004003du, 0x00000006u,
    0x0000007bu, 0x00000014u, 0x00050083u, 0x00000006u, 0x0000007cu, 0x00000038u, 0x0000007bu, 0x0004003du,
    0x00000006u, 0x0000007du, 0x00000076u, 0x00050085u, 0x00000006u, 0x0000007eu, 0x0000007cu, 0x0000007du,
    0x0004003du, 0x00000006u, 0x0000007fu, 0x00000076u, 0x00050085u, 0x00000006u, 0x00000080u, 0x0000007eu,
    0x0000007fu, 0x0004003du, 0x00000006u, 0x00000081u, 0x00000071u, 0x00050085u, 0x00000006u, 0x00000082u,
    0x00000080u, 0x00000081u, 0x00050081u, 0x00000006u, 0x00000083u, 0x0000007au, 0x00000082u, 0x000200feu,
    0x00000083u, 0x00010038u, 0x00050036u, 0x00000006u, 0x0000001du, 0x00000000u, 0x00000019u, 0x00030037u,
    0x00000018u, 0x0000001au, 0x00030037u, 0x00000018u, 0x0000001bu, 0x00030037u, 0x00000018u, 0x0000001cu,
    0x000200f8u, 0x0000001eu, 0x0004003bu, 0x00000087u, 0x00000088u, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000000a4u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000000adu, 0x00000007u, 0x0004003bu, 0x00000087u,
    0x000000beu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000000dcu, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000000e0u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000000e7u, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000000ebu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000000f0u, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000000f5u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000000fcu, 0x00000007u, 0x0004003bu, 0x00000106u,
    0x00000107u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x00000117u, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x0000011cu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x0000012fu, 0x00000007u, 0x0004003bu, 0x00000087u,
    0x0000013du, 0x00000007u, 0x0004003bu, 0x00000087u, 0x00000142u, 0x00000007u, 0x0004003bu, 0x00000087u,
    0x00000148u, 0x00000007u, 0x0004003bu, 0x00000087u, 0x0000014eu, 0x00000007u, 0x0004003bu, 0x00000087u,
    0x00000155u, 0x00000007u, 0x0004003bu, 0x00000087u, 0x0000015au, 0x00000007u, 0x0004003bu, 0x00000087u,
    0x0000015fu, 0x00000007u, 0x0004003bu, 0x00000087u, 0x00000166u, 0x00000007u, 0x0004003bu, 0x00000177u,
    0x00000178u, 0x00000007u, 0x0004003bu, 0x00000177u, 0x00000179u, 0x00000007u, 0x0004003bu, 0x00000087u,
    0x0000017au, 0x00000007u, 0x0004003bu, 0x00000087u, 0x00000184u, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x0000018eu, 0x00000007u, 0x00060041u, 0x00000097u, 0x00000098u, 0x00000094u, 0x00000095u, 0x00000096u,
    0x0004003du, 0x00000006u, 0x00000099u, 0x00000098u, 0x00050081u, 0x00000006u, 0x0000009bu, 0x00000099u,
    0x0000009au, 0x0004006eu, 0x00000086u, 0x0000009cu, 0x0000009bu, 0x0003003eu, 0x00000088u, 0x0000009cu,
    0x0004003du, 0x00000086u, 0x0000009du, 0x00000088u, 0x000500b3u, 0x0000009fu, 0x000000a0u, 0x0000009du,
    0x0000009eu, 0x000300f7u, 0x000000a2u, 0x00000000u, 0x000400fau, 0x000000a0u, 0x000000a1u, 0x000000a2u,
    0x000200f8u, 0x000000a1u, 0x000200feu, 0x00000038u, 0x000200f8u, 0x000000a2u, 0x0004003du, 0x00000017u,
    0x000000a5u, 0x0000001bu, 0x0004003du, 0x00000017u, 0x000000a6u, 0x0000001cu, 0x00050094u, 0x00000006u,
    0x000000a7u, 0x000000a5u, 0x000000a6u, 0x0003003eu, 0x000000a4u, 0x000000a7u, 0x0004003du, 0x00000006u,
    0x000000a8u, 0x000000a4u, 0x000500bcu, 0x0000009fu, 0x000000a9u, 0x000000a8u, 0x00000073u, 0x000300f7u,
    0x000000abu, 0x00000000u, 0x000400fau, 0x000000a9u, 0x000000aau, 0x000000abu, 0x000200f8u, 0x000000aau,
    0x000200feu, 0x00000038u, 0x000200f8u, 0x000000abu, 0x0004003du, 0x00000017u, 0x000000aeu, 0x0000001au,
    0x00050041u, 0x000000afu, 0x000000b0u, 0x00000094u, 0x0000009eu, 0x0004003du, 0x00000089u, 0x000000b1u,
    0x000000b0u, 0x0008004fu, 0x00000017u, 0x000000b2u, 0x000000b1u, 0x000000b1u, 0x00000000u, 0x00000001u,
    0x00000002u, 0x00050083u, 0x00000017u, 0x000000b3u, 0x000000aeu, 0x000000b2u, 0x00050041u, 0x000000afu,
    0x000000b5u, 0x00000094u, 0x000000b4u, 0x0004003du, 0x00000089u, 0x000000b6u, 0x000000b5u, 0x0008004fu,
    0x00000017u, 0x000000b7u, 0x000000b6u, 0x000000b6u, 0x00000000u, 0x00000001u, 0x00000002u, 0x00050094u,
    0x00000006u, 0x000000b8u, 0x000000b3u, 0x000000b7u, 0x0003003eu, 0x000000adu, 0x000000b8u, 0x0004003du,
    0x00000006u, 0x000000b9u, 0x000000adu, 0x000500b8u, 0x0000009fu, 0x000000bau, 0x000000b9u, 0x00000073u,
    0x000300f7u, 0x000000bcu, 0x00000000u, 0x000400fau, 0x000000bau, 0x000000bbu, 0x000000bcu, 0x000200f8u,
    0x000000bbu, 0x000200feu, 0x00000038u, 0x000200f8u, 0x000000bcu, 0x0003003eu, 0x000000beu, 0x0000009eu,
    0x000200f9u, 0x000000bfu, 0x000200f8u, 0x000000bfu, 0x000400f6u, 0x000000c1u, 0x000000c2u, 0x00000000u,
    0x000200f9u, 0x000000c3u, 0x000200f8u, 0x000000c3u, 0x0004003du, 0x00000086u, 0x000000c4u, 0x000000beu,
    0x00050080u, 0x00000086u, 0x000000c5u, 0x000000c4u, 0x000000b4u, 0x0004003du, 0x00000086u, 0x000000c6u,
    0x00000088u, 0x000500b1u, 0x0000009fu, 0x000000c7u, 0x000000c5u, 0x000000c6u, 0x000300f7u, 0x000000c9u,
    0x00000000u, 0x000400fau, 0x000000c7u, 0x000000c8u, 0x000000c9u, 0x000200f8u, 0x000000c8u, 0x0004003du,
    0x00000006u, 0x000000cau, 0x000000adu, 0x0004003du, 0x00000086u, 0x000000ccu, 0x000000beu, 0x00070041u,
    0x00000097u, 0x000000ceu, 0x00000094u, 0x000000cbu, 0x000000ccu, 0x000000cdu, 0x0004003du, 0x00000006u,
    0x000000cfu, 0x000000ceu, 0x000500bau, 0x0000009fu, 0x000000d0u, 0x000000cau, 0x000000cfu, 0x000200f9u,
    0x000000c9u, 0x000200f8u, 0x000000c9u, 0x000700f5u, 0x0000009fu, 0x000000d1u, 0x000000c7u, 0x000000c3u,
    0x000000d0u, 0x000000c8u, 0x000400fau, 0x000000d1u, 0x000000c0u, 0x000000c1u, 0x000200f8u, 0x000000c0u,
    0x0004003du, 0x00000086u, 0x000000d2u, 0x000000beu, 0x00050080u, 0x00000086u, 0x000000d3u, 0x000000d2u,
    0x000000b4u, 0x0003003eu, 0x000000beu, 0x000000d3u, 0x000200f9u, 0x000000c2u, 0x000200f8u, 0x000000c2u,
    0x000200f9u, 0x000000bfu, 0x000200f8u, 0x000000c1u, 0x0004003du, 0x00000006u, 0x000000d4u, 0x000000adu,
    0x0004003du, 0x00000086u, 0x000000d5u, 0x000000beu, 0x00070041u, 0x00000097u, 0x000000d6u, 0x00000094u,
    0x000000cbu, 0x000000d5u, 0x000000cdu, 0x0004003du, 0x00000006u, 0x000000d7u, 0x000000d6u, 0x000500bau,
    0x0000009fu, 0x000000d8u, 0x000000d4u, 0x000000d7u, 0x000300f7u, 0x000000dau, 0x00000000u, 0x000400fau,
    0x000000d8u, 0x000000d9u, 0x000000dau, 0x000200f8u, 0x000000d9u, 0x000200feu, 0x00000038u, 0x000200f8u,
    0x000000dau, 0x0004003du, 0x00000006u, 0x000000ddu, 0x000000a4u, 0x0008000cu, 0x00000006u, 0x000000dfu,
    0x00000001u, 0x0000002bu, 0x000000ddu, 0x000000deu, 0x00000038u, 0x0003003eu, 0x000000dcu, 0x000000dfu,
    0x0004003du, 0x00000006u, 0x000000e1u, 0x000000dcu, 0x0004003du, 0x00000006u, 0x000000e2u, 0x000000dcu,
    0x00050085u, 0x00000006u, 0x000000e3u, 0x000000e1u, 0x000000e2u, 0x00050083u, 0x00000006u, 0x000000e4u,
    0x00000038u, 0x000000e3u, 0x0007000cu, 0x00000006u, 0x000000e5u, 0x00000001u, 0x00000028u, 0x00000073u,
    0x000000e4u, 0x0006000cu, 0x00000006u, 0x000000e6u, 0x00000001u, 0x0000001fu, 0x000000e5u, 0x0003003eu,
    0x000000e0u, 0x000000e6u, 0x0004003du, 0x00000006u, 0x000000e8u, 0x000000e0u, 0x0004003du, 0x00000006u,
    0x000000e9u, 0x000000dcu, 0x00050088u, 0x00000006u, 0x000000eau, 0x000000e8u, 0x000000e9u, 0x0003003eu,
    0x000000e7u, 0x000000eau, 0x0004003du, 0x00000086u, 0x000000ecu, 0x000000beu, 0x00070041u, 0x00000097u,
    0x000000eeu, 0x00000094u, 0x000000cbu, 0x000000ecu, 0x000000edu, 0x0004003du, 0x00000006u, 0x000000efu,
    0x000000eeu, 0x0003003eu, 0x000000ebu, 0x000000efu, 0x0004003du, 0x00000086u, 0x000000f1u, 0x000000beu,
    0x00070041u, 0x00000097u, 0x000000f3u, 0x00000094u, 0x000000cbu, 0x000000f1u, 0x000000f2u, 0x0004003du,
    0x00000006u, 0x000000f4u, 0x000000f3u, 0x0003003eu, 0x000000f0u, 0x000000f4u, 0x0004003du, 0x00000006u,
    0x000000f6u, 0x000000ebu, 0x0004003du, 0x00000006u, 0x000000f7u, 0x000000dcu, 0x00050083u, 0x00000006u,
    0x000000f8u, 0x00000038u, 0x000000f7u, 0x00050085u, 0x00000006u, 0x000000f9u, 0x0000009au, 0x000000f8u,
    0x00050081u, 0x00000006u, 0x000000fau, 0x00000038u, 0x000000f9u, 0x00050085u, 0x00000006u, 0x000000fbu,
    0x000000f6u, 0x000000fau, 0x0003003eu, 0x000000f5u, 0x000000fbu, 0x0004003du, 0x00000006u, 0x000000fdu,
    0x000000ebu, 0x0004003du, 0x00000006u, 0x00000100u, 0x000000e7u, 0x00050085u, 0x00000006u, 0x00000101u,
    0x000000ffu, 0x00000100u, 0x00050081u, 0x00000006u, 0x00000102u, 0x000000feu, 0x00000101u, 0x0008000cu,
    0x00000006u, 0x00000104u, 0x00000001u, 0x0000002bu, 0x00000102u, 0x000000feu, 0x00000103u, 0x00050085u,
    0x00000006u, 0x00000105u, 0x000000fdu, 0x00000104u, 0x0003003eu, 0x000000fcu, 0x00000105u, 0x0004003du,
    0x00000086u, 0x00000109u, 0x000000beu, 0x00060041u, 0x0000010au, 0x0000010bu, 0x00000094u, 0x00000108u,
    0x00000109u, 0x0004003du, 0x0000008au, 0x0000010cu, 0x0000010bu, 0x0004003du, 0x00000017u, 0x0000010du,
    0x0000001au, 0x0004003du, 0x00000017u, 0x0000010eu, 0x0000001bu, 0x0004003du, 0x00000006u, 0x0000010fu,
    0x000000f5u, 0x0005008eu, 0x00000017u, 0x00000110u, 0x0000010eu, 0x0000010fu, 0x00050081u, 0x00000017u,
    0x00000111u, 0x0000010du, 0x00000110u, 0x00050051u, 0x00000006u, 0x00000112u, 0x00000111u, 0x00000000u,
    0x00050051u, 0x00000006u, 0x00000113u, 0x00000111u, 0x00000001u, 0x00050051u, 0x00000006u, 0x00000114u,
    0x00000111u, 0x00000002u, 0x00070050u, 0x00000089u, 0x00000115u, 0x00000112u, 0x00000113u, 0x00000114u,
    0x00000038u, 0x00050091u, 0x00000089u, 0x00000116u, 0x0000010cu, 0x00000115u, 0x0003003eu, 0x00000107u,
    0x00000116u, 0x00050041u, 0x00000007u, 0x00000118u, 0x00000107u, 0x000000edu, 0x0004003du, 0x00000006u,
    0x00000119u, 0x00000118u, 0x00050085u, 0x00000006u, 0x0000011au, 0x00000119u, 0x0000009au, 0x00050081u,
    0x00000006u, 0x0000011bu, 0x0000011au, 0x0000009au, 0x0003003eu, 0x00000117u, 0x0000011bu, 0x00050041u,
    0x00000007u, 0x0000011du, 0x00000107u, 0x000000f2u, 0x0004003du, 0x00000006u, 0x0000011eu, 0x0000011du,
    0x00050085u, 0x00000006u, 0x0000011fu, 0x0000011eu, 0x0000009au, 0x00050083u, 0x00000006u, 0x00000120u,
    0x0000009au, 0x0000011fu, 0x0003003eu, 0x0000011cu, 0x00000120u, 0x0004003du, 0x00000006u, 0x00000121u,
    0x00000117u, 0x000500b8u, 0x0000009fu, 0x00000122u, 0x00000121u, 0x00000073u, 0x0004003du, 0x00000006u,
    0x00000123u, 0x00000117u, 0x000500bau, 0x0000009fu, 0x00000124u, 0x00000123u, 0x00000038u, 0x000500a6u,
    0x0000009fu, 0x00000125u, 0x00000122u, 0x00000124u, 0x0004003du, 0x00000006u, 0x00000126u, 0x0000011cu,
    0x000500b8u, 0x0000009fu, 0x00000127u, 0x00000126u, 0x00000073u, 0x000500a6u, 0x0000009fu, 0x00000128u,
    0x00000125u, 0x00000127u, 0x0004003du, 0x00000006u, 0x00000129u, 0x0000011cu, 0x000500bau, 0x0000009fu,
    0x0000012au, 0x00000129u, 0x00000038u, 0x000500a6u, 0x0000009fu, 0x0000012bu, 0x00000128u, 0x0000012au,
    0x000300f7u, 0x0000012du, 0x00000000u, 0x000400fau, 0x0000012bu, 0x0000012cu, 0x0000012du, 0x000200f8u,
    0x0000012cu, 0x000200feu, 0x00000038u, 0x000200f8u, 0x0000012du, 0x00050041u, 0x00000007u, 0x00000130u,
    0x00000107u, 0x000000cdu, 0x0004003du, 0x00000006u, 0x00000131u, 0x00000130u, 0x00050085u, 0x00000006u,
    0x00000132u, 0x00000131u, 0x0000009au, 0x00050081u, 0x00000006u, 0x00000133u, 0x00000132u, 0x0000009au,
    0x0004003du, 0x00000006u, 0x00000134u, 0x000000fcu, 0x0004003du, 0x00000006u, 0x00000135u, 0x000000f0u,
    0x00050088u, 0x00000006u, 0x00000136u, 0x00000134u, 0x00000135u, 0x00050083u, 0x00000006u, 0x00000137u,
    0x00000133u, 0x00000136u, 0x0003003eu, 0x0000012fu, 0x00000137u, 0x0004003du, 0x00000006u, 0x00000138u,
    0x0000012fu, 0x000500bcu, 0x0000009fu, 0x00000139u, 0x00000138u, 0x00000073u, 0x000300f7u, 0x0000013bu,
    0x00000000u, 0x000400fau, 0x00000139u, 0x0000013au, 0x0000013bu, 0x000200f8u, 0x0000013au, 0x000200feu,
    0x00000038u, 0x000200f8u, 0x0000013bu, 0x00060041u, 0x00000097u, 0x0000013eu, 0x00000094u, 0x00000095u,
    0x000000edu, 0x0004003du, 0x00000006u, 0x0000013fu, 0x0000013eu, 0x00050081u, 0x00000006u, 0x00000140u,
    0x0000013fu, 0x0000009au, 0x0004006eu, 0x00000086u, 0x00000141u, 0x00000140u, 0x0003003eu, 0x0000013du,
    0x00000141u, 0x0004003du, 0x00000006u, 0x00000143u, 0x00000117u, 0x0004003du, 0x00000086u, 0x00000144u,
    0x0000013du, 0x0004006fu, 0x00000006u, 0x00000145u, 0x00000144u, 0x00050085u, 0x00000006u, 0x00000146u,
    0x00000143u, 0x00000145u, 0x0004006eu, 0x00000086u, 0x00000147u, 0x00000146u, 0x0003003eu, 0x00000142u,
    0x00000147u, 0x0004003du, 0x00000006u, 0x00000149u, 0x0000011cu, 0x0004003du, 0x00000086u, 0x0000014au,
    0x0000013du, 0x0004006fu, 0x00000006u, 0x0000014bu, 0x0000014au, 0x00050085u, 0x00000006u, 0x0000014cu,
    0x00000149u, 0x0000014bu, 0x0004006eu, 0x00000086u, 0x0000014du, 0x0000014cu, 0x0003003eu, 0x00000148u,
    0x0000014du, 0x00060041u, 0x00000097u, 0x0000014fu, 0x00000094u, 0x00000095u, 0x000000f2u, 0x0004003du,
    0x00000006u, 0x00000150u, 0x0000014fu, 0x000500beu, 0x0000009fu, 0x00000152u, 0x00000150u, 0x00000151u,
    0x000600a9u, 0x00000086u, 0x00000154u, 0x00000152u, 0x00000153u, 0x000000b4u, 0x0003003eu, 0x0000014eu,
    0x00000154u, 0x0004003du, 0x00000086u, 0x00000156u, 0x00000142u, 0x0004003du, 0x00000086u, 0x00000157u,
    0x0000014eu, 0x00050082u, 0x00000086u, 0x00000158u, 0x00000156u, 0x00000157u, 0x0007000cu, 0x00000086u,
    0x00000159u, 0x00000001u, 0x0000002au, 0x00000158u, 0x0000009eu, 0x0003003eu, 0x00000155u, 0x00000159u,
    0x0004003du, 0x00000086u, 0x0000015bu, 0x00000148u, 0x0004003du, 0x00000086u, 0x0000015cu, 0x0000014eu,
    0x00050082u, 0x00000086u, 0x0000015du, 0x0000015bu, 0x0000015cu, 0x0007000cu, 0x00000086u, 0x0000015eu,
    0x00000001u, 0x0000002au, 0x0000015du, 0x0000009eu, 0x0003003eu, 0x0000015au, 0x0000015eu, 0x0004003du,
    0x00000086u, 0x00000160u, 0x00000142u, 0x0004003du, 0x00000086u, 0x00000161u, 0x0000014eu, 0x00050080u,
    0x00000086u, 0x00000162u, 0x00000160u, 0x00000161u, 0x0004003du, 0x00000086u, 0x00000163u, 0x0000013du,
    0x00050082u, 0x00000086u, 0x00000164u, 0x00000163u, 0x000000b4u, 0x0007000cu, 0x00000086u, 0x00000165u,
    0x00000001u, 0x00000027u, 0x00000162u, 0x00000164u, 0x0003003eu, 0x0000015fu, 0x00000165u, 0x0004003du,
    0x00000086u, 0x00000167u, 0x00000148u, 0x0004003du, 0x00000086u, 0x00000168u, 0x0000014eu, 0x00050080u,
    0x00000086u, 0x00000169u, 0x00000167u, 0x00000168u, 0x0004003du, 0x00000086u, 0x0000016au, 0x0000013du,
    0x00050082u, 0x00000086u, 0x0000016bu, 0x0000016au, 0x000000b4u, 0x0007000cu, 0x00000086u, 0x0000016cu,
    0x00000001u, 0x00000027u, 0x00000169u, 0x0000016bu, 0x0003003eu, 0x00000166u, 0x0000016cu, 0x0004003du,
    0x00000086u, 0x0000016du, 0x00000155u, 0x0004003du, 0x00000086u, 0x0000016eu, 0x0000015fu, 0x000500adu,
    0x0000009fu, 0x0000016fu, 0x0000016du, 0x0000016eu, 0x0004003du, 0x00000086u, 0x00000170u, 0x0000015au,
    0x0004003du, 0x00000086u, 0x00000171u, 0x00000166u, 0x000500adu, 0x0000009fu, 0x00000172u, 0x00000170u,
    0x00000171u, 0x000500a6u, 0x0000009fu, 0x00000173u, 0x0000016fu, 0x00000172u, 0x000300f7u, 0x00000175u,
    0x00000000u, 0x000400fau, 0x00000173u, 0x00000174u, 0x00000175u, 0x000200f8u, 0x00000174u, 0x000200feu,
    0x00000038u, 0x000200f8u, 0x00000175u, 0x0003003eu, 0x00000178u, 0x000000edu, 0x0003003eu, 0x00000179u,
    0x000000edu, 0x0004003du, 0x00000086u, 0x0000017bu, 0x0000015au, 0x0003003eu, 0x0000017au, 0x0000017bu,
    0x000200f9u, 0x0000017cu, 0x000200f8u, 0x0000017cu, 0x000400f6u, 0x0000017eu, 0x0000017fu, 0x00000000u,
    0x000200f9u, 0x00000180u, 0x000200f8u, 0x00000180u, 0x0004003du, 0x00000086u, 0x00000181u, 0x0000017au,
    0x0004003du, 0x00000086u, 0x00000182u, 0x00000166u, 0x000500b3u, 0x0000009fu, 0x00000183u, 0x00000181u,
    0x00000182u, 0x000400fau, 0x00000183u, 0x0000017du, 0x0000017eu, 0x000200f8u, 0x0000017du, 0x0004003du,
    0x00000086u, 0x00000185u, 0x00000155u, 0x0003003eu, 0x00000184u, 0x00000185u, 0x000200f9u, 0x00000186u,
    0x000200f8u, 0x00000186u, 0x000400f6u, 0x00000188u, 0x00000189u, 0x00000000u, 0x000200f9u, 0x0000018au,
    0x000200f8u, 0x0000018au, 0x0004003du, 0x00000086u, 0x0000018bu, 0x00000184u, 0x0004003du, 0x00000086u,
    0x0000018cu, 0x0000015fu, 0x000500b3u, 0x0000009fu, 0x0000018du, 0x0000018bu, 0x0000018cu, 0x000400fau,
    0x0000018du, 0x00000187u, 0x00000188u, 0x000200f8u, 0x00000187u, 0x0004003du, 0x00000190u, 0x00000193u,
    0x00000192u, 0x0004003du, 0x00000086u, 0x00000194u, 0x00000184u, 0x0004003du, 0x00000086u, 0x00000195u,
    0x0000017au, 0x0004003du, 0x00000086u, 0x00000196u, 0x000000beu, 0x00060050u, 0x00000197u, 0x00000198u,
    0x00000194u, 0x00000195u, 0x00000196u, 0x00040064u, 0x0000018fu, 0x00000199u, 0x00000193u, 0x0007005fu,
    0x00000089u, 0x0000019au, 0x00000199u, 0x00000198u, 0x00000002u, 0x0000009eu, 0x00050051u, 0x00000006u,
    0x0000019bu, 0x0000019au, 0x00000000u, 0x0003003eu, 0x0000018eu, 0x0000019bu, 0x0004003du, 0x00000006u,
    0x0000019cu, 0x0000012fu, 0x0004003du, 0x00000006u, 0x0000019du, 0x0000018eu, 0x000500bcu, 0x0000009fu,
    0x0000019eu, 0x0000019cu, 0x0000019du, 0x000600a9u, 0x0000008bu, 0x0000019fu, 0x0000019eu, 0x000000f2u,
    0x000000edu, 0x0004003du, 0x0000008bu, 0x000001a0u, 0x00000178u, 0x00050080u, 0x0000008bu, 0x000001a1u,
    0x000001a0u, 0x0000019fu, 0x0003003eu, 0x00000178u, 0x000001a1u, 0x0004003du, 0x0000008bu, 0x000001a2u,
    0x00000179u, 0x00050080u, 0x0000008bu, 0x000001a3u, 0x000001a2u, 0x000000b4u, 0x0003003eu, 0x00000179u,
    0x000001a3u, 0x000200f9u, 0x00000189u, 0x000200f8u, 0x00000189u, 0x0004003du, 0x00000086u, 0x000001a4u,
    0x00000184u, 0x00050080u, 0x00000086u, 0x000001a5u, 0x000001a4u, 0x000000b4u, 0x0003003eu, 0x00000184u,
    0x000001a5u, 0x000200f9u, 0x00000186u, 0x000200f8u, 0x00000188u, 0x000200f9u, 0x0000017fu, 0x000200f8u,
    0x0000017fu, 0x0004003du, 0x00000086u, 0x000001a6u, 0x0000017au, 0x00050080u, 0x00000086u, 0x000001a7u,
    0x000001a6u, 0x000000b4u, 0x0003003eu, 0x0000017au, 0x000001a7u, 0x000200f9u, 0x0000017cu, 0x000200f8u,
    0x0000017eu, 0x0004003du, 0x0000008bu, 0x000001a8u, 0x00000178u, 0x00040070u, 0x00000006u, 0x000001a9u,
    0x000001a8u, 0x0004003du, 0x0000008bu, 0x000001aau, 0x00000179u, 0x00040070u, 0x00000006u, 0x000001abu,
    0x000001aau, 0x00050088u, 0x00000006u, 0x000001acu, 0x000001a9u, 0x000001abu, 0x000200feu, 0x000001acu,
    0x00010038u, 0x00050036u, 0x00000002u, 0x0000002au, 0x00000000u, 0x0000001fu, 0x00030037u, 0x00000018u,
    0x00000020u, 0x00030037u, 0x00000018u, 0x00000021u, 0x00030037u, 0x00000018u, 0x00000022u, 0x00030037u,
    0x00000007u, 0x00000023u, 0x00030037u, 0x00000007u, 0x00000024u, 0x00030037u, 0x00000007u, 0x00000025u,
    0x00030037u, 0x00000018u, 0x00000026u, 0x00030037u, 0x00000018u, 0x00000027u, 0x00030037u, 0x00000018u,
    0x00000028u, 0x00030037u, 0x00000018u, 0x00000029u, 0x000200f8u, 0x0000002bu, 0x0004003bu, 0x00000007u,
    0x000001afu, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000001b8u, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000001bcu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000001cau, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000001cfu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000001d4u, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000001d5u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000001d7u, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000001dau, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000001dbu, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000001ddu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000001dfu, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000001e2u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x000001eeu, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000001efu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000001f1u, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000001f5u, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000001f7u, 0x00000007u, 0x0004003bu, 0x00000007u,
    0x000001fbu, 0x00000007u, 0x0004003bu, 0x00000007u, 0x000001fdu, 0x00000007u, 0x0004003du, 0x00000017u,
    0x000001b0u, 0x00000021u, 0x0004003du, 0x00000017u, 0x000001b1u, 0x00000028u, 0x00050094u, 0x00000006u,
    0x000001b2u, 0x000001b0u, 0x000001b1u, 0x0003003eu, 0x000001afu, 0x000001b2u, 0x0004003du, 0x00000006u,
    0x000001b3u, 0x000001afu, 0x000500bcu, 0x0000009fu, 0x000001b4u, 0x000001b3u, 0x00000073u, 0x000300f7u,
    0x000001b6u, 0x00000000u, 0x000400fau, 0x000001b4u, 0x000001b5u, 0x000001b6u, 0x000200f8u, 0x000001b5u,
    0x000100fdu, 0x000200f8u, 0x000001b6u, 0x0004003du, 0x00000017u, 0x000001b9u, 0x00000028u, 0x0004003du,
    0x00000017u, 0x000001bau, 0x00000022u, 0x00050081u, 0x00000017u, 0x000001bbu, 0x000001b9u, 0x000001bau,
    0x0003003eu, 0x000001b8u, 0x000001bbu, 0x0004003du, 0x00000017u, 0x000001bdu, 0x000001b8u, 0x0004003du,
    0x00000017u, 0x000001beu, 0x000001b8u, 0x00050094u, 0x00000006u, 0x000001bfu, 0x000001bdu, 0x000001beu,
    0x0003003eu, 0x000001bcu, 0x000001bfu, 0x0004003du, 0x00000006u, 0x000001c0u, 0x000001bcu, 0x000500b8u,
    0x0000009fu, 0x000001c2u, 0x000001c0u, 0x000001c1u, 0x000300f7u, 0x000001c4u, 0x00000000u, 0x000400fau,
    0x000001c2u, 0x000001c3u, 0x000001c4u, 0x000200f8u, 0x000001c3u, 0x000100fdu, 0x000200f8u, 0x000001c4u,
    0x0004003du, 0x00000006u, 0x000001c6u, 0x000001bcu, 0x0006000cu, 0x00000006u, 0x000001c7u, 0x00000001u,
    0x00000020u, 0x000001c6u, 0x0004003du, 0x00000017u, 0x000001c8u, 0x000001b8u, 0x0005008eu, 0x00000017u,
    0x000001c9u, 0x000001c8u, 0x000001c7u, 0x0003003eu, 0x000001b8u, 0x000001c9u, 0x0004003du, 0x00000017u,
    0x000001cbu, 0x00000021u, 0x0004003du, 0x00000017u, 0x000001ccu, 0x000001b8u, 0x00050094u, 0x00000006u,
    0x000001cdu, 0x000001cbu, 0x000001ccu, 0x0008000cu, 0x00000006u, 0x000001ceu, 0x00000001u, 0x0000002bu,
    0x000001cdu, 0x00000073u, 0x00000038u, 0x0003003eu, 0x000001cau, 0x000001ceu, 0x0004003du, 0x00000017u,
    0x000001d0u, 0x00000022u, 0x0004003du, 0x00000017u, 0x000001d1u, 0x000001b8u, 0x00050094u, 0x00000006u,
    0x000001d2u, 0x000001d0u, 0x000001d1u, 0x0008000cu, 0x00000006u, 0x000001d3u, 0x00000001u, 0x0000002bu,
    0x000001d2u, 0x00000073u, 0x00000038u, 0x0003003eu, 0x000001cfu, 0x000001d3u, 0x0004003du, 0x00000006u,
    0x000001d6u, 0x000001cau, 0x0003003eu, 0x000001d5u, 0x000001d6u, 0x0004003du, 0x00000006u, 0x000001d8u,
    0x00000025u, 0x0003003eu, 0x000001d7u, 0x000001d8u, 0x00060039u, 0x00000006u, 0x000001d9u, 0x0000000bu,
    0x000001d5u, 0x000001d7u, 0x0003003eu, 0x000001d4u, 0x000001d9u, 0x0004003du, 0x00000006u, 0x000001dcu,
    0x00000023u, 0x0003003eu, 0x000001dbu, 0x000001dcu, 0x0004003du, 0x00000006u, 0x000001deu, 0x000001afu,
    0x0003003eu, 0x000001ddu, 0x000001deu, 0x0004003du, 0x00000006u, 0x000001e0u, 0x00000024u, 0x0003003eu,
    0x000001dfu, 0x000001e0u, 0x00070039u, 0x00000006u, 0x000001e1u, 0x00000011u, 0x000001dbu, 0x000001ddu,
    0x000001dfu, 0x0003003eu, 0x000001dau, 0x000001e1u, 0x0004003du, 0x00000006u, 0x000001e3u, 0x000001d4u,
    0x0004003du, 0x00000006u, 0x000001e4u, 0x000001dau, 0x00050085u, 0x00000006u, 0x000001e5u, 0x000001e3u,
    0x000001e4u, 0x0004003du, 0x00000006u, 0x000001e7u, 0x00000023u, 0x00050085u, 0x00000006u, 0x000001e8u,
    0x000001e6u, 0x000001e7u, 0x0004003du, 0x00000006u, 0x000001e9u, 0x000001afu, 0x00050085u, 0x00000006u,
    0x000001eau, 0x000001e8u, 0x000001e9u, 0x00050081u, 0x00000006u, 0x000001ecu, 0x000001eau, 0x000001ebu,
    0x00050088u, 0x00000006u, 0x000001edu, 0x000001e5u, 0x000001ecu, 0x0003003eu, 0x000001e2u, 0x000001edu,
    0x0004003du, 0x00000006u, 0x000001f0u, 0x000001cfu, 0x0003003eu, 0x000001efu, 0x000001f0u, 0x00050041u,
    0x00000007u, 0x000001f2u, 0x00000026u, 0x000000edu, 0x0004003du, 0x00000006u, 0x000001f3u, 0x000001f2u,
    0x0003003eu, 0x000001f1u, 0x000001f3u, 0x00060039u, 0x00000006u, 0x000001f4u, 0x00000015u, 0x000001efu,
    0x000001f1u, 0x0004003du, 0x00000006u, 0x000001f6u, 0x000001cfu, 0x0003003eu, 0x000001f5u, 0x000001f6u,
    0x00050041u, 0x00000007u, 0x000001f8u, 0x00000026u, 0x000000f2u, 0x0004003du, 0x00000006u, 0x000001f9u,
    0x000001f8u, 0x0003003eu, 0x000001f7u, 0x000001f9u, 0x00060039u, 0x00000006u, 0x000001fau, 0x00000015u,
    0x000001f5u, 0x000001f7u, 0x0004003du, 0x00000006u, 0x000001fcu, 0x000001cfu, 0x0003003eu, 0x000001fbu,
    0x000001fcu, 0x00050041u, 0x00000007u, 0x000001feu, 0x00000026u, 0x000000cdu, 0x0004003du, 0x00000006u,
    0x000001ffu, 0x000001feu, 0x0003003eu, 0x000001fdu, 0x000001ffu, 0x00060039u, 0x00000006u, 0x00000200u,
    0x00000015u, 0x000001fbu, 0x000001fdu, 0x00060050u, 0x00000017u, 0x00000201u, 0x000001f4u, 0x000001fau,
    0x00000200u, 0x0003003eu, 0x000001eeu, 0x00000201u, 0x0004003du, 0x00000017u, 0x00000202u, 0x00000027u,
    0x0005008eu, 0x00000017u, 0x00000204u, 0x00000202u, 0x00000203u, 0x0004003du, 0x00000017u, 0x00000205u,
    0x000001eeu, 0x0004003du, 0x00000006u, 0x00000206u, 0x000001e2u, 0x0005008eu, 0x00000017u, 0x00000207u,
    0x00000205u, 0x00000206u, 0x00050081u, 0x00000017u, 0x00000208u, 0x00000204u, 0x00000207u, 0x0004003du,
    0x00000017u, 0x00000209u, 0x00000029u, 0x00050085u, 0x00000017u, 0x0000020au, 0x00000208u, 0x00000209u,
    0x0004003du, 0x00000006u, 0x0000020bu, 0x000001afu, 0x0005008eu, 0x00000017u, 0x0000020cu, 0x0000020au,
    0x0000020bu, 0x0004003du, 0x00000017u, 0x0000020du, 0x00000020u, 0x00050081u, 0x00000017u, 0x0000020eu,
    0x0000020du, 0x0000020cu, 0x0003003eu, 0x00000020u, 0x0000020eu, 0x000100fdu, 0x00010038u, 0x00050036u,
    0x00000017u, 0x0000002eu, 0x00000000u, 0x0000002cu, 0x00030037u, 0x00000018u, 0x0000002du, 0x000200f8u,
    0x0000002fu, 0x0004003bu, 0x00000018u, 0x00000213u, 0x00000007u, 0x0004003bu, 0x00000018u, 0x00000217u,
    0x00000007u, 0x0004003du, 0x00000017u, 0x0000020fu, 0x0000002du, 0x00060050u, 0x00000017u, 0x00000210u,
    0x00000073u, 0x00000073u, 0x00000073u, 0x00060050u, 0x00000017u, 0x00000211u, 0x00000038u, 0x00000038u,
    0x00000038u, 0x0008000cu, 0x00000017u, 0x00000212u, 0x00000001u, 0x0000002bu, 0x0000020fu, 0x00000210u,
    0x00000211u, 0x0003003eu, 0x0000002du, 0x00000212u, 0x0004003du, 0x00000017u, 0x00000214u, 0x0000002du,
    0x0005008eu, 0x00000017u, 0x00000216u, 0x00000214u, 0x00000215u, 0x0003003eu, 0x00000213u, 0x00000216u,
    0x0004003du, 0x00000017u, 0x00000219u, 0x0000002du, 0x0007000cu, 0x00000017u, 0x0000021cu, 0x00000001u,
    0x0000001au, 0x00000219u, 0x0000021bu, 0x0005008eu, 0x00000017u, 0x0000021du, 0x0000021cu, 0x00000218u,
    0x00060050u, 0x00000017u, 0x0000021fu, 0x0000021eu, 0x0000021eu, 0x0000021eu, 0x00050083u, 0x00000017u,
    0x00000220u, 0x0000021du, 0x0000021fu, 0x0003003eu, 0x00000217u, 0x00000220u, 0x0004003du, 0x00000017u,
    0x00000221u, 0x00000213u, 0x0004003du, 0x00000017u, 0x00000222u, 0x00000217u, 0x0004003du, 0x00000017u,
    0x00000225u, 0x0000002du, 0x0007000cu, 0x00000017u, 0x00000226u, 0x00000001u, 0x00000030u, 0x00000224u,
    0x00000225u, 0x0008000cu, 0x00000017u, 0x00000227u, 0x00000001u, 0x0000002eu, 0x00000221u, 0x00000222u,
    0x00000226u, 0x000200feu, 0x00000227u, 0x00010038u, 0x00050036u, 0x00000017u, 0x00000031u, 0x00000000u,
    0x0000002cu, 0x00030037u, 0x00000018u, 0x00000030u, 0x000200f8u, 0x00000032u, 0x0004003du, 0x00000017u,
    0x0000022au, 0x00000030u, 0x00060050u, 0x00000017u, 0x0000022bu, 0x00000073u, 0x00000073u, 0x00000073u,
    0x0007000cu, 0x00000017u, 0x0000022cu, 0x00000001u, 0x00000028u, 0x0000022au, 0x0000022bu, 0x0003003eu,
    0x00000030u, 0x0000022cu, 0x0004003du, 0x00000017u, 0x0000022du, 0x00000030u, 0x0004003du, 0x00000017u,
    0x0000022fu, 0x00000030u, 0x0005008eu, 0x00000017u, 0x00000230u, 0x0000022fu, 0x0000022eu, 0x00060050u,
    0x00000017u, 0x00000232u, 0x00000231u, 0x00000231u, 0x00000231u, 0x00050081u, 0x00000017u, 0x00000233u,
    0x00000230u, 0x00000232u, 0x00050085u, 0x00000017u, 0x00000234u, 0x0000022du, 0x00000233u, 0x0004003du,
    0x00000017u, 0x00000235u, 0x00000030u, 0x0004003du, 0x00000017u, 0x00000237u, 0x00000030u, 0x0005008eu,
    0x00000017u, 0x00000238u, 0x00000237u, 0x00000236u, 0x00060050u, 0x00000017u, 0x0000023au, 0x00000239u,
    0x00000239u, 0x00000239u, 0x00050081u, 0x00000017u, 0x0000023bu, 0x00000238u, 0x0000023au, 0x00050085u,
    0x00000017u, 0x0000023cu, 0x00000235u, 0x0000023bu, 0x00060050u, 0x00000017u, 0x0000023eu, 0x0000023du,
    0x0000023du, 0x0000023du, 0x00050081u, 0x00000017u, 0x0000023fu, 0x0000023cu, 0x0000023eu, 0x00050088u,
    0x00000017u, 0x00000240u, 0x00000234u, 0x0000023fu, 0x00060050u, 0x00000017u, 0x00000241u, 0x00000073u,
    0x00000073u, 0x00000073u, 0x00060050u, 0x00000017u, 0x00000242u, 0x00000038u, 0x00000038u, 0x00000038u,
    0x0008000cu, 0x00000017u, 0x00000243u, 0x00000001u, 0x0000002bu, 0x00000240u, 0x00000241u, 0x00000242u,
    0x000200feu, 0x00000243u, 0x00010038u,
};
const u32 kShadowVertSpv[346] = {
    0x07230203u, 0x00010000u, 0x0008000bu, 0x00000033u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0007000fu, 0x00000000u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000015u, 0x00000022u, 0x00030003u,
    0x00000002u, 0x000001c2u, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00040005u, 0x00000009u,
    0x70696c63u, 0x00000000u, 0x00040005u, 0x0000000bu, 0x68737550u, 0x00004243u, 0x00040006u, 0x0000000bu,
    0x00000000u, 0x0070766du, 0x00030005u, 0x0000000du, 0x00006350u, 0x00040005u, 0x00000015u, 0x6f506e69u,
    0x00000073u, 0x00060005u, 0x00000020u, 0x505f6c67u, 0x65567265u, 0x78657472u, 0x00000000u, 0x00060006u,
    0x00000020u, 0x00000000u, 0x505f6c67u, 0x7469736fu, 0x006e6f69u, 0x00070006u, 0x00000020u, 0x00000001u,
    0x505f6c67u, 0x746e696fu, 0x657a6953u, 0x00000000u, 0x00070006u, 0x00000020u, 0x00000002u, 0x435f6c67u,
    0x4470696cu, 0x61747369u, 0x0065636eu, 0x00070006u, 0x00000020u, 0x00000003u, 0x435f6c67u, 0x446c6c75u,
    0x61747369u, 0x0065636eu, 0x00030005u, 0x00000022u, 0x00000000u, 0x00030047u, 0x0000000bu, 0x00000002u,
    0x00040048u, 0x0000000bu, 0x00000000u, 0x00000005u, 0x00050048u, 0x0000000bu, 0x00000000u, 0x00000007u,
    0x00000010u, 0x00050048u, 0x0000000bu, 0x00000000u, 0x00000023u, 0x00000000u, 0x00040047u, 0x00000015u,
    0x0000001eu, 0x00000000u, 0x00030047u, 0x00000020u, 0x00000002u, 0x00050048u, 0x00000020u, 0x00000000u,
    0x0000000bu, 0x00000000u, 0x00050048u, 0x00000020u, 0x00000001u, 0x0000000bu, 0x00000001u, 0x00050048u,
    0x00000020u, 0x00000002u, 0x0000000bu, 0x00000003u, 0x00050048u, 0x00000020u, 0x00000003u, 0x0000000bu,
    0x00000004u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u,
    0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000007u,
    0x00000007u, 0x00040018u, 0x0000000au, 0x00000007u, 0x00000004u, 0x0003001eu, 0x0000000bu, 0x0000000au,
    0x00040020u, 0x0000000cu, 0x00000009u, 0x0000000bu, 0x0004003bu, 0x0000000cu, 0x0000000du, 0x00000009u,
    0x00040015u, 0x0000000eu, 0x00000020u, 0x00000001u, 0x0004002bu, 0x0000000eu, 0x0000000fu, 0x00000000u,
    0x00040020u, 0x00000010u, 0x00000009u, 0x0000000au, 0x00040017u, 0x00000013u, 0x00000006u, 0x00000003u,
    0x00040020u, 0x00000014u, 0x00000001u, 0x00000013u, 0x0004003bu, 0x00000014u, 0x00000015u, 0x00000001u,
    0x0004002bu, 0x00000006u, 0x00000017u, 0x3f800000u, 0x00040015u, 0x0000001du, 0x00000020u, 0x00000000u,
    0x0004002bu, 0x0000001du, 0x0000001eu, 0x00000001u, 0x0004001cu, 0x0000001fu, 0x00000006u, 0x0000001eu,
    0x0006001eu, 0x00000020u, 0x00000007u, 0x00000006u, 0x0000001fu, 0x0000001fu, 0x00040020u, 0x00000021u,
    0x00000003u, 0x00000020u, 0x0004003bu, 0x00000021u, 0x00000022u, 0x00000003u, 0x0004002bu, 0x0000001du,
    0x00000023u, 0x00000000u, 0x00040020u, 0x00000024u, 0x00000007u, 0x00000006u, 0x0004002bu, 0x0000001du,
    0x0000002au, 0x00000002u, 0x0004002bu, 0x00000006u, 0x0000002du, 0x3f000000u, 0x00040020u, 0x00000031u,
    0x00000003u, 0x00000007u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u,
    0x00000005u, 0x0004003bu, 0x00000008u, 0x00000009u, 0x00000007u, 0x00050041u, 0x00000010u, 0x00000011u,
    0x0000000du, 0x0000000fu, 0x0004003du, 0x0000000au, 0x00000012u, 0x00000011u, 0x0004003du, 0x00000013u,
    0x00000016u, 0x00000015u, 0x00050051u, 0x00000006u, 0x00000018u, 0x00000016u, 0x00000000u, 0x00050051u,
    0x00000006u, 0x00000019u, 0x00000016u, 0x00000001u, 0x00050051u, 0x00000006u, 0x0000001au, 0x00000016u,
    0x00000002u, 0x00070050u, 0x00000007u, 0x0000001bu, 0x00000018u, 0x00000019u, 0x0000001au, 0x00000017u,
    0x00050091u, 0x00000007u, 0x0000001cu, 0x00000012u, 0x0000001bu, 0x0003003eu, 0x00000009u, 0x0000001cu,
    0x00050041u, 0x00000024u, 0x00000025u, 0x00000009u, 0x00000023u, 0x0004003du, 0x00000006u, 0x00000026u,
    0x00000025u, 0x00050041u, 0x00000024u, 0x00000027u, 0x00000009u, 0x0000001eu, 0x0004003du, 0x00000006u,
    0x00000028u, 0x00000027u, 0x0004007fu, 0x00000006u, 0x00000029u, 0x00000028u, 0x00050041u, 0x00000024u,
    0x0000002bu, 0x00000009u, 0x0000002au, 0x0004003du, 0x00000006u, 0x0000002cu, 0x0000002bu, 0x00050085u,
    0x00000006u, 0x0000002eu, 0x0000002cu, 0x0000002du, 0x00050081u, 0x00000006u, 0x0000002fu, 0x0000002eu,
    0x0000002du, 0x00070050u, 0x00000007u, 0x00000030u, 0x00000026u, 0x00000029u, 0x0000002fu, 0x00000017u,
    0x00050041u, 0x00000031u, 0x00000032u, 0x00000022u, 0x0000000fu, 0x0003003eu, 0x00000032u, 0x00000030u,
    0x000100fdu, 0x00010038u,
};
const u32 kShadowFragSpv[45] = {
    0x07230203u, 0x00010000u, 0x0008000bu, 0x00000006u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0005000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00030010u, 0x00000004u, 0x00000007u,
    0x00030003u, 0x00000002u, 0x000001c2u, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00020013u,
    0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
    0x00000003u, 0x000200f8u, 0x00000005u, 0x000100fdu, 0x00010038u,
};

bool VulkanBackend::loadLoader() noexcept
{
    if (loader_ != nullptr) {
        return true;
    }
#if defined(_WIN32)
    HMODULE module = LoadLibraryW(L"vulkan-1.dll");
    if (module == nullptr) {
        return false;
    }
    loader_ = static_cast<void *>(module);
    void *raw = reinterpret_cast<void *>(GetProcAddress(module, "vkGetInstanceProcAddr"));
#else
    void *handle = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        handle = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (handle == nullptr) {
        return false;
    }
    loader_ = handle;
    void *raw = dlsym(handle, "vkGetInstanceProcAddr");
#endif
    if (raw == nullptr) {
        unloadLoader();
        return false;
    }
    api_.GetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(raw);
    api_.CreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
        reinterpret_cast<void *>(api_.GetInstanceProcAddr(nullptr, "vkCreateInstance")));
    api_.EnumerateInstanceExtensionProperties =
        reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
            reinterpret_cast<void *>(api_.GetInstanceProcAddr(
                nullptr, "vkEnumerateInstanceExtensionProperties")));
    api_.EnumerateInstanceLayerProperties =
        reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(
            reinterpret_cast<void *>(api_.GetInstanceProcAddr(
                nullptr, "vkEnumerateInstanceLayerProperties")));
    if (api_.CreateInstance == nullptr || api_.EnumerateInstanceExtensionProperties == nullptr ||
        api_.EnumerateInstanceLayerProperties == nullptr) {
        unloadLoader();
        return false;
    }
    return true;
}

void VulkanBackend::unloadLoader() noexcept
{
    if (loader_ != nullptr) {
#if defined(_WIN32)
        FreeLibrary(static_cast<HMODULE>(loader_));
#else
        dlclose(loader_);
#endif
        loader_ = nullptr;
    }
    api_ = VkApi{};
}

bool VulkanBackend::loadInstanceFunctions() noexcept
{
#define APEX_VK_LOAD_INSTANCE(field)                                                          \
    api_.field = reinterpret_cast<decltype(api_.field)>(                                      \
        reinterpret_cast<void *>(api_.GetInstanceProcAddr(instance_, "vk" #field)))
    APEX_VK_LOAD_INSTANCE(DestroyInstance);
    APEX_VK_LOAD_INSTANCE(EnumeratePhysicalDevices);
    APEX_VK_LOAD_INSTANCE(EnumerateDeviceExtensionProperties);
    APEX_VK_LOAD_INSTANCE(CreateDebugUtilsMessengerEXT);
    APEX_VK_LOAD_INSTANCE(DestroyDebugUtilsMessengerEXT);
    APEX_VK_LOAD_INSTANCE(CreateDevice);
    APEX_VK_LOAD_INSTANCE(GetDeviceProcAddr);
    APEX_VK_LOAD_INSTANCE(GetPhysicalDeviceFeatures);
    APEX_VK_LOAD_INSTANCE(GetPhysicalDeviceProperties);
    APEX_VK_LOAD_INSTANCE(GetPhysicalDeviceQueueFamilyProperties);
    APEX_VK_LOAD_INSTANCE(GetPhysicalDeviceMemoryProperties);
    APEX_VK_LOAD_INSTANCE(GetPhysicalDeviceSurfaceSupportKHR);
    APEX_VK_LOAD_INSTANCE(GetPhysicalDeviceSurfaceCapabilitiesKHR);
    APEX_VK_LOAD_INSTANCE(GetPhysicalDeviceSurfaceFormatsKHR);
    APEX_VK_LOAD_INSTANCE(GetPhysicalDeviceSurfacePresentModesKHR);
    APEX_VK_LOAD_INSTANCE(DestroySurfaceKHR);
#undef APEX_VK_LOAD_INSTANCE
    const bool coreOk = api_.DestroyInstance != nullptr &&
                        api_.EnumeratePhysicalDevices != nullptr &&
                        api_.CreateDevice != nullptr && api_.GetDeviceProcAddr != nullptr &&
                        api_.GetPhysicalDeviceFeatures != nullptr &&
                        api_.GetPhysicalDeviceProperties != nullptr &&
                        api_.GetPhysicalDeviceQueueFamilyProperties != nullptr &&
                        api_.GetPhysicalDeviceMemoryProperties != nullptr;
    if (!coreOk) {
        return false;
    }
    if (offscreen_) {
        return true;
    }
    return api_.GetPhysicalDeviceSurfaceSupportKHR != nullptr &&
           api_.GetPhysicalDeviceSurfaceCapabilitiesKHR != nullptr &&
           api_.GetPhysicalDeviceSurfaceFormatsKHR != nullptr &&
           api_.GetPhysicalDeviceSurfacePresentModesKHR != nullptr &&
           api_.DestroySurfaceKHR != nullptr;
}

bool VulkanBackend::createInstance() noexcept
{
    validation_ = false;
    const char *val = std::getenv("APEX_VK_VALIDATION");
    if (val == nullptr) {
        val = std::getenv("APEX_VK_DEBUG");
    }
    if (val != nullptr && std::atoi(val) != 0) {
        validation_ = true;
    }
    bool haveValidation = false;
    if (validation_) {
        u32 count = 0;
        if (api_.EnumerateInstanceLayerProperties(&count, nullptr) == VK_SUCCESS && count > 0) {
            VkLayerProperties *props =
                static_cast<VkLayerProperties *>(std::malloc(count * sizeof(VkLayerProperties)));
            if (props != nullptr) {
                if (api_.EnumerateInstanceLayerProperties(&count, props) == VK_SUCCESS) {
                    for (u32 i = 0; i < count; ++i) {
                        if (std::strcmp(props[i].layerName, "VK_LAYER_KHRONOS_validation") == 0) {
                            haveValidation = true;
                            break;
                        }
                    }
                }
                std::free(props);
            }
        }
        if (!haveValidation) {
            std::fprintf(stderr,
                         "[Vulkan] validation layer VK_LAYER_KHRONOS_validation not available\n");
            validation_ = false;
        }
    }

    auto hasExtension = [&](const char *name) noexcept {
        u32 count = 0;
        if (api_.EnumerateInstanceExtensionProperties(nullptr, &count, nullptr) != VK_SUCCESS ||
            count == 0) {
            return false;
        }
        VkExtensionProperties *props = static_cast<VkExtensionProperties *>(
            std::malloc(count * sizeof(VkExtensionProperties)));
        if (props == nullptr) {
            return false;
        }
        bool found = false;
        if (api_.EnumerateInstanceExtensionProperties(nullptr, &count, props) == VK_SUCCESS) {
            for (u32 i = 0; i < count; ++i) {
                if (std::strcmp(props[i].extensionName, name) == 0) {
                    found = true;
                    break;
                }
            }
        }
        std::free(props);
        return found;
    };

    const char *extensions[4];
    u32 extensionCount = 0;
    if (!offscreen_) {
#if defined(_WIN32)
        const char *platformExt = VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
#else
        const char *platformExt = "VK_KHR_xlib_surface";
#endif
        if (hasExtension(VK_KHR_SURFACE_EXTENSION_NAME) && hasExtension(platformExt)) {
            extensions[extensionCount++] = VK_KHR_SURFACE_EXTENSION_NAME;
            extensions[extensionCount++] = platformExt;
        } else {
            std::fprintf(stderr, "[Vulkan] surface extensions unavailable, running offscreen\n");
            offscreen_ = true;
        }
    }
    bool haveDebugUtils = false;
    if (validation_ && hasExtension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
        extensions[extensionCount++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        haveDebugUtils = true;
    }
    const char *layers[1] = {"VK_LAYER_KHRONOS_validation"};
    const u32 layerCount = validation_ ? 1u : 0u;

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "Renderbud";
    app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app.pEngineName = "Renderbud";
    app.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledLayerCount = layerCount;
    ici.ppEnabledLayerNames = layerCount > 0 ? layers : nullptr;
    ici.enabledExtensionCount = extensionCount;
    ici.ppEnabledExtensionNames = extensionCount > 0 ? extensions : nullptr;
    const VkResult instanceResult = api_.CreateInstance(&ici, nullptr, &instance_);
    if (instanceResult != VK_SUCCESS) {
        std::fprintf(stderr, "[Vulkan] vkCreateInstance failed: %d\n",
                     static_cast<int>(instanceResult));
        return false;
    }
    if (!loadInstanceFunctions()) {
        return false;
    }
    if (validation_ && haveDebugUtils && api_.CreateDebugUtilsMessengerEXT != nullptr) {
        VkDebugUtilsMessengerCreateInfoEXT dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dci.pfnUserCallback = vkDebugCallback;
        dci.pUserData = &validationErrors_;
        if (api_.CreateDebugUtilsMessengerEXT(instance_, &dci, nullptr, &messenger_) !=
            VK_SUCCESS) {
            messenger_ = VK_NULL_HANDLE;
        }
    }
    return true;
}

bool VulkanBackend::createSurface() noexcept
{
    if (offscreen_) {
        return true;
    }
#if defined(_WIN32)
    api_.CreateSurfaceKHR = reinterpret_cast<ApexPFN_vkCreateSurfaceKHR>(
        reinterpret_cast<void *>(api_.GetInstanceProcAddr(instance_, "vkCreateWin32SurfaceKHR")));
    if (api_.CreateSurfaceKHR == nullptr || hwnd_ == nullptr) {
        return false;
    }
    VkWin32SurfaceCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    sci.hinstance = GetModuleHandleW(nullptr);
    sci.hwnd = static_cast<HWND>(hwnd_);
    return api_.CreateSurfaceKHR(instance_, &sci, nullptr, &surface_) == VK_SUCCESS;
#else
    api_.CreateSurfaceKHR = reinterpret_cast<ApexPFN_vkCreateSurfaceKHR>(
        reinterpret_cast<void *>(api_.GetInstanceProcAddr(instance_, "vkCreateXlibSurfaceKHR")));
    void *display = platform::x11ActiveDisplay();
    void *window = platform::x11ActiveWindowHandle();
    if (api_.CreateSurfaceKHR == nullptr || display == nullptr || window == nullptr) {
        return false;
    }
    struct XlibSurfaceCreateInfo {
        VkStructureType sType;
        const void *pNext;
        VkFlags flags;
        void *dpy;
        unsigned long window;
    };
    XlibSurfaceCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
    sci.dpy = display;
    sci.window = reinterpret_cast<unsigned long>(window);
    return api_.CreateSurfaceKHR(instance_, &sci, nullptr, &surface_) == VK_SUCCESS;
#endif
}

bool VulkanBackend::pickPhysicalDevice() noexcept
{
    u32 count = 0;
    if (api_.EnumeratePhysicalDevices(instance_, &count, nullptr) != VK_SUCCESS || count == 0) {
        return false;
    }
    VkPhysicalDevice *devices = static_cast<VkPhysicalDevice *>(
        std::malloc(count * sizeof(VkPhysicalDevice)));
    if (devices == nullptr) {
        return false;
    }
    if (api_.EnumeratePhysicalDevices(instance_, &count, devices) != VK_SUCCESS) {
        std::free(devices);
        return false;
    }
    auto hasDeviceExtension = [&](VkPhysicalDevice dev, const char *name) noexcept {
        u32 extCount = 0;
        if (api_.EnumerateDeviceExtensionProperties(dev, nullptr, &extCount, nullptr) !=
                VK_SUCCESS ||
            extCount == 0) {
            return false;
        }
        VkExtensionProperties *exts = static_cast<VkExtensionProperties *>(
            std::malloc(extCount * sizeof(VkExtensionProperties)));
        if (exts == nullptr) {
            return false;
        }
        bool found = false;
        if (api_.EnumerateDeviceExtensionProperties(dev, nullptr, &extCount, exts) == VK_SUCCESS) {
            for (u32 i = 0; i < extCount; ++i) {
                if (std::strcmp(exts[i].extensionName, name) == 0) {
                    found = true;
                    break;
                }
            }
        }
        std::free(exts);
        return found;
    };

    VkPhysicalDevice best = VK_NULL_HANDLE;
    u32 bestFamily = 0;
    int bestScore = -1;
    for (u32 d = 0; d < count; ++d) {
        VkPhysicalDevice dev = devices[d];
        u32 qcount = 0;
        api_.GetPhysicalDeviceQueueFamilyProperties(dev, &qcount, nullptr);
        if (qcount == 0) {
            continue;
        }
        VkQueueFamilyProperties *families = static_cast<VkQueueFamilyProperties *>(
            std::malloc(qcount * sizeof(VkQueueFamilyProperties)));
        if (families == nullptr) {
            continue;
        }
        api_.GetPhysicalDeviceQueueFamilyProperties(dev, &qcount, families);
        i32 graphics = -1;
        for (u32 i = 0; i < qcount; ++i) {
            if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) {
                continue;
            }
            if (surface_ != VK_NULL_HANDLE) {
                VkBool32 present = VK_FALSE;
                if (api_.GetPhysicalDeviceSurfaceSupportKHR(dev, i, surface_, &present) !=
                        VK_SUCCESS ||
                    present != VK_TRUE) {
                    continue;
                }
            }
            graphics = static_cast<i32>(i);
            break;
        }
        std::free(families);
        if (graphics < 0) {
            continue;
        }
        if (surface_ != VK_NULL_HANDLE) {
            if (!hasDeviceExtension(dev, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
                continue;
            }
            u32 formatCount = 0;
            u32 presentCount = 0;
            api_.GetPhysicalDeviceSurfaceFormatsKHR(dev, surface_, &formatCount, nullptr);
            api_.GetPhysicalDeviceSurfacePresentModesKHR(dev, surface_, &presentCount, nullptr);
            if (formatCount == 0 || presentCount == 0) {
                continue;
            }
        }
        VkPhysicalDeviceProperties props{};
        api_.GetPhysicalDeviceProperties(dev, &props);
        int score = 1;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            score = 4;
        } else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
            score = 3;
        } else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) {
            score = 2;
        }
        if (score > bestScore) {
            bestScore = score;
            best = dev;
            bestFamily = static_cast<u32>(graphics);
        }
    }
    std::free(devices);
    if (best == VK_NULL_HANDLE) {
        return false;
    }
    physical_ = best;
    queueFamily_ = bestFamily;
    api_.GetPhysicalDeviceProperties(physical_, &props_);
    api_.GetPhysicalDeviceMemoryProperties(physical_, &memProps_);
    return true;
}

bool VulkanBackend::createDevice() noexcept
{
    VkPhysicalDeviceFeatures available{};
    api_.GetPhysicalDeviceFeatures(physical_, &available);
    anisotropy_ = available.samplerAnisotropy == VK_TRUE;
    maxAnisotropy_ = 1.0f;
    if (anisotropy_) {
        maxAnisotropy_ = props_.limits.maxSamplerAnisotropy < 16.0f
                             ? props_.limits.maxSamplerAnisotropy
                             : 16.0f;
        if (maxAnisotropy_ < 1.0f) {
            maxAnisotropy_ = 1.0f;
        }
    }
    VkPhysicalDeviceFeatures enabled{};
    enabled.samplerAnisotropy = anisotropy_ ? VK_TRUE : VK_FALSE;
    const f32 priority = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = queueFamily_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    const char *deviceExtensions[1] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = surface_ != VK_NULL_HANDLE ? 1u : 0u;
    dci.ppEnabledExtensionNames = deviceExtensions;
    dci.pEnabledFeatures = &enabled;
    return api_.CreateDevice(physical_, &dci, nullptr, &device_) == VK_SUCCESS;
}

bool VulkanBackend::loadDeviceFunctions() noexcept
{
#define APEX_VK_LOAD_DEVICE(field)                                                            \
    api_.field = reinterpret_cast<decltype(api_.field)>(                                      \
        reinterpret_cast<void *>(api_.GetDeviceProcAddr(device_, "vk" #field)))
    APEX_VK_LOAD_DEVICE(DestroyDevice);
    APEX_VK_LOAD_DEVICE(GetDeviceQueue);
    APEX_VK_LOAD_DEVICE(CreateSwapchainKHR);
    APEX_VK_LOAD_DEVICE(DestroySwapchainKHR);
    APEX_VK_LOAD_DEVICE(GetSwapchainImagesKHR);
    APEX_VK_LOAD_DEVICE(AcquireNextImageKHR);
    APEX_VK_LOAD_DEVICE(QueuePresentKHR);
    APEX_VK_LOAD_DEVICE(DeviceWaitIdle);
    APEX_VK_LOAD_DEVICE(QueueWaitIdle);
    APEX_VK_LOAD_DEVICE(QueueSubmit);
    APEX_VK_LOAD_DEVICE(CreateCommandPool);
    APEX_VK_LOAD_DEVICE(DestroyCommandPool);
    APEX_VK_LOAD_DEVICE(AllocateCommandBuffers);
    APEX_VK_LOAD_DEVICE(FreeCommandBuffers);
    APEX_VK_LOAD_DEVICE(BeginCommandBuffer);
    APEX_VK_LOAD_DEVICE(EndCommandBuffer);
    APEX_VK_LOAD_DEVICE(ResetCommandPool);
    APEX_VK_LOAD_DEVICE(CreateBuffer);
    APEX_VK_LOAD_DEVICE(DestroyBuffer);
    APEX_VK_LOAD_DEVICE(GetBufferMemoryRequirements);
    APEX_VK_LOAD_DEVICE(BindBufferMemory);
    APEX_VK_LOAD_DEVICE(CreateImage);
    APEX_VK_LOAD_DEVICE(DestroyImage);
    APEX_VK_LOAD_DEVICE(GetImageMemoryRequirements);
    APEX_VK_LOAD_DEVICE(BindImageMemory);
    APEX_VK_LOAD_DEVICE(CreateImageView);
    APEX_VK_LOAD_DEVICE(DestroyImageView);
    APEX_VK_LOAD_DEVICE(AllocateMemory);
    APEX_VK_LOAD_DEVICE(FreeMemory);
    APEX_VK_LOAD_DEVICE(MapMemory);
    APEX_VK_LOAD_DEVICE(UnmapMemory);
    APEX_VK_LOAD_DEVICE(CreateRenderPass);
    APEX_VK_LOAD_DEVICE(DestroyRenderPass);
    APEX_VK_LOAD_DEVICE(CreateFramebuffer);
    APEX_VK_LOAD_DEVICE(DestroyFramebuffer);
    APEX_VK_LOAD_DEVICE(CreateShaderModule);
    APEX_VK_LOAD_DEVICE(DestroyShaderModule);
    APEX_VK_LOAD_DEVICE(CreatePipelineLayout);
    APEX_VK_LOAD_DEVICE(DestroyPipelineLayout);
    APEX_VK_LOAD_DEVICE(CreateGraphicsPipelines);
    APEX_VK_LOAD_DEVICE(DestroyPipeline);
    APEX_VK_LOAD_DEVICE(CreateDescriptorSetLayout);
    APEX_VK_LOAD_DEVICE(DestroyDescriptorSetLayout);
    APEX_VK_LOAD_DEVICE(CreateDescriptorPool);
    APEX_VK_LOAD_DEVICE(DestroyDescriptorPool);
    APEX_VK_LOAD_DEVICE(AllocateDescriptorSets);
    APEX_VK_LOAD_DEVICE(UpdateDescriptorSets);
    APEX_VK_LOAD_DEVICE(CreateSampler);
    APEX_VK_LOAD_DEVICE(DestroySampler);
    APEX_VK_LOAD_DEVICE(CmdBeginRenderPass);
    APEX_VK_LOAD_DEVICE(CmdEndRenderPass);
    APEX_VK_LOAD_DEVICE(CmdBindPipeline);
    APEX_VK_LOAD_DEVICE(CmdBindVertexBuffers);
    APEX_VK_LOAD_DEVICE(CmdBindIndexBuffer);
    APEX_VK_LOAD_DEVICE(CmdBindDescriptorSets);
    APEX_VK_LOAD_DEVICE(CmdDrawIndexed);
    APEX_VK_LOAD_DEVICE(CmdSetViewport);
    APEX_VK_LOAD_DEVICE(CmdSetScissor);
    APEX_VK_LOAD_DEVICE(CmdCopyBufferToImage);
    APEX_VK_LOAD_DEVICE(CmdCopyImageToBuffer);
    APEX_VK_LOAD_DEVICE(CmdBlitImage);
    APEX_VK_LOAD_DEVICE(CmdPipelineBarrier);
    APEX_VK_LOAD_DEVICE(CmdPushConstants);
    APEX_VK_LOAD_DEVICE(CreateFence);
    APEX_VK_LOAD_DEVICE(DestroyFence);
    APEX_VK_LOAD_DEVICE(WaitForFences);
    APEX_VK_LOAD_DEVICE(ResetFences);
    APEX_VK_LOAD_DEVICE(CreateSemaphore);
    APEX_VK_LOAD_DEVICE(DestroySemaphore);
#undef APEX_VK_LOAD_DEVICE
    const bool ok = api_.DestroyDevice != nullptr && api_.GetDeviceQueue != nullptr &&
           api_.QueueSubmit != nullptr && api_.CreateCommandPool != nullptr &&
           api_.AllocateCommandBuffers != nullptr && api_.BeginCommandBuffer != nullptr &&
           api_.EndCommandBuffer != nullptr && api_.CreateBuffer != nullptr &&
           api_.CreateImage != nullptr && api_.CreateImageView != nullptr &&
           api_.AllocateMemory != nullptr && api_.MapMemory != nullptr &&
           api_.CreateRenderPass != nullptr && api_.CreateFramebuffer != nullptr &&
           api_.CreateShaderModule != nullptr && api_.CreateGraphicsPipelines != nullptr &&
           api_.CreateDescriptorSetLayout != nullptr && api_.CreateDescriptorPool != nullptr &&
           api_.AllocateDescriptorSets != nullptr && api_.UpdateDescriptorSets != nullptr &&
           api_.CreateSampler != nullptr && api_.CmdBeginRenderPass != nullptr &&
           api_.CmdEndRenderPass != nullptr && api_.CmdBindPipeline != nullptr &&
           api_.CmdBindVertexBuffers != nullptr && api_.CmdBindIndexBuffer != nullptr &&
           api_.CmdBindDescriptorSets != nullptr && api_.CmdDrawIndexed != nullptr &&
           api_.CmdSetViewport != nullptr && api_.CmdSetScissor != nullptr &&
           api_.CmdCopyBufferToImage != nullptr && api_.CmdCopyImageToBuffer != nullptr &&
           api_.CmdBlitImage != nullptr && api_.CmdPipelineBarrier != nullptr &&
           api_.CmdPushConstants != nullptr && api_.CreateFence != nullptr &&
           api_.WaitForFences != nullptr && api_.ResetFences != nullptr &&
           api_.CreateSemaphore != nullptr && api_.DeviceWaitIdle != nullptr &&
           api_.QueueWaitIdle != nullptr;
    if (!ok) {
        return false;
    }
    if (surface_ != VK_NULL_HANDLE) {
        if (api_.CreateSwapchainKHR == nullptr || api_.DestroySwapchainKHR == nullptr ||
            api_.GetSwapchainImagesKHR == nullptr || api_.AcquireNextImageKHR == nullptr ||
            api_.QueuePresentKHR == nullptr) {
            return false;
        }
    }
    api_.GetDeviceQueue(device_, queueFamily_, 0, &queue_);
    return queue_ != VK_NULL_HANDLE;
}

bool VulkanBackend::createCommandsAndSync() noexcept
{
    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = queueFamily_;
    if (api_.CreateCommandPool(device_, &cpci, nullptr, &cmdPool_) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cmdPool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    if (api_.AllocateCommandBuffers(device_, &cbai, &cmd_) != VK_SUCCESS) {
        return false;
    }
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (api_.CreateFence(device_, &fci, nullptr, &frameFence_) != VK_SUCCESS) {
        return false;
    }
    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (api_.CreateSemaphore(device_, &sci, nullptr, &imageAvailable_) != VK_SUCCESS) {
        return false;
    }
    if (api_.CreateSemaphore(device_, &sci, nullptr, &renderFinished_) != VK_SUCCESS) {
        return false;
    }
    return true;
}

bool VulkanBackend::createSamplers() noexcept
{
    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.minLod = 0.0f;
    sci.maxLod = 6.0f;
    sci.anisotropyEnable = anisotropy_ ? VK_TRUE : VK_FALSE;
    sci.maxAnisotropy = anisotropy_ ? maxAnisotropy_ : 1.0f;
    if (api_.CreateSampler(device_, &sci, nullptr, &sampler_) != VK_SUCCESS) {
        return false;
    }
    VkSamplerCreateInfo ssi{};
    ssi.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ssi.magFilter = VK_FILTER_NEAREST;
    ssi.minFilter = VK_FILTER_NEAREST;
    ssi.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ssi.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ssi.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ssi.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ssi.minLod = 0.0f;
    ssi.maxLod = 0.0f;
    return api_.CreateSampler(device_, &ssi, nullptr, &shadowSampler_) == VK_SUCCESS;
}

bool VulkanBackend::createDescriptors() noexcept
{
    VkDescriptorSetLayoutBinding bindings[5]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    for (u32 i = 2; i < 5; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dlci{};
    dlci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dlci.bindingCount = 5;
    dlci.pBindings = bindings;
    if (api_.CreateDescriptorSetLayout(device_, &dlci, nullptr, &setLayout_) != VK_SUCCESS) {
        return false;
    }
    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &setLayout_;
    if (api_.CreatePipelineLayout(device_, &plci, nullptr, &pipelineLayout_) != VK_SUCCESS) {
        return false;
    }
    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pcr.offset = 0;
    pcr.size = 64;
    VkPipelineLayoutCreateInfo splci{};
    splci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    splci.pushConstantRangeCount = 1;
    splci.pPushConstantRanges = &pcr;
    if (api_.CreatePipelineLayout(device_, &splci, nullptr, &shadowPipelineLayout_) != VK_SUCCESS) {
        return false;
    }
    VkDescriptorPoolSize sizes[2]{};
    sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    sizes[0].descriptorCount = 2;
    sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    sizes[1].descriptorCount = 3;
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 1;
    dpci.poolSizeCount = 2;
    dpci.pPoolSizes = sizes;
    if (api_.CreateDescriptorPool(device_, &dpci, nullptr, &descriptorPool_) != VK_SUCCESS) {
        return false;
    }
    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = descriptorPool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &setLayout_;
    return api_.AllocateDescriptorSets(device_, &dsai, &descriptorSet_) == VK_SUCCESS;
}

bool VulkanBackend::createRenderPasses() noexcept
{
    VkAttachmentDescription sceneAtt[2]{};
    sceneAtt[0].format = VK_FORMAT_B8G8R8A8_UNORM;
    sceneAtt[0].samples = VK_SAMPLE_COUNT_1_BIT;
    sceneAtt[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    sceneAtt[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    sceneAtt[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    sceneAtt[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    sceneAtt[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    sceneAtt[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    sceneAtt[1].format = VK_FORMAT_D32_SFLOAT;
    sceneAtt[1].samples = VK_SAMPLE_COUNT_1_BIT;
    sceneAtt[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    sceneAtt[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    sceneAtt[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    sceneAtt[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    sceneAtt[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    sceneAtt[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference colorRef{};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference depthRef{};
    depthRef.attachment = 1;
    depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;
    sub.pDepthStencilAttachment = &depthRef;
    VkSubpassDependency sceneDep[2]{};
    sceneDep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    sceneDep[0].dstSubpass = 0;
    sceneDep[0].srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    sceneDep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    sceneDep[0].srcAccessMask = 0;
    sceneDep[0].dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    sceneDep[1].srcSubpass = 0;
    sceneDep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    sceneDep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    sceneDep[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    sceneDep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    sceneDep[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rpci{};
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 2;
    rpci.pAttachments = sceneAtt;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    rpci.dependencyCount = 2;
    rpci.pDependencies = sceneDep;
    if (api_.CreateRenderPass(device_, &rpci, nullptr, &sceneRP_) != VK_SUCCESS) {
        return false;
    }

    VkAttachmentDescription shadowAtt{};
    shadowAtt.format = VK_FORMAT_D32_SFLOAT;
    shadowAtt.samples = VK_SAMPLE_COUNT_1_BIT;
    shadowAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    shadowAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    shadowAtt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    shadowAtt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    shadowAtt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    shadowAtt.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    VkAttachmentReference shadowDepthRef{};
    shadowDepthRef.attachment = 0;
    shadowDepthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkSubpassDescription shadowSub{};
    shadowSub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    shadowSub.pDepthStencilAttachment = &shadowDepthRef;
    VkSubpassDependency shadowDep[2]{};
    shadowDep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    shadowDep[0].dstSubpass = 0;
    shadowDep[0].srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    shadowDep[0].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    shadowDep[0].srcAccessMask = 0;
    shadowDep[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    shadowDep[1].srcSubpass = 0;
    shadowDep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    shadowDep[1].srcStageMask = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    shadowDep[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    shadowDep[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    shadowDep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo srpci{};
    srpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    srpci.attachmentCount = 1;
    srpci.pAttachments = &shadowAtt;
    srpci.subpassCount = 1;
    srpci.pSubpasses = &shadowSub;
    srpci.dependencyCount = 2;
    srpci.pDependencies = shadowDep;
    return api_.CreateRenderPass(device_, &srpci, nullptr, &shadowRP_) == VK_SUCCESS;
}

bool VulkanBackend::createPipelines() noexcept
{
    VkShaderModule mainVS = VK_NULL_HANDLE;
    VkShaderModule mainFS = VK_NULL_HANDLE;
    VkShaderModule shadowVS = VK_NULL_HANDLE;
    VkShaderModule shadowFS = VK_NULL_HANDLE;
    auto makeModule = [&](const u32 *code, usize bytes, VkShaderModule *out) noexcept {
        VkShaderModuleCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = bytes;
        ci.pCode = code;
        return api_.CreateShaderModule(device_, &ci, nullptr, out) == VK_SUCCESS;
    };
    auto destroyModules = [&]() noexcept {
        if (mainVS != VK_NULL_HANDLE) {
            api_.DestroyShaderModule(device_, mainVS, nullptr);
        }
        if (mainFS != VK_NULL_HANDLE) {
            api_.DestroyShaderModule(device_, mainFS, nullptr);
        }
        if (shadowVS != VK_NULL_HANDLE) {
            api_.DestroyShaderModule(device_, shadowVS, nullptr);
        }
        if (shadowFS != VK_NULL_HANDLE) {
            api_.DestroyShaderModule(device_, shadowFS, nullptr);
        }
    };
    if (!makeModule(kMainVertSpv, sizeof(kMainVertSpv), &mainVS) ||
        !makeModule(kMainFragSpv, sizeof(kMainFragSpv), &mainFS) ||
        !makeModule(kShadowVertSpv, sizeof(kShadowVertSpv), &shadowVS) ||
        !makeModule(kShadowFragSpv, sizeof(kShadowFragSpv), &shadowFS)) {
        destroyModules();
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = mainVS;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = mainFS;
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = static_cast<u32>(sizeof(renderer::Vertex));
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    VkVertexInputAttributeDescription attrs[5]{};
    attrs[0].location = 0;
    attrs[0].binding = 0;
    attrs[0].format = VK_FORMAT_R32G32B32_SFLOAT;
    attrs[0].offset = 0;
    attrs[1].location = 1;
    attrs[1].binding = 0;
    attrs[1].format = VK_FORMAT_R32G32B32_SFLOAT;
    attrs[1].offset = 12;
    attrs[2].location = 2;
    attrs[2].binding = 0;
    attrs[2].format = VK_FORMAT_R32G32_SFLOAT;
    attrs[2].offset = 24;
    attrs[3].location = 3;
    attrs[3].binding = 0;
    attrs[3].format = VK_FORMAT_R32G32B32_SFLOAT;
    attrs[3].offset = 32;
    attrs[4].location = 4;
    attrs[4].binding = 0;
    attrs[4].format = VK_FORMAT_R32_SFLOAT;
    attrs[4].offset = 44;
    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 5;
    vi.pVertexAttributeDescriptions = attrs;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    VkDynamicState dynamicStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynci{};
    dynci.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynci.dynamicStateCount = 2;
    dynci.pDynamicStates = dynamicStates;

    VkGraphicsPipelineCreateInfo gpci{};
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vp;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pDepthStencilState = &ds;
    gpci.pColorBlendState = &cb;
    gpci.pDynamicState = &dynci;
    gpci.layout = pipelineLayout_;
    gpci.renderPass = sceneRP_;
    gpci.subpass = 0;
    gpci.basePipelineIndex = -1;
    if (api_.CreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gpci, nullptr,
                                     &mainPipeline_) != VK_SUCCESS) {
        destroyModules();
        return false;
    }

    VkPipelineShaderStageCreateInfo shadowStages[2]{};
    shadowStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shadowStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    shadowStages[0].module = shadowVS;
    shadowStages[0].pName = "main";
    shadowStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shadowStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    shadowStages[1].module = shadowFS;
    shadowStages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo svi{};
    svi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    svi.vertexBindingDescriptionCount = 1;
    svi.pVertexBindingDescriptions = &binding;
    svi.vertexAttributeDescriptionCount = 1;
    svi.pVertexAttributeDescriptions = attrs;
    VkPipelineColorBlendStateCreateInfo scb{};
    scb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    scb.attachmentCount = 0;
    scb.pAttachments = nullptr;
    VkGraphicsPipelineCreateInfo sgpci{};
    sgpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    sgpci.stageCount = 2;
    sgpci.pStages = shadowStages;
    sgpci.pVertexInputState = &svi;
    sgpci.pInputAssemblyState = &ia;
    sgpci.pViewportState = &vp;
    sgpci.pRasterizationState = &rs;
    sgpci.pMultisampleState = &ms;
    sgpci.pDepthStencilState = &ds;
    sgpci.pColorBlendState = &scb;
    sgpci.pDynamicState = &dynci;
    sgpci.layout = shadowPipelineLayout_;
    sgpci.renderPass = shadowRP_;
    sgpci.subpass = 0;
    sgpci.basePipelineIndex = -1;
    if (api_.CreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &sgpci, nullptr,
                                     &shadowPipeline_) != VK_SUCCESS) {
        destroyModules();
        return false;
    }
    destroyModules();
    return true;
}

bool VulkanBackend::createUniformBuffers() noexcept
{
    uboAlignment_ = static_cast<VkDeviceSize>(props_.limits.minUniformBufferOffsetAlignment);
    if (uboAlignment_ < 1u) {
        uboAlignment_ = 1u;
    }
    drawStride_ = (sizeof(DrawConstants) + uboAlignment_ - 1u) / uboAlignment_ * uboAlignment_;
    const VkDeviceSize drawSize = static_cast<VkDeviceSize>(kMaxDraws) * drawStride_;
    if (!createBuffer(drawSize, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      &drawUBO_, &drawUBOMemory_, &drawUBOMapped_)) {
        return false;
    }
    const VkDeviceSize frameSize =
        (sizeof(FrameConstants) + uboAlignment_ - 1u) / uboAlignment_ * uboAlignment_;
    return createBuffer(frameSize, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        &frameUBO_, &frameUBOMemory_, &frameUBOMapped_);
}

u32 VulkanBackend::findMemoryType(u32 typeBits, VkMemoryPropertyFlags props) const noexcept
{
    for (u32 i = 0; i < memProps_.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) != 0u &&
            (memProps_.memoryTypes[i].propertyFlags & props) == props) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

bool VulkanBackend::createImage(u32 width, u32 height, VkFormat format, VkImageUsageFlags usage,
                                u32 arrayLayers, u32 mipLevels, VkImageAspectFlags aspect,
                                VkImageViewType viewType, VkImage *image,
                                VkDeviceMemory *memory, VkImageView *view) noexcept
{
    VkImageCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent.width = width;
    ci.extent.height = height;
    ci.extent.depth = 1;
    ci.mipLevels = mipLevels;
    ci.arrayLayers = arrayLayers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (api_.CreateImage(device_, &ci, nullptr, image) != VK_SUCCESS) {
        return false;
    }
    VkMemoryRequirements req{};
    api_.GetImageMemoryRequirements(device_, *image, &req);
    u32 type = findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type == 0xFFFFFFFFu) {
        type = findMemoryType(req.memoryTypeBits, 0);
    }
    if (type == 0xFFFFFFFFu) {
        api_.DestroyImage(device_, *image, nullptr);
        *image = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = type;
    if (api_.AllocateMemory(device_, &ai, nullptr, memory) != VK_SUCCESS) {
        api_.DestroyImage(device_, *image, nullptr);
        *image = VK_NULL_HANDLE;
        return false;
    }
    if (api_.BindImageMemory(device_, *image, *memory, 0) != VK_SUCCESS) {
        api_.FreeMemory(device_, *memory, nullptr);
        api_.DestroyImage(device_, *image, nullptr);
        *memory = VK_NULL_HANDLE;
        *image = VK_NULL_HANDLE;
        return false;
    }
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = *image;
    vi.viewType = viewType;
    vi.format = format;
    vi.subresourceRange.aspectMask = aspect;
    vi.subresourceRange.baseMipLevel = 0;
    vi.subresourceRange.levelCount = mipLevels;
    vi.subresourceRange.baseArrayLayer = 0;
    vi.subresourceRange.layerCount = arrayLayers;
    if (api_.CreateImageView(device_, &vi, nullptr, view) != VK_SUCCESS) {
        api_.FreeMemory(device_, *memory, nullptr);
        api_.DestroyImage(device_, *image, nullptr);
        *memory = VK_NULL_HANDLE;
        *image = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

bool VulkanBackend::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                 VkMemoryPropertyFlags props, VkBuffer *buffer,
                                 VkDeviceMemory *memory, void **mapped) noexcept
{
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (api_.CreateBuffer(device_, &bi, nullptr, buffer) != VK_SUCCESS) {
        return false;
    }
    VkMemoryRequirements req{};
    api_.GetBufferMemoryRequirements(device_, *buffer, &req);
    const u32 type = findMemoryType(req.memoryTypeBits, props);
    if (type == 0xFFFFFFFFu) {
        api_.DestroyBuffer(device_, *buffer, nullptr);
        *buffer = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = type;
    if (api_.AllocateMemory(device_, &ai, nullptr, memory) != VK_SUCCESS) {
        api_.DestroyBuffer(device_, *buffer, nullptr);
        *buffer = VK_NULL_HANDLE;
        return false;
    }
    if (api_.BindBufferMemory(device_, *buffer, *memory, 0) != VK_SUCCESS) {
        api_.FreeMemory(device_, *memory, nullptr);
        api_.DestroyBuffer(device_, *buffer, nullptr);
        *memory = VK_NULL_HANDLE;
        *buffer = VK_NULL_HANDLE;
        return false;
    }
    if (mapped != nullptr) {
        if (api_.MapMemory(device_, *memory, 0, VK_WHOLE_SIZE, 0, mapped) != VK_SUCCESS) {
            api_.FreeMemory(device_, *memory, nullptr);
            api_.DestroyBuffer(device_, *buffer, nullptr);
            *memory = VK_NULL_HANDLE;
            *buffer = VK_NULL_HANDLE;
            *mapped = nullptr;
            return false;
        }
    }
    return true;
}

void VulkanBackend::destroyImage(VkImage &image, VkDeviceMemory &memory,
                                 VkImageView &view) noexcept
{
    if (view != VK_NULL_HANDLE) {
        api_.DestroyImageView(device_, view, nullptr);
        view = VK_NULL_HANDLE;
    }
    if (image != VK_NULL_HANDLE) {
        api_.DestroyImage(device_, image, nullptr);
        image = VK_NULL_HANDLE;
    }
    if (memory != VK_NULL_HANDLE) {
        api_.FreeMemory(device_, memory, nullptr);
        memory = VK_NULL_HANDLE;
    }
}

void VulkanBackend::destroyBuffer(VkBuffer &buffer, VkDeviceMemory &memory,
                                  void *&mapped) noexcept
{
    if (mapped != nullptr && memory != VK_NULL_HANDLE) {
        api_.UnmapMemory(device_, memory);
        mapped = nullptr;
    }
    if (buffer != VK_NULL_HANDLE) {
        api_.DestroyBuffer(device_, buffer, nullptr);
        buffer = VK_NULL_HANDLE;
    }
    if (memory != VK_NULL_HANDLE) {
        api_.FreeMemory(device_, memory, nullptr);
        memory = VK_NULL_HANDLE;
    }
}

bool VulkanBackend::transitionImage(VkImage image, VkImageAspectFlags aspect, u32 layers,
                                    VkImageLayout oldLayout, VkImageLayout newLayout) noexcept
{
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = cmdPool_;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer temp = VK_NULL_HANDLE;
    if (api_.AllocateCommandBuffers(device_, &ai, &temp) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (api_.BeginCommandBuffer(temp, &bi) != VK_SUCCESS) {
        api_.FreeCommandBuffers(device_, cmdPool_, 1, &temp);
        return false;
    }
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = aspect;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = layers;
    api_.CmdPipelineBarrier(temp, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                            &barrier);
    if (api_.EndCommandBuffer(temp) != VK_SUCCESS) {
        api_.FreeCommandBuffers(device_, cmdPool_, 1, &temp);
        return false;
    }
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &temp;
    const VkResult submit = api_.QueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
    const VkResult idle = api_.QueueWaitIdle(queue_);
    api_.FreeCommandBuffers(device_, cmdPool_, 1, &temp);
    return submit == VK_SUCCESS && idle == VK_SUCCESS;
}

bool VulkanBackend::createSizeResources(u32 width, u32 height) noexcept
{
    destroySizeResources();
    renderWidth_ = width > 0 ? width : 1;
    renderHeight_ = height > 0 ? height : 1;
    if (!createImage(renderWidth_, renderHeight_, VK_FORMAT_B8G8R8A8_UNORM,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 1, 1,
                     VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, &colorImage_,
                     &colorMemory_, &colorView_)) {
        destroySizeResources();
        return false;
    }
    if (!createImage(renderWidth_, renderHeight_, VK_FORMAT_D32_SFLOAT,
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 1, 1,
                     VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_VIEW_TYPE_2D, &depthImage_,
                     &depthMemory_, &depthView_)) {
        destroySizeResources();
        return false;
    }
    VkImageView attachments[2] = {colorView_, depthView_};
    VkFramebufferCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fci.renderPass = sceneRP_;
    fci.attachmentCount = 2;
    fci.pAttachments = attachments;
    fci.width = renderWidth_;
    fci.height = renderHeight_;
    fci.layers = 1;
    if (api_.CreateFramebuffer(device_, &fci, nullptr, &sceneFB_) != VK_SUCCESS) {
        destroySizeResources();
        return false;
    }
    if (!createBuffer(static_cast<VkDeviceSize>(renderWidth_) * renderHeight_ * 4u,
                      VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      &readbackBuffer_, &readbackMemory_, &readbackMapped_)) {
        destroySizeResources();
        return false;
    }
    if (!createImage(renderWidth_, renderHeight_, VK_FORMAT_B8G8R8A8_UNORM,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                         VK_IMAGE_USAGE_SAMPLED_BIT,
                     1, 1, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, &presentImage_,
                     &presentMemory_, &presentView_)) {
        destroySizeResources();
        return false;
    }
    if (!createBuffer(static_cast<VkDeviceSize>(renderWidth_) * renderHeight_ * 4u,
                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      &presentStaging_, &presentStagingMemory_, &presentStagingMapped_)) {
        destroySizeResources();
        return false;
    }
    return true;
}

void VulkanBackend::destroySizeResources() noexcept
{
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    if (sceneFB_ != VK_NULL_HANDLE) {
        api_.DestroyFramebuffer(device_, sceneFB_, nullptr);
        sceneFB_ = VK_NULL_HANDLE;
    }
    destroyImage(colorImage_, colorMemory_, colorView_);
    destroyImage(depthImage_, depthMemory_, depthView_);
    destroyBuffer(readbackBuffer_, readbackMemory_, readbackMapped_);
    destroyImage(presentImage_, presentMemory_, presentView_);
    destroyBuffer(presentStaging_, presentStagingMemory_, presentStagingMapped_);
}

bool VulkanBackend::ensureShadowMap(u32 resolution) noexcept
{
    if (resolution < 256u) {
        resolution = 256u;
    }
    if (resolution > 2048u) {
        resolution = 2048u;
    }
    if (shadowImage_ != VK_NULL_HANDLE && shadowRes_ == resolution) {
        return true;
    }
    destroyShadowMap();
    if (!createImage(resolution, resolution, VK_FORMAT_D32_SFLOAT,
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     kShadowLayers, 1, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                     &shadowImage_, &shadowMemory_, &shadowView_)) {
        destroyShadowMap();
        return false;
    }
    for (u32 i = 0; i < kShadowLayers; ++i) {
        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = shadowImage_;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = VK_FORMAT_D32_SFLOAT;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        vi.subresourceRange.baseMipLevel = 0;
        vi.subresourceRange.levelCount = 1;
        vi.subresourceRange.baseArrayLayer = i;
        vi.subresourceRange.layerCount = 1;
        if (api_.CreateImageView(device_, &vi, nullptr, &shadowLayerViews_[i]) != VK_SUCCESS) {
            destroyShadowMap();
            return false;
        }
        VkFramebufferCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fci.renderPass = shadowRP_;
        fci.attachmentCount = 1;
        fci.pAttachments = &shadowLayerViews_[i];
        fci.width = resolution;
        fci.height = resolution;
        fci.layers = 1;
        if (api_.CreateFramebuffer(device_, &fci, nullptr, &shadowFB_[i]) != VK_SUCCESS) {
            destroyShadowMap();
            return false;
        }
    }
    if (!transitionImage(shadowImage_, VK_IMAGE_ASPECT_DEPTH_BIT, kShadowLayers,
                         VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL)) {
        destroyShadowMap();
        return false;
    }
    shadowRes_ = resolution;
    return true;
}

void VulkanBackend::destroyShadowMap() noexcept
{
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    for (u32 i = 0; i < kShadowLayers; ++i) {
        if (shadowFB_[i] != VK_NULL_HANDLE) {
            api_.DestroyFramebuffer(device_, shadowFB_[i], nullptr);
            shadowFB_[i] = VK_NULL_HANDLE;
        }
        if (shadowLayerViews_[i] != VK_NULL_HANDLE) {
            api_.DestroyImageView(device_, shadowLayerViews_[i], nullptr);
            shadowLayerViews_[i] = VK_NULL_HANDLE;
        }
    }
    destroyImage(shadowImage_, shadowMemory_, shadowView_);
    shadowRes_ = 0;
}

void VulkanBackend::destroyAtlas() noexcept
{
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    destroyImage(atlasImage_, atlasMemory_, atlasView_);
    destroyImage(normalImage_, normalMemory_, normalView_);
    destroyBuffer(atlasStaging_, atlasStagingMemory_, atlasStagingMapped_);
    lastAtlas_ = nullptr;
    atlasDirty_ = true;
}

bool VulkanBackend::uploadAtlas(const renderer::LinearAtlas *atlas) noexcept
{
    if (atlas == nullptr || atlas->pixels == nullptr) {
        return false;
    }
    if (!atlasDirty_ && lastAtlas_ == atlas && atlasImage_ != VK_NULL_HANDLE) {
        return true;
    }
    destroyAtlas();
    if (!createImage(renderer::kTileSize, renderer::kTileSize, VK_FORMAT_R32G32B32A32_SFLOAT,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     renderer::kTextureCount, renderer::kAtlasMipCount,
                     VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D_ARRAY, &atlasImage_,
                     &atlasMemory_, &atlasView_)) {
        destroyAtlas();
        return false;
    }
    const bool hasNormal = atlas->normalPixels != nullptr;
    if (hasNormal) {
        if (!createImage(renderer::kTileSize, renderer::kTileSize, VK_FORMAT_R32G32B32A32_SFLOAT,
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         renderer::kTextureCount, renderer::kAtlasMipCount,
                         VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D_ARRAY, &normalImage_,
                         &normalMemory_, &normalView_)) {
            destroyAtlas();
            return false;
        }
    }
    u32 levelOffsets[renderer::kAtlasMipCount]{};
    u32 levelSizes[renderer::kAtlasMipCount]{};
    u32 sliceBytes = 0;
    for (u32 level = 0; level < renderer::kAtlasMipCount; ++level) {
        const u32 levelSize = renderer::kTileSize >> level;
        levelSizes[level] = levelSize;
        levelOffsets[level] = sliceBytes;
        sliceBytes += levelSize * levelSize * 4u * static_cast<u32>(sizeof(f32));
    }
    const u32 totalBytes = sliceBytes * renderer::kTextureCount;
    const VkDeviceSize stagingSize =
        static_cast<VkDeviceSize>(totalBytes) * (hasNormal ? 2u : 1u);
    if (!createBuffer(stagingSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      &atlasStaging_, &atlasStagingMemory_, &atlasStagingMapped_)) {
        destroyAtlas();
        return false;
    }
    u8 *base = static_cast<u8 *>(atlasStagingMapped_);
    for (u32 slice = 0; slice < renderer::kTextureCount; ++slice) {
        for (u32 level = 0; level < renderer::kAtlasMipCount; ++level) {
            const u32 levelSize = levelSizes[level];
            const u32 atlasSize = renderer::kAtlasSize >> level;
            const usize tileBase = static_cast<usize>((slice / 4u) * levelSize) * atlasSize +
                                   static_cast<usize>(slice % 4u) * levelSize;
            const usize srcOffset = (static_cast<usize>(atlas->levelOffset[level]) + tileBase) * 4u;
            const f32 *src = atlas->pixels + srcOffset;
            u8 *dst = base + static_cast<usize>(slice) * sliceBytes + levelOffsets[level];
            for (u32 y = 0; y < levelSize; ++y) {
                std::memcpy(dst + static_cast<usize>(y) * levelSize * 4u * sizeof(f32),
                            src + static_cast<usize>(y) * atlasSize * 4u,
                            static_cast<usize>(levelSize) * 4u * sizeof(f32));
            }
            if (hasNormal) {
                const f32 *nsrc = atlas->normalPixels + srcOffset;
                u8 *ndst = base + static_cast<usize>(totalBytes) +
                           static_cast<usize>(slice) * sliceBytes + levelOffsets[level];
                for (u32 y = 0; y < levelSize; ++y) {
                    std::memcpy(ndst + static_cast<usize>(y) * levelSize * 4u * sizeof(f32),
                                nsrc + static_cast<usize>(y) * atlasSize * 4u,
                                static_cast<usize>(levelSize) * 4u * sizeof(f32));
                }
            }
        }
    }
    auto recordUpload = [&](VkImage image, VkDeviceSize baseOffset) noexcept {
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange.baseMipLevel = 0;
        b.subresourceRange.levelCount = renderer::kAtlasMipCount;
        b.subresourceRange.baseArrayLayer = 0;
        b.subresourceRange.layerCount = renderer::kTextureCount;
        api_.CmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                                &b);
        VkBufferImageCopy regions[renderer::kTextureCount * renderer::kAtlasMipCount];
        u32 regionCount = 0;
        for (u32 slice = 0; slice < renderer::kTextureCount; ++slice) {
            for (u32 level = 0; level < renderer::kAtlasMipCount; ++level) {
                VkBufferImageCopy &r = regions[regionCount++];
                r = VkBufferImageCopy{};
                r.bufferOffset = baseOffset + static_cast<VkDeviceSize>(slice) * sliceBytes +
                                 levelOffsets[level];
                r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                r.imageSubresource.mipLevel = level;
                r.imageSubresource.baseArrayLayer = slice;
                r.imageSubresource.layerCount = 1;
                r.imageExtent.width = levelSizes[level];
                r.imageExtent.height = levelSizes[level];
                r.imageExtent.depth = 1;
            }
        }
        api_.CmdCopyBufferToImage(cmd_, atlasStaging_, image,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, regionCount, regions);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        api_.CmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
                                1, &b);
    };
    recordUpload(atlasImage_, 0);
    if (hasNormal) {
        recordUpload(normalImage_, static_cast<VkDeviceSize>(totalBytes));
    }
    lastAtlas_ = atlas;
    atlasDirty_ = false;
    return true;
}

void VulkanBackend::destroyGeometryBuffers() noexcept
{
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    destroyBuffer(vertexBuffer_, vertexMemory_, vertexMapped_);
    destroyBuffer(indexBuffer_, indexMemory_, indexMapped_);
    vertexCapacity_ = 0;
    indexCapacity_ = 0;
}

bool VulkanBackend::ensureGeometryBuffers(const renderer::Geometry &geometry) noexcept
{
    if (geometry.vertices == nullptr || geometry.indices == nullptr ||
        geometry.vertexCapacity == 0 || geometry.indexCapacity == 0) {
        return false;
    }
    if (vertexBuffer_ != VK_NULL_HANDLE && vertexCapacity_ == geometry.vertexCapacity &&
        indexBuffer_ != VK_NULL_HANDLE && indexCapacity_ == geometry.indexCapacity) {
        return true;
    }
    destroyGeometryBuffers();
    if (!createBuffer(static_cast<VkDeviceSize>(geometry.vertexCapacity) *
                          sizeof(renderer::Vertex),
                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      &vertexBuffer_, &vertexMemory_, &vertexMapped_)) {
        destroyGeometryBuffers();
        return false;
    }
    if (!createBuffer(static_cast<VkDeviceSize>(geometry.indexCapacity) * sizeof(u32),
                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      &indexBuffer_, &indexMemory_, &indexMapped_)) {
        destroyGeometryBuffers();
        return false;
    }
    vertexCapacity_ = geometry.vertexCapacity;
    indexCapacity_ = geometry.indexCapacity;
    return true;
}

bool VulkanBackend::createSwapchain() noexcept
{
    if (surface_ == VK_NULL_HANDLE) {
        return true;
    }
    VkSurfaceCapabilitiesKHR caps{};
    if (api_.GetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps) != VK_SUCCESS) {
        return false;
    }
    u32 formatCount = 0;
    if (api_.GetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &formatCount, nullptr) !=
            VK_SUCCESS ||
        formatCount == 0) {
        return false;
    }
    VkSurfaceFormatKHR *formats = static_cast<VkSurfaceFormatKHR *>(
        std::malloc(formatCount * sizeof(VkSurfaceFormatKHR)));
    if (formats == nullptr) {
        return false;
    }
    if (api_.GetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &formatCount, formats) !=
        VK_SUCCESS) {
        std::free(formats);
        return false;
    }
    VkSurfaceFormatKHR chosen = formats[0];
    for (u32 i = 0; i < formatCount; ++i) {
        if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM &&
            formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = formats[i];
            break;
        }
    }
    if (chosen.format != VK_FORMAT_B8G8R8A8_UNORM) {
        for (u32 i = 0; i < formatCount; ++i) {
            if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM ||
                formats[i].format == VK_FORMAT_R8G8B8A8_UNORM) {
                chosen = formats[i];
                break;
            }
        }
    }
    std::free(formats);

    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu || extent.height == 0xFFFFFFFFu) {
        extent.width = clientWidth_ > 0 ? clientWidth_ : 1;
        extent.height = clientHeight_ > 0 ? clientHeight_ : 1;
        if (extent.width < caps.minImageExtent.width) {
            extent.width = caps.minImageExtent.width;
        }
        if (extent.width > caps.maxImageExtent.width) {
            extent.width = caps.maxImageExtent.width;
        }
        if (extent.height < caps.minImageExtent.height) {
            extent.height = caps.minImageExtent.height;
        }
        if (extent.height > caps.maxImageExtent.height) {
            extent.height = caps.maxImageExtent.height;
        }
    }
    u32 imageCount = caps.minImageCount + 1u;
    if (caps.maxImageCount > 0 && imageCount > caps.maxImageCount) {
        imageCount = caps.maxImageCount;
    }
    if (imageCount > kMaxSwapImages) {
        imageCount = kMaxSwapImages;
    }
    VkCompositeAlphaFlagBitsKHR composite = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if ((caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) == 0) {
        if ((caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) != 0) {
            composite = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
        } else if ((caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR) !=
                   0) {
            composite = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
        } else {
            composite = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        }
    }
    VkSwapchainCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = surface_;
    sci.minImageCount = imageCount;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = extent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = composite;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;
    sci.oldSwapchain = VK_NULL_HANDLE;
    if (api_.CreateSwapchainKHR(device_, &sci, nullptr, &swapchain_) != VK_SUCCESS) {
        return false;
    }
    swapFormat_ = chosen.format;
    swapExtent_ = extent;
    u32 count = 0;
    if (api_.GetSwapchainImagesKHR(device_, swapchain_, &count, nullptr) != VK_SUCCESS ||
        count == 0) {
        destroySwapchain();
        return false;
    }
    if (count > kMaxSwapImages) {
        count = kMaxSwapImages;
    }
    if (api_.GetSwapchainImagesKHR(device_, swapchain_, &count, swapImages_) != VK_SUCCESS) {
        destroySwapchain();
        return false;
    }
    swapImageCount_ = count;
    for (u32 i = 0; i < count; ++i) {
        swapLayouts_[i] = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    return true;
}

void VulkanBackend::destroySwapchain() noexcept
{
    if (device_ == VK_NULL_HANDLE) {
        return;
    }
    for (u32 i = 0; i < swapImageCount_ && i < kMaxSwapImages; ++i) {
        swapImages_[i] = VK_NULL_HANDLE;
        swapLayouts_[i] = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    swapImageCount_ = 0;
    if (swapchain_ != VK_NULL_HANDLE) {
        api_.DestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

bool VulkanBackend::recreateSwapchain() noexcept
{
    if (device_ == VK_NULL_HANDLE || surface_ == VK_NULL_HANDLE) {
        return false;
    }
    if (api_.DeviceWaitIdle(device_) != VK_SUCCESS) {
        return false;
    }
    destroySwapchain();
    if (!createSwapchain()) {
        return false;
    }
    ++stats_.resizes;
    return true;
}

void VulkanBackend::updateDescriptors() noexcept
{
    if (descriptorSet_ == VK_NULL_HANDLE || atlasView_ == VK_NULL_HANDLE) {
        return;
    }
    VkDescriptorBufferInfo drawInfo{};
    drawInfo.buffer = drawUBO_;
    drawInfo.offset = 0;
    drawInfo.range = sizeof(DrawConstants);
    VkDescriptorBufferInfo frameInfo{};
    frameInfo.buffer = frameUBO_;
    frameInfo.offset = 0;
    frameInfo.range = sizeof(FrameConstants);
    VkDescriptorImageInfo atlasInfo{};
    atlasInfo.sampler = sampler_;
    atlasInfo.imageView = atlasView_;
    atlasInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const bool hasShadow = shadowView_ != VK_NULL_HANDLE;
    VkDescriptorImageInfo shadowInfo{};
    shadowInfo.sampler = shadowSampler_;
    shadowInfo.imageView = hasShadow ? shadowView_ : atlasView_;
    shadowInfo.imageLayout = hasShadow ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                       : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo normalInfo{};
    normalInfo.sampler = sampler_;
    normalInfo.imageView = normalView_ != VK_NULL_HANDLE ? normalView_ : atlasView_;
    normalInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet writes[5]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = descriptorSet_;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[0].pBufferInfo = &drawInfo;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = descriptorSet_;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[1].pBufferInfo = &frameInfo;
    writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[2].dstSet = descriptorSet_;
    writes[2].dstBinding = 2;
    writes[2].descriptorCount = 1;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[2].pImageInfo = &atlasInfo;
    writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[3].dstSet = descriptorSet_;
    writes[3].dstBinding = 3;
    writes[3].descriptorCount = 1;
    writes[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[3].pImageInfo = &shadowInfo;
    writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[4].dstSet = descriptorSet_;
    writes[4].dstBinding = 4;
    writes[4].descriptorCount = 1;
    writes[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[4].pImageInfo = &normalInfo;
    api_.UpdateDescriptorSets(device_, 5, writes, 0, nullptr);
}

void VulkanBackend::buildCascades(const GpuFrame &frame, u32 &outCount, u32 &outPcf,
                                  u32 &outLightIndex) noexcept
{
    outCount = 0;
    outPcf = 3;
    outLightIndex = 0;
    if (frame.shadowQuality == 0u || frame.shadowResolution == 0u || frame.lights == nullptr ||
        frame.lights->count == 0u) {
        return;
    }
    u32 count = 0;
    switch (frame.shadowQuality) {
    case 1u:
        count = 2u;
        break;
    case 2u:
        count = 3u;
        break;
    case 3u:
        count = 4u;
        break;
    default:
        return;
    }
    u32 lightIndex = 0;
    bool found = false;
    for (u32 i = 0; i < frame.lights->count && i < renderer::kMaxLights; ++i) {
        if (frame.lights->lights[i].type == renderer::LightType::Directional) {
            lightIndex = i;
            found = true;
            break;
        }
    }
    if (!found) {
        return;
    }
    const renderer::Light &light = frame.lights->lights[lightIndex];
    const ViewInfo &view = frame.view;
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
    auto sliceCorners = [&](f32 n, f32 farDist, Vec3 out[8]) noexcept {
        const f32 hhN = view.orthographic ? view.orthoHalfHeight : tanHalf * n;
        const f32 hhF = view.orthographic ? view.orthoHalfHeight : tanHalf * farDist;
        const f32 hwN = hhN * view.aspect;
        const f32 hwF = hhF * view.aspect;
        const Vec3 cN = view.position + fwd * n;
        const Vec3 cF = view.position + fwd * farDist;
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
    const f32 resF = static_cast<f32>(frame.shadowResolution);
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
            radius = std::fmax(radius, std::sqrt(dot(d, d)));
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
        cascadeMat_[i] = m;
        cascadeParams_[i][0] = texel;
        cascadeParams_[i][1] = zRange;
        cascadeParams_[i][2] = split;
        cascadeParams_[i][3] = 0.0f;
        previous = split;
    }
    outCount = count;
    outPcf = frame.shadowQuality == 3u ? 5u : 3u;
    outLightIndex = lightIndex;
}

bool VulkanBackend::initDevice(u32 width, u32 height) noexcept
{
    if (!loadLoader()) {
        std::fprintf(stderr, "[Vulkan] loader unavailable\n");
        return false;
    }
    if (!createInstance()) {
        std::fprintf(stderr, "[Vulkan] instance creation failed\n");
        releaseAll();
        return false;
    }
    if (!offscreen_) {
        if (!createSurface()) {
            std::fprintf(stderr, "[Vulkan] surface creation failed, running offscreen\n");
            offscreen_ = true;
            surface_ = VK_NULL_HANDLE;
        }
    }
    if (!pickPhysicalDevice()) {
        std::fprintf(stderr, "[Vulkan] no suitable physical device\n");
        releaseAll();
        return false;
    }
    if (!createDevice()) {
        std::fprintf(stderr, "[Vulkan] device creation failed\n");
        releaseAll();
        return false;
    }
    if (!loadDeviceFunctions()) {
        std::fprintf(stderr, "[Vulkan] device function loading failed\n");
        releaseAll();
        return false;
    }
    if (!createCommandsAndSync()) {
        std::fprintf(stderr, "[Vulkan] command pool creation failed\n");
        releaseAll();
        return false;
    }
    if (!createSamplers()) {
        std::fprintf(stderr, "[Vulkan] sampler creation failed\n");
        releaseAll();
        return false;
    }
    if (!createDescriptors()) {
        std::fprintf(stderr, "[Vulkan] descriptor creation failed\n");
        releaseAll();
        return false;
    }
    if (!createRenderPasses()) {
        std::fprintf(stderr, "[Vulkan] render pass creation failed\n");
        releaseAll();
        return false;
    }
    if (!createPipelines()) {
        std::fprintf(stderr, "[Vulkan] pipeline creation failed\n");
        releaseAll();
        return false;
    }
    if (!createUniformBuffers()) {
        std::fprintf(stderr, "[Vulkan] uniform buffer creation failed\n");
        releaseAll();
        return false;
    }
    if (!createSizeResources(width, height)) {
        std::fprintf(stderr, "[Vulkan] size resources creation failed\n");
        releaseAll();
        return false;
    }
    if (!ensureShadowMap(1024u)) {
        std::fprintf(stderr, "[Vulkan] shadow map creation failed\n");
        releaseAll();
        return false;
    }
    if (!offscreen_) {
        if (!createSwapchain()) {
            std::fprintf(stderr, "[Vulkan] swap chain creation failed\n");
            releaseAll();
            return false;
        }
    }
    return true;
}

void VulkanBackend::releaseAll() noexcept
{
    if (device_ != VK_NULL_HANDLE) {
        api_.DeviceWaitIdle(device_);
    }
    destroySwapchain();
    destroySizeResources();
    destroyShadowMap();
    destroyAtlas();
    destroyGeometryBuffers();
    if (device_ != VK_NULL_HANDLE) {
        destroyBuffer(drawUBO_, drawUBOMemory_, drawUBOMapped_);
        destroyBuffer(frameUBO_, frameUBOMemory_, frameUBOMapped_);
        if (mainPipeline_ != VK_NULL_HANDLE) {
            api_.DestroyPipeline(device_, mainPipeline_, nullptr);
            mainPipeline_ = VK_NULL_HANDLE;
        }
        if (shadowPipeline_ != VK_NULL_HANDLE) {
            api_.DestroyPipeline(device_, shadowPipeline_, nullptr);
            shadowPipeline_ = VK_NULL_HANDLE;
        }
        if (pipelineLayout_ != VK_NULL_HANDLE) {
            api_.DestroyPipelineLayout(device_, pipelineLayout_, nullptr);
            pipelineLayout_ = VK_NULL_HANDLE;
        }
        if (shadowPipelineLayout_ != VK_NULL_HANDLE) {
            api_.DestroyPipelineLayout(device_, shadowPipelineLayout_, nullptr);
            shadowPipelineLayout_ = VK_NULL_HANDLE;
        }
        if (descriptorPool_ != VK_NULL_HANDLE) {
            api_.DestroyDescriptorPool(device_, descriptorPool_, nullptr);
            descriptorPool_ = VK_NULL_HANDLE;
            descriptorSet_ = VK_NULL_HANDLE;
        }
        if (setLayout_ != VK_NULL_HANDLE) {
            api_.DestroyDescriptorSetLayout(device_, setLayout_, nullptr);
            setLayout_ = VK_NULL_HANDLE;
        }
        if (sampler_ != VK_NULL_HANDLE) {
            api_.DestroySampler(device_, sampler_, nullptr);
            sampler_ = VK_NULL_HANDLE;
        }
        if (shadowSampler_ != VK_NULL_HANDLE) {
            api_.DestroySampler(device_, shadowSampler_, nullptr);
            shadowSampler_ = VK_NULL_HANDLE;
        }
        if (frameFence_ != VK_NULL_HANDLE) {
            api_.DestroyFence(device_, frameFence_, nullptr);
            frameFence_ = VK_NULL_HANDLE;
        }
        if (imageAvailable_ != VK_NULL_HANDLE) {
            api_.DestroySemaphore(device_, imageAvailable_, nullptr);
            imageAvailable_ = VK_NULL_HANDLE;
        }
        if (renderFinished_ != VK_NULL_HANDLE) {
            api_.DestroySemaphore(device_, renderFinished_, nullptr);
            renderFinished_ = VK_NULL_HANDLE;
        }
        if (cmdPool_ != VK_NULL_HANDLE) {
            api_.DestroyCommandPool(device_, cmdPool_, nullptr);
            cmdPool_ = VK_NULL_HANDLE;
            cmd_ = VK_NULL_HANDLE;
        }
        if (sceneRP_ != VK_NULL_HANDLE) {
            api_.DestroyRenderPass(device_, sceneRP_, nullptr);
            sceneRP_ = VK_NULL_HANDLE;
        }
        if (shadowRP_ != VK_NULL_HANDLE) {
            api_.DestroyRenderPass(device_, shadowRP_, nullptr);
            shadowRP_ = VK_NULL_HANDLE;
        }
        api_.DestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
        queue_ = VK_NULL_HANDLE;
    }
    if (surface_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
        api_.DestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }
    if (messenger_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
        api_.DestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
        messenger_ = VK_NULL_HANDLE;
    }
    if (instance_ != VK_NULL_HANDLE) {
        api_.DestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }
    physical_ = VK_NULL_HANDLE;
    queueFamily_ = 0;
    shadowRes_ = 0;
    vertexCapacity_ = 0;
    indexCapacity_ = 0;
    lastAtlas_ = nullptr;
    atlasDirty_ = true;
    lastTarget_ = nullptr;
}

bool VulkanBackend::recreateDevice() noexcept
{
    const u32 rw = renderWidth_;
    const u32 rh = renderHeight_;
    const u32 cw = clientWidth_;
    const u32 ch = clientHeight_;
    const bool off = offscreen_;
    void *hwnd = hwnd_;
    const GpuStats saved = stats_;
    const u32 frameCounter = frameCounter_;
    releaseAll();
    offscreen_ = off;
    hwnd_ = hwnd;
    clientWidth_ = cw;
    clientHeight_ = ch;
    if (!initDevice(rw, rh)) {
        releaseAll();
        return false;
    }
    initialized_ = true;
    stats_ = saved;
    stats_.resets += 1;
    frameCounter_ = frameCounter;
    atlasDirty_ = true;
    lastAtlas_ = nullptr;
    return true;
}

bool VulkanBackend::create(void *nativeWindow, u32 width, u32 height) noexcept
{
    if (initialized_) {
        return true;
    }
    nativeWindow_ = nativeWindow;
    if (const char *fail = std::getenv("APEX_GPU_FAIL")) {
        if (std::atoi(fail) != 0) {
            return false;
        }
    }
    if (const char *gpu = std::getenv("APEX_GPU")) {
        if (std::atoi(gpu) == 0) {
            return false;
        }
    }
    if (const char *renderer = std::getenv("APEX_RENDERER")) {
        if (std::strcmp(renderer, "cpu") == 0) {
            return false;
        }
    }
    renderWidth_ = width > 0 ? width : 1;
    renderHeight_ = height > 0 ? height : 1;
#if defined(_WIN32)
    hwnd_ = platform::win32ActiveWindowHandle();
    offscreen_ = hwnd_ == nullptr;
    if (offscreen_) {
        clientWidth_ = renderWidth_;
        clientHeight_ = renderHeight_;
    } else {
        RECT rect{};
        GetClientRect(static_cast<HWND>(hwnd_), &rect);
        clientWidth_ = static_cast<u32>(rect.right - rect.left);
        clientHeight_ = static_cast<u32>(rect.bottom - rect.top);
        if (clientWidth_ == 0) {
            clientWidth_ = 1;
        }
        if (clientHeight_ == 0) {
            clientHeight_ = 1;
        }
    }
#else
    hwnd_ = nullptr;
    offscreen_ = true;
    clientWidth_ = renderWidth_;
    clientHeight_ = renderHeight_;
    const char *off = std::getenv("APEX_OFFSCREEN");
    const bool forceOffscreen = off != nullptr && std::atoi(off) != 0;
    const char *x11 = std::getenv("APEX_X11_WINDOW");
    const bool wantX11 = !forceOffscreen && x11 != nullptr && std::atoi(x11) != 0;
    // The native window layer opens the X11 window first. Reuse it when it is
    // there, and only take ownership when the backend had to create it itself.
    const bool windowAlreadyOpen = platform::x11ActiveWindowHandle() != nullptr;
    if (!forceOffscreen && (wantX11 || windowAlreadyOpen) &&
        platform::x11CreateWindow("Renderbud", renderWidth_, renderHeight_)) {
        ownsX11Window_ = !windowAlreadyOpen;
        offscreen_ = false;
    }
#endif
    if (const char *lost = std::getenv("APEX_GPU_LOST")) {
        const int parsed = std::atoi(lost);
        if (parsed > 0) {
            lostFrame_ = static_cast<u32>(parsed);
        }
    }
    if (const char *lostFail = std::getenv("APEX_GPU_LOST_FAIL")) {
        lostFail_ = std::atoi(lostFail) != 0;
    }
    if (const char *resizeAt = std::getenv("APEX_GPU_RESIZE_AT")) {
        const int parsed = std::atoi(resizeAt);
        if (parsed > 0) {
            resizeFrame_ = static_cast<u32>(parsed);
        }
    }
    if (!initDevice(renderWidth_, renderHeight_)) {
        releaseAll();
        unloadLoader();
#if !defined(_WIN32)
        if (ownsX11Window_) {
            platform::x11DestroyWindow();
            ownsX11Window_ = false;
        }
#endif
        return false;
    }
    initialized_ = true;
    stats_ = GpuStats{};
    stats_.width = renderWidth_;
    stats_.height = renderHeight_;
    return true;
}

void VulkanBackend::destroy() noexcept
{
    if (validation_ && validationErrors_ > 0u) {
        std::fprintf(stderr, "[Vulkan] validation errors: %u\n", validationErrors_);
    }
    releaseAll();
    unloadLoader();
#if !defined(_WIN32)
    if (ownsX11Window_) {
        platform::x11DestroyWindow();
        ownsX11Window_ = false;
    }
#endif
    initialized_ = false;
    offscreen_ = false;
    hwnd_ = nullptr;
    nativeWindow_ = nullptr;
    lastTarget_ = nullptr;
    frameCounter_ = 0;
    lostFrame_ = 0;
    lostFail_ = false;
    resizeFrame_ = 0;
    resizeBackFrame_ = 0;
    resizeRestoreW_ = 0;
    resizeRestoreH_ = 0;
    validationErrors_ = 0;
}

void VulkanBackend::stats(GpuStats &out) const noexcept
{
    out = stats_;
}

bool VulkanBackend::execute(const GpuFrame &frame) noexcept
{
    if (!initialized_ || device_ == VK_NULL_HANDLE) {
        return false;
    }
    if (frame.commands == nullptr || frame.geometry == nullptr || frame.atlas == nullptr ||
        frame.target == nullptr || frame.width == 0 || frame.height == 0) {
        return false;
    }
    ++frameCounter_;
    if (lostFrame_ > 0u && frameCounter_ == lostFrame_) {
        if (lostFail_) {
            destroy();
            return false;
        }
        if (!recreateDevice()) {
            destroy();
            return false;
        }
    }
    if (resizeFrame_ > 0u && frameCounter_ == resizeFrame_) {
        resizeRestoreW_ = clientWidth_;
        resizeRestoreH_ = clientHeight_;
        if (!resize(clientWidth_ + 64u, clientHeight_ + 36u)) {
            destroy();
            return false;
        }
        resizeBackFrame_ = frameCounter_ + 1u;
    } else if (resizeBackFrame_ > 0u && frameCounter_ == resizeBackFrame_) {
        resizeBackFrame_ = 0u;
        if (!resize(resizeRestoreW_, resizeRestoreH_)) {
            destroy();
            return false;
        }
    }
    VkResult wait = api_.WaitForFences(device_, 1, &frameFence_, VK_TRUE, UINT64_MAX);
    if (wait == VK_ERROR_DEVICE_LOST) {
        if (!recreateDevice()) {
            destroy();
            return false;
        }
        wait = api_.WaitForFences(device_, 1, &frameFence_, VK_TRUE, UINT64_MAX);
    }
    if (wait != VK_SUCCESS) {
        return false;
    }
    if (frame.width != renderWidth_ || frame.height != renderHeight_) {
        if (!createSizeResources(frame.width, frame.height)) {
            return false;
        }
    }
    if (!ensureGeometryBuffers(*frame.geometry)) {
        return false;
    }
    if (frame.shadowQuality != 0u && frame.shadowResolution != 0u) {
        if (!ensureShadowMap(frame.shadowResolution)) {
            return false;
        }
    }
    if (api_.ResetFences(device_, 1, &frameFence_) != VK_SUCCESS) {
        return false;
    }
    if (api_.ResetCommandPool(device_, cmdPool_, 0) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (api_.BeginCommandBuffer(cmd_, &bi) != VK_SUCCESS) {
        return false;
    }
    if (!uploadAtlas(frame.atlas)) {
        api_.EndCommandBuffer(cmd_);
        return false;
    }
    updateDescriptors();

    std::memcpy(vertexMapped_, frame.geometry->vertices,
                static_cast<usize>(vertexCapacity_) * sizeof(renderer::Vertex));
    std::memcpy(indexMapped_, frame.geometry->indices,
                static_cast<usize>(indexCapacity_) * sizeof(u32));

    u32 cascadeCount = 0;
    u32 pcfTaps = 3;
    u32 lightIndex = 0;
    buildCascades(frame, cascadeCount, pcfTaps, lightIndex);

    FrameConstants fc{};
    fc.cameraPos[0] = frame.view.position.x;
    fc.cameraPos[1] = frame.view.position.y;
    fc.cameraPos[2] = frame.view.position.z;
    fc.cameraPos[3] = 0.0f;
    fc.cameraFwd[0] = frame.view.forward.x;
    fc.cameraFwd[1] = frame.view.forward.y;
    fc.cameraFwd[2] = frame.view.forward.z;
    fc.cameraFwd[3] = frame.view.orthographic ? 1.0f : 0.0f;
    fc.sky[0] = frame.skyColor.x;
    fc.sky[1] = frame.skyColor.y;
    fc.sky[2] = frame.skyColor.z;
    fc.sky[3] = 0.0f;
    fc.shadow[0] = static_cast<f32>(shadowRes_);
    fc.shadow[1] = static_cast<f32>(pcfTaps);
    fc.shadow[2] = static_cast<f32>(lightIndex);
    fc.shadow[3] = static_cast<f32>(cascadeCount);
    for (u32 i = 0; i < 4u; ++i) {
        std::memcpy(fc.cascade[i], cascadeMat_[i].m, sizeof(fc.cascade[i]));
        std::memcpy(fc.cascadeParams[i], cascadeParams_[i], sizeof(fc.cascadeParams[i]));
    }
    u32 lightCount = 0;
    if (frame.lights != nullptr) {
        lightCount = frame.lights->count < renderer::kMaxLights ? frame.lights->count
                                                               : renderer::kMaxLights;
        for (u32 i = 0; i < lightCount; ++i) {
            const renderer::Light &l = frame.lights->lights[i];
            GpuLightData &dst = fc.lights[i];
            dst.typePos[0] = static_cast<f32>(static_cast<u32>(l.type));
            dst.typePos[1] = l.position.x;
            dst.typePos[2] = l.position.y;
            dst.typePos[3] = l.position.z;
            dst.dirRange[0] = l.direction.x;
            dst.dirRange[1] = l.direction.y;
            dst.dirRange[2] = l.direction.z;
            dst.dirRange[3] = l.range;
            dst.colorIntensity[0] = l.color.x;
            dst.colorIntensity[1] = l.color.y;
            dst.colorIntensity[2] = l.color.z;
            dst.colorIntensity[3] = l.intensity;
            dst.spot[0] = l.innerCos;
            dst.spot[1] = l.outerCos;
            dst.spot[2] = 0.0f;
            dst.spot[3] = 0.0f;
        }
    }
    fc.lightCount[0] = static_cast<f32>(lightCount);
    std::memcpy(frameUBOMapped_, &fc, sizeof(fc));

    if (cascadeCount > 0u && shadowImage_ != VK_NULL_HANDLE) {
        for (u32 cascade = 0; cascade < cascadeCount && cascade < kShadowLayers; ++cascade) {
            VkClearValue clear{};
            clear.depthStencil.depth = 1.0f;
            clear.depthStencil.stencil = 0;
            VkRenderPassBeginInfo rbi{};
            rbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            rbi.renderPass = shadowRP_;
            rbi.framebuffer = shadowFB_[cascade];
            rbi.renderArea.offset.x = 0;
            rbi.renderArea.offset.y = 0;
            rbi.renderArea.extent.width = shadowRes_;
            rbi.renderArea.extent.height = shadowRes_;
            rbi.clearValueCount = 1;
            rbi.pClearValues = &clear;
            api_.CmdBeginRenderPass(cmd_, &rbi, VK_SUBPASS_CONTENTS_INLINE);
            VkViewport vp{};
            vp.width = static_cast<f32>(shadowRes_);
            vp.height = static_cast<f32>(shadowRes_);
            vp.minDepth = 0.0f;
            vp.maxDepth = 1.0f;
            VkRect2D sc{};
            sc.extent.width = shadowRes_;
            sc.extent.height = shadowRes_;
            api_.CmdSetViewport(cmd_, 0, 1, &vp);
            api_.CmdSetScissor(cmd_, 0, 1, &sc);
            api_.CmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipeline_);
            VkDeviceSize vbOffset = 0;
            api_.CmdBindVertexBuffers(cmd_, 0, 1, &vertexBuffer_, &vbOffset);
            api_.CmdBindIndexBuffer(cmd_, indexBuffer_, 0, VK_INDEX_TYPE_UINT32);
            for (u32 ci = 0; ci < frame.count; ++ci) {
                const renderer::RenderCommand &command = frame.commands[ci];
                if (static_cast<renderer::CommandType>(command.type) !=
                    renderer::CommandType::DrawIndexed) {
                    continue;
                }
                if (command.mesh >= renderer::kMeshCount || command.indexCount == 0u) {
                    continue;
                }
                if (frame.geometry->meshes[command.mesh].indexCount == 0u) {
                    continue;
                }
                const u32 instanceCount =
                    (command.instanceCount > 1u && command.instances != nullptr)
                        ? command.instanceCount
                        : 1u;
                for (u32 inst = 0u; inst < instanceCount; ++inst) {
                    const f32 *srcModel =
                        instanceCount > 1u ? command.instances[inst].model : command.model;
                    Mat4 model{};
                    std::memcpy(model.m, srcModel, sizeof(model.m));
                    const Mat4 mvp = multiply(cascadeMat_[cascade], model);
                    api_.CmdPushConstants(cmd_, shadowPipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT,
                                          0, sizeof(mvp.m), mvp.m);
                    api_.CmdDrawIndexed(cmd_, command.indexCount, 1, command.firstIndex,
                                        static_cast<i32>(command.firstVertex), 0);
                }
            }
            api_.CmdEndRenderPass(cmd_);
        }
    }

    f32 sky[4];
    clearColorFor(frame.skyColor, frame.exposure, frame.debugView, sky);
    VkClearValue clears[2]{};
    clears[0].color.float32[0] = sky[0];
    clears[0].color.float32[1] = sky[1];
    clears[0].color.float32[2] = sky[2];
    clears[0].color.float32[3] = 1.0f;
    clears[1].depthStencil.depth = 1.0f;
    clears[1].depthStencil.stencil = 0;
    VkRenderPassBeginInfo rbi{};
    rbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rbi.renderPass = sceneRP_;
    rbi.framebuffer = sceneFB_;
    rbi.renderArea.offset.x = 0;
    rbi.renderArea.offset.y = 0;
    rbi.renderArea.extent.width = renderWidth_;
    rbi.renderArea.extent.height = renderHeight_;
    rbi.clearValueCount = 2;
    rbi.pClearValues = clears;
    api_.CmdBeginRenderPass(cmd_, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{};
    vp.width = static_cast<f32>(renderWidth_);
    vp.height = static_cast<f32>(renderHeight_);
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    VkRect2D sc{};
    sc.extent.width = renderWidth_;
    sc.extent.height = renderHeight_;
    api_.CmdSetViewport(cmd_, 0, 1, &vp);
    api_.CmdSetScissor(cmd_, 0, 1, &sc);
    api_.CmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, mainPipeline_);
    VkDeviceSize vbOffset = 0;
    api_.CmdBindVertexBuffers(cmd_, 0, 1, &vertexBuffer_, &vbOffset);
    api_.CmdBindIndexBuffer(cmd_, indexBuffer_, 0, VK_INDEX_TYPE_UINT32);

    const bool normalMapsEnabled = [] {
        const char *value = std::getenv("APEX_NORMALMAP");
        return value == nullptr || std::atoi(value) != 0;
    }();
    u32 drawIndex = 0;
    for (u32 ci = 0; ci < frame.count && drawIndex < kMaxDraws; ++ci) {
        const renderer::RenderCommand &command = frame.commands[ci];
        if (static_cast<renderer::CommandType>(command.type) !=
            renderer::CommandType::DrawIndexed) {
            continue;
        }
        if (command.indexCount == 0u) {
            continue;
        }
        const u32 instanceCount =
            (command.instanceCount > 1u && command.instances != nullptr)
                ? command.instanceCount
                : 1u;
        for (u32 inst = 0u; inst < instanceCount && drawIndex < kMaxDraws; ++inst) {
            const f32 *srcMvp = instanceCount > 1u ? command.instances[inst].mvp : command.mvp;
            const f32 *srcModel =
                instanceCount > 1u ? command.instances[inst].model : command.model;
            DrawConstants *c = reinterpret_cast<DrawConstants *>(
                static_cast<u8 *>(drawUBOMapped_) + static_cast<usize>(drawIndex) * drawStride_);
            std::memset(c, 0, sizeof(DrawConstants));
            std::memcpy(c->mvp, srcMvp, sizeof(c->mvp));
            std::memcpy(c->model, srcModel, sizeof(c->model));
            c->baseColor[0] = decodeSrgbByte((command.color >> 16) & 0xFFu);
            c->baseColor[1] = decodeSrgbByte((command.color >> 8) & 0xFFu);
            c->baseColor[2] = decodeSrgbByte(command.color & 0xFFu);
            c->baseColor[3] = 1.0f;
            const renderer::TextureId texId = static_cast<renderer::TextureId>(command.texture);
            const f32 normalStrength =
                normalMapsEnabled ? renderer::materialNormalStrength(texId) : 0.0f;
            c->material[0] = command.roughness;
            c->material[1] = command.metallic;
            c->material[2] = normalStrength;
            c->material[3] = std::pow(2.0f, renderer::materialMipBias(texId));
            c->emissive[0] = command.emissiveR * command.emissiveIntensity;
            c->emissive[1] = command.emissiveG * command.emissiveIntensity;
            c->emissive[2] = command.emissiveB * command.emissiveIntensity;
            c->emissive[3] =
                (normalStrength > 0.0f && normalView_ != VK_NULL_HANDLE) ? 1.0f : 0.0f;
            c->uv[0] = command.uvScaleX;
            c->uv[1] = command.uvScaleY;
            c->uv[2] = command.uvMeters > 0.01f ? command.uvMeters : 1.0f;
            c->uv[3] = static_cast<f32>(command.texture);
            c->misc[0] = static_cast<f32>(frame.debugView);
            c->misc[1] = frame.exposure;
            c->misc[2] = static_cast<f32>(command.flags);
            c->misc[3] = 0.0f;
            c->alpha[0] = static_cast<f32>(command.alphaMode);
            c->alpha[1] = command.alphaCutoff;
            c->alpha[2] = command.opacity;
            c->alpha[3] = (command.flags & renderer::kRenderDoubleSided) != 0u ? 1.0f : 0.0f;
            c->preset[0] = static_cast<f32>(command.preset);
            c->preset[1] = command.animTime;
            const u32 offsets[2] = {
                static_cast<u32>(static_cast<usize>(drawIndex) * drawStride_), 0u};
            api_.CmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0,
                                       1, &descriptorSet_, 2, offsets);
            api_.CmdDrawIndexed(cmd_, command.indexCount, 1, command.firstIndex,
                                static_cast<i32>(command.firstVertex), 0);
            ++stats_.drawCalls;
            stats_.triangles += command.indexCount / 3u;
            ++drawIndex;
        }
    }
    api_.CmdEndRenderPass(cmd_);

    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.mipLevel = 0;
    region.imageSubresource.baseArrayLayer = 0;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = renderWidth_;
    region.imageExtent.height = renderHeight_;
    region.imageExtent.depth = 1;
    api_.CmdCopyImageToBuffer(cmd_, colorImage_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              readbackBuffer_, 1, &region);
    if (api_.EndCommandBuffer(cmd_) != VK_SUCCESS) {
        return false;
    }
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    const VkResult submit = api_.QueueSubmit(queue_, 1, &si, frameFence_);
    if (submit != VK_SUCCESS) {
        if (submit == VK_ERROR_DEVICE_LOST) {
            destroy();
        }
        return false;
    }
    wait = api_.WaitForFences(device_, 1, &frameFence_, VK_TRUE, UINT64_MAX);
    if (wait != VK_SUCCESS) {
        if (wait == VK_ERROR_DEVICE_LOST) {
            destroy();
        }
        return false;
    }
    const u32 *src = static_cast<const u32 *>(readbackMapped_);
    u32 *dst = frame.target;
    const usize pixels = static_cast<usize>(renderWidth_) * renderHeight_;
    for (usize i = 0; i < pixels; ++i) {
        dst[i] = src[i] & 0x00FFFFFFu;
    }
    lastTarget_ = frame.target;
    ++stats_.frames;
    stats_.pixels += static_cast<u64>(renderWidth_) * renderHeight_;
    stats_.width = renderWidth_;
    stats_.height = renderHeight_;
    return true;
}

bool VulkanBackend::present() noexcept
{
    if (!initialized_) {
        return true;
    }
    if (offscreen_) {
#if defined(__linux__) && !defined(__APPLE__)
        // Vulkan renders offscreen on Wayland; the native window still owns
        // the SHM surface, so hand the finished back buffer to it.
        if (platform::waylandActive() && nativeWindow_ != nullptr) {
            platform::presentNativeWindow(nativeWindow_);
        }
#endif
        return true;
    }
    if (swapchain_ == VK_NULL_HANDLE || lastTarget_ == nullptr) {
        return true;
    }
#if !defined(_WIN32)
    if (ownsX11Window_) {
        platform::x11Pump();
    }
#endif
    if (presentImage_ == VK_NULL_HANDLE || presentStagingMapped_ == nullptr) {
        return true;
    }
    const u32 *src = lastTarget_;
    u32 *dst = static_cast<u32 *>(presentStagingMapped_);
    const usize pixels = static_cast<usize>(renderWidth_) * renderHeight_;
    for (usize i = 0; i < pixels; ++i) {
        dst[i] = 0xFF000000u | (src[i] & 0x00FFFFFFu);
    }
    u32 imageIndex = 0;
    const VkResult acquired = api_.AcquireNextImageKHR(device_, swapchain_, UINT64_MAX,
                                                       imageAvailable_, VK_NULL_HANDLE,
                                                       &imageIndex);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR || acquired == VK_SUBOPTIMAL_KHR) {
        return recreateSwapchain();
    }
    if (acquired != VK_SUCCESS) {
        return false;
    }
    if (imageIndex >= swapImageCount_) {
        return false;
    }
    if (api_.ResetCommandPool(device_, cmdPool_, 0) != VK_SUCCESS) {
        return false;
    }
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (api_.BeginCommandBuffer(cmd_, &bi) != VK_SUCCESS) {
        return false;
    }
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = presentImage_;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;
    api_.CmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                            &barrier);
    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.mipLevel = 0;
    region.imageSubresource.baseArrayLayer = 0;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = renderWidth_;
    region.imageExtent.height = renderHeight_;
    region.imageExtent.depth = 1;
    api_.CmdCopyBufferToImage(cmd_, presentStaging_, presentImage_,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    api_.CmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                            &barrier);

    VkImageMemoryBarrier swapBarrier{};
    swapBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    swapBarrier.srcAccessMask = 0;
    swapBarrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    swapBarrier.oldLayout = swapLayouts_[imageIndex];
    swapBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    swapBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    swapBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    swapBarrier.image = swapImages_[imageIndex];
    swapBarrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    swapBarrier.subresourceRange.baseMipLevel = 0;
    swapBarrier.subresourceRange.levelCount = 1;
    swapBarrier.subresourceRange.baseArrayLayer = 0;
    swapBarrier.subresourceRange.layerCount = 1;
    api_.CmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                            &swapBarrier);
    VkImageBlit blit{};
    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    blit.srcSubresource.mipLevel = 0;
    blit.srcSubresource.baseArrayLayer = 0;
    blit.srcSubresource.layerCount = 1;
    blit.srcOffsets[0].x = 0;
    blit.srcOffsets[0].y = 0;
    blit.srcOffsets[0].z = 0;
    blit.srcOffsets[1].x = static_cast<i32>(renderWidth_);
    blit.srcOffsets[1].y = static_cast<i32>(renderHeight_);
    blit.srcOffsets[1].z = 1;
    blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    blit.dstSubresource.mipLevel = 0;
    blit.dstSubresource.baseArrayLayer = 0;
    blit.dstSubresource.layerCount = 1;
    blit.dstOffsets[0].x = 0;
    blit.dstOffsets[0].y = 0;
    blit.dstOffsets[0].z = 0;
    blit.dstOffsets[1].x = static_cast<i32>(swapExtent_.width);
    blit.dstOffsets[1].y = static_cast<i32>(swapExtent_.height);
    blit.dstOffsets[1].z = 1;
    api_.CmdBlitImage(cmd_, presentImage_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      swapImages_[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                      VK_FILTER_LINEAR);
    swapBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    swapBarrier.dstAccessMask = 0;
    swapBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    swapBarrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    api_.CmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1,
                            &swapBarrier);
    if (api_.EndCommandBuffer(cmd_) != VK_SUCCESS) {
        return false;
    }
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &imageAvailable_;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &renderFinished_;
    if (api_.QueueSubmit(queue_, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) {
        return false;
    }
    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &renderFinished_;
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &imageIndex;
    const VkResult presented = api_.QueuePresentKHR(queue_, &pi);
    api_.QueueWaitIdle(queue_);
    swapLayouts_[imageIndex] = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR) {
        return recreateSwapchain();
    }
    return presented == VK_SUCCESS;
}

bool VulkanBackend::resize(u32 width, u32 height) noexcept
{
    if (!initialized_) {
        return false;
    }
    if (width == 0 || height == 0) {
        return true;
    }
    if (offscreen_ || swapchain_ == VK_NULL_HANDLE) {
        clientWidth_ = width;
        clientHeight_ = height;
        return true;
    }
    if (width == clientWidth_ && height == clientHeight_) {
        return true;
    }
    clientWidth_ = width;
    clientHeight_ = height;
    if (api_.DeviceWaitIdle(device_) != VK_SUCCESS) {
        return false;
    }
    destroySwapchain();
    if (!createSwapchain()) {
        return false;
    }
    ++stats_.resizes;
    return true;
}

VulkanBackend g_vulkanBackend;

bool vulkanCreate(void *nativeWindow, u32 width, u32 height) noexcept
{
    return g_vulkanBackend.create(nativeWindow, width, height);
}

bool vulkanExecute(const GpuFrame &frame) noexcept
{
    return g_vulkanBackend.execute(frame);
}

bool vulkanPresent() noexcept
{
    return g_vulkanBackend.present();
}

bool vulkanResize(u32 width, u32 height) noexcept
{
    return g_vulkanBackend.resize(width, height);
}

void vulkanDestroy() noexcept
{
    g_vulkanBackend.destroy();
}

void vulkanStats(GpuStats &out) noexcept
{
    g_vulkanBackend.stats(out);
}

const GpuBackend *vulkanBackend() noexcept
{
    static const GpuBackend backend{"Vulkan", vulkanCreate, vulkanExecute, vulkanPresent,
                                    vulkanResize, vulkanDestroy, vulkanStats};
    return &backend;
}

} // namespace

} // namespace apex::backend

#endif

#if defined(__APPLE__)

namespace apex::platform {
void *cocoaActiveMetalLayer() noexcept;
void cocoaSetMetalLayerSize(u32 width, u32 height) noexcept;
} // namespace apex::platform

namespace apex::backend {

namespace {

constexpr u32 kMetalShadowLayers = 4u;

const char *kMetalShaderSource = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct DrawConstants {
    float4x4 mvp;
    float4x4 model;
    float4 baseColor;
    float4 material;
    float4 emissive;
    float4 uv;
    float4 misc;
    float4 alpha;
    float4 preset;
};

struct GpuLight {
    float4 typePos;
    float4 dirRange;
    float4 colorIntensity;
    float4 spot;
};

struct FrameConstants {
    float4 cameraPos;
    float4 cameraFwd;
    float4 sky;
    float4 shadow;
    float4x4 cascade[4];
    float4 cascadeParams[4];
    GpuLight lights[16];
    float4 lightCount;
};

struct VertexIn {
    float3 position [[attribute(0)]];
    float3 normal [[attribute(1)]];
    float2 uv [[attribute(2)]];
    float3 tangent [[attribute(3)]];
    float tangentSign [[attribute(4)]];
};

struct VertexOut {
    float4 position [[position]];
    float3 worldPos;
    float3 normal;
    float3 tangent;
    float3 localRot;
    float2 uv;
    float tangentSign;
};

vertex VertexOut vsMain(VertexIn i [[stage_in]], constant DrawConstants &draw [[buffer(0)]])
{
    VertexOut o;
    float4 clip = draw.mvp * float4(i.position, 1.0);
    o.position = float4(clip.x, clip.y, clip.z * 0.5 + clip.w * 0.5, clip.w);
    o.worldPos = (draw.model * float4(i.position, 1.0)).xyz;
    float3x3 m3 = float3x3(draw.model[0].xyz, draw.model[1].xyz, draw.model[2].xyz);
    float3 wn = m3 * i.normal;
    float nl = length(wn);
    o.normal = float3(0.0, 1.0, 0.0);
    if (nl > 1e-6) {
        o.normal = wn / nl;
    }
    float3 wt = m3 * i.tangent;
    float tl = length(wt);
    o.tangent = float3(1.0, 0.0, 0.0);
    if (tl > 1e-6) {
        o.tangent = wt / tl;
    }
    o.localRot = m3 * i.position;
    o.uv = i.uv * float2(draw.uv.x, draw.uv.y);
    o.tangentSign = i.tangentSign;
    return o;
}

struct ShadowVertexIn {
    float3 position [[attribute(0)]];
};

struct ShadowOut {
    float4 position [[position]];
};

vertex ShadowOut vsShadow(ShadowVertexIn i [[stage_in]], constant float4x4 &mvp [[buffer(0)]])
{
    ShadowOut o;
    float4 clip = mvp * float4(i.position, 1.0);
    o.position = float4(clip.x, clip.y, clip.z * 0.5 + 0.5, 1.0);
    return o;
}

float distributionGGX(float nDotH, float alpha2)
{
    float d = nDotH * nDotH * (alpha2 - 1.0) + 1.0;
    return alpha2 / (3.14159265 * d * d + 1e-7);
}

float geometrySmith(float nDotV, float nDotL, float alpha)
{
    float a2 = alpha * alpha;
    float gv = 2.0 * nDotV / (nDotV + sqrt(a2 + (1.0 - a2) * nDotV * nDotV) + 1e-7);
    float gl = 2.0 * nDotL / (nDotL + sqrt(a2 + (1.0 - a2) * nDotL * nDotL) + 1e-7);
    return gv * gl;
}

float fresnelSchlick(float cosTheta, float f0)
{
    float c = 1.0 - clamp(cosTheta, 0.0, 1.0);
    float c2 = c * c;
    return f0 + (1.0 - f0) * c2 * c2 * c;
}

float shadowVisibility(float3 p, float3 gn, float3 l,
                       constant FrameConstants &frame,
                       texture2d_array<float> shadowMap,
                       sampler shadowSamp)
{
    int count = (int)(frame.shadow.w + 0.5);
    if (count <= 0) {
        return 1.0;
    }
    float nDotL = dot(gn, l);
    if (nDotL <= 0.0) {
        return 1.0;
    }
    float viewDepth = dot(p - frame.cameraPos.xyz, frame.cameraFwd.xyz);
    if (viewDepth < 0.0) {
        return 1.0;
    }
    int ci = 0;
    while (ci + 1 < count && viewDepth > frame.cascadeParams[ci].z) {
        ++ci;
    }
    if (viewDepth > frame.cascadeParams[ci].z) {
        return 1.0;
    }
    float ndl = clamp(nDotL, 0.05, 1.0);
    float sinTheta = sqrt(max(0.0, 1.0 - ndl * ndl));
    float tanTheta = sinTheta / ndl;
    float texel = frame.cascadeParams[ci].x;
    float zRange = frame.cascadeParams[ci].y;
    float normalOffset = texel * (1.0 + 0.5 * (1.0 - ndl));
    float biasWorld = texel * clamp(0.35 + 0.75 * tanTheta, 0.35, 3.0);
    float4 clip = frame.cascade[ci] * float4(p + gn * normalOffset, 1.0);
    float u = clip.x * 0.5 + 0.5;
    float v = 0.5 - clip.y * 0.5;
    if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) {
        return 1.0;
    }
    float receiver = clip.z * 0.5 + 0.5 - biasWorld / zRange;
    if (receiver <= 0.0) {
        return 1.0;
    }
    int res = (int)(frame.shadow.x + 0.5);
    int cx = (int)(u * (float)res);
    int cy = (int)(v * (float)res);
    int radius = frame.shadow.y >= 4.5 ? 2 : 1;
    int x0 = max(cx - radius, 0);
    int y0 = max(cy - radius, 0);
    int x1 = min(cx + radius, res - 1);
    int y1 = min(cy + radius, res - 1);
    if (x0 > x1 || y0 > y1) {
        return 1.0;
    }
    float invRes = 1.0 / (float)res;
    uint lit = 0;
    uint total = 0;
    for (int yy = y0; yy <= y1; ++yy) {
        for (int xx = x0; xx <= x1; ++xx) {
            float su = ((float)xx + 0.5) * invRes;
            float sv = ((float)yy + 0.5) * invRes;
            float d = shadowMap.sample(shadowSamp, float2(su, sv), uint(ci)).r;
            lit += receiver <= d ? 1u : 0u;
            ++total;
        }
    }
    return (float)lit / (float)total;
}

float3 addLight(float3 n, float3 V, float nDotV, float alpha, float alpha2,
                float3 f0, float3 diffuse, float3 l, float3 lc)
{
    float nDotL = dot(n, l);
    if (nDotL <= 0.0) {
        return float3(0.0);
    }
    float3 h = l + V;
    float hLen2 = dot(h, h);
    if (hLen2 < 1e-8) {
        return float3(0.0);
    }
    h = h * rsqrt(hLen2);
    float nDotH = clamp(dot(n, h), 0.0, 1.0);
    float vDotH = clamp(dot(V, h), 0.0, 1.0);
    float D = distributionGGX(nDotH, alpha2);
    float G = geometrySmith(nDotV, nDotL, alpha);
    float k = D * G / (4.0 * nDotV * nDotL + 1e-6);
    float3 f = float3(fresnelSchlick(vDotH, f0.x), fresnelSchlick(vDotH, f0.y),
                      fresnelSchlick(vDotH, f0.z));
    return (diffuse * (1.0 / 3.14159265) + f * k) * lc * nDotL;
}

float3 encodeSrgb(float3 c)
{
    c = clamp(c, float3(0.0), float3(1.0));
    float3 lo = c * 12.92;
    float3 hi = float3(1.055) * pow(c, float3(1.0 / 2.4)) - float3(0.055);
    return lo + (hi - lo) * step(float3(0.0031308), c);
}

float3 acesToneMap(float3 x)
{
    x = max(x, float3(0.0));
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14),
                 float3(0.0), float3(1.0));
}

fragment float4 psMain(VertexOut in [[stage_in]],
                       bool frontFacing [[front_facing]],
                       constant DrawConstants &draw [[buffer(0)]],
                       constant FrameConstants &frame [[buffer(1)]],
                       texture2d_array<float> atlasTex [[texture(0)]],
                       texture2d_array<float> shadowMap [[texture(1)]],
                       texture2d_array<float> normalAtlas [[texture(2)]],
                       sampler samp [[sampler(0)]],
                       sampler shadowSamp [[sampler(1)]])
{
    float3 gn = normalize(in.normal);
    if (draw.alpha.w > 0.5 && !frontFacing) {
        gn = -gn;
    }
    float3 dnx = dfdx(in.normal);
    float3 dny = dfdy(in.normal);
    bool flat = max(length(dnx), length(dny)) < 1e-3;
    float2 uv = in.uv;
    bool keepUv = (((int)(draw.misc.z + 0.5)) & 2) != 0;
    if (flat && !keepUv) {
        float3 an = abs(gn);
        float invMeters = 1.0 / max(draw.uv.z, 0.01);
        if (an.x >= an.y && an.x >= an.z) {
            uv = float2(in.localRot.z, in.localRot.y) * invMeters;
        } else if (an.y >= an.z) {
            uv = float2(in.localRot.x, in.localRot.z) * invMeters;
        } else {
            uv = float2(in.localRot.x, in.localRot.y) * invMeters;
        }
    }

    float mipScale = draw.material.w;
    float2 dx = dfdx(uv) * mipScale;
    float2 dy = dfdy(uv) * mipScale;
    uint slice = uint(draw.uv.w + 0.5);
    float2 uvSample = uv;
    float2 uvNormal = uv;
    if (draw.preset.x > 1.5 && draw.preset.x < 2.5) {
        uvSample += float2(draw.preset.y * 0.05, draw.preset.y * 0.08);
        uvNormal += float2(-draw.preset.y * 0.11, draw.preset.y * 0.04);
    }
    float4 tex = atlasTex.sample(samp, uvSample, slice, gradient2d(dx, dy));
    float3 albedo = draw.baseColor.rgb * tex.rgb;
    if (draw.preset.x > 0.5 && draw.preset.x < 1.5) {
        float variation = 0.85 + 0.30 * (0.5 + 0.5 * sin(in.worldPos.x * 3.1 + in.worldPos.y * 2.3 + in.worldPos.z * 1.7));
        albedo *= variation;
    }
    float texAlpha = tex.a * draw.alpha.z;
    if (draw.alpha.x > 0.5 && draw.alpha.x < 1.5 && texAlpha < draw.alpha.y) {
        discard_fragment();
    }
    float outAlpha = draw.alpha.x > 1.5 ? texAlpha : 1.0;
    float metallic = clamp(draw.material.y, 0.0, 1.0);
    float rough = clamp(draw.material.x, 0.045, 1.0);
    int debugView = (int)(draw.misc.x + 0.5);
    float exposure = draw.misc.y;

    if (debugView == 3) {
        return float4(encodeSrgb(albedo * exposure), 1.0);
    }
    if (debugView == 6) {
        return float4(encodeSrgb(float3(rough, rough, rough) * exposure), 1.0);
    }

    float3 n = gn;
    if (draw.emissive.w > 0.5) {
        float4 nm = normalAtlas.sample(samp, uvNormal, slice, gradient2d(dx, dy));
        float3 mrgb = nm.rgb;
        float3 t = normalize(in.tangent);
        t = t - n * dot(t, n);
        float tl = length(t);
        if (tl < 1e-5) {
            float ax = abs(n.y) < 0.9 ? 0.0 : 1.0;
            float ay = abs(n.y) < 0.9 ? 1.0 : 0.0;
            t = float3(ay * n.z, -ax * n.z, ax * n.y - ay * n.x);
            tl = length(t);
        }
        if (tl > 1e-6) {
            t = t / tl;
        } else {
            t = float3(0.0);
        }
        float sign = in.tangentSign >= 0.0 ? 1.0 : -1.0;
        float3 b = cross(n, t) * sign;
        mrgb.x *= draw.material.z;
        mrgb.y *= draw.material.z;
        float3 mn = t * mrgb.x + b * mrgb.y + n * mrgb.z;
        float ml = length(mn);
        if (ml > 1e-6) {
            n = mn / ml;
        }
    }

    if (debugView == 4) {
        return float4(encodeSrgb((n * 0.5 + 0.5) * exposure), 1.0);
    }

    float alpha = rough * rough;
    float alpha2 = alpha * alpha;
    float3 f0 = float3(0.04) + (albedo - float3(0.04)) * metallic;
    float3 diffuse = albedo * (1.0 - metallic);
    float3 V = normalize(frame.cameraPos.xyz - in.worldPos);
    float nDotV = max(dot(n, V), 1e-4);
    float3 Lo = float3(0.0, 0.0, 0.0);

    int lightCount = (int)(frame.lightCount.x + 0.5);
    if (lightCount > 0) {
        int shadowLight = (int)(frame.shadow.z + 0.5);
        for (int li = 0; li < lightCount && li < 16; ++li) {
            GpuLight L = frame.lights[li];
            int type = (int)(L.typePos.x + 0.5);
            float3 lc = L.colorIntensity.rgb * L.colorIntensity.w;
            float3 l = float3(0.0, 1.0, 0.0);
            if (type == 0) {
                l = -L.dirRange.xyz;
                if (li == shadowLight && frame.shadow.w > 0.5) {
                    float vis = shadowVisibility(in.worldPos, gn, l, frame, shadowMap, shadowSamp);
                    if (vis <= 0.0) {
                        continue;
                    }
                    lc = lc * vis;
                }
            } else {
                float3 to = L.typePos.yzw - in.worldPos;
                float d2 = dot(to, to);
                if (d2 < 1e-8) {
                    continue;
                }
                float dist = sqrt(d2);
                float range = L.dirRange.w;
                if (dist >= range) {
                    continue;
                }
                float ratio = dist / range;
                float r2 = ratio * ratio;
                float win = 1.0 - r2 * r2;
                float att = (win > 0.0 ? win * win : 0.0) / (d2 > 0.01 ? d2 : 0.01);
                l = to / dist;
                if (type == 2) {
                    float cosA = -dot(L.dirRange.xyz, l);
                    float denom = L.spot.x - L.spot.y;
                    float t = denom > 1e-5 ? clamp((cosA - L.spot.y) / denom, 0.0, 1.0)
                                           : (cosA >= L.spot.x ? 1.0 : 0.0);
                    float cone = t * t * (3.0 - 2.0 * t);
                    if (cone <= 0.0) {
                        continue;
                    }
                    lc = lc * (att * cone);
                } else {
                    lc = lc * att;
                }
            }
            Lo = Lo + addLight(n, V, nDotV, alpha, alpha2, f0, diffuse, l, lc);
        }
    } else {
        float3 l = normalize(float3(0.40, 0.82, 0.41));
        Lo = Lo + addLight(n, V, nDotV, alpha, alpha2, f0, diffuse, l,
                           float3(2.2, 2.134, 2.046));
    }

    float3 skyAmb = float3(0.30, 0.33, 0.38);
    float3 groundAmb = float3(0.09, 0.08, 0.07);
    float up = clamp(0.5 + 0.5 * n.y, 0.0, 1.0);
    float3 hemi = groundAmb + (skyAmb - groundAmb) * up;
    float ao = 0.55 + 0.45 * up;
    float ambSpec = (1.0 - 0.55 * rough) * ao;
    float3 color = Lo + diffuse * hemi * ao + f0 * hemi * ambSpec + draw.emissive.rgb;

    if (debugView <= 2) {
        float viewDepth = dot(in.worldPos - frame.cameraPos.xyz, frame.cameraFwd.xyz);
        float fog = frame.cameraFwd.w > 0.5 ? 0.0 : clamp((viewDepth - 70.0) * (1.0 / 130.0), 0.0, 0.85);
        color = color + (frame.sky.rgb - color) * fog;
    }
    if (debugView == 1) {
        return float4(encodeSrgb(color * exposure), outAlpha);
    }
    return float4(encodeSrgb(acesToneMap(color * exposure)), outAlpha);
}

struct PresentOut {
    float4 position [[position]];
    float2 uv;
};

vertex PresentOut vsPresent(uint vid [[vertex_id]])
{
    float2 p = float2(vid == 1 ? 3.0 : -1.0, vid == 2 ? 3.0 : -1.0);
    PresentOut o;
    o.position = float4(p, 0.0, 1.0);
    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}

fragment float4 psPresent(PresentOut in [[stage_in]],
                          texture2d<float> presentTex [[texture(0)]],
                          sampler samp [[sampler(0)]])
{
    float3 c = presentTex.sample(samp, in.uv).rgb;
    return float4(c, 1.0);
}
)MSL";

const char *metalErrorText(NSError *error) noexcept
{
    if (error == nil) {
        return "(no message)";
    }
    NSString *message = error.localizedDescription;
    if (message == nil) {
        return "(no message)";
    }
    const char *text = [message UTF8String];
    return text != nullptr ? text : "(no message)";
}

class MetalBackend {
public:
    bool create(void *nativeWindow, u32 width, u32 height) noexcept;
    bool execute(const GpuFrame &frame) noexcept;
    bool present() noexcept;
    bool resize(u32 width, u32 height) noexcept;
    void destroy() noexcept;
    void stats(GpuStats &out) const noexcept;

private:
    bool initDevice(u32 width, u32 height) noexcept;
    void releaseAll() noexcept;
    bool recreateDevice() noexcept;
    bool createSamplers() noexcept;
    bool createPipelines() noexcept;
    bool createSizeResources(u32 width, u32 height) noexcept;
    void destroySizeResources() noexcept;
    bool ensureShadowMap(u32 resolution) noexcept;
    void destroyShadowMap() noexcept;
    bool uploadAtlas(const renderer::LinearAtlas *atlas) noexcept;
    void destroyAtlas() noexcept;
    bool ensureGeometryBuffers(const renderer::Geometry &geometry) noexcept;
    void destroyGeometryBuffers() noexcept;
    void buildCascades(const GpuFrame &frame, u32 &outCount, u32 &outPcf,
                       u32 &outLightIndex) noexcept;

    __strong id<MTLDevice> device_ = nil;
    __strong id<MTLCommandQueue> queue_ = nil;
    __strong CAMetalLayer *layer_ = nil;
    __strong id<MTLRenderPipelineState> mainPipeline_ = nil;
    __strong id<MTLRenderPipelineState> shadowPipeline_ = nil;
    __strong id<MTLRenderPipelineState> presentPipeline_ = nil;
    __strong id<MTLDepthStencilState> depthState_ = nil;
    __strong id<MTLSamplerState> sampler_ = nil;
    __strong id<MTLSamplerState> shadowSampler_ = nil;
    __strong id<MTLSamplerState> blitSampler_ = nil;
    __strong MTLVertexDescriptor * mainVertexDesc_ = nil;
    __strong MTLVertexDescriptor * shadowVertexDesc_ = nil;

    __strong id<MTLTexture> sceneColor_ = nil;
    __strong id<MTLTexture> sceneDepth_ = nil;
    __strong id<MTLTexture> presentTexture_ = nil;
    __strong id<MTLBuffer> readbackBuffer_ = nil;
    __strong id<MTLTexture> shadowTexture_ = nil;
    u32 shadowRes_ = 0;

    __strong id<MTLTexture> atlasTexture_ = nil;
    __strong id<MTLTexture> normalTexture_ = nil;
    __strong id<MTLBuffer> atlasStaging_ = nil;
    const renderer::LinearAtlas *lastAtlas_ = nullptr;
    bool atlasDirty_ = true;
    bool atlasUploadPending_ = false;
    bool atlasUploadNormal_ = false;

    __strong id<MTLBuffer> vertexBuffer_ = nil;
    __strong id<MTLBuffer> indexBuffer_ = nil;
    u32 vertexCapacity_ = 0;
    u32 indexCapacity_ = 0;

    u32 renderWidth_ = 0;
    u32 renderHeight_ = 0;
    u32 clientWidth_ = 0;
    u32 clientHeight_ = 0;
    u32 *lastTarget_ = nullptr;
    bool initialized_ = false;
    bool offscreen_ = false;

    u32 frameCounter_ = 0;
    u32 lostFrame_ = 0;
    bool lostFail_ = false;
    u32 resizeFrame_ = 0;
    u32 resizeBackFrame_ = 0;
    u32 resizeRestoreW_ = 0;
    u32 resizeRestoreH_ = 0;
    Mat4 cascadeMat_[4]{};
    f32 cascadeParams_[4][4]{};
    GpuStats stats_{};
};

bool MetalBackend::initDevice(u32 width, u32 height) noexcept
{
    @autoreleasepool {
        device_ = MTLCreateSystemDefaultDevice();
        if (device_ == nil) {
            std::fprintf(stderr, "[Metal] no Metal device\n");
            return false;
        }
        queue_ = [device_ newCommandQueue];
        if (queue_ == nil) {
            std::fprintf(stderr, "[Metal] command queue creation failed\n");
            return false;
        }
        if (layer_ != nil) {
            layer_.device = device_;
            layer_.pixelFormat = MTLPixelFormatBGRA8Unorm;
            layer_.framebufferOnly = YES;
        }
        if (!createSamplers()) {
            std::fprintf(stderr, "[Metal] sampler creation failed\n");
            return false;
        }
        if (!createPipelines()) {
            std::fprintf(stderr, "[Metal] pipeline creation failed\n");
            return false;
        }
        if (!createSizeResources(width, height)) {
            std::fprintf(stderr, "[Metal] render target creation failed\n");
            return false;
        }
        if (!ensureShadowMap(1024u)) {
            std::fprintf(stderr, "[Metal] shadow map creation failed\n");
            return false;
        }
        return true;
    }
}

void MetalBackend::releaseAll() noexcept
{
    destroyGeometryBuffers();
    destroyAtlas();
    destroyShadowMap();
    destroySizeResources();
    presentPipeline_ = nil;
    shadowPipeline_ = nil;
    mainPipeline_ = nil;
    depthState_ = nil;
    sampler_ = nil;
    shadowSampler_ = nil;
    blitSampler_ = nil;
    mainVertexDesc_ = nil;
    shadowVertexDesc_ = nil;
    queue_ = nil;
    device_ = nil;
    layer_ = nil;
    lastTarget_ = nullptr;
}

bool MetalBackend::recreateDevice() noexcept
{
    const u32 rw = renderWidth_;
    const u32 rh = renderHeight_;
    const u32 cw = clientWidth_;
    const u32 ch = clientHeight_;
    const bool off = offscreen_;
    __strong CAMetalLayer *layer = layer_;
    const GpuStats saved = stats_;
    const u32 frameCounter = frameCounter_;
    releaseAll();
    layer_ = layer;
    offscreen_ = off;
    clientWidth_ = cw;
    clientHeight_ = ch;
    if (!initDevice(rw, rh)) {
        releaseAll();
        return false;
    }
    initialized_ = true;
    stats_ = saved;
    stats_.resets += 1u;
    frameCounter_ = frameCounter;
    return true;
}

bool MetalBackend::createSamplers() noexcept
{
    MTLSamplerDescriptor *desc = [[MTLSamplerDescriptor alloc] init];
    desc.minFilter = MTLSamplerMinMagFilterLinear;
    desc.magFilter = MTLSamplerMinMagFilterLinear;
    desc.mipFilter = MTLSamplerMipFilterLinear;
    desc.sAddressMode = MTLSamplerAddressModeRepeat;
    desc.tAddressMode = MTLSamplerAddressModeRepeat;
    desc.rAddressMode = MTLSamplerAddressModeClampToEdge;
    desc.maxAnisotropy = 16;
    desc.lodMinClamp = 0.0f;
    desc.lodMaxClamp = 6.0f;
    sampler_ = [device_ newSamplerStateWithDescriptor:desc];
    if (sampler_ == nil) {
        return false;
    }

    MTLSamplerDescriptor *shadow = [[MTLSamplerDescriptor alloc] init];
    shadow.minFilter = MTLSamplerMinMagFilterNearest;
    shadow.magFilter = MTLSamplerMinMagFilterNearest;
    shadow.mipFilter = MTLSamplerMipFilterNotMipmapped;
    shadow.sAddressMode = MTLSamplerAddressModeClampToEdge;
    shadow.tAddressMode = MTLSamplerAddressModeClampToEdge;
    shadow.rAddressMode = MTLSamplerAddressModeClampToEdge;
    shadow.maxAnisotropy = 1;
    shadow.lodMinClamp = 0.0f;
    shadow.lodMaxClamp = 0.0f;
    shadowSampler_ = [device_ newSamplerStateWithDescriptor:shadow];
    if (shadowSampler_ == nil) {
        return false;
    }

    MTLSamplerDescriptor *blit = [[MTLSamplerDescriptor alloc] init];
    blit.minFilter = MTLSamplerMinMagFilterLinear;
    blit.magFilter = MTLSamplerMinMagFilterLinear;
    blit.mipFilter = MTLSamplerMipFilterNotMipmapped;
    blit.sAddressMode = MTLSamplerAddressModeClampToEdge;
    blit.tAddressMode = MTLSamplerAddressModeClampToEdge;
    blit.rAddressMode = MTLSamplerAddressModeClampToEdge;
    blit.maxAnisotropy = 1;
    blit.lodMinClamp = 0.0f;
    blit.lodMaxClamp = 0.0f;
    blitSampler_ = [device_ newSamplerStateWithDescriptor:blit];
    return blitSampler_ != nil;
}

bool MetalBackend::createPipelines() noexcept
{
    NSError *error = nil;
    NSString *source = [NSString stringWithUTF8String:kMetalShaderSource];
    id<MTLLibrary> library = [device_ newLibraryWithSource:source options:nil error:&error];
    if (library == nil) {
        std::fprintf(stderr, "[Metal] shader compilation failed: %s\n", metalErrorText(error));
        return false;
    }
    id<MTLFunction> vsMain = [library newFunctionWithName:@"vsMain"];
    id<MTLFunction> fsMain = [library newFunctionWithName:@"psMain"];
    id<MTLFunction> vsShadow = [library newFunctionWithName:@"vsShadow"];
    id<MTLFunction> vsPresent = [library newFunctionWithName:@"vsPresent"];
    id<MTLFunction> fsPresent = [library newFunctionWithName:@"psPresent"];
    if (vsMain == nil || fsMain == nil || vsShadow == nil || vsPresent == nil ||
        fsPresent == nil) {
        std::fprintf(stderr, "[Metal] shader function missing\n");
        return false;
    }

    mainVertexDesc_ = [MTLVertexDescriptor vertexDescriptor];
    mainVertexDesc_.attributes[0].format = MTLVertexFormatFloat3;
    mainVertexDesc_.attributes[0].offset = 0;
    mainVertexDesc_.attributes[0].bufferIndex = 1;
    mainVertexDesc_.attributes[1].format = MTLVertexFormatFloat3;
    mainVertexDesc_.attributes[1].offset = 12;
    mainVertexDesc_.attributes[1].bufferIndex = 1;
    mainVertexDesc_.attributes[2].format = MTLVertexFormatFloat2;
    mainVertexDesc_.attributes[2].offset = 24;
    mainVertexDesc_.attributes[2].bufferIndex = 1;
    mainVertexDesc_.attributes[3].format = MTLVertexFormatFloat3;
    mainVertexDesc_.attributes[3].offset = 32;
    mainVertexDesc_.attributes[3].bufferIndex = 1;
    mainVertexDesc_.attributes[4].format = MTLVertexFormatFloat;
    mainVertexDesc_.attributes[4].offset = 44;
    mainVertexDesc_.attributes[4].bufferIndex = 1;
    mainVertexDesc_.layouts[1].stride = sizeof(renderer::Vertex);
    mainVertexDesc_.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
    mainVertexDesc_.layouts[1].stepRate = 1;

    shadowVertexDesc_ = [MTLVertexDescriptor vertexDescriptor];
    shadowVertexDesc_.attributes[0].format = MTLVertexFormatFloat3;
    shadowVertexDesc_.attributes[0].offset = 0;
    shadowVertexDesc_.attributes[0].bufferIndex = 1;
    shadowVertexDesc_.layouts[1].stride = sizeof(renderer::Vertex);
    shadowVertexDesc_.layouts[1].stepFunction = MTLVertexStepFunctionPerVertex;
    shadowVertexDesc_.layouts[1].stepRate = 1;

    MTLRenderPipelineDescriptor *mainDesc = [[MTLRenderPipelineDescriptor alloc] init];
    mainDesc.vertexFunction = vsMain;
    mainDesc.fragmentFunction = fsMain;
    mainDesc.vertexDescriptor = mainVertexDesc_;
    mainDesc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    mainDesc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    mainDesc.rasterSampleCount = 1;
    mainPipeline_ = [device_ newRenderPipelineStateWithDescriptor:mainDesc error:&error];
    if (mainPipeline_ == nil) {
        std::fprintf(stderr, "[Metal] main pipeline failed: %s\n", metalErrorText(error));
        return false;
    }

    MTLRenderPipelineDescriptor *shadowDesc = [[MTLRenderPipelineDescriptor alloc] init];
    shadowDesc.vertexFunction = vsShadow;
    shadowDesc.fragmentFunction = nil;
    shadowDesc.vertexDescriptor = shadowVertexDesc_;
    shadowDesc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    shadowDesc.rasterSampleCount = 1;
    shadowPipeline_ = [device_ newRenderPipelineStateWithDescriptor:shadowDesc error:&error];
    if (shadowPipeline_ == nil) {
        std::fprintf(stderr, "[Metal] shadow pipeline failed: %s\n", metalErrorText(error));
        return false;
    }

    MTLRenderPipelineDescriptor *presentDesc = [[MTLRenderPipelineDescriptor alloc] init];
    presentDesc.vertexFunction = vsPresent;
    presentDesc.fragmentFunction = fsPresent;
    presentDesc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    presentDesc.rasterSampleCount = 1;
    presentPipeline_ = [device_ newRenderPipelineStateWithDescriptor:presentDesc error:&error];
    if (presentPipeline_ == nil) {
        std::fprintf(stderr, "[Metal] present pipeline failed: %s\n", metalErrorText(error));
        return false;
    }

    MTLDepthStencilDescriptor *depthDesc = [[MTLDepthStencilDescriptor alloc] init];
    depthDesc.depthCompareFunction = MTLCompareFunctionLess;
    depthDesc.depthWriteEnabled = YES;
    depthState_ = [device_ newDepthStencilStateWithDescriptor:depthDesc];
    return depthState_ != nil;
}

bool MetalBackend::createSizeResources(u32 width, u32 height) noexcept
{
    destroySizeResources();
    renderWidth_ = width > 0 ? width : 1;
    renderHeight_ = height > 0 ? height : 1;
    const NSUInteger w = renderWidth_;
    const NSUInteger h = renderHeight_;

    MTLTextureDescriptor *colorDesc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                     width:w
                                    height:h
                                 mipmapped:NO];
    colorDesc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    colorDesc.storageMode = MTLStorageModePrivate;
    sceneColor_ = [device_ newTextureWithDescriptor:colorDesc];
    if (sceneColor_ == nil) {
        destroySizeResources();
        return false;
    }

    MTLTextureDescriptor *depthDesc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                     width:w
                                    height:h
                                 mipmapped:NO];
    depthDesc.usage = MTLTextureUsageRenderTarget;
    depthDesc.storageMode = MTLStorageModePrivate;
    sceneDepth_ = [device_ newTextureWithDescriptor:depthDesc];
    if (sceneDepth_ == nil) {
        destroySizeResources();
        return false;
    }

    MTLTextureDescriptor *presentDesc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                     width:w
                                    height:h
                                 mipmapped:NO];
    presentDesc.usage = MTLTextureUsageShaderRead;
    presentTexture_ = [device_ newTextureWithDescriptor:presentDesc];
    if (presentTexture_ == nil) {
        destroySizeResources();
        return false;
    }

    readbackBuffer_ = [device_ newBufferWithLength:static_cast<NSUInteger>(w * h * 4u)
                                           options:MTLResourceStorageModeShared];
    if (readbackBuffer_ == nil) {
        destroySizeResources();
        return false;
    }
    return true;
}

void MetalBackend::destroySizeResources() noexcept
{
    sceneColor_ = nil;
    sceneDepth_ = nil;
    presentTexture_ = nil;
    readbackBuffer_ = nil;
}

bool MetalBackend::ensureShadowMap(u32 resolution) noexcept
{
    u32 res = resolution;
    if (res < 256u) {
        res = 256u;
    }
    if (res > 2048u) {
        res = 2048u;
    }
    if (shadowTexture_ != nil && shadowRes_ == res) {
        return true;
    }
    destroyShadowMap();
    MTLTextureDescriptor *td = [[MTLTextureDescriptor alloc] init];
    td.textureType = MTLTextureType2DArray;
    td.pixelFormat = MTLPixelFormatDepth32Float;
    td.width = res;
    td.height = res;
    td.arrayLength = kMetalShadowLayers;
    td.mipmapLevelCount = 1;
    td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModePrivate;
    shadowTexture_ = [device_ newTextureWithDescriptor:td];
    if (shadowTexture_ == nil) {
        destroyShadowMap();
        return false;
    }
    shadowRes_ = res;
    return true;
}

void MetalBackend::destroyShadowMap() noexcept
{
    shadowTexture_ = nil;
    shadowRes_ = 0;
}

bool MetalBackend::uploadAtlas(const renderer::LinearAtlas *atlas) noexcept
{
    if (atlas == nullptr || atlas->pixels == nullptr) {
        return false;
    }
    if (!atlasDirty_ && lastAtlas_ == atlas && atlasTexture_ != nil) {
        return true;
    }
    destroyAtlas();
    const bool hasNormal = atlas->normalPixels != nullptr;
    u32 levelOffsets[renderer::kAtlasMipCount]{};
    u32 levelSizes[renderer::kAtlasMipCount]{};
    u32 sliceBytes = 0;
    for (u32 level = 0; level < renderer::kAtlasMipCount; ++level) {
        const u32 levelSize = renderer::kTileSize >> level;
        levelSizes[level] = levelSize;
        levelOffsets[level] = sliceBytes;
        sliceBytes += levelSize * levelSize * 4u * static_cast<u32>(sizeof(f32));
    }
    const u32 totalBytes = sliceBytes * renderer::kTextureCount;
    const NSUInteger stagingSize =
        static_cast<NSUInteger>(totalBytes) * (hasNormal ? 2u : 1u);
    atlasStaging_ = [device_ newBufferWithLength:stagingSize
                                        options:MTLResourceStorageModeShared];
    if (atlasStaging_ == nil || [atlasStaging_ contents] == nullptr) {
        destroyAtlas();
        return false;
    }
    u8 *base = static_cast<u8 *>([atlasStaging_ contents]);
    for (u32 slice = 0; slice < renderer::kTextureCount; ++slice) {
        for (u32 level = 0; level < renderer::kAtlasMipCount; ++level) {
            const u32 levelSize = levelSizes[level];
            const u32 atlasSize = renderer::kAtlasSize >> level;
            const usize tileBase = static_cast<usize>((slice / 4u) * levelSize) * atlasSize +
                                   static_cast<usize>(slice % 4u) * levelSize;
            const usize srcOffset = (static_cast<usize>(atlas->levelOffset[level]) + tileBase) * 4u;
            const f32 *src = atlas->pixels + srcOffset;
            u8 *dst = base + static_cast<usize>(slice) * sliceBytes + levelOffsets[level];
            for (u32 y = 0; y < levelSize; ++y) {
                std::memcpy(dst + static_cast<usize>(y) * levelSize * 4u * sizeof(f32),
                            src + static_cast<usize>(y) * atlasSize * 4u,
                            static_cast<usize>(levelSize) * 4u * sizeof(f32));
            }
            if (hasNormal) {
                const f32 *nsrc = atlas->normalPixels + srcOffset;
                u8 *ndst = base + static_cast<usize>(totalBytes) +
                           static_cast<usize>(slice) * sliceBytes + levelOffsets[level];
                for (u32 y = 0; y < levelSize; ++y) {
                    std::memcpy(ndst + static_cast<usize>(y) * levelSize * 4u * sizeof(f32),
                                nsrc + static_cast<usize>(y) * atlasSize * 4u,
                                static_cast<usize>(levelSize) * 4u * sizeof(f32));
                }
            }
        }
    }

    MTLTextureDescriptor *td = [[MTLTextureDescriptor alloc] init];
    td.textureType = MTLTextureType2DArray;
    td.pixelFormat = MTLPixelFormatRGBA32Float;
    td.width = renderer::kTileSize;
    td.height = renderer::kTileSize;
    td.arrayLength = renderer::kTextureCount;
    td.mipmapLevelCount = renderer::kAtlasMipCount;
    td.usage = MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModePrivate;
    atlasTexture_ = [device_ newTextureWithDescriptor:td];
    if (atlasTexture_ == nil) {
        destroyAtlas();
        return false;
    }
    if (hasNormal) {
        normalTexture_ = [device_ newTextureWithDescriptor:td];
        if (normalTexture_ == nil) {
            destroyAtlas();
            return false;
        }
    }
    lastAtlas_ = atlas;
    atlasDirty_ = false;
    atlasUploadPending_ = true;
    atlasUploadNormal_ = hasNormal;
    return true;
}

void MetalBackend::destroyAtlas() noexcept
{
    atlasTexture_ = nil;
    normalTexture_ = nil;
    atlasStaging_ = nil;
    lastAtlas_ = nullptr;
    atlasDirty_ = true;
    atlasUploadPending_ = false;
    atlasUploadNormal_ = false;
}

bool MetalBackend::ensureGeometryBuffers(const renderer::Geometry &geometry) noexcept
{
    if (geometry.vertices == nullptr || geometry.indices == nullptr ||
        geometry.vertexCapacity == 0u || geometry.indexCapacity == 0u) {
        return false;
    }
    if (vertexBuffer_ != nil && vertexCapacity_ == geometry.vertexCapacity &&
        indexBuffer_ != nil && indexCapacity_ == geometry.indexCapacity) {
        return true;
    }
    destroyGeometryBuffers();
    vertexBuffer_ = [device_ newBufferWithLength:
        static_cast<NSUInteger>(geometry.vertexCapacity) * sizeof(renderer::Vertex)
                                           options:MTLResourceStorageModeShared];
    if (vertexBuffer_ == nil) {
        destroyGeometryBuffers();
        return false;
    }
    indexBuffer_ = [device_ newBufferWithLength:
        static_cast<NSUInteger>(geometry.indexCapacity) * sizeof(u32)
                                          options:MTLResourceStorageModeShared];
    if (indexBuffer_ == nil) {
        destroyGeometryBuffers();
        return false;
    }
    vertexCapacity_ = geometry.vertexCapacity;
    indexCapacity_ = geometry.indexCapacity;
    return true;
}

void MetalBackend::destroyGeometryBuffers() noexcept
{
    vertexBuffer_ = nil;
    indexBuffer_ = nil;
    vertexCapacity_ = 0;
    indexCapacity_ = 0;
}

void MetalBackend::buildCascades(const GpuFrame &frame, u32 &outCount, u32 &outPcf,
                                 u32 &outLightIndex) noexcept
{
    outCount = 0;
    outPcf = 3;
    outLightIndex = 0;
    if (frame.shadowQuality == 0u || frame.shadowResolution == 0u || frame.lights == nullptr ||
        frame.lights->count == 0u) {
        return;
    }
    u32 count = 0;
    switch (frame.shadowQuality) {
    case 1u:
        count = 2u;
        break;
    case 2u:
        count = 3u;
        break;
    case 3u:
        count = 4u;
        break;
    default:
        return;
    }
    u32 lightIndex = 0;
    bool found = false;
    for (u32 i = 0; i < frame.lights->count && i < renderer::kMaxLights; ++i) {
        if (frame.lights->lights[i].type == renderer::LightType::Directional) {
            lightIndex = i;
            found = true;
            break;
        }
    }
    if (!found) {
        return;
    }
    const renderer::Light &light = frame.lights->lights[lightIndex];
    const ViewInfo &view = frame.view;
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
    auto sliceCorners = [&](f32 n, f32 farDist, Vec3 out[8]) noexcept {
        const f32 hhN = view.orthographic ? view.orthoHalfHeight : tanHalf * n;
        const f32 hhF = view.orthographic ? view.orthoHalfHeight : tanHalf * farDist;
        const f32 hwN = hhN * view.aspect;
        const f32 hwF = hhF * view.aspect;
        const Vec3 cN = view.position + fwd * n;
        const Vec3 cF = view.position + fwd * farDist;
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
    const f32 resF = static_cast<f32>(frame.shadowResolution);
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
            radius = std::fmax(radius, std::sqrt(dot(d, d)));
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
        cascadeMat_[i] = m;
        cascadeParams_[i][0] = texel;
        cascadeParams_[i][1] = zRange;
        cascadeParams_[i][2] = split;
        cascadeParams_[i][3] = 0.0f;
        previous = split;
    }
    outCount = count;
    outPcf = frame.shadowQuality == 3u ? 5u : 3u;
    outLightIndex = lightIndex;
}

bool MetalBackend::execute(const GpuFrame &frame) noexcept
{
    if (!initialized_ || device_ == nil || queue_ == nil) {
        return false;
    }
    if (frame.commands == nullptr || frame.geometry == nullptr || frame.atlas == nullptr ||
        frame.target == nullptr || frame.width == 0 || frame.height == 0) {
        return false;
    }

    @autoreleasepool {
        ++frameCounter_;
        if (lostFrame_ > 0u && frameCounter_ == lostFrame_) {
            if (lostFail_) {
                destroy();
                return false;
            }
            if (!recreateDevice()) {
                destroy();
                return false;
            }
        }
        if (resizeFrame_ > 0u && frameCounter_ == resizeFrame_) {
            resizeRestoreW_ = clientWidth_;
            resizeRestoreH_ = clientHeight_;
            if (!resize(clientWidth_ + 64u, clientHeight_ + 36u)) {
                destroy();
                return false;
            }
            resizeBackFrame_ = frameCounter_ + 1u;
        } else if (resizeBackFrame_ > 0u && frameCounter_ == resizeBackFrame_) {
            resizeBackFrame_ = 0u;
            if (!resize(resizeRestoreW_, resizeRestoreH_)) {
                destroy();
                return false;
            }
        }
        if (frame.width != renderWidth_ || frame.height != renderHeight_) {
            if (!createSizeResources(frame.width, frame.height)) {
                return false;
            }
        }
        if (!ensureGeometryBuffers(*frame.geometry)) {
            return false;
        }
        if (!uploadAtlas(frame.atlas)) {
            return false;
        }
        if (frame.shadowQuality != 0u && frame.shadowResolution != 0u) {
            if (!ensureShadowMap(frame.shadowResolution)) {
                return false;
            }
        }
        if (vertexBuffer_ == nil || indexBuffer_ == nil || sceneColor_ == nil ||
            sceneDepth_ == nil || presentTexture_ == nil || readbackBuffer_ == nil ||
            atlasTexture_ == nil || shadowTexture_ == nil) {
            return false;
        }

        std::memcpy([vertexBuffer_ contents], frame.geometry->vertices,
                    static_cast<usize>(vertexCapacity_) * sizeof(renderer::Vertex));
        std::memcpy([indexBuffer_ contents], frame.geometry->indices,
                    static_cast<usize>(indexCapacity_) * sizeof(u32));

        u32 cascadeCount = 0;
        u32 pcfTaps = 3;
        u32 lightIndex = 0;
        buildCascades(frame, cascadeCount, pcfTaps, lightIndex);

        FrameConstants fc{};
        fc.cameraPos[0] = frame.view.position.x;
        fc.cameraPos[1] = frame.view.position.y;
        fc.cameraPos[2] = frame.view.position.z;
        fc.cameraPos[3] = 0.0f;
        fc.cameraFwd[0] = frame.view.forward.x;
        fc.cameraFwd[1] = frame.view.forward.y;
        fc.cameraFwd[2] = frame.view.forward.z;
        fc.cameraFwd[3] = frame.view.orthographic ? 1.0f : 0.0f;
        fc.sky[0] = frame.skyColor.x;
        fc.sky[1] = frame.skyColor.y;
        fc.sky[2] = frame.skyColor.z;
        fc.sky[3] = 0.0f;
        fc.shadow[0] = static_cast<f32>(shadowRes_);
        fc.shadow[1] = static_cast<f32>(pcfTaps);
        fc.shadow[2] = static_cast<f32>(lightIndex);
        fc.shadow[3] = static_cast<f32>(cascadeCount);
        for (u32 i = 0; i < 4u; ++i) {
            std::memcpy(fc.cascade[i], cascadeMat_[i].m, sizeof(fc.cascade[i]));
            std::memcpy(fc.cascadeParams[i], cascadeParams_[i], sizeof(fc.cascadeParams[i]));
        }
        u32 lightCount = 0;
        if (frame.lights != nullptr) {
            lightCount = frame.lights->count < renderer::kMaxLights ? frame.lights->count
                                                                   : renderer::kMaxLights;
            for (u32 i = 0; i < lightCount; ++i) {
                const renderer::Light &l = frame.lights->lights[i];
                GpuLightData &dst = fc.lights[i];
                dst.typePos[0] = static_cast<f32>(static_cast<u32>(l.type));
                dst.typePos[1] = l.position.x;
                dst.typePos[2] = l.position.y;
                dst.typePos[3] = l.position.z;
                dst.dirRange[0] = l.direction.x;
                dst.dirRange[1] = l.direction.y;
                dst.dirRange[2] = l.direction.z;
                dst.dirRange[3] = l.range;
                dst.colorIntensity[0] = l.color.x;
                dst.colorIntensity[1] = l.color.y;
                dst.colorIntensity[2] = l.color.z;
                dst.colorIntensity[3] = l.intensity;
                dst.spot[0] = l.innerCos;
                dst.spot[1] = l.outerCos;
                dst.spot[2] = 0.0f;
                dst.spot[3] = 0.0f;
            }
        }
        fc.lightCount[0] = static_cast<f32>(lightCount);

        f32 sky[4];
        clearColorFor(frame.skyColor, frame.exposure, frame.debugView, sky);

        id<MTLCommandBuffer> cb = [queue_ commandBuffer];
        if (cb == nil) {
            return false;
        }

        if (atlasUploadPending_ && atlasStaging_ != nil) {
            id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
            if (blit == nil) {
                return false;
            }
            u32 levelSizes[renderer::kAtlasMipCount]{};
            u32 levelOffsets[renderer::kAtlasMipCount]{};
            u32 sliceBytes = 0;
            for (u32 level = 0; level < renderer::kAtlasMipCount; ++level) {
                const u32 levelSize = renderer::kTileSize >> level;
                levelSizes[level] = levelSize;
                levelOffsets[level] = sliceBytes;
                sliceBytes += levelSize * levelSize * 4u * static_cast<u32>(sizeof(f32));
            }
            const u32 totalBytes = sliceBytes * renderer::kTextureCount;
            const u32 uploadCount = (atlasUploadNormal_ && normalTexture_ != nil) ? 2u : 1u;
            for (u32 which = 0; which < uploadCount; ++which) {
                __strong id<MTLTexture> texture = which == 0 ? atlasTexture_ : normalTexture_;
                if (texture == nil) {
                    continue;
                }
                const u32 baseBytes = which == 0 ? 0u : totalBytes;
                for (u32 slice = 0; slice < renderer::kTextureCount; ++slice) {
                    for (u32 level = 0; level < renderer::kAtlasMipCount; ++level) {
                        const u32 levelSize = levelSizes[level];
                        const NSUInteger offset =
                            static_cast<NSUInteger>(baseBytes) +
                            static_cast<NSUInteger>(slice) * sliceBytes + levelOffsets[level];
                        [blit copyFromBuffer:atlasStaging_
                                sourceOffset:offset
                           sourceBytesPerRow:static_cast<NSUInteger>(levelSize) * 4u * sizeof(f32)
                         sourceBytesPerImage:static_cast<NSUInteger>(levelSize) * levelSize * 4u *
                                             sizeof(f32)
                                  sourceSize:MTLSizeMake(levelSize, levelSize, 1)
                                   toTexture:texture
                            destinationSlice:slice
                            destinationLevel:level
                           destinationOrigin:MTLOriginMake(0, 0, 0)];
                    }
                }
            }
            [blit endEncoding];
        }

        if (cascadeCount > 0u && shadowTexture_ != nil && shadowPipeline_ != nil) {
            for (u32 cascade = 0; cascade < cascadeCount && cascade < kMetalShadowLayers; ++cascade) {
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                rp.depthAttachment.texture = shadowTexture_;
                rp.depthAttachment.slice = cascade;
                rp.depthAttachment.loadAction = MTLLoadActionClear;
                rp.depthAttachment.storeAction = MTLStoreActionStore;
                rp.depthAttachment.clearDepth = 1.0;
                id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
                if (enc == nil) {
                    return false;
                }
                [enc setRenderPipelineState:shadowPipeline_];
                [enc setDepthStencilState:depthState_];
                [enc setCullMode:MTLCullModeNone];
                MTLViewport vp = {0.0, 0.0, static_cast<double>(shadowRes_),
                                  static_cast<double>(shadowRes_), 0.0, 1.0};
                [enc setViewport:vp];
                [enc setVertexBuffer:vertexBuffer_ offset:0 atIndex:1];
                for (u32 ci = 0; ci < frame.count; ++ci) {
                    const renderer::RenderCommand &command = frame.commands[ci];
                    if (static_cast<renderer::CommandType>(command.type) !=
                        renderer::CommandType::DrawIndexed) {
                        continue;
                    }
                    if (command.mesh >= renderer::kMeshCount || command.indexCount == 0u) {
                        continue;
                    }
                    if (frame.geometry->meshes[command.mesh].indexCount == 0u) {
                        continue;
                    }
                    const u32 instanceCount =
                        (command.instanceCount > 1u && command.instances != nullptr)
                            ? command.instanceCount
                            : 1u;
                    for (u32 inst = 0u; inst < instanceCount; ++inst) {
                        const f32 *srcModel =
                            instanceCount > 1u ? command.instances[inst].model : command.model;
                        Mat4 model{};
                        std::memcpy(model.m, srcModel, sizeof(model.m));
                        const Mat4 mvp = multiply(cascadeMat_[cascade], model);
                        [enc setVertexBytes:mvp.m length:sizeof(mvp.m) atIndex:0];
                        [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                                         indexCount:command.indexCount
                                          indexType:MTLIndexTypeUInt32
                                       indexBuffer:indexBuffer_
                                 indexBufferOffset:static_cast<NSUInteger>(command.firstIndex) *
                                                   sizeof(u32)
                                     instanceCount:1
                                        baseVertex:command.firstVertex
                                      baseInstance:0];
                    }
                }
                [enc endEncoding];
            }
        }

        {
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
            rp.colorAttachments[0].texture = sceneColor_;
            rp.colorAttachments[0].loadAction = MTLLoadActionClear;
            rp.colorAttachments[0].clearColor = MTLClearColorMake(sky[0], sky[1], sky[2], 1.0);
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            rp.depthAttachment.texture = sceneDepth_;
            rp.depthAttachment.loadAction = MTLLoadActionClear;
            rp.depthAttachment.clearDepth = 1.0;
            rp.depthAttachment.storeAction = MTLStoreActionDontCare;
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            if (enc == nil) {
                return false;
            }
            [enc setRenderPipelineState:mainPipeline_];
            [enc setDepthStencilState:depthState_];
            [enc setCullMode:MTLCullModeNone];
            MTLViewport vp = {0.0, 0.0, static_cast<double>(renderWidth_),
                              static_cast<double>(renderHeight_), 0.0, 1.0};
            [enc setViewport:vp];
            [enc setVertexBuffer:vertexBuffer_ offset:0 atIndex:1];
            [enc setFragmentTexture:atlasTexture_ atIndex:0];
            [enc setFragmentTexture:shadowTexture_ atIndex:1];
            __strong id<MTLTexture> normalBound =
                normalTexture_ != nil ? normalTexture_ : atlasTexture_;
            [enc setFragmentTexture:normalBound atIndex:2];
            [enc setFragmentSamplerState:sampler_ atIndex:0];
            [enc setFragmentSamplerState:shadowSampler_ atIndex:1];
            [enc setFragmentBytes:&fc length:sizeof(fc) atIndex:1];

            const bool normalMapsEnabled = [] {
                const char *value = std::getenv("APEX_NORMALMAP");
                return value == nullptr || std::atoi(value) != 0;
            }();
            for (u32 ci = 0; ci < frame.count; ++ci) {
                const renderer::RenderCommand &command = frame.commands[ci];
                if (static_cast<renderer::CommandType>(command.type) !=
                    renderer::CommandType::DrawIndexed) {
                    continue;
                }
                if (command.indexCount == 0u) {
                    continue;
                }
                const u32 instanceCount =
                    (command.instanceCount > 1u && command.instances != nullptr)
                        ? command.instanceCount
                        : 1u;
                for (u32 inst = 0u; inst < instanceCount; ++inst) {
                    const f32 *srcMvp =
                        instanceCount > 1u ? command.instances[inst].mvp : command.mvp;
                    const f32 *srcModel =
                        instanceCount > 1u ? command.instances[inst].model : command.model;
                    DrawConstants dc{};
                    std::memcpy(dc.mvp, srcMvp, sizeof(dc.mvp));
                    std::memcpy(dc.model, srcModel, sizeof(dc.model));
                    dc.baseColor[0] = decodeSrgbByte((command.color >> 16) & 0xFFu);
                    dc.baseColor[1] = decodeSrgbByte((command.color >> 8) & 0xFFu);
                    dc.baseColor[2] = decodeSrgbByte(command.color & 0xFFu);
                    dc.baseColor[3] = 1.0f;
                    const renderer::TextureId texId =
                        static_cast<renderer::TextureId>(command.texture);
                    const f32 normalStrength =
                        normalMapsEnabled ? renderer::materialNormalStrength(texId) : 0.0f;
                    dc.material[0] = command.roughness;
                    dc.material[1] = command.metallic;
                    dc.material[2] = normalStrength;
                    dc.material[3] = std::pow(2.0f, renderer::materialMipBias(texId));
                    dc.emissive[0] = command.emissiveR;
                    dc.emissive[1] = command.emissiveG;
                    dc.emissive[2] = command.emissiveB;
                    dc.emissive[3] =
                        (normalStrength > 0.0f && normalTexture_ != nil) ? 1.0f : 0.0f;
                    dc.uv[0] = command.uvScaleX;
                    dc.uv[1] = command.uvScaleY;
                    dc.uv[2] = command.uvMeters > 0.01f ? command.uvMeters : 1.0f;
                    dc.uv[3] = static_cast<f32>(command.texture);
                    dc.misc[0] = static_cast<f32>(frame.debugView);
                    dc.misc[1] = frame.exposure;
                    dc.misc[2] = static_cast<f32>(command.flags);
                    dc.misc[3] = 0.0f;
                    dc.alpha[0] = static_cast<f32>(command.alphaMode);
                    dc.alpha[1] = command.alphaCutoff;
                    dc.alpha[2] = command.opacity;
                    dc.alpha[3] =
                        (command.flags & renderer::kRenderDoubleSided) != 0u ? 1.0f : 0.0f;
                    dc.preset[0] = static_cast<f32>(command.preset);
                    dc.preset[1] = command.animTime;
                    dc.emissive[0] *= command.emissiveIntensity;
                    dc.emissive[1] *= command.emissiveIntensity;
                    dc.emissive[2] *= command.emissiveIntensity;
                    [enc setVertexBytes:&dc length:sizeof(dc) atIndex:0];
                    [enc setFragmentBytes:&dc length:sizeof(dc) atIndex:0];
                    [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                                     indexCount:command.indexCount
                                      indexType:MTLIndexTypeUInt32
                                   indexBuffer:indexBuffer_
                             indexBufferOffset:static_cast<NSUInteger>(command.firstIndex) *
                                               sizeof(u32)
                                 instanceCount:1
                                    baseVertex:command.firstVertex
                                  baseInstance:0];
                    ++stats_.drawCalls;
                    stats_.triangles += command.indexCount / 3u;
                }
            }
            [enc endEncoding];
        }

        id<MTLBlitCommandEncoder> readBlit = [cb blitCommandEncoder];
        if (readBlit == nil) {
            return false;
        }
        [readBlit copyFromTexture:sceneColor_
                      sourceSlice:0
                      sourceLevel:0
                     sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(renderWidth_, renderHeight_, 1)
                         toBuffer:readbackBuffer_
                destinationOffset:0
           destinationBytesPerRow:static_cast<NSUInteger>(renderWidth_) * 4u
         destinationBytesPerImage:static_cast<NSUInteger>(renderWidth_) * renderHeight_ * 4u];
        [readBlit endEncoding];

        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) {
            std::fprintf(stderr, "[Metal] command buffer failed: %s\n", metalErrorText(cb.error));
            return false;
        }
        if (atlasUploadPending_) {
            atlasUploadPending_ = false;
            atlasStaging_ = nil;
        }

        const u32 *src = static_cast<const u32 *>([readbackBuffer_ contents]);
        u32 *dst = frame.target;
        const usize pixels = static_cast<usize>(renderWidth_) * renderHeight_;
        for (usize i = 0; i < pixels; ++i) {
            dst[i] = src[i] & 0x00FFFFFFu;
        }
        lastTarget_ = frame.target;
        ++stats_.frames;
        stats_.pixels += static_cast<u64>(renderWidth_) * renderHeight_;
        stats_.width = renderWidth_;
        stats_.height = renderHeight_;
        return true;
    }
}

bool MetalBackend::present() noexcept
{
    if (!initialized_ || offscreen_ || layer_ == nil || lastTarget_ == nullptr) {
        return true;
    }
    @autoreleasepool {
        if (presentTexture_ == nil || presentPipeline_ == nil || blitSampler_ == nil ||
            renderWidth_ == 0 || renderHeight_ == 0) {
            return true;
        }
        [presentTexture_ replaceRegion:MTLRegionMake2D(0, 0, renderWidth_, renderHeight_)
                           mipmapLevel:0
                             withBytes:lastTarget_
                           bytesPerRow:static_cast<NSUInteger>(renderWidth_) * 4u];
        id<CAMetalDrawable> drawable = [layer_ nextDrawable];
        if (drawable == nil) {
            return true;
        }
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = drawable.texture;
        rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLCommandBuffer> cb = [queue_ commandBuffer];
        if (cb == nil) {
            return false;
        }
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
        if (enc == nil) {
            return false;
        }
        [enc setRenderPipelineState:presentPipeline_];
        MTLViewport vp = {0.0, 0.0, static_cast<double>(drawable.texture.width),
                          static_cast<double>(drawable.texture.height), 0.0, 1.0};
        [enc setViewport:vp];
        [enc setFragmentTexture:presentTexture_ atIndex:0];
        [enc setFragmentSamplerState:blitSampler_ atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb presentDrawable:drawable];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) {
            std::fprintf(stderr, "[Metal] present failed: %s\n", metalErrorText(cb.error));
            return false;
        }
        return true;
    }
}

bool MetalBackend::resize(u32 width, u32 height) noexcept
{
    if (!initialized_) {
        return false;
    }
    if (width == 0 || height == 0) {
        return true;
    }
    if (offscreen_ || layer_ == nil) {
        clientWidth_ = width;
        clientHeight_ = height;
        return true;
    }
    if (width == clientWidth_ && height == clientHeight_) {
        return true;
    }
    clientWidth_ = width;
    clientHeight_ = height;
    platform::cocoaSetMetalLayerSize(width, height);
    ++stats_.resizes;
    return true;
}

bool MetalBackend::create(void *nativeWindow, u32 width, u32 height) noexcept
{
    (void)nativeWindow;
    if (initialized_) {
        return true;
    }
    if (const char *fail = std::getenv("APEX_GPU_FAIL")) {
        if (std::atoi(fail) != 0) {
            return false;
        }
    }
    if (const char *gpu = std::getenv("APEX_GPU")) {
        if (std::atoi(gpu) == 0) {
            return false;
        }
    }
    if (const char *renderer = std::getenv("APEX_RENDERER")) {
        if (std::strcmp(renderer, "cpu") == 0) {
            return false;
        }
    }
    renderWidth_ = width > 0 ? width : 1;
    renderHeight_ = height > 0 ? height : 1;
    layer_ = (__bridge CAMetalLayer *)platform::cocoaActiveMetalLayer();
    offscreen_ = layer_ == nil;
    if (offscreen_) {
        clientWidth_ = renderWidth_;
        clientHeight_ = renderHeight_;
    } else {
        const CGRect bounds = layer_.bounds;
        clientWidth_ = bounds.size.width > 0.0 ? static_cast<u32>(bounds.size.width) : renderWidth_;
        clientHeight_ =
            bounds.size.height > 0.0 ? static_cast<u32>(bounds.size.height) : renderHeight_;
    }
    if (const char *lost = std::getenv("APEX_GPU_LOST")) {
        const int parsed = std::atoi(lost);
        if (parsed > 0) {
            lostFrame_ = static_cast<u32>(parsed);
        }
    }
    if (const char *lostFail = std::getenv("APEX_GPU_LOST_FAIL")) {
        lostFail_ = std::atoi(lostFail) != 0;
    }
    if (const char *resizeAt = std::getenv("APEX_GPU_RESIZE_AT")) {
        const int parsed = std::atoi(resizeAt);
        if (parsed > 0) {
            resizeFrame_ = static_cast<u32>(parsed);
        }
    }
    if (!initDevice(renderWidth_, renderHeight_)) {
        releaseAll();
        offscreen_ = false;
        return false;
    }
    initialized_ = true;
    stats_ = GpuStats{};
    stats_.width = renderWidth_;
    stats_.height = renderHeight_;
    return true;
}

void MetalBackend::destroy() noexcept
{
    @autoreleasepool {
        releaseAll();
    }
    initialized_ = false;
    offscreen_ = false;
    lastTarget_ = nullptr;
    frameCounter_ = 0;
    lostFrame_ = 0;
    lostFail_ = false;
    resizeFrame_ = 0;
    resizeBackFrame_ = 0;
}

void MetalBackend::stats(GpuStats &out) const noexcept
{
    out = stats_;
}

MetalBackend g_metalBackend;

bool metalCreate(void *nativeWindow, u32 width, u32 height) noexcept
{
    return g_metalBackend.create(nativeWindow, width, height);
}

bool metalExecute(const GpuFrame &frame) noexcept
{
    return g_metalBackend.execute(frame);
}

bool metalPresent() noexcept
{
    return g_metalBackend.present();
}

bool metalResize(u32 width, u32 height) noexcept
{
    return g_metalBackend.resize(width, height);
}

void metalDestroy() noexcept
{
    g_metalBackend.destroy();
}

void metalStats(GpuStats &out) noexcept
{
    g_metalBackend.stats(out);
}

const GpuBackend *metalBackend() noexcept
{
    static const GpuBackend backend{"Metal", metalCreate, metalExecute, metalPresent,
                                    metalResize, metalDestroy, metalStats};
    return &backend;
}
} // namespace
} // namespace apex::backend
#endif

namespace apex::backend {

const GpuBackend *gpuBackend() noexcept
{
#if defined(_WIN32)
    if (const char *env = std::getenv("APEX_GPU_BACKEND")) {
        if (std::strcmp(env, "vulkan") == 0) {
            return vulkanBackend();
        }
    }
    return d3d11Backend();
#elif defined(__linux__)
    return vulkanBackend();
#elif defined(__APPLE__)
    return metalBackend();
#else
    return nullptr;
#endif
}

} // namespace apex::backend
