#include "animation/skeleton.h"

#include <cstring>

namespace apex::animation {

i32 Skeleton::findJoint(const char *name) const noexcept
{
    if (name == nullptr) {
        return -1;
    }
    for (usize i = 0; i < joints.size(); ++i) {
        if (std::strcmp(joints[i].name, name) == 0) {
            return static_cast<i32>(i);
        }
    }
    return -1;
}

Pose Skeleton::bindPose() const noexcept
{
    Pose pose;
    pose.joints.resize(joints.size());
    for (usize i = 0; i < joints.size(); ++i) {
        pose.joints[i].translation = joints[i].bindTranslation;
        pose.joints[i].rotation = joints[i].bindRotation;
        pose.joints[i].scale = joints[i].bindScale;
    }
    return pose;
}

void Skeleton::computeWorld(const Pose &pose, std::vector<Mat4> &world) const noexcept
{
    const usize count = joints.size();
    world.assign(count, Mat4::identity());
    if (count == 0) {
        return;
    }
    std::vector<u8> ready(count, 0);
    for (usize pass = 0; pass < count; ++pass) {
        bool progress = false;
        for (usize i = 0; i < count; ++i) {
            if (ready[i] != 0) {
                continue;
            }
            const Joint &joint = joints[i];
            const JointTransform local = i < pose.joints.size() ? pose.joints[i] : JointTransform{
                joint.bindTranslation, joint.bindRotation, joint.bindScale};
            const Mat4 localMatrix = mat4FromTRS(local.translation, local.rotation, local.scale);
            if (joint.parent < 0) {
                world[i] = localMatrix;
                ready[i] = 1;
                progress = true;
            } else if (static_cast<usize>(joint.parent) < count &&
                       ready[static_cast<usize>(joint.parent)] != 0) {
                world[i] = world[static_cast<usize>(joint.parent)] * localMatrix;
                ready[i] = 1;
                progress = true;
            }
        }
        if (!progress) {
            break;
        }
    }
}

void Skeleton::computeSkinPalette(const Pose &pose, const Mat4 &model,
                                  std::vector<Mat4> &palette) const noexcept
{
    std::vector<Mat4> world;
    computeWorld(pose, world);
    palette.resize(joints.size());
    for (usize i = 0; i < joints.size(); ++i) {
        palette[i] = model * world[i] * joints[i].inverseBind;
    }
}

} // namespace apex::animation
