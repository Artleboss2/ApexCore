#include "animation/blend.h"

#include <cmath>

namespace apex::animation {

PoseMask makeMask(u32 jointCount, f32 defaultWeight) noexcept
{
    PoseMask mask;
    mask.weights.assign(jointCount, clampf(defaultWeight, 0.0f, 1.0f));
    return mask;
}

void setMaskJoint(PoseMask &mask, u32 joint, f32 weight) noexcept
{
    if (joint >= mask.weights.size()) {
        mask.weights.resize(joint + 1u, 0.0f);
    }
    mask.weights[joint] = clampf(weight, 0.0f, 1.0f);
}

void copyPose(const Pose &src, Pose &dst) noexcept
{
    dst.joints = src.joints;
}

void blendPose(const Pose &a, const Pose &b, f32 t, Pose &out) noexcept
{
    const f32 blend = clampf(t, 0.0f, 1.0f);
    const usize count = a.joints.size() > b.joints.size() ? a.joints.size() : b.joints.size();
    out.joints.resize(count);
    for (usize i = 0; i < count; ++i) {
        const JointTransform ja = i < a.joints.size() ? a.joints[i] : JointTransform{};
        const JointTransform jb = i < b.joints.size() ? b.joints[i] : JointTransform{};
        out.joints[i].translation = lerp(ja.translation, jb.translation, blend);
        out.joints[i].rotation = slerpQuat(ja.rotation, jb.rotation, blend);
        out.joints[i].scale = lerp(ja.scale, jb.scale, blend);
    }
}

void blendPoseMasked(const Pose &base, const Pose &layer, const PoseMask &mask, f32 weight,
                     Pose &out) noexcept
{
    const f32 layerWeight = clampf(weight, 0.0f, 1.0f);
    const usize count = base.joints.size() > layer.joints.size() ? base.joints.size()
                                                                 : layer.joints.size();
    out.joints.resize(count);
    for (usize i = 0; i < count; ++i) {
        const JointTransform jb = i < base.joints.size() ? base.joints[i] : JointTransform{};
        const JointTransform jl = i < layer.joints.size() ? layer.joints[i] : JointTransform{};
        const f32 w = clampf(layerWeight * mask.weightFor(static_cast<u32>(i)), 0.0f, 1.0f);
        out.joints[i].translation = lerp(jb.translation, jl.translation, w);
        out.joints[i].rotation = slerpQuat(jb.rotation, jl.rotation, w);
        out.joints[i].scale = lerp(jb.scale, jl.scale, w);
    }
}

void AnimationMixer::init(const Skeleton *skeleton, const std::vector<AnimationClip> *clips) noexcept
{
    skeleton_ = skeleton;
    clips_ = clips;
    layers_.clear();
    scratch_.joints.clear();
}

u32 AnimationMixer::addLayer(u32 clip, f32 weight, const PoseMask &mask, bool loop,
                             f32 speed) noexcept
{
    AnimationLayer layer;
    layer.clip = clip;
    layer.weight = clampf(weight, 0.0f, 1.0f);
    layer.mask = mask;
    layer.loop = loop;
    layer.speed = speed;
    layers_.push_back(layer);
    return static_cast<u32>(layers_.size() - 1u);
}

void AnimationMixer::setLayerWeight(u32 layerIndex, f32 weight) noexcept
{
    if (layerIndex < layers_.size()) {
        layers_[layerIndex].weight = clampf(weight, 0.0f, 1.0f);
    }
}

void AnimationMixer::setLayerMask(u32 layerIndex, const PoseMask &mask) noexcept
{
    if (layerIndex < layers_.size()) {
        layers_[layerIndex].mask = mask;
    }
}

void AnimationMixer::setLayerTime(u32 layerIndex, f32 time) noexcept
{
    if (layerIndex < layers_.size()) {
        layers_[layerIndex].time = time;
    }
}

AnimationLayer *AnimationMixer::layer(u32 index) noexcept
{
    return index < layers_.size() ? &layers_[index] : nullptr;
}

void AnimationMixer::update(f32 dt, Pose &outPose) noexcept
{
    if (skeleton_ == nullptr) {
        outPose.joints.clear();
        return;
    }
    outPose = skeleton_->bindPose();
    if (clips_ == nullptr) {
        return;
    }
    for (AnimationLayer &layer : layers_) {
        if (layer.clip >= clips_->size()) {
            continue;
        }
        const AnimationClip &clip = (*clips_)[layer.clip];
        layer.time += dt * layer.speed;
        if (clip.duration > 0.0f) {
            if (layer.loop) {
                layer.time = std::fmod(layer.time, clip.duration);
                if (layer.time < 0.0f) {
                    layer.time += clip.duration;
                }
            } else {
                layer.time = clampf(layer.time, 0.0f, clip.duration);
            }
        }
        sampleClip(clip, *skeleton_, layer.time, scratch_);
        blendPoseMasked(outPose, scratch_, layer.mask, layer.weight, outPose);
    }
}

} // namespace apex::animation
