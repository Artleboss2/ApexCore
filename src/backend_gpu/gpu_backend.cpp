#include "backend_gpu/gpu_backend.h"

namespace apex::backend {

// No native GPU module is compiled in this build. The CPU rasterizer is the
// only execution mode; the seam stays here so a Direct3D / Metal / Vulkan
// module can be dropped in without touching the engine.
const GpuBackend *gpuBackend() noexcept
{
    return nullptr;
}

} // namespace apex::backend
