#include "editor/EditorDocument.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "animation/clip.h"

namespace apex::editor {

void EditorScene::clear() noexcept
{
    nodes_.clear();
    nextId_ = 1;
    hasTerrain = false;
    terrain.clear();
}

const SceneNode *EditorScene::find(NodeId id) const noexcept
{
    if (id == kNoNode) {
        return nullptr;
    }
    for (const SceneNode &node : nodes_) {
        if (node.id == id) {
            return &node;
        }
    }
    return nullptr;
}

SceneNode *EditorScene::find(NodeId id) noexcept
{
    if (id == kNoNode) {
        return nullptr;
    }
    for (SceneNode &node : nodes_) {
        if (node.id == id) {
            return &node;
        }
    }
    return nullptr;
}

u32 EditorScene::indexOf(NodeId id) const noexcept
{
    for (usize i = 0; i < nodes_.size(); ++i) {
        if (nodes_[i].id == id) {
            return static_cast<u32>(i);
        }
    }
    return 0xFFFFFFFFu;
}

SceneNode EditorScene::makeNode(NodeId parent, const char *name, renderer::MeshId mesh,
                                renderer::TextureId texture, Vec3 position, Vec3 scale)
{
    SceneNode node;
    node.id = nextId_++;
    node.parent = parent;
    node.transform.position = position;
    node.transform.scale = scale;
    node.hasRender = true;
    node.render = scene::RenderComponent{};
    node.render.mesh = mesh;
    node.render.texture = texture;
    node.render.color = packColor(Vec3(0.8f, 0.8f, 0.85f));
    if (name != nullptr && name[0] != '\0') {
        node.name = name;
    } else {
        char generated[32];
        std::snprintf(generated, sizeof(generated), "Entity %llu",
                      static_cast<unsigned long long>(node.id));
        node.name = generated;
    }
    return node;
}

bool EditorScene::insertNodeAt(const SceneNode &node, u32 index)
{
    if (node.id == kNoNode) {
        return false;
    }
    if (find(node.id) != nullptr) {
        return false;
    }
    const u32 at = std::min(index, static_cast<u32>(nodes_.size()));
    nodes_.insert(nodes_.begin() + static_cast<std::ptrdiff_t>(at), node);
    if (node.id >= nextId_) {
        nextId_ = node.id + 1u;
    }
    return true;
}

bool EditorScene::eraseNode(NodeId id) noexcept
{
    for (usize i = 0; i < nodes_.size(); ++i) {
        if (nodes_[i].id == id) {
            nodes_.erase(nodes_.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    }
    return false;
}

std::vector<NodeId> EditorScene::childrenOf(NodeId parent) const
{
    std::vector<NodeId> out;
    for (const SceneNode &node : nodes_) {
        if (node.parent == parent) {
            out.push_back(node.id);
        }
    }
    return out;
}

bool EditorScene::isDescendant(NodeId child, NodeId ancestor) const noexcept
{
    if (child == kNoNode || ancestor == kNoNode || child == ancestor) {
        return false;
    }
    const SceneNode *node = find(child);
    u32 guard = 0;
    while (node != nullptr && node->parent != kNoNode && guard <= nodes_.size()) {
        if (node->parent == ancestor) {
            return true;
        }
        node = find(node->parent);
        ++guard;
    }
    return false;
}

void EditorScene::collectSubtree(NodeId root, std::vector<NodeId> &out) const
{
    if (root == kNoNode || find(root) == nullptr) {
        return;
    }
    std::vector<NodeId> visited;
    std::vector<NodeId> stack;
    stack.push_back(root);
    while (!stack.empty()) {
        const NodeId current = stack.back();
        stack.pop_back();
        bool seen = false;
        for (NodeId value : visited) {
            if (value == current) {
                seen = true;
                break;
            }
        }
        if (seen) {
            continue;
        }
        visited.push_back(current);
        out.push_back(current);
        // Push children in reverse order so DFS follows document order.
        const std::vector<NodeId> children = childrenOf(current);
        for (usize i = children.size(); i > 0; --i) {
            stack.push_back(children[i - 1u]);
        }
    }
}

void EditorScene::flatten(NodeId id, u32 depth, std::vector<NodeId> &visited,
                          std::vector<HierarchyRow> &out) const
{
    for (NodeId value : visited) {
        if (value == id) {
            return;
        }
    }
    const SceneNode *node = find(id);
    if (node == nullptr) {
        return;
    }
    visited.push_back(id);
    HierarchyRow row;
    row.id = id;
    row.depth = depth;
    unsigned char hasChildren = 0;
    for (const SceneNode &candidate : nodes_) {
        if (candidate.parent == id) {
            hasChildren = 1;
            break;
        }
    }
    row.hasChildren = hasChildren != 0;
    out.push_back(row);
    for (const SceneNode &candidate : nodes_) {
        if (candidate.parent == id) {
            flatten(candidate.id, depth + 1u, visited, out);
        }
    }
}

void EditorScene::flatHierarchy(std::vector<HierarchyRow> &out) const
{
    out.clear();
    std::vector<NodeId> visited;
    for (const SceneNode &node : nodes_) {
        const bool parentExists = node.parent != kNoNode && find(node.parent) != nullptr;
        if (!parentExists) {
            flatten(node.id, 0u, visited, out);
        }
    }
    // Orphaned cycles (not expected from editor actions) still show up.
    for (const SceneNode &node : nodes_) {
        bool shown = false;
        for (NodeId value : visited) {
            if (value == node.id) {
                shown = true;
                break;
            }
        }
        if (!shown) {
            flatten(node.id, 0u, visited, out);
        }
    }
}

bool EditorScene::sameTransform(const scene::TransformComponent &a,
                                const scene::TransformComponent &b) noexcept
{
    const f32 eps = 1e-5f;
    return std::fabs(a.position.x - b.position.x) <= eps &&
           std::fabs(a.position.y - b.position.y) <= eps &&
           std::fabs(a.position.z - b.position.z) <= eps &&
           std::fabs(a.rotation.x - b.rotation.x) <= eps &&
           std::fabs(a.rotation.y - b.rotation.y) <= eps &&
           std::fabs(a.rotation.z - b.rotation.z) <= eps &&
           std::fabs(a.scale.x - b.scale.x) <= eps &&
           std::fabs(a.scale.y - b.scale.y) <= eps &&
           std::fabs(a.scale.z - b.scale.z) <= eps;
}

bool EditorScene::sameRender(const scene::RenderComponent &a,
                             const scene::RenderComponent &b) noexcept
{
    const f32 eps = 1e-5f;
    return a.mesh == b.mesh && a.texture == b.texture && a.color == b.color &&
           std::fabs(a.roughness - b.roughness) <= eps &&
           std::fabs(a.metallic - b.metallic) <= eps &&
           std::fabs(a.emissive.x - b.emissive.x) <= eps &&
           std::fabs(a.emissive.y - b.emissive.y) <= eps &&
           std::fabs(a.emissive.z - b.emissive.z) <= eps &&
           a.assetToken == b.assetToken &&
           std::strcmp(a.assetPath, b.assetPath) == 0;
}

bool EditorScene::sameAnimation(const scene::AnimationComponent &a,
                                const scene::AnimationComponent &b) noexcept
{
    if (a.clipCount != b.clipCount) {
        return false;
    }
    for (u32 c = 0; c < a.clipCount && c < scene::kMaxAnimationClips; ++c) {
        const scene::AnimationClip &ca = a.clips[c];
        const scene::AnimationClip &cb = b.clips[c];
        if (std::strcmp(ca.name, cb.name) != 0 ||
            std::fabs(ca.duration - cb.duration) > 1e-5f || ca.loop != cb.loop ||
            ca.keyCount != cb.keyCount) {
            return false;
        }
        for (u32 k = 0; k < ca.keyCount && k < scene::kMaxAnimationKeys; ++k) {
            if (std::fabs(ca.keys[k].time - cb.keys[k].time) > 1e-5f ||
                !sameTransform(ca.keys[k].transform, cb.keys[k].transform)) {
                return false;
            }
        }
    }
    return true;
}

bool sampleAnimationClip(const scene::AnimationClip &clip, f32 time,
                         scene::TransformComponent &out)
{
    if (clip.keyCount == 0u) {
        return false;
    }
    const f32 duration = clip.duration > 0.0f ? clip.duration : 0.0f;
    f32 local = time;
    if (duration > 0.0f) {
        if (clip.loop) {
            local = std::fmod(local, duration);
            if (local < 0.0f) {
                local += duration;
            }
        } else {
            local = clampf(local, 0.0f, duration);
        }
    } else {
        local = 0.0f;
    }
    const scene::AnimationKey &first = clip.keys[0];
    animation::Track positionTrack;
    animation::Track rotationTrack;
    animation::Track scaleTrack;
    positionTrack.path = animation::TrackPath::Translation;
    rotationTrack.path = animation::TrackPath::Rotation;
    scaleTrack.path = animation::TrackPath::Scale;
    for (u32 k = 0; k < clip.keyCount && k < scene::kMaxAnimationKeys; ++k) {
        const scene::AnimationKey &key = clip.keys[k];
        positionTrack.times.push_back(key.time);
        positionTrack.values.push_back(key.transform.position.x);
        positionTrack.values.push_back(key.transform.position.y);
        positionTrack.values.push_back(key.transform.position.z);
        rotationTrack.times.push_back(key.time);
        rotationTrack.values.push_back(key.transform.rotation.x);
        rotationTrack.values.push_back(key.transform.rotation.y);
        rotationTrack.values.push_back(key.transform.rotation.z);
        scaleTrack.times.push_back(key.time);
        scaleTrack.values.push_back(key.transform.scale.x);
        scaleTrack.values.push_back(key.transform.scale.y);
        scaleTrack.values.push_back(key.transform.scale.z);
    }
    out.position = animation::sampleVec3Track(positionTrack, local, first.transform.position);
    out.rotation = animation::sampleVec3Track(rotationTrack, local, first.transform.rotation);
    out.scale = animation::sampleVec3Track(scaleTrack, local, first.transform.scale);
    return true;
}

void EditorScene::syncToWorld(World &world) const
{
    world.clear();
    std::vector<std::pair<NodeId, Entity>> map;
    map.reserve(nodes_.size());
    for (const SceneNode &node : nodes_) {
        const Entity entity = world.createEntity();
        if (!entity.valid()) {
            break;
        }
        world.setLocalTransformRaw(entity, node.transform);
        world.setNameRaw(entity, node.name.c_str());
        if (node.hasRender) {
            world.setRenderRaw(entity, node.render);
        }
        if (node.hasCollider) {
            world.setCollider(entity, node.collider);
        }
        if (node.hasLight) {
            world.setLightComponent(entity, node.light);
        }
        if (!node.script.empty()) {
            world.setScript(entity, node.script.c_str());
        }
        if (node.hasAnimation && node.animation.clipCount > 0u) {
            world.setAnimationRaw(entity, node.animation);
        }
        map.push_back(std::pair<NodeId, Entity>{node.id, entity});
    }
    for (const SceneNode &node : nodes_) {
        if (node.parent == kNoNode) {
            continue;
        }
        Entity childEntity = Entity::invalid();
        Entity parentEntity = Entity::invalid();
        for (const auto &entry : map) {
            if (entry.first == node.id) {
                childEntity = entry.second;
            } else if (entry.first == node.parent) {
                parentEntity = entry.second;
            }
        }
        if (childEntity.valid() && parentEntity.valid()) {
            (void)world.setParent(childEntity, parentEntity);
        }
    }
    if (hasTerrain && terrain.valid()) {
        world.setTerrain(terrain);
    }
    world.updateTransforms();
}

void EditorScene::loadFromWorld(const World &world)
{
    clear();
    if (world.hasTerrain()) {
        hasTerrain = true;
        terrain = world.terrain();
    }
    std::vector<NodeId> slotToNode(static_cast<usize>(world.count()) + 1u, kNoNode);
    for (u32 slot = 0; slot < world.count(); ++slot) {
        if (!world.isAlive(slot)) {
            continue;
        }
        const Entity entity = world.entityAt(slot);
        SceneNode node;
        node.id = nextId_++;
        node.name = world.nameOf(entity);
        node.transform = world.localTransform(entity);
        node.hasRender = world.hasRenderAt(slot);
        if (const scene::RenderComponent *render = world.getComponent<scene::RenderComponent>(entity)) {
            node.render = *render;
        }
        if (const scene::ColliderComponent *collider = world.colliderAt(entity)) {
            node.hasCollider = true;
            node.collider = *collider;
        }
        if (const scene::LightComponent *light = world.lightComponentAt(entity)) {
            node.hasLight = true;
            node.light = *light;
        }
        if (world.hasComponent<scene::ScriptComponent>(entity)) {
            node.script = world.scriptAt(entity);
        }
        if (const scene::AnimationComponent *anim = world.animationAt(entity)) {
            node.hasAnimation = true;
            node.animation = *anim;
        }
        nodes_.push_back(node);
        slotToNode[slot] = node.id;
    }
    // Second pass using slot order and the World parent links.
    usize nodeIndex = 0;
    for (u32 slot = 0; slot < world.count(); ++slot) {
        if (!world.isAlive(slot)) {
            continue;
        }
        if (nodeIndex >= nodes_.size()) {
            break;
        }
        const Entity entity = world.entityAt(slot);
        const Entity parent = world.parentOf(entity);
        if (parent.valid() && parent.index < slotToNode.size() &&
            slotToNode[parent.index] != kNoNode) {
            nodes_[nodeIndex].parent = slotToNode[parent.index];
        }
        ++nodeIndex;
    }
}

} // namespace apex::editor
