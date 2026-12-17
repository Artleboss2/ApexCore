#pragma once

// ApexShowcase content: a small editable scene (terrain, hero, props), the
// cooked glTF rig sidecar, and nine streamed cells. Everything is generated
// deterministically from code so the showcase needs no downloaded asset.

#include <vector>

#include "apex/Renderbud.h"

namespace apex::showcase {

inline constexpr f32 kCellSize = 24.0f;
inline constexpr i32 kCellMin = -1;
inline constexpr i32 kCellMax = 1;
inline constexpr f32 kTerrainSize = 72.0f;
inline constexpr u32 kTerrainResolution = 33u;

inline constexpr const char *kScenePath = "scenes/showcase.apex";
inline constexpr const char *kRigSidecarPath = "scenes/showcase.apex.rig";
inline constexpr const char *kCellDir = "scenes/showcase_cells";
inline constexpr const char *kHeroAsset = "assets/runtime_character.apxb";
inline constexpr const char *kCrateAsset = "assets/runtime_crate.apxb";

// Terrain used by both the editor scene and the running showcase.
[[nodiscard]] terrain::Terrain buildShowcaseTerrain() noexcept;

// Idle -> Walk -> Idle state machine shared by the runtime and the rig sidecar.
void buildShowcaseStates(std::vector<animation::StateDef> &states,
                         std::vector<animation::TransitionDef> &transitions) noexcept;

// Writes the scene, the rig sidecar and the nine cells that are missing under
// rootDir. Existing files are kept so edits made in ApexEditor are not lost;
// APEX_SHOWCASE_REGEN=1 forces regeneration.
[[nodiscard]] bool ensureShowcaseContent(const char *rootDir) noexcept;

} // namespace apex::showcase
