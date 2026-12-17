#pragma once

// Headless editor session: scene document + stable selection + command undo +
// dock layout + gizmo drag + play-in-editor with script hot reload. The window
// (Editor.cpp) only draws and forwards input to this object, and the headless
// ApexEditorCheck exercises the same API.

#include <memory>
#include <string>
#include <vector>

#include "core/arena.h"
#include "core/world.h"
#include "editor/EditorCommands.h"
#include "editor/EditorDocument.h"
#include "editor/EditorGizmo.h"
#include "editor/EditorLayout.h"
#include "script/bindings.h"
#include "script/hot_reload.h"
#include "script/vm.h"

namespace apex {
namespace audio {
class Audio;
}
namespace ui {
class Context;
}
namespace scene {
struct SceneError;
}
} // namespace apex

namespace apex::editor {

enum class EditorMode : u8 {
    Edit = 0,
    Playing,
};

class EditorCore {
public:
    EditorCore();
    ~EditorCore() = default;
    EditorCore(const EditorCore &) = delete;
    EditorCore &operator=(const EditorCore &) = delete;

    // ---- Scene document ---------------------------------------------------
    [[nodiscard]] EditorScene &scene() noexcept { return scene_; }
    [[nodiscard]] const EditorScene &scene() const noexcept { return scene_; }
    [[nodiscard]] const SceneNode *node(NodeId id) const noexcept { return scene_.find(id); }
    [[nodiscard]] SceneNode *node(NodeId id) noexcept { return scene_.find(id); }

    void newScene();
    [[nodiscard]] bool loadSceneFile(const char *path,
                                     scene::SceneError *error = nullptr);
    [[nodiscard]] bool saveSceneFile(const char *path, const char *sceneName = nullptr,
                                     scene::SceneError *error = nullptr);
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    void setDirty(bool dirty) noexcept { dirty_ = dirty; }
    [[nodiscard]] const std::string &scenePath() const noexcept { return scenePath_; }
    void setScenePath(const char *path);
    [[nodiscard]] const std::string &sceneName() const noexcept { return sceneName_; }

    // ---- Selection --------------------------------------------------------
    void select(NodeId id, bool additive = false);
    void deselect(NodeId id);
    void clearSelection();
    [[nodiscard]] bool isSelected(NodeId id) const noexcept;
    [[nodiscard]] const std::vector<NodeId> &selection() const noexcept { return selection_; }
    [[nodiscard]] NodeId activeNode() const noexcept { return active_; }

    // ---- Inspector / scene edits (each one becomes a command) ------------
    [[nodiscard]] bool renameNode(NodeId id, const char *name);
    [[nodiscard]] bool setNodeTransform(NodeId id,
                                        const scene::TransformComponent &transform);
    [[nodiscard]] bool setNodeRender(NodeId id, const scene::RenderComponent &render);
    [[nodiscard]] bool setNodeParent(NodeId id, NodeId parent);
    [[nodiscard]] NodeId createNode(const char *name = nullptr, NodeId parent = kNoNode,
                                   renderer::MeshId mesh = renderer::MeshId::Box,
                                   Vec3 position = Vec3(0.0f, 0.5f, 0.0f),
                                   Vec3 scale = Vec3(1.0f, 1.0f, 1.0f));
    [[nodiscard]] bool deleteSelected();
    [[nodiscard]] bool deleteNodes(const std::vector<NodeId> &roots);
    [[nodiscard]] std::vector<NodeId> duplicateSelected();

    // ---- Undo / redo ------------------------------------------------------
    [[nodiscard]] CommandStack &commands() noexcept { return commands_; }
    [[nodiscard]] const CommandStack &commands() const noexcept { return commands_; }
    [[nodiscard]] bool undo();
    [[nodiscard]] bool redo();

    // ---- Layout -----------------------------------------------------------
    [[nodiscard]] EditorLayout &layout() noexcept { return layout_; }
    [[nodiscard]] const EditorLayout &layout() const noexcept { return layout_; }
    [[nodiscard]] bool saveLayout(const char *path, const char *name) const;
    [[nodiscard]] bool loadLayout(const char *path, const char *name);

    // ---- Gizmo ------------------------------------------------------------
    [[nodiscard]] GizmoSettings &gizmoSettings() noexcept { return gizmo_; }
    [[nodiscard]] const GizmoSettings &gizmoSettings() const noexcept { return gizmo_; }
    void setGizmoMode(GizmoMode mode) noexcept { gizmo_.mode = mode; }
    [[nodiscard]] GizmoMode gizmoMode() const noexcept { return gizmo_.mode; }
    void setSnap(bool enabled) noexcept { gizmo_.snap = enabled; }
    [[nodiscard]] bool snapEnabled() const noexcept { return gizmo_.snap; }
    [[nodiscard]] bool beginGizmoDrag(GizmoAxis axis);
    [[nodiscard]] bool updateGizmoDrag(f32 rawDelta);
    [[nodiscard]] bool endGizmoDrag();
    [[nodiscard]] bool cancelGizmoDrag();
    [[nodiscard]] bool gizmoDragging() const noexcept { return drag_.active; }
    [[nodiscard]] Vec3 selectionPivot() const noexcept;

    // ---- World sync -------------------------------------------------------
    void syncWorld(World &world) const;

    // ---- Play in editor and hot reload -----------------------------------
    [[nodiscard]] bool play(World &world, const char *scriptPath = nullptr,
                            audio::Audio *audio = nullptr, ui::Context *ui = nullptr,
                            script::ScriptError *error = nullptr);
    [[nodiscard]] bool stop(World &world);
    [[nodiscard]] bool tickPlay(World &world, f32 dt,
                                script::ScriptError *error = nullptr);
    [[nodiscard]] bool playing() const noexcept { return mode_ == EditorMode::Playing; }
    [[nodiscard]] EditorMode mode() const noexcept { return mode_; }

    [[nodiscard]] script::ScriptHotReload::PollResult pollScriptHotReload(
        script::ScriptError *error = nullptr);
    void setScriptPath(const char *path);
    [[nodiscard]] const std::string &scriptPath() const noexcept { return scriptPath_; }
    [[nodiscard]] bool scriptLoaded() const noexcept { return scriptLoaded_; }
    [[nodiscard]] u32 scriptReloadCount() const noexcept { return scriptReloadCount_; }
    [[nodiscard]] script::VM *scriptVm() noexcept { return &vm_; }
    [[nodiscard]] const script::VM *scriptVm() const noexcept { return &vm_; }

    // Scene file hot reload in edit mode. The reload is a command, so undo
    // restores the edited scene.
    enum class SceneReload : u8 { Unchanged = 0, Reloaded = 1, Failed = 2 };
    void watchSceneFile(const char *path);
    [[nodiscard]] SceneReload pollSceneHotReload(scene::SceneError *error = nullptr);

    [[nodiscard]] const std::string &lastMessage() const noexcept { return lastMessage_; }
    [[nodiscard]] const script::ScriptError &lastScriptError() const noexcept
    {
        return lastError_;
    }

private:
    [[nodiscard]] bool canEdit() const noexcept;
    [[nodiscard]] bool executeCommand(std::unique_ptr<Command> command);
    void pruneSelection() noexcept;
    void setMessage(const std::string &message);
    void refreshSceneWatchHash() noexcept;

    EditorScene scene_;
    std::vector<NodeId> selection_;
    NodeId active_ = kNoNode;
    CommandStack commands_;
    EditorLayout layout_;
    GizmoSettings gizmo_{};
    GizmoDragState drag_{};
    bool dirty_ = false;
    std::string scenePath_;
    std::string sceneName_ = "scene";

    memory::ArenaAllocator ioArena_;
    World ioWorld_;
    bool ioReady_ = false;

    EditorMode mode_ = EditorMode::Edit;
    EditorScene editSnapshot_;
    std::vector<NodeId> editSelection_;
    NodeId editActive_ = kNoNode;
    World *playWorld_ = nullptr;
    script::VM vm_;
    script::ScriptBindings bindings_;
    script::ScriptHotReload hotReload_;
    std::string scriptPath_;
    bool scriptLoaded_ = false;
    u32 scriptReloadCount_ = 0;
    script::ScriptError lastError_{};

    std::string sceneWatchPath_;
    u64 sceneWatchHash_ = 0;
    bool sceneWatchActive_ = false;

    std::string lastMessage_;
};

} // namespace apex::editor
