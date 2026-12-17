#pragma once

// Command-based undo/redo for every scene edit: transforms, names, render
// properties, hierarchy links, creates, deletes and duplicates. Each command
// stores the exact before/after data, so undo and redo are deterministic and
// do not depend on snapshots of the whole scene.

#include <memory>
#include <string>
#include <vector>

#include "editor/EditorDocument.h"

namespace apex::editor {

class Command {
public:
    virtual ~Command() = default;
    [[nodiscard]] virtual const char *name() const noexcept = 0;
    [[nodiscard]] virtual bool execute(EditorScene &scene) = 0;
    [[nodiscard]] virtual bool undo(EditorScene &scene) = 0;
};

struct TransformEntry {
    NodeId id = kNoNode;
    scene::TransformComponent before{};
    scene::TransformComponent after{};
};

class TransformNodesCommand final : public Command {
public:
    explicit TransformNodesCommand(std::vector<TransformEntry> entries)
        : entries_(std::move(entries))
    {
    }
    [[nodiscard]] const char *name() const noexcept override { return "Transform"; }
    [[nodiscard]] bool execute(EditorScene &scene) override;
    [[nodiscard]] bool undo(EditorScene &scene) override;
    [[nodiscard]] const std::vector<TransformEntry> &entries() const noexcept { return entries_; }

private:
    std::vector<TransformEntry> entries_;
};

class RenameNodeCommand final : public Command {
public:
    RenameNodeCommand(NodeId id, std::string before, std::string after)
        : id_(id), before_(std::move(before)), after_(std::move(after))
    {
    }
    [[nodiscard]] const char *name() const noexcept override { return "Renommer"; }
    [[nodiscard]] bool execute(EditorScene &scene) override;
    [[nodiscard]] bool undo(EditorScene &scene) override;

private:
    NodeId id_ = kNoNode;
    std::string before_;
    std::string after_;
};

class RenderNodeCommand final : public Command {
public:
    RenderNodeCommand(NodeId id, scene::RenderComponent before, scene::RenderComponent after)
        : id_(id), before_(before), after_(after)
    {
    }
    [[nodiscard]] const char *name() const noexcept override { return "Materiau"; }
    [[nodiscard]] bool execute(EditorScene &scene) override;
    [[nodiscard]] bool undo(EditorScene &scene) override;

private:
    NodeId id_ = kNoNode;
    scene::RenderComponent before_{};
    scene::RenderComponent after_{};
};

class AnimationNodeCommand final : public Command {
public:
    AnimationNodeCommand(NodeId id, scene::AnimationComponent before,
                         scene::AnimationComponent after,
                         const char *label = "Animation")
        : id_(id), before_(before), after_(after), label_(label != nullptr ? label : "Animation")
    {
    }
    [[nodiscard]] const char *name() const noexcept override { return label_.c_str(); }
    [[nodiscard]] bool execute(EditorScene &scene) override;
    [[nodiscard]] bool undo(EditorScene &scene) override;

private:
    NodeId id_ = kNoNode;
    scene::AnimationComponent before_{};
    scene::AnimationComponent after_{};
    std::string label_;
};

class ParentNodeCommand final : public Command {
public:
    ParentNodeCommand(NodeId child, NodeId before, NodeId after)
        : child_(child), before_(before), after_(after)
    {
    }
    [[nodiscard]] const char *name() const noexcept override { return "Hierarchie"; }
    [[nodiscard]] bool execute(EditorScene &scene) override;
    [[nodiscard]] bool undo(EditorScene &scene) override;

private:
    NodeId child_ = kNoNode;
    NodeId before_ = kNoNode;
    NodeId after_ = kNoNode;
};

struct NodeEntry {
    u32 index = 0;
    SceneNode node;
};

// Adds one or more nodes (new entity, duplicate). Undo removes them and redo
// puts them back with the same stable ids and vector positions.
class CreateNodesCommand final : public Command {
public:
    explicit CreateNodesCommand(std::vector<NodeEntry> entries)
        : entries_(std::move(entries))
    {
    }
    [[nodiscard]] const char *name() const noexcept override { return "Creer"; }
    [[nodiscard]] bool execute(EditorScene &scene) override;
    [[nodiscard]] bool undo(EditorScene &scene) override;
    [[nodiscard]] const std::vector<NodeEntry> &entries() const noexcept { return entries_; }

private:
    std::vector<NodeEntry> entries_;
};

// Removes a subtree (parent and descendants) and restores the exact order.
class DeleteNodesCommand final : public Command {
public:
    explicit DeleteNodesCommand(std::vector<NodeEntry> entries)
        : entries_(std::move(entries))
    {
    }
    [[nodiscard]] const char *name() const noexcept override { return "Supprimer"; }
    [[nodiscard]] bool execute(EditorScene &scene) override;
    [[nodiscard]] bool undo(EditorScene &scene) override;
    [[nodiscard]] const std::vector<NodeEntry> &entries() const noexcept { return entries_; }

private:
    std::vector<NodeEntry> entries_;
};

// Whole-scene replacement (external scene hot reload); still a command so undo
// brings the previous edited scene back.
class ReplaceSceneCommand final : public Command {
public:
    ReplaceSceneCommand(EditorScene before, EditorScene after)
        : before_(std::move(before)), after_(std::move(after))
    {
    }
    [[nodiscard]] const char *name() const noexcept override { return "Recharger"; }
    [[nodiscard]] bool execute(EditorScene &scene) override;
    [[nodiscard]] bool undo(EditorScene &scene) override;

private:
    EditorScene before_;
    EditorScene after_;
};

class CommandStack {
public:
    static constexpr u32 kMaxDepth = 256;

    [[nodiscard]] bool execute(std::unique_ptr<Command> command, EditorScene &scene);
    [[nodiscard]] bool undo(EditorScene &scene);
    [[nodiscard]] bool redo(EditorScene &scene);
    void clear() noexcept;

    [[nodiscard]] bool canUndo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool canRedo() const noexcept { return !redo_.empty(); }
    [[nodiscard]] u32 undoCount() const noexcept { return static_cast<u32>(undo_.size()); }
    [[nodiscard]] u32 redoCount() const noexcept { return static_cast<u32>(redo_.size()); }
    [[nodiscard]] const char *undoName() const noexcept;
    [[nodiscard]] const char *redoName() const noexcept;

private:
    std::vector<std::unique_ptr<Command>> undo_;
    std::vector<std::unique_ptr<Command>> redo_;
};

} // namespace apex::editor
