#pragma once

// Versioned scene formats.
//
// .apex v2 is the readable text format:
//   scene "name" version 2
//   entity 1 "ground" parent 0
//     transform position 0 0 0 rotation 0 0 0 1 scale 44 1 44
//     mesh quad material asphalt color .78 .78 .80
//     collider box 22 .5 22
//     script "spin"
//
// The legacy one-line format (mesh x y z sx sy sz texture [r g b]) is still
// accepted on load. .apxs is the cooked binary form of the same scene.

#include "core/types.h"
#include "core/world.h"

namespace apex::scene {

struct SceneError {
    u32 line = 0;
    u32 column = 0;
    char message[128]{};
};

struct SceneInfo {
    char name[64]{};
    u32 version = 2;
    u32 entities = 0;
    u32 lines = 0;
    u32 malformed = 0;
};

[[nodiscard]] bool parseSceneText(World &world, const char *text, u32 length,
                                  SceneInfo *info = nullptr,
                                  SceneError *error = nullptr) noexcept;

[[nodiscard]] bool saveSceneText(const World &world, const char *path,
                                 const char *sceneName,
                                 SceneError *error = nullptr) noexcept;
[[nodiscard]] bool loadSceneText(World &world, const char *path,
                                 SceneInfo *info = nullptr,
                                 SceneError *error = nullptr) noexcept;

[[nodiscard]] bool saveSceneBinary(const World &world, const char *path,
                                   const char *sceneName,
                                   SceneError *error = nullptr) noexcept;
[[nodiscard]] bool loadSceneBinary(World &world, const char *path,
                                   SceneInfo *info = nullptr,
                                   SceneError *error = nullptr) noexcept;

// Detects the format from the file magic and loads either text or binary.
[[nodiscard]] bool loadScene(World &world, const char *path,
                             SceneInfo *info = nullptr,
                             SceneError *error = nullptr) noexcept;

// ---- Streaming cells ----------------------------------------------------
// A cell is a bounded square of the world stored either as text (.apexcell)
// or as binary (.apexb, magic APXC). Both wrap a scene v2 body (the same
// entity records as .apex / .apxs) and add a cell header and a dependency
// list:
//   text   : cell "name" grid gx gz bounds minX minZ maxX maxZ
//            depends "path/to/asset"
//            scene "name" version 2
//            entity ...
//   binary : "APXC" u32 version=1, name[64], i32 gridX/Z, f32 bounds[4],
//            u32 dependencyCount, (u32 length + bytes) dependencies,
//            u32 sceneBytes, APXS scene v2 bytes.
// Limits: cell name fits in 64 bytes, at most kMaxCellDependencies paths of
// less than kMaxAssetPath bytes each; entity count is limited by the World
// capacity used to load the cell (the streaming loader uses maxCellEntities).

inline constexpr u32 kMaxCellDependencies = 16u;

struct CellHeader {
    char name[64]{};
    i32 gridX = 0;
    i32 gridZ = 0;
    f32 minX = 0.0f;
    f32 minZ = 0.0f;
    f32 maxX = 0.0f;
    f32 maxZ = 0.0f;
    u32 dependencyCount = 0u;
};

struct CellDependency {
    char path[kMaxAssetPath]{};
};

[[nodiscard]] bool saveCellText(const World &world, const char *path,
                                const CellHeader &header, const CellDependency *dependencies,
                                u32 dependencyCount, SceneError *error = nullptr) noexcept;
[[nodiscard]] bool saveCellBinary(const World &world, const char *path,
                                  const CellHeader &header,
                                  const CellDependency *dependencies, u32 dependencyCount,
                                  SceneError *error = nullptr) noexcept;
[[nodiscard]] bool loadCellText(World &world, const char *path, CellHeader *header,
                                CellDependency *dependencies, u32 maxDependencies,
                                u32 &dependencyCount, SceneInfo *info = nullptr,
                                SceneError *error = nullptr) noexcept;
[[nodiscard]] bool loadCellBinary(World &world, const char *path, CellHeader *header,
                                  CellDependency *dependencies, u32 maxDependencies,
                                  u32 &dependencyCount, SceneInfo *info = nullptr,
                                  SceneError *error = nullptr) noexcept;
// Detects APXC magic and loads either the binary or text cell form.
[[nodiscard]] bool loadCell(World &world, const char *path, CellHeader *header,
                            CellDependency *dependencies, u32 maxDependencies,
                            u32 &dependencyCount, SceneInfo *info = nullptr,
                            SceneError *error = nullptr) noexcept;

} // namespace apex::scene
