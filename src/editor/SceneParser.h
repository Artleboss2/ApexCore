#pragma once

// Scene text parser.
//
// Shared by the editor and by ApexSceneCheck, so the grammar is tested without
// a window, a keyboard or a human. It accepts the version 2 format (see
// scene/scene_format.h) and the legacy one-line format:
//   <mesh> <x> <y> <z> <sizeX> <sizeY> <sizeZ> <texture> [r g b]
//   mesh    : box | sphere | cylinder | quad | car | canopy | track | crate
//   texture : white | checker | brick | grass | asphalt | metal | target | wood
//   colour  : three 0..1 values, optional (white by default)
// '#' starts a comment, blank lines are skipped.

#include "core/types.h"
#include "renderer/mesh.h"

namespace apex {
class World;
}

namespace apex::editor {

struct SceneStats {
    u32 entities = 0;
    u32 lines = 0;
    u32 malformed = 0; // a known mesh name without the seven required values
};

// Clears the world, then spawns every valid line into it.
SceneStats parseScene(const char *text, u32 length, World &world) noexcept;

// Mesh name for a mesh id, "?" when the id is not a known mesh.
[[nodiscard]] const char *meshName(renderer::MeshId mesh) noexcept;
[[nodiscard]] const char *textureName(renderer::TextureId texture) noexcept;

} // namespace apex::editor
