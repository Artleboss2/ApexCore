#include "animation/gltf_anim.h"

#include <cstdio>
#include <cstring>

namespace apex::animation {

bool importGltfAnimation(const assets::ModelData &model, ImportedAnimation &out) noexcept
{
    out = ImportedAnimation{};
    if (model.skins.empty() || model.skins[0].joints.empty()) {
        return false;
    }
    const assets::Skin &skin = model.skins[0];
    const usize jointCount = skin.joints.size();
    std::vector<i32> nodeToJoint(model.nodes.size(), -1);
    for (usize j = 0; j < jointCount; ++j) {
        if (skin.joints[j] < model.nodes.size()) {
            nodeToJoint[skin.joints[j]] = static_cast<i32>(j);
        }
    }

    // Fallback inverse bind matrices when the glTF skin omits them.
    std::vector<Mat4> nodeWorld(model.nodes.size(), Mat4::identity());
    if (skin.inverseBindMatrices.size() != jointCount) {
        std::vector<u8> ready(model.nodes.size(), 0);
        for (usize pass = 0; pass < model.nodes.size(); ++pass) {
            bool progress = false;
            for (usize i = 0; i < model.nodes.size(); ++i) {
                if (ready[i] != 0) {
                    continue;
                }
                const assets::Node &node = model.nodes[i];
                const Mat4 local = mat4FromTRS(node.local.position,
                                               quatFromEulerYXZ(node.local.rotation),
                                               node.local.scale);
                if (node.parent < 0) {
                    nodeWorld[i] = local;
                    ready[i] = 1;
                    progress = true;
                } else if (static_cast<usize>(node.parent) < model.nodes.size() &&
                           ready[static_cast<usize>(node.parent)] != 0) {
                    nodeWorld[i] = nodeWorld[static_cast<usize>(node.parent)] * local;
                    ready[i] = 1;
                    progress = true;
                }
            }
            if (!progress) {
                break;
            }
        }
    }

    out.skeleton.joints.resize(jointCount);
    for (usize j = 0; j < jointCount; ++j) {
        const u32 nodeIndex = skin.joints[j];
        if (nodeIndex >= model.nodes.size()) {
            return false;
        }
        const assets::Node &node = model.nodes[nodeIndex];
        Joint &joint = out.skeleton.joints[j];
        std::snprintf(joint.name, sizeof(joint.name), "%s", node.name);
        joint.parent = node.parent >= 0 && static_cast<usize>(node.parent) < nodeToJoint.size()
                           ? nodeToJoint[static_cast<usize>(node.parent)]
                           : -1;
        joint.bindTranslation = node.local.position;
        joint.bindRotation = quatFromEulerYXZ(node.local.rotation);
        joint.bindScale = node.local.scale;
        joint.inverseBind = skin.inverseBindMatrices.size() == jointCount
                                ? skin.inverseBindMatrices[j]
                                : mat4Inverse(nodeWorld[nodeIndex]);
    }

    for (const assets::Animation &animation : model.animations) {
        AnimationClip clip;
        std::snprintf(clip.name, sizeof(clip.name), "%s", animation.name);
        clip.loop = true;
        for (const assets::AnimationChannel &channel : animation.channels) {
            if (channel.node >= nodeToJoint.size()) {
                continue;
            }
            const i32 joint = nodeToJoint[channel.node];
            if (joint < 0 || channel.path == assets::AnimationChannel::Path::Weights) {
                continue;
            }
            Track track;
            track.joint = static_cast<u32>(joint);
            if (channel.path == assets::AnimationChannel::Path::Translation) {
                track.path = TrackPath::Translation;
            } else if (channel.path == assets::AnimationChannel::Path::Rotation) {
                track.path = TrackPath::Rotation;
            } else {
                track.path = TrackPath::Scale;
            }
            if (channel.interpolation == assets::AnimationChannel::Interpolation::Step) {
                track.interpolation = Interpolation::Step;
            } else if (channel.interpolation ==
                       assets::AnimationChannel::Interpolation::CubicSpline) {
                track.interpolation = Interpolation::CubicSpline;
            } else {
                track.interpolation = Interpolation::Linear;
            }
            track.times = channel.times;
            track.values = channel.values;
            if (!track.times.empty()) {
                clip.duration = clip.duration > track.times.back() ? clip.duration
                                                                   : track.times.back();
            }
            clip.tracks.push_back(std::move(track));
        }
        out.clips.push_back(std::move(clip));
    }

    for (const assets::Mesh &mesh : model.meshes) {
        for (const assets::MeshPrimitive &primitive : mesh.primitives) {
            SkinnedMesh skinned;
            skinned.vertices.resize(primitive.vertices.size());
            Vec3 color(0.8f, 0.8f, 0.8f);
            if (primitive.material >= 0 &&
                static_cast<usize>(primitive.material) < model.materials.size()) {
                color = model.materials[static_cast<usize>(primitive.material)].baseColor;
            }
            for (usize i = 0; i < primitive.vertices.size(); ++i) {
                const assets::MeshVertex &src = primitive.vertices[i];
                SkinVertex &dst = skinned.vertices[i];
                dst.position = src.position;
                dst.normal = src.normal;
                dst.uv = src.uv;
                dst.color = color;
                f32 weightSum = 0.0f;
                for (u32 k = 0; k < 4u; ++k) {
                    dst.joints[k] = src.joints[k];
                    dst.weights[k] = src.weights[k];
                    weightSum += src.weights[k];
                }
                if (weightSum <= 1e-8f) {
                    dst.joints[0] = 0u;
                    dst.weights[0] = 1.0f;
                    dst.weights[1] = 0.0f;
                    dst.weights[2] = 0.0f;
                    dst.weights[3] = 0.0f;
                }
            }
            skinned.indices = primitive.indices;
            out.meshes.push_back(std::move(skinned));
        }
    }
    return true;
}

} // namespace apex::animation
