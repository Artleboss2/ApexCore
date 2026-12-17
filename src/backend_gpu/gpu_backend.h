#pragma once

// GPU mode seam.
//
// The command buffer is backend-agnostic on purpose: a native GPU module
// translates it into Direct3D 11 (Windows), Metal (Apple) or Vulkan (Linux).
// No third-party library is involved, only the system API.
//
// The Windows build ships a Direct3D 11 backend and a Vulkan backend (selected
// with APEX_GPU_BACKEND=vulkan); Linux uses Vulkan and macOS uses Metal behind
// a Cocoa window. The engine prefers the GPU backend when the device can be
// created and falls back to the CPU rasterizer when it cannot start (old GPU,
// VM, headless machine, no Vulkan loader, no Metal device) or when the device
// is lost.

#include "core/camera.h"
#include "core/types.h"
#include "renderer/renderer.h"

namespace apex::backend {

// Everything one GPU frame needs. The command buffer stays the same as the
// CPU path; the extra pointers give the backend the shared geometry, the
// linear atlas, the lights and the destination DIB.
struct GpuFrame {
    const renderer::RenderCommand *commands = nullptr;
    u32 count = 0;
    const renderer::Geometry *geometry = nullptr;
    const renderer::LinearAtlas *atlas = nullptr;
    const renderer::LightBuffer *lights = nullptr;
    Vec3 skyColor{0.05f, 0.07f, 0.10f};
    ViewInfo view;
    u32 width = 0;
    u32 height = 0;
    f32 exposure = 1.0f;
    u32 debugView = 0;
    u32 shadowQuality = 0;
    u32 shadowResolution = 0;
    bool shadowStaticBake = false;
    u32 *target = nullptr; // 0x00RRGGBB pixels, top-down, width * height
};

struct GpuStats {
    u64 frames = 0;
    u64 drawCalls = 0;
    u64 triangles = 0;
    u64 pixels = 0;
    u32 resizes = 0;
    u32 resets = 0;
    u32 width = 0;
    u32 height = 0;
};

struct GpuBackend {
    const char *name = "none";
    // Creates the native device and swap chain for the active window. The
    // window handle is resolved by the platform module; nativeWindow is kept
    // for platforms that pass it directly.
    bool (*create)(void *nativeWindow, u32 width, u32 height) = nullptr;
    // Renders one frame into frame.target. Returns false when the device is
    // lost and cannot be recreated: the engine then switches to the CPU path.
    bool (*execute)(const GpuFrame &frame) = nullptr;
    // Blits the last frame to the swap chain. Returns false on an unrecoverable
    // device loss.
    bool (*present)() = nullptr;
    // Resizes the swap chain to the new client size. Optional.
    bool (*resize)(u32 width, u32 height) = nullptr;
    void (*destroy)() = nullptr;
    void (*stats)(GpuStats &out) = nullptr;
    // True when the backend shader can draw imported cooked models with their
    // authored UVs (D3D11); other backends keep the CPU fallback for them.
    bool supportsImportedMeshes = false;
};

// Returns the native backend compiled into this binary, or nullptr.
[[nodiscard]] const GpuBackend *gpuBackend() noexcept;

} // namespace apex::backend
