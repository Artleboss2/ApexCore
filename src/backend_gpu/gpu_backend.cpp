// Direct3D 11 backend for Windows.
//
// The backend consumes the same command buffer as the CPU rasterizer. It
// uploads the shared geometry and the linear atlas once per frame, renders the
// cascaded shadow maps, draws the indexed commands with an HLSL PBR shader and
// resolves the result into the engine DIB (0x00RRGGBB, top-down). The window
// blit is a fullscreen triangle that scales the DIB to the swap chain.
//
// Only the system API is used: d3d11.dll and d3dcompiler_47.dll are loaded at
// run time, so no import library is needed and a machine without them simply
// falls back to the CPU rasterizer.

#include "backend_gpu/gpu_backend.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>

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

float4 psMain(VSOut i) : SV_Target
{
    float3 gn = normalize(i.normal);
    float3 dnx = ddx(i.normal);
    float3 dny = ddy(i.normal);
    bool flat = max(length(dnx), length(dny)) < 1e-3;
    float2 uv;
    if (flat)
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
    float4 tex = gAtlas.SampleGrad(gSampler, float3(uv, slice), dx, dy);
    float3 albedo = gBaseColor.rgb * tex.rgb;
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
        float4 nm = gNormalAtlas.SampleGrad(gSampler, float3(uv, slice), dx, dy);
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
        return float4(encodeSrgb(color * exposure), 1.0);
    }
    return float4(encodeSrgb(acesToneMap(color * exposure)), 1.0);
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
            std::fprintf(stderr, "[ApexCore] shader %s failed: %s\n", entry,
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
            const Mat4 model = *reinterpret_cast<const Mat4 *>(command.model);
            const Mat4 mvp = multiply(cascadeMat_[cascade], model);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context_->Map(drawCB_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                return;
            }
            DrawConstants *c = static_cast<DrawConstants *>(mapped.pData);
            std::memset(c, 0, sizeof(DrawConstants));
            std::memcpy(c->mvp, mvp.m, sizeof(c->mvp));
            context_->Unmap(drawCB_, 0);
            context_->DrawIndexed(command.indexCount, command.firstIndex, command.firstVertex);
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
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(context_->Map(drawCB_, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
            return;
        }
        DrawConstants *c = static_cast<DrawConstants *>(map.pData);
        std::memset(c, 0, sizeof(DrawConstants));
        std::memcpy(c->mvp, command.mvp, sizeof(c->mvp));
        std::memcpy(c->model, command.model, sizeof(c->model));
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
        c->misc[2] = 0.0f;
        c->misc[3] = 0.0f;
        context_->Unmap(drawCB_, 0);
        context_->DrawIndexed(command.indexCount, command.firstIndex, command.firstVertex);
        ++stats_.drawCalls;
        stats_.triangles += command.indexCount / 3u;
    }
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

const GpuBackend *gpuBackend() noexcept
{
    static const GpuBackend backend{"Direct3D 11", backendCreate, backendExecute,
                                    backendPresent, backendResize, backendDestroy,
                                    backendStats};
    return &backend;
}

} // namespace apex::backend

#else

namespace apex::backend {

const GpuBackend *gpuBackend() noexcept
{
    return nullptr;
}

} // namespace apex::backend

#endif
