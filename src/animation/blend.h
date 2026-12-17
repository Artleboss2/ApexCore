#pragma once

// Pose blending, per-joint masks and layered animation playback.

#include <vector>

#include "animation/clip.h"

namespace apex::animation {

struct PoseMask {
    std::vector<f32> weights;

    [[nodiscard]] f32 weightFor(u32 joint) const noexcept
    {
        if (weights.empty()) {
            return 1.0f;
        }
        return joint < weights.size() ? clampf(weights[joint], 0.0f, 1.0f) : 0.0f;
    }
};

[[nodiscard]] PoseMask makeMask(u32 jointCount, f32 defaultWeight = 1.0f) noexcept;
void setMaskJoint(PoseMask &mask, u32 joint, f32 weight) noexcept;

void copyPose(const Pose &src, Pose &dst) noexcept;
void blendPose(const Pose &a, const Pose &b, f32 t, Pose &out) noexcept;
void blendPoseMasked(const Pose &base, const Pose &layer, const PoseMask &mask, f32 weight,
                     Pose &out) noexcept;

struct AnimationLayer {
    u32 clip = 0;
    f32 time = 0.0f;
    f32 weight = 1.0f;
    f32 speed = 1.0f;
    bool loop = true;
    PoseMask mask;
};

class AnimationMixer {
public:
    void init(const Skeleton *skeleton, const std::vector<AnimationClip> *clips) noexcept;
    void clearLayers() noexcept { layers_.clear(); }
    u32 addLayer(u32 clip, f32 weight = 1.0f, const PoseMask &mask = PoseMask{},
                 bool loop = true, f32 speed = 1.0f) noexcept;
    void setLayerWeight(u32 layer, f32 weight) noexcept;
    void setLayerMask(u32 layer, const PoseMask &mask) noexcept;
    void setLayerTime(u32 layer, f32 time) noexcept;
    void update(f32 dt, Pose &outPose) noexcept;
    [[nodiscard]] u32 layerCount() const noexcept { return static_cast<u32>(layers_.size()); }
    [[nodiscard]] AnimationLayer *layer(u32 index) noexcept;

private:
    const Skeleton *skeleton_ = nullptr;
    const std::vector<AnimationClip> *clips_ = nullptr;
    std::vector<AnimationLayer> layers_;
    Pose scratch_;
};

} // namespace apex::animation
