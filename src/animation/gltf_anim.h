#pragma once

// Converts an imported glTF model (skins, joint/weight attributes, animation
// channels) into runtime skeletons, clips and skinned meshes.

#include <vector>

#include "animation/clip.h"
#include "animation/skin.h"
#include "assets/model.h"

namespace apex::animation {

struct ImportedAnimation {
    Skeleton skeleton;
    std::vector<AnimationClip> clips;
    std::vector<SkinnedMesh> meshes;
};

[[nodiscard]] bool importGltfAnimation(const assets::ModelData &model,
                                       ImportedAnimation &out) noexcept;

} // namespace apex::animation
