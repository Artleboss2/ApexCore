#pragma once

// Saveable rig asset: skeleton, clips (tracks, keys, events) and a simple
// animation state machine. The text format is versioned and line oriented:
//
//   apexrig 1
//   skeleton "name"
//   joint <index> "<name>" parent <index|-1>
//   bind <px py pz> <qx qy qz qw> <sx sy sz>
//   ibm <16 floats, column-major>
//   clip "<name>" duration <seconds> loop <0|1>
//   track <joint> <pos|rot|scale> <linear|step|cubic> <keyCount>
//   key <time> <values...>
//   event <time> "<name>"
//   state "<name>" clip <index> loop <0|1> speed <value>
//   transition <from|any> <to> duration <seconds> exit <0|1> <time> trigger "<name>"
//   initial <state index>
//
// Values per key are 3 (pos/scale) or 4 (rot) floats for linear/step tracks,
// and 3x that for cubic spline tracks (in-tangent, value, out-tangent).

#include <string>
#include <vector>

#include "animation/clip.h"
#include "animation/gltf_anim.h"
#include "animation/state_machine.h"

namespace apex::animation {

struct RigAsset {
    char name[64]{};
    Skeleton skeleton;
    std::vector<AnimationClip> clips;
    std::vector<StateDef> states;
    std::vector<TransitionDef> transitions;
    u32 initialState = 0u;

    [[nodiscard]] bool hasStateMachine() const noexcept { return !states.empty(); }
};

struct RigError {
    u32 line = 0u;
    char message[128]{};
};

// Builds a rig asset from an imported glTF animation (skeleton and clips).
// Default state machine: one state per clip, plus a 0 -> 1 "walk" transition
// when at least two clips exist.
[[nodiscard]] bool buildRigFromImported(const ImportedAnimation &imported,
                                        RigAsset &out) noexcept;

[[nodiscard]] bool saveRigAssetText(const RigAsset &rig, std::string &out) noexcept;
[[nodiscard]] bool parseRigAssetText(const char *text, usize length, RigAsset &out,
                                     RigError *error = nullptr) noexcept;
[[nodiscard]] bool saveRigAsset(const RigAsset &rig, const char *path,
                                RigError *error = nullptr) noexcept;
[[nodiscard]] bool loadRigAsset(const char *path, RigAsset &out,
                                RigError *error = nullptr) noexcept;

[[nodiscard]] bool rigAssetsEqual(const RigAsset &a, const RigAsset &b) noexcept;

} // namespace apex::animation
