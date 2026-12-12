#pragma once

// GPU mode seam.
//
// The command buffer is backend-agnostic on purpose: a native GPU module
// translates it into Direct3D 11 (Windows), Metal (Apple) or Vulkan (Linux).
// No third-party library is involved, only the system API.
//
// This build ships the CPU mode only. gpuBackendAvailable() returns false and
// the engine renders in software; when a native module is present, the engine
// prefers it and falls back to the CPU when it cannot start (old GPU, VM,
// headless machine).

#include "core/types.h"
#include "renderer/renderer.h"

namespace apex::backend {

struct GpuBackend {
    const char *name = "none";
    // Creates the native device and swap chain for the given window handle.
    bool (*create)(void *nativeWindow, u32 width, u32 height) = nullptr;
    // Runs a command buffer.
    void (*execute)(const renderer::RenderCommand *commands, u32 count) = nullptr;
    void (*present)() = nullptr;
    void (*destroy)() = nullptr;
};

// Returns the native backend compiled into this binary, or nullptr.
[[nodiscard]] const GpuBackend *gpuBackend() noexcept;

} // namespace apex::backend
