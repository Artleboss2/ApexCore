#pragma once

// Skeleton: joints in parent-before-child order, bind pose and inverse bind
// matrices. A Pose stores one local transform per joint.

#include <vector>

#include "animation/animation_math.h"

namespace apex::animation {

struct Joint {
    char name[64]{};
    i32 parent = -1;
    Vec3 bindTranslation{0.0f, 0.0f, 0.0f};
    Quat bindRotation{0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 bindScale{1.0f, 1.0f, 1.0f};
    Mat4 inverseBind = Mat4::identity();
};

struct JointTransform {
    Vec3 translation{0.0f, 0.0f, 0.0f};
    Quat rotation{0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

struct Pose {
    std::vector<JointTransform> joints;
};

struct Skeleton {
    std::vector<Joint> joints;

    [[nodiscard]] u32 jointCount() const noexcept { return static_cast<u32>(joints.size()); }
    [[nodiscard]] i32 findJoint(const char *name) const noexcept;
    [[nodiscard]] Pose bindPose() const noexcept;
    void computeWorld(const Pose &pose, std::vector<Mat4> &world) const noexcept;
    // Zero-allocation variant: readyScratch must have capacity >= jointCount.
    void computeWorld(const Pose &pose, std::vector<Mat4> &world,
                      std::vector<u8> &readyScratch) const noexcept;
    void computeSkinPalette(const Pose &pose, const Mat4 &model,
                            std::vector<Mat4> &palette) const noexcept;
    void computeSkinPalette(const Pose &pose, const Mat4 &model,
                            std::vector<Mat4> &palette, std::vector<Mat4> &worldScratch,
                            std::vector<u8> &readyScratch) const noexcept;
};

} // namespace apex::animation
