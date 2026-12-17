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

} // namespace apex::scene
