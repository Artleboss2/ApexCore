#pragma once

#include "core/Types.h"

namespace apex::renderer {

// Loads an image with stb_image, uploads it to an immutable GL texture and frees
// the CPU pixels immediately (stbi_image_free) before returning.
//
// The demo scene needs no texture, so this path is not called by default: it is
// the ready-to-use asset entry point for the next step.
// Returns 0 on failure.
[[nodiscard]] u32 uploadTexture2D(const char *path) noexcept;

} // namespace apex::renderer
