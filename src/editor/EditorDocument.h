#pragma once

// Editor scene document: stable node ids independent of World handles, so
// commands, selection and undo survive scene resync and play/stop. The node
// model mirrors the v2 scene components and converts to/from apex::World.

#include <string>
#include <vector>

#include "animation/rig_asset.h"
#include "core/types.h"
#include "core/world.h"
#include "scene/components.h"
#include "terrain/terrain.h"

namespace apex::editor {

using NodeId = u64;
inline constexpr NodeId kNoNode = 0;

struct SceneNode {
    NodeId id = kNoNode;
    NodeId parent = kNoNode;
    std::string name;
    scene::TransformComponent transform{};
    bool hasRender = true;
    scene::RenderComponent render{};
    bool hasCollider = false;
    scene::ColliderComponent collider{};
    bool hasLight = false;
    scene::LightComponent light{};
    std::string script;
    bool hasAnimation = false;
    scene::AnimationComponent animation{};
    // Skeletal rig asset (skeleton, clips, events, state machine). Edited by
    // the Animation panel and saved in the scene sidecar rig file.
    bool hasRig = false;
    animation::RigAsset rig{};
};

struct HierarchyRow {
    NodeId id = kNoNode;
    u32 depth = 0;
    bool hasChildren = false;
};

class EditorScene {
public:
    EditorScene() = default;

    void clear() noexcept;
    [[nodiscard]] bool empty() const noexcept { return nodes_.empty(); }
    [[nodiscard]] u32 size() const noexcept { return static_cast<u32>(nodes_.size()); }
    [[nodiscard]] std::vector<SceneNode> &nodes() noexcept { return nodes_; }
    [[nodiscard]] const std::vector<SceneNode> &nodes() const noexcept { return nodes_; }

    [[nodiscard]] const SceneNode *find(NodeId id) const noexcept;
    [[nodiscard]] SceneNode *find(NodeId id) noexcept;
    [[nodiscard]] u32 indexOf(NodeId id) const noexcept;

    // Allocates a fresh stable id and returns a node ready to insert. The id
    // counter is monotonic, so ids are never reused after delete/undo.
    [[nodiscard]] NodeId allocateId() noexcept { return nextId_++; }
    [[nodiscard]] SceneNode makeNode(NodeId parent, const char *name,
                                     renderer::MeshId mesh, renderer::TextureId texture,
                                     Vec3 position, Vec3 scale);
    [[nodiscard]] bool insertNodeAt(const SceneNode &node, u32 index);
    [[nodiscard]] bool eraseNode(NodeId id) noexcept;

    [[nodiscard]] std::vector<NodeId> childrenOf(NodeId parent) const;
    [[nodiscard]] bool isDescendant(NodeId child, NodeId ancestor) const noexcept;
    void collectSubtree(NodeId root, std::vector<NodeId> &out) const;

    // Scene-level heightmap terrain (one per scene).
    bool hasTerrain = false;
    terrain::Terrain terrain{};
    void flatHierarchy(std::vector<HierarchyRow> &out) const;

    // Converts the document to a World (spawns every node, hierarchy and
    // components) and reads a World back after scene file loading.
    void syncToWorld(World &world) const;
    void loadFromWorld(const World &world);

    [[nodiscard]] static bool sameTransform(const scene::TransformComponent &a,
                                            const scene::TransformComponent &b) noexcept;
    [[nodiscard]] static bool sameRender(const scene::RenderComponent &a,
                                         const scene::RenderComponent &b) noexcept;
    [[nodiscard]] static bool sameAnimation(const scene::AnimationComponent &a,
                                            const scene::AnimationComponent &b) noexcept;

private:
    void flatten(NodeId id, u32 depth, std::vector<NodeId> &visited,
                 std::vector<HierarchyRow> &out) const;

    std::vector<SceneNode> nodes_;
    NodeId nextId_ = 1;
};

// Samples a node transform clip at `time`. Loop clips wrap over the duration,
// one-shot clips clamp. The sampling reuses the animation module's track
// sampler (linear interpolation on position, Euler rotation and scale).
[[nodiscard]] bool sampleAnimationClip(const scene::AnimationClip &clip, f32 time,
                                       scene::TransformComponent &out);

} // namespace apex::editor
