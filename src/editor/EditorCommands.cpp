#include "editor/EditorCommands.h"

#include <algorithm>
#include <utility>

namespace apex::editor {

bool TransformNodesCommand::execute(EditorScene &scene)
{
    bool any = false;
    for (const TransformEntry &entry : entries_) {
        SceneNode *node = scene.find(entry.id);
        if (node == nullptr) {
            return false;
        }
        node->transform = entry.after;
        any = true;
    }
    return any;
}

bool TransformNodesCommand::undo(EditorScene &scene)
{
    bool any = false;
    for (const TransformEntry &entry : entries_) {
        SceneNode *node = scene.find(entry.id);
        if (node == nullptr) {
            return false;
        }
        node->transform = entry.before;
        any = true;
    }
    return any;
}

bool RenameNodeCommand::execute(EditorScene &scene)
{
    SceneNode *node = scene.find(id_);
    if (node == nullptr) {
        return false;
    }
    node->name = after_;
    return true;
}

bool RenameNodeCommand::undo(EditorScene &scene)
{
    SceneNode *node = scene.find(id_);
    if (node == nullptr) {
        return false;
    }
    node->name = before_;
    return true;
}

bool RenderNodeCommand::execute(EditorScene &scene)
{
    SceneNode *node = scene.find(id_);
    if (node == nullptr) {
        return false;
    }
    node->render = after_;
    node->hasRender = true;
    return true;
}

bool RenderNodeCommand::undo(EditorScene &scene)
{
    SceneNode *node = scene.find(id_);
    if (node == nullptr) {
        return false;
    }
    node->render = before_;
    return true;
}

bool AnimationNodeCommand::execute(EditorScene &scene)
{
    SceneNode *node = scene.find(id_);
    if (node == nullptr) {
        return false;
    }
    node->animation = after_;
    node->hasAnimation = after_.clipCount > 0u;
    return true;
}

bool AnimationNodeCommand::undo(EditorScene &scene)
{
    SceneNode *node = scene.find(id_);
    if (node == nullptr) {
        return false;
    }
    node->animation = before_;
    node->hasAnimation = before_.clipCount > 0u;
    return true;
}

bool RigNodeCommand::execute(EditorScene &scene)
{
    SceneNode *node = scene.find(id_);
    if (node == nullptr) {
        return false;
    }
    node->rig = after_;
    node->hasRig = afterHas_;
    return true;
}

bool RigNodeCommand::undo(EditorScene &scene)
{
    SceneNode *node = scene.find(id_);
    if (node == nullptr) {
        return false;
    }
    node->rig = before_;
    node->hasRig = beforeHas_;
    return true;
}

bool ParentNodeCommand::execute(EditorScene &scene)
{
    SceneNode *node = scene.find(child_);
    if (node == nullptr || (after_ != kNoNode && scene.find(after_) == nullptr)) {
        return false;
    }
    node->parent = after_;
    return true;
}

bool ParentNodeCommand::undo(EditorScene &scene)
{
    SceneNode *node = scene.find(child_);
    if (node == nullptr) {
        return false;
    }
    node->parent = before_;
    return true;
}

bool CreateNodesCommand::execute(EditorScene &scene)
{
    if (entries_.empty()) {
        return false;
    }
    for (const NodeEntry &entry : entries_) {
        if (!scene.insertNodeAt(entry.node, entry.index)) {
            // Roll back inserted nodes when a later one fails.
            for (const NodeEntry &inserted : entries_) {
                (void)scene.eraseNode(inserted.node.id);
            }
            return false;
        }
    }
    return true;
}

bool CreateNodesCommand::undo(EditorScene &scene)
{
    for (const NodeEntry &entry : entries_) {
        (void)scene.eraseNode(entry.node.id);
    }
    return true;
}

bool DeleteNodesCommand::execute(EditorScene &scene)
{
    if (entries_.empty()) {
        return false;
    }
    for (const NodeEntry &entry : entries_) {
        if (!scene.eraseNode(entry.node.id)) {
            return false;
        }
    }
    return true;
}

bool DeleteNodesCommand::undo(EditorScene &scene)
{
    for (const NodeEntry &entry : entries_) {
        if (!scene.insertNodeAt(entry.node, entry.index)) {
            return false;
        }
    }
    return true;
}

bool ReplaceSceneCommand::execute(EditorScene &scene)
{
    scene = after_;
    return true;
}

bool ReplaceSceneCommand::undo(EditorScene &scene)
{
    scene = before_;
    return true;
}

bool PlaceAssetCommand::execute(EditorScene &scene)
{
    return scene.insertNodeAt(entry_.node, entry_.index);
}

bool PlaceAssetCommand::undo(EditorScene &scene)
{
    return scene.eraseNode(entry_.node.id);
}

bool ReplaceAssetCommand::execute(EditorScene &scene)
{
    SceneNode *node = scene.find(id_);
    if (node == nullptr) {
        return false;
    }
    node->render = after_;
    node->hasRender = true;
    return true;
}

bool ReplaceAssetCommand::undo(EditorScene &scene)
{
    SceneNode *node = scene.find(id_);
    if (node == nullptr) {
        return false;
    }
    node->render = before_;
    node->hasRender = beforeHasRender_;
    return true;
}

bool TerrainCommand::execute(EditorScene &scene)
{
    scene.terrain = after_;
    scene.hasTerrain = afterHas_;
    return true;
}

bool TerrainCommand::undo(EditorScene &scene)
{
    scene.terrain = before_;
    scene.hasTerrain = beforeHas_;
    return true;
}

bool CommandStack::execute(std::unique_ptr<Command> command, EditorScene &scene)
{
    if (command == nullptr) {
        return false;
    }
    if (!command->execute(scene)) {
        return false;
    }
    redo_.clear();
    undo_.push_back(std::move(command));
    if (undo_.size() > kMaxDepth) {
        undo_.erase(undo_.begin());
    }
    return true;
}

bool CommandStack::undo(EditorScene &scene)
{
    if (undo_.empty()) {
        return false;
    }
    Command &command = *undo_.back();
    if (!command.undo(scene)) {
        return false;
    }
    redo_.push_back(std::move(undo_.back()));
    undo_.pop_back();
    return true;
}

bool CommandStack::redo(EditorScene &scene)
{
    if (redo_.empty()) {
        return false;
    }
    Command &command = *redo_.back();
    if (!command.execute(scene)) {
        return false;
    }
    undo_.push_back(std::move(redo_.back()));
    redo_.pop_back();
    return true;
}

void CommandStack::clear() noexcept
{
    undo_.clear();
    redo_.clear();
}

const char *CommandStack::undoName() const noexcept
{
    return undo_.empty() ? "" : undo_.back()->name();
}

const char *CommandStack::redoName() const noexcept
{
    return redo_.empty() ? "" : redo_.back()->name();
}

} // namespace apex::editor
