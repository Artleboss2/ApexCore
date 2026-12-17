#include "editor/EditorCore.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#ifdef _WIN32
#include <io.h>
#else
#include <dirent.h>
#endif

#include "audio/audio.h"
#include "scene/scene_format.h"
#include "ui/ui.h"

namespace apex::editor {

namespace {

const char *baseName(const std::string &path) noexcept
{
    const char *text = path.c_str();
    const char *slash = std::strrchr(text, '/');
    const char *backslash = std::strrchr(text, '\\');
    if (slash == nullptr || (backslash != nullptr && backslash > slash)) {
        slash = backslash;
    }
    return slash != nullptr ? slash + 1 : text;
}

u64 fnv1a(const std::string &text) noexcept
{
    u64 hash = 1469598103934665603ULL;
    for (unsigned char c : text) {
        hash ^= static_cast<u64>(c);
        hash *= 1099511628211ULL;
    }
    return hash;
}

bool readTextFile(const std::string &path, std::string &out)
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    out.clear();
    char buffer[4096];
    usize read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        out.append(buffer, read);
    }
    const bool ok = std::ferror(file) == 0;
    std::fclose(file);
    return ok;
}

scene::SceneError localError(u32 line, u32 column, const char *message) noexcept
{
    scene::SceneError error;
    error.line = line;
    error.column = column;
    std::snprintf(error.message, sizeof(error.message), "%s", message != nullptr ? message : "");
    return error;
}

} // namespace

EditorCore::EditorCore()
    : ioArena_(8u * 1024u * 1024u)
{
    layout_.resetDefault();
    ioReady_ = ioWorld_.init(ioArena_, 4096);
}

void EditorCore::setMessage(const std::string &message)
{
    lastMessage_ = message;
}

bool EditorCore::canEdit() const noexcept
{
    return mode_ == EditorMode::Edit && !drag_.active;
}

void EditorCore::pruneSelection() noexcept
{
    std::vector<NodeId> kept;
    kept.reserve(selection_.size());
    for (NodeId id : selection_) {
        if (scene_.find(id) != nullptr) {
            kept.push_back(id);
        }
    }
    selection_.swap(kept);
    if (active_ != kNoNode && scene_.find(active_) == nullptr) {
        active_ = selection_.empty() ? kNoNode : selection_.back();
    }
    if (active_ == kNoNode && !selection_.empty()) {
        active_ = selection_.back();
    }
}

// ---------------------------------------------------------------- scene files

void EditorCore::newScene()
{
    if (playing()) {
        return;
    }
    scene_.clear();
    commands_.clear();
    selection_.clear();
    active_ = kNoNode;
    drag_ = GizmoDragState{};
    dirty_ = false;
    scenePath_.clear();
    sceneName_ = "scene";
    sceneWatchActive_ = false;
    sceneWatchPath_.clear();
    setMessage("nouvelle scene");
}

bool EditorCore::loadSceneFile(const char *path, scene::SceneError *error)
{
    if (playing()) {
        if (error != nullptr) {
            *error = localError(0, 0, "cannot load a scene while playing");
        }
        return false;
    }
    if (path == nullptr || path[0] == '\0') {
        if (error != nullptr) {
            *error = localError(0, 0, "no scene path");
        }
        return false;
    }
    if (!ioReady_) {
        if (error != nullptr) {
            *error = localError(0, 0, "scene io world is not initialized");
        }
        return false;
    }
    scene::SceneInfo info;
    scene::SceneError local;
    if (!scene::loadSceneText(ioWorld_, path, &info, &local)) {
        if (error != nullptr) {
            *error = local;
        }
        setMessage(local.message[0] != '\0' ? local.message : "scene load failed");
        return false;
    }
    scene_.loadFromWorld(ioWorld_);
    commands_.clear();
    selection_.clear();
    active_ = kNoNode;
    drag_ = GizmoDragState{};
    dirty_ = false;
    scenePath_ = path;
    sceneName_ = info.name[0] != '\0' ? info.name : baseName(scenePath_);
    watchSceneFile(path);
    setMessage(std::string("scene chargee: ") + scenePath_);
    return true;
}

bool EditorCore::saveSceneFile(const char *path, const char *sceneName,
                               scene::SceneError *error)
{
    if (playing()) {
        if (error != nullptr) {
            *error = localError(0, 0, "cannot save a scene while playing");
        }
        return false;
    }
    if (path == nullptr || path[0] == '\0') {
        if (error != nullptr) {
            *error = localError(0, 0, "no scene path");
        }
        return false;
    }
    if (!ioReady_) {
        if (error != nullptr) {
            *error = localError(0, 0, "scene io world is not initialized");
        }
        return false;
    }
    scene_.syncToWorld(ioWorld_);
    std::string name;
    if (sceneName != nullptr && sceneName[0] != '\0') {
        name = sceneName;
    } else if (!sceneName_.empty()) {
        name = sceneName_;
    } else {
        name = baseName(std::string(path));
    }
    scene::SceneError local;
    if (!scene::saveSceneText(ioWorld_, path, name.c_str(), &local)) {
        if (error != nullptr) {
            *error = local;
        }
        setMessage(local.message[0] != '\0' ? local.message : "scene save failed");
        return false;
    }
    scenePath_ = path;
    sceneName_ = name;
    dirty_ = false;
    if (sceneWatchActive_ && sceneWatchPath_ == scenePath_) {
        refreshSceneWatchHash();
    }
    setMessage(std::string("scene sauvee: ") + scenePath_);
    return true;
}

void EditorCore::setScenePath(const char *path)
{
    scenePath_ = path != nullptr ? path : "";
    sceneName_ = scenePath_.empty() ? std::string("scene") : std::string(baseName(scenePath_));
}

void EditorCore::refreshSceneWatchHash() noexcept
{
    if (!sceneWatchActive_) {
        return;
    }
    std::string text;
    if (readTextFile(sceneWatchPath_, text)) {
        sceneWatchHash_ = fnv1a(text);
    }
}

void EditorCore::watchSceneFile(const char *path)
{
    sceneWatchActive_ = false;
    sceneWatchPath_.clear();
    sceneWatchHash_ = 0;
    if (path == nullptr || path[0] == '\0') {
        return;
    }
    std::string text;
    if (!readTextFile(path, text)) {
        return;
    }
    sceneWatchPath_ = path;
    sceneWatchHash_ = fnv1a(text);
    sceneWatchActive_ = true;
}

EditorCore::SceneReload EditorCore::pollSceneHotReload(scene::SceneError *error)
{
    if (error != nullptr) {
        *error = scene::SceneError{};
    }
    if (!sceneWatchActive_ || sceneWatchPath_.empty()) {
        return SceneReload::Unchanged;
    }
    if (playing()) {
        if (error != nullptr) {
            *error = localError(0, 0, "scene hot reload is only available in edit mode");
        }
        return SceneReload::Failed;
    }
    std::string text;
    if (!readTextFile(sceneWatchPath_, text)) {
        if (error != nullptr) {
            *error = localError(0, 0, "cannot read scene file");
        }
        setMessage("scene hot reload: lecture impossible");
        return SceneReload::Failed;
    }
    const u64 hash = fnv1a(text);
    if (hash == sceneWatchHash_) {
        return SceneReload::Unchanged;
    }
    // Remember the hash so a broken file is reported once, not every frame.
    sceneWatchHash_ = hash;
    if (!ioReady_) {
        if (error != nullptr) {
            *error = localError(0, 0, "scene io world is not initialized");
        }
        return SceneReload::Failed;
    }
    scene::SceneInfo info;
    scene::SceneError local;
    if (!scene::parseSceneText(ioWorld_, text.data(), static_cast<u32>(text.size()),
                               &info, &local)) {
        if (error != nullptr) {
            *error = local;
        }
        setMessage(std::string("scene hot reload: ") + local.message);
        return SceneReload::Failed;
    }
    EditorScene loaded;
    loaded.loadFromWorld(ioWorld_);
    auto command = std::make_unique<ReplaceSceneCommand>(scene_, loaded);
    if (!executeCommand(std::move(command))) {
        if (error != nullptr) {
            *error = localError(0, 0, "scene hot reload command failed");
        }
        return SceneReload::Failed;
    }
    selection_.clear();
    active_ = kNoNode;
    dirty_ = true;
    setMessage("scene rechargee (hot reload)");
    return SceneReload::Reloaded;
}

// ------------------------------------------------------------------ selection

void EditorCore::select(NodeId id, bool additive)
{
    if (scene_.find(id) == nullptr) {
        if (!additive) {
            clearSelection();
        }
        return;
    }
    if (additive) {
        for (usize i = 0; i < selection_.size(); ++i) {
            if (selection_[i] == id) {
                selection_.erase(selection_.begin() + static_cast<std::ptrdiff_t>(i));
                if (active_ == id) {
                    active_ = selection_.empty() ? kNoNode : selection_.back();
                }
                return;
            }
        }
        selection_.push_back(id);
        active_ = id;
        return;
    }
    selection_.clear();
    selection_.push_back(id);
    active_ = id;
}

void EditorCore::deselect(NodeId id)
{
    for (usize i = 0; i < selection_.size(); ++i) {
        if (selection_[i] == id) {
            selection_.erase(selection_.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
    if (active_ == id) {
        active_ = selection_.empty() ? kNoNode : selection_.back();
    }
}

void EditorCore::clearSelection()
{
    selection_.clear();
    active_ = kNoNode;
}

bool EditorCore::isSelected(NodeId id) const noexcept
{
    for (NodeId selected : selection_) {
        if (selected == id) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- edit actions

bool EditorCore::executeCommand(std::unique_ptr<Command> command)
{
    if (!canEdit() || command == nullptr) {
        return false;
    }
    if (!commands_.execute(std::move(command), scene_)) {
        return false;
    }
    dirty_ = true;
    pruneSelection();
    return true;
}

bool EditorCore::renameNode(NodeId id, const char *name)
{
    if (!canEdit() || name == nullptr) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr) {
        return false;
    }
    std::string after = name;
    if (after.size() > 47u) {
        after.resize(47u);
    }
    if (after == node->name) {
        return false;
    }
    auto command = std::make_unique<RenameNodeCommand>(id, node->name, after);
    if (!executeCommand(std::move(command))) {
        return false;
    }
    setMessage("entite renommee: " + after);
    return true;
}

bool EditorCore::setNodeTransform(NodeId id, const scene::TransformComponent &transform)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || EditorScene::sameTransform(node->transform, transform)) {
        return false;
    }
    std::vector<TransformEntry> entries;
    TransformEntry entry;
    entry.id = id;
    entry.before = node->transform;
    entry.after = transform;
    entries.push_back(entry);
    auto command = std::make_unique<TransformNodesCommand>(std::move(entries));
    if (!executeCommand(std::move(command))) {
        return false;
    }
    setMessage("transform modifie");
    return true;
}

bool EditorCore::setNodeRender(NodeId id, const scene::RenderComponent &render)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || EditorScene::sameRender(node->render, render)) {
        return false;
    }
    scene::RenderComponent before = node->render;
    auto command = std::make_unique<RenderNodeCommand>(id, before, render);
    if (!executeCommand(std::move(command))) {
        return false;
    }
    setMessage("materiau modifie");
    return true;
}

bool EditorCore::setNodeParent(NodeId id, NodeId parent)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || node->parent == parent) {
        return false;
    }
    if (parent != kNoNode) {
        if (parent == id || scene_.find(parent) == nullptr ||
            scene_.isDescendant(parent, id)) {
            return false;
        }
    }
    auto command = std::make_unique<ParentNodeCommand>(id, node->parent, parent);
    if (!executeCommand(std::move(command))) {
        return false;
    }
    setMessage("parent modifie");
    return true;
}

NodeId EditorCore::createNode(const char *name, NodeId parent, renderer::MeshId mesh,
                              Vec3 position, Vec3 scale)
{
    if (!canEdit()) {
        return kNoNode;
    }
    if (parent != kNoNode && scene_.find(parent) == nullptr) {
        return kNoNode;
    }
    SceneNode node = scene_.makeNode(parent, name, mesh, renderer::TextureId::White,
                                     position, scale);
    const NodeId id = node.id;
    const u32 index = scene_.size();
    std::vector<NodeEntry> entries;
    entries.push_back(NodeEntry{index, std::move(node)});
    auto command = std::make_unique<CreateNodesCommand>(std::move(entries));
    if (!executeCommand(std::move(command))) {
        return kNoNode;
    }
    selection_.clear();
    selection_.push_back(id);
    active_ = id;
    setMessage("entite creee");
    return id;
}

bool EditorCore::deleteNodes(const std::vector<NodeId> &roots)
{
    if (!canEdit() || roots.empty()) {
        return false;
    }
    std::vector<NodeId> toDelete;
    for (NodeId root : roots) {
        if (scene_.find(root) == nullptr) {
            continue;
        }
        scene_.collectSubtree(root, toDelete);
    }
    if (toDelete.empty()) {
        return false;
    }
    std::sort(toDelete.begin(), toDelete.end());
    toDelete.erase(std::unique(toDelete.begin(), toDelete.end()), toDelete.end());
    std::vector<NodeEntry> entries;
    for (u32 index = 0; index < scene_.size(); ++index) {
        const SceneNode &node = scene_.nodes()[index];
        if (std::find(toDelete.begin(), toDelete.end(), node.id) == toDelete.end()) {
            continue;
        }
        entries.push_back(NodeEntry{index, node});
    }
    std::sort(entries.begin(), entries.end(),
              [](const NodeEntry &a, const NodeEntry &b) { return a.index < b.index; });
    if (entries.empty()) {
        return false;
    }
    auto command = std::make_unique<DeleteNodesCommand>(std::move(entries));
    if (!executeCommand(std::move(command))) {
        return false;
    }
    pruneSelection();
    setMessage("entites supprimees");
    return true;
}

bool EditorCore::deleteSelected()
{
    if (!canEdit() || selection_.empty()) {
        return false;
    }
    const std::vector<NodeId> roots = selection_;
    return deleteNodes(roots);
}

std::vector<NodeId> EditorCore::duplicateSelected()
{
    std::vector<NodeId> newRoots;
    if (!canEdit() || selection_.empty()) {
        return newRoots;
    }
    // Only duplicate top-level selected roots; children travel with them.
    std::vector<NodeId> roots;
    for (NodeId id : selection_) {
        if (scene_.find(id) == nullptr) {
            continue;
        }
        bool parentSelected = false;
        const SceneNode *node = scene_.find(id);
        NodeId parent = node != nullptr ? node->parent : kNoNode;
        while (parent != kNoNode) {
            if (isSelected(parent)) {
                parentSelected = true;
                break;
            }
            const SceneNode *parentNode = scene_.find(parent);
            parent = parentNode != nullptr ? parentNode->parent : kNoNode;
        }
        if (!parentSelected) {
            roots.push_back(id);
        }
    }
    if (roots.empty()) {
        return newRoots;
    }
    std::vector<NodeEntry> entries;
    const u32 baseIndex = scene_.size();
    std::vector<std::pair<NodeId, NodeId>> idMap;
    auto copySubtree = [&](auto &self, NodeId originalId, bool isRoot) -> NodeId {
        const SceneNode *original = scene_.find(originalId);
        if (original == nullptr) {
            return kNoNode;
        }
        SceneNode copy = *original;
        copy.id = scene_.allocateId();
        const NodeId createdId = copy.id;
        if (isRoot) {
            copy.name = original->name + " Copy";
            if (copy.name.size() > 47u) {
                copy.name.resize(47u);
            }
        }
        idMap.push_back(std::pair<NodeId, NodeId>{originalId, createdId});
        entries.push_back(NodeEntry{baseIndex + static_cast<u32>(entries.size()),
                                    std::move(copy)});
        std::vector<NodeId> children;
        for (const SceneNode &candidate : scene_.nodes()) {
            if (candidate.parent == originalId) {
                children.push_back(candidate.id);
            }
        }
        for (NodeId child : children) {
            (void)self(self, child, false);
        }
        return createdId;
    };
    for (NodeId root : roots) {
        const NodeId newRoot = copySubtree(copySubtree, root, true);
        if (newRoot != kNoNode) {
            newRoots.push_back(newRoot);
        }
    }
    // Recompute parent links from the copy mapping: a child copy points to
    // its original parent's copy, a root copy keeps its original parent.
    for (NodeEntry &entry : entries) {
        for (const auto &mapping : idMap) {
            if (mapping.second == entry.node.id) {
                const SceneNode *original = scene_.find(mapping.first);
                if (original != nullptr) {
                    entry.node.parent = original->parent;
                    for (const auto &parentMap : idMap) {
                        if (parentMap.first == original->parent) {
                            entry.node.parent = parentMap.second;
                            break;
                        }
                    }
                }
                break;
            }
        }
    }
    auto command = std::make_unique<CreateNodesCommand>(std::move(entries));
    if (!executeCommand(std::move(command))) {
        return {};
    }
    selection_.clear();
    selection_.insert(selection_.end(), newRoots.begin(), newRoots.end());
    active_ = newRoots.back();
    setMessage("selection dupliquee");
    return newRoots;
}

bool EditorCore::undo()
{
    if (!canEdit()) {
        return false;
    }
    const std::string name = commands_.undoName();
    if (!commands_.undo(scene_)) {
        return false;
    }
    dirty_ = true;
    pruneSelection();
    setMessage(name.empty() ? "annule" : std::string("annule: ") + name);
    return true;
}

bool EditorCore::redo()
{
    if (!canEdit()) {
        return false;
    }
    const std::string name = commands_.redoName();
    if (!commands_.redo(scene_)) {
        return false;
    }
    dirty_ = true;
    pruneSelection();
    setMessage(name.empty() ? "retabli" : std::string("retabli: ") + name);
    return true;
}

// --------------------------------------------------------------------- layout

bool EditorCore::saveLayout(const char *path, const char *name) const
{
    return LayoutStore::savePreset(path, name, layout_);
}

bool EditorCore::loadLayout(const char *path, const char *name)
{
    EditorLayout loaded;
    if (!LayoutStore::loadPreset(path, name, loaded)) {
        return false;
    }
    layout_ = loaded;
    return true;
}

// ---------------------------------------------------------------------- gizmo

Vec3 EditorCore::selectionPivot() const noexcept
{
    Vec3 sum(0.0f, 0.0f, 0.0f);
    u32 count = 0;
    for (NodeId id : selection_) {
        const SceneNode *node = scene_.find(id);
        if (node == nullptr) {
            continue;
        }
        sum = sum + node->transform.position;
        ++count;
    }
    return count > 0u ? sum / static_cast<f32>(count) : Vec3(0.0f, 0.0f, 0.0f);
}

bool EditorCore::beginGizmoDrag(GizmoAxis axis)
{
    if (!canEdit() || selection_.empty()) {
        return false;
    }
    GizmoDragState drag;
    drag.active = true;
    drag.axis = axis;
    drag.settings = gizmo_;
    drag.pivot = selectionPivot();
    for (NodeId id : selection_) {
        const SceneNode *node = scene_.find(id);
        if (node == nullptr) {
            continue;
        }
        GizmoEntry entry;
        entry.id = id;
        entry.initial = node->transform;
        drag.entries.push_back(entry);
    }
    if (drag.entries.empty()) {
        return false;
    }
    drag_ = std::move(drag);
    return true;
}

bool EditorCore::updateGizmoDrag(f32 rawDelta)
{
    if (!drag_.active || !std::isfinite(rawDelta)) {
        return false;
    }
    drag_.rawDelta = rawDelta;
    drag_.settings = gizmo_;
    drag_.appliedDelta = gizmoSnappedDelta(drag_.settings, rawDelta);
    applyGizmoPreview(scene_, drag_, drag_.appliedDelta);
    return true;
}

bool EditorCore::endGizmoDrag()
{
    if (!drag_.active) {
        return false;
    }
    std::vector<TransformEntry> entries;
    bool changed = false;
    for (const GizmoEntry &entry : drag_.entries) {
        const SceneNode *node = scene_.find(entry.id);
        if (node == nullptr) {
            continue;
        }
        TransformEntry transformEntry;
        transformEntry.id = entry.id;
        transformEntry.before = entry.initial;
        transformEntry.after = node->transform;
        if (!EditorScene::sameTransform(transformEntry.before, transformEntry.after)) {
            changed = true;
        }
        entries.push_back(transformEntry);
    }
    drag_ = GizmoDragState{};
    if (!changed) {
        return false;
    }
    auto command = std::make_unique<TransformNodesCommand>(std::move(entries));
    if (!executeCommand(std::move(command))) {
        return false;
    }
    setMessage("gizmo: transform applique");
    return true;
}

bool EditorCore::cancelGizmoDrag()
{
    if (!drag_.active) {
        return false;
    }
    for (const GizmoEntry &entry : drag_.entries) {
        SceneNode *node = scene_.find(entry.id);
        if (node != nullptr) {
            node->transform = entry.initial;
        }
    }
    drag_ = GizmoDragState{};
    return true;
}

void EditorCore::syncWorld(World &world) const
{
    scene_.syncToWorld(world);
}

// ------------------------------------------------------- play / hot reload

void EditorCore::setScriptPath(const char *path)
{
    scriptPath_ = path != nullptr ? path : "";
}

bool EditorCore::play(World &world, const char *scriptPath, audio::Audio *audio,
                      ui::Context *ui, script::ScriptError *error)
{
    if (playing()) {
        return false;
    }
    if (error != nullptr) {
        error->clear();
    }
    editSnapshot_ = scene_;
    editSelection_ = selection_;
    editActive_ = active_;
    drag_ = GizmoDragState{};
    if (scriptPath != nullptr) {
        scriptPath_ = scriptPath;
    }
    mode_ = EditorMode::Playing;
    playWorld_ = &world;
    scriptLoaded_ = false;
    scriptReloadCount_ = 0;
    lastError_.clear();

    bindings_ = script::ScriptBindings{};
    vm_ = script::VM{};
    hotReload_ = script::ScriptHotReload{};
    bindings_.world = &world;
    bindings_.audio = audio;
    bindings_.ui = ui;
    bindings_.input = &bindings_.ownedInput;
    vm_.setBindings(&bindings_);

    syncWorld(world);

    if (!scriptPath_.empty()) {
        script::ScriptError local;
        if (!hotReload_.init(vm_, scriptPath_.c_str(), &local)) {
            if (error != nullptr) {
                *error = local;
            }
            lastError_ = local;
            setMessage(local.set ? local.format() : std::string("script load failed"));
            // Roll back to the edit mode cleanly; the scene is still intact.
            mode_ = EditorMode::Edit;
            playWorld_ = nullptr;
            bindings_ = script::ScriptBindings{};
            vm_ = script::VM{};
            hotReload_ = script::ScriptHotReload{};
            syncWorld(world);
            return false;
        }
        scriptLoaded_ = true;
        if (vm_.hasFunction("on_start")) {
            script::Value result;
            if (!vm_.call("on_start", result, &local)) {
                lastError_ = local;
                setMessage(local.format());
                if (error != nullptr) {
                    *error = local;
                }
            }
        }
    }
    if (lastError_.set) {
        setMessage(lastError_.format());
    } else {
        setMessage("play");
    }
    return true;
}

bool EditorCore::stop(World &world)
{
    if (!playing()) {
        return false;
    }
    drag_ = GizmoDragState{};
    scene_ = editSnapshot_;
    selection_ = editSelection_;
    active_ = editActive_;
    editSnapshot_.clear();
    editSelection_.clear();
    editActive_ = kNoNode;
    mode_ = EditorMode::Edit;
    playWorld_ = nullptr;
    vm_ = script::VM{};
    bindings_ = script::ScriptBindings{};
    hotReload_ = script::ScriptHotReload{};
    scriptLoaded_ = false;
    lastError_.clear();
    syncWorld(world);
    setMessage("edit");
    return true;
}

script::ScriptHotReload::PollResult EditorCore::pollScriptHotReload(script::ScriptError *error)
{
    if (error != nullptr) {
        error->clear();
    }
    if (!playing() || !hotReload_.isWatching()) {
        return script::ScriptHotReload::PollResult::Unchanged;
    }
    script::ScriptError local;
    const script::ScriptHotReload::PollResult result = hotReload_.poll(&local);
    if (result == script::ScriptHotReload::PollResult::Reloaded) {
        scriptReloadCount_ = hotReload_.reloadCount();
        lastError_.clear();
        setMessage("script recharge (hot reload)");
    } else if (result == script::ScriptHotReload::PollResult::Failed) {
        lastError_ = local;
        setMessage(local.set ? local.format() : std::string("script reload failed"));
        if (error != nullptr) {
            *error = local;
        }
    }
    return result;
}

// ------------------------------------------------------------------ animation

bool EditorCore::setNodeAnimation(NodeId id, const scene::AnimationComponent &animation)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr) {
        return false;
    }
    if (node->hasAnimation == (animation.clipCount > 0u) &&
        EditorScene::sameAnimation(node->animation, animation)) {
        return false;
    }
    auto command = std::make_unique<AnimationNodeCommand>(id, node->animation, animation);
    if (!executeCommand(std::move(command))) {
        return false;
    }
    setMessage("animation modifiee");
    return true;
}

bool EditorCore::addAnimationClip(NodeId id, const char *name, f32 duration, bool loop)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr) {
        return false;
    }
    scene::AnimationComponent anim = node->animation;
    if (anim.clipCount >= scene::kMaxAnimationClips) {
        setMessage("animations: nombre maximum de clips atteint");
        return false;
    }
    scene::AnimationClip &clip = anim.clips[anim.clipCount];
    clip = scene::AnimationClip{};
    if (name != nullptr && name[0] != '\0') {
        std::snprintf(clip.name, sizeof(clip.name), "%.31s", name);
    } else {
        std::snprintf(clip.name, sizeof(clip.name), "Clip %u",
                      static_cast<unsigned>(anim.clipCount + 1u));
    }
    clip.duration = duration > 0.0f ? duration : 1.0f;
    clip.loop = loop;
    clip.keyCount = 0;
    ++anim.clipCount;
    return setNodeAnimation(id, anim);
}

bool EditorCore::removeAnimationClip(NodeId id, u32 clip)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || clip >= node->animation.clipCount) {
        return false;
    }
    scene::AnimationComponent anim = node->animation;
    for (u32 c = clip + 1u; c < anim.clipCount; ++c) {
        anim.clips[c - 1u] = anim.clips[c];
    }
    --anim.clipCount;
    anim.clips[anim.clipCount] = scene::AnimationClip{};
    if (previewActive_ && previewNode_ == id && previewClip_ == clip) {
        (void)stopAnimationPreview();
    }
    return setNodeAnimation(id, anim);
}

bool EditorCore::addAnimationKey(NodeId id, u32 clip, f32 time,
                                 const scene::TransformComponent &transform)
{
    if (!canEdit() || !std::isfinite(time) || time < 0.0f) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasAnimation || clip >= node->animation.clipCount) {
        return false;
    }
    scene::AnimationComponent anim = node->animation;
    scene::AnimationClip &target = anim.clips[clip];
    if (target.keyCount >= scene::kMaxAnimationKeys) {
        setMessage("animation: nombre maximum de cles atteint");
        return false;
    }
    u32 insertAt = target.keyCount;
    while (insertAt > 0u && target.keys[insertAt - 1u].time > time) {
        target.keys[insertAt] = target.keys[insertAt - 1u];
        --insertAt;
    }
    target.keys[insertAt].time = time;
    target.keys[insertAt].transform = transform;
    ++target.keyCount;
    return setNodeAnimation(id, anim);
}

bool EditorCore::removeAnimationKey(NodeId id, u32 clip, u32 key)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasAnimation || clip >= node->animation.clipCount) {
        return false;
    }
    scene::AnimationComponent anim = node->animation;
    scene::AnimationClip &target = anim.clips[clip];
    if (key >= target.keyCount) {
        return false;
    }
    for (u32 k = key + 1u; k < target.keyCount; ++k) {
        target.keys[k - 1u] = target.keys[k];
    }
    --target.keyCount;
    target.keys[target.keyCount] = scene::AnimationKey{};
    return setNodeAnimation(id, anim);
}

bool EditorCore::moveAnimationKey(NodeId id, u32 clip, u32 key, f32 time)
{
    if (!canEdit() || !std::isfinite(time) || time < 0.0f) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasAnimation || clip >= node->animation.clipCount) {
        return false;
    }
    scene::AnimationComponent anim = node->animation;
    scene::AnimationClip &target = anim.clips[clip];
    if (key >= target.keyCount || target.keys[key].time == time) {
        return false;
    }
    target.keys[key].time = time;
    // Keep the clip sorted by time after the move.
    for (u32 k = 1u; k < target.keyCount; ++k) {
        scene::AnimationKey carried = target.keys[k];
        u32 j = k;
        while (j > 0u && target.keys[j - 1u].time > carried.time) {
            target.keys[j] = target.keys[j - 1u];
            --j;
        }
        target.keys[j] = carried;
    }
    return setNodeAnimation(id, anim);
}

bool EditorCore::setAnimationKeyTransform(NodeId id, u32 clip, u32 key,
                                          const scene::TransformComponent &transform)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasAnimation || clip >= node->animation.clipCount) {
        return false;
    }
    scene::AnimationComponent anim = node->animation;
    scene::AnimationClip &target = anim.clips[clip];
    if (key >= target.keyCount ||
        EditorScene::sameTransform(target.keys[key].transform, transform)) {
        return false;
    }
    target.keys[key].transform = transform;
    return setNodeAnimation(id, anim);
}

bool EditorCore::setAnimationClipLoop(NodeId id, u32 clip, bool loop)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasAnimation || clip >= node->animation.clipCount) {
        return false;
    }
    if (node->animation.clips[clip].loop == loop) {
        return false;
    }
    scene::AnimationComponent anim = node->animation;
    anim.clips[clip].loop = loop;
    return setNodeAnimation(id, anim);
}

void EditorCore::applyAnimationPreview() noexcept
{
    if (!previewActive_) {
        return;
    }
    SceneNode *node = scene_.find(previewNode_);
    if (node == nullptr || !node->hasAnimation || previewClip_ >= node->animation.clipCount) {
        previewActive_ = false;
        previewPlaying_ = false;
        previewNode_ = kNoNode;
        return;
    }
    scene::TransformComponent sampled;
    if (sampleAnimationClip(node->animation.clips[previewClip_], previewTime_, sampled)) {
        node->transform = sampled;
    }
}

bool EditorCore::startAnimationPreview(NodeId id, u32 clip)
{
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasAnimation || clip >= node->animation.clipCount ||
        node->animation.clips[clip].keyCount == 0u) {
        return false;
    }
    if (previewActive_ && previewNode_ != id) {
        (void)stopAnimationPreview();
    }
    if (!previewActive_) {
        previewRest_ = node->transform;
    }
    previewNode_ = id;
    previewClip_ = clip;
    previewTime_ = 0.0f;
    previewPlaying_ = true;
    previewActive_ = true;
    applyAnimationPreview();
    return true;
}

bool EditorCore::setAnimationPreviewPlaying(bool playing)
{
    if (!previewActive_) {
        return false;
    }
    previewPlaying_ = playing;
    return true;
}

bool EditorCore::setAnimationPreviewTime(f32 time, World *world)
{
    if (!previewActive_ || !std::isfinite(time)) {
        return false;
    }
    const SceneNode *node = scene_.find(previewNode_);
    if (node == nullptr || !node->hasAnimation || previewClip_ >= node->animation.clipCount) {
        return false;
    }
    const scene::AnimationClip &clip = node->animation.clips[previewClip_];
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
    previewTime_ = local;
    applyAnimationPreview();
    if (world != nullptr) {
        syncWorld(*world);
    }
    return true;
}

bool EditorCore::tickAnimationPreview(f32 dt, World *world)
{
    if (!previewActive_ || !previewPlaying_ || dt <= 0.0f) {
        return false;
    }
    const SceneNode *node = scene_.find(previewNode_);
    if (node == nullptr || !node->hasAnimation || previewClip_ >= node->animation.clipCount) {
        return false;
    }
    const scene::AnimationClip &clip = node->animation.clips[previewClip_];
    const f32 duration = clip.duration > 0.0f ? clip.duration : 0.0f;
    f32 next = previewTime_ + dt;
    if (duration > 0.0f) {
        if (clip.loop) {
            next = std::fmod(next, duration);
        } else if (next >= duration) {
            next = duration;
            previewPlaying_ = false;
        }
    } else {
        next = 0.0f;
    }
    previewTime_ = next;
    applyAnimationPreview();
    if (world != nullptr) {
        syncWorld(*world);
    }
    return true;
}

bool EditorCore::stopAnimationPreview()
{
    if (!previewActive_) {
        return false;
    }
    if (SceneNode *node = scene_.find(previewNode_)) {
        node->transform = previewRest_;
    }
    previewActive_ = false;
    previewPlaying_ = false;
    previewNode_ = kNoNode;
    previewTime_ = 0.0f;
    return true;
}

// ----------------------------------------------------------------------- code

bool EditorCore::openCodeFile(const char *path)
{
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    for (usize i = 0; i < codeFiles_.size(); ++i) {
        if (codeFiles_[i].path() == path) {
            activeCode_ = static_cast<u32>(i);
            return true;
        }
    }
    if (codeFiles_.size() >= 32u) {
        setMessage("onglets de code pleins");
        return false;
    }
    CodeBuffer buffer;
    if (!buffer.loadFile(path)) {
        setMessage(std::string("ouverture impossible: ") + path);
        return false;
    }
    codeFiles_.push_back(std::move(buffer));
    activeCode_ = static_cast<u32>(codeFiles_.size() - 1u);
    setMessage(std::string("fichier ouvert: ") + path);
    return true;
}

void EditorCore::scanCodeFiles(const char *directory, u32 maxFiles)
{
    if (directory == nullptr) {
        return;
    }
    std::string dir = directory;
    if (dir.empty()) {
        dir = ".";
    }
    while (dir.size() > 1u && (dir.back() == '/' || dir.back() == '\\')) {
        dir.pop_back();
    }
    std::vector<std::string> names;
#ifdef _WIN32
    struct _finddata_t data {};
    const std::string pattern = dir + "/*";
    const intptr_t handle = _findfirst(pattern.c_str(), &data);
    if (handle != -1) {
        do {
            if ((data.attrib & _A_SUBDIR) == 0) {
                names.push_back(data.name);
            }
        } while (_findnext(handle, &data) == 0);
        _findclose(handle);
    }
#else
    DIR *handle = opendir(dir.c_str());
    if (handle != nullptr) {
        while (struct dirent *entry = readdir(handle)) {
            if (entry->d_name[0] != '.') {
                names.push_back(entry->d_name);
            }
        }
        closedir(handle);
    }
#endif
    std::sort(names.begin(), names.end());
    u32 opened = 0;
    for (const std::string &name : names) {
        if (opened >= maxFiles) {
            break;
        }
        CodeBuffer::Language language = CodeBuffer::languageForPath(name.c_str());
        if (language == CodeBuffer::Language::Plain) {
            continue;
        }
        const std::string full = dir + "/" + name;
        bool exists = false;
        for (const CodeBuffer &buffer : codeFiles_) {
            if (buffer.path() == full) {
                exists = true;
                break;
            }
        }
        if (!exists && openCodeFile(full.c_str())) {
            ++opened;
        }
    }
    if (opened > 0u) {
        setMessage("fichiers du projet scannes");
    }
}

CodeBuffer *EditorCore::codeFile(u32 index) noexcept
{
    return index < codeFiles_.size() ? &codeFiles_[index] : nullptr;
}

const CodeBuffer *EditorCore::codeFile(u32 index) const noexcept
{
    return index < codeFiles_.size() ? &codeFiles_[index] : nullptr;
}

CodeBuffer *EditorCore::activeCodeFile() noexcept
{
    return codeFile(activeCode_);
}

const CodeBuffer *EditorCore::activeCodeFile() const noexcept
{
    return codeFile(activeCode_);
}

bool EditorCore::setActiveCodeFile(u32 index) noexcept
{
    if (index >= codeFiles_.size()) {
        return false;
    }
    activeCode_ = index;
    return true;
}

bool EditorCore::saveActiveCodeFile()
{
    CodeBuffer *buffer = activeCodeFile();
    if (buffer == nullptr) {
        return false;
    }
    if (!buffer->saveFile()) {
        setMessage("sauvegarde du code impossible");
        return false;
    }
    setMessage(std::string("code sauve: ") + buffer->path());
    return true;
}

void EditorCore::setBuildCommand(const char *command)
{
    buildCommand_ = command != nullptr ? command : "";
}

bool EditorCore::buildActiveCode()
{
    lastBuild_ = CodeBuildResult{};
    if (buildCommand_.empty()) {
        lastBuild_.output = "aucune commande de build (APEX_BUILD_CMD)";
        setMessage(lastBuild_.output);
        return false;
    }
    if (CodeBuffer *buffer = activeCodeFile()) {
        if (buffer->dirty() && !buffer->path().empty()) {
            (void)buffer->saveFile();
        }
    }
    lastBuild_ = runShellCommand(buildCommand_.c_str());
    setMessage(lastBuild_.ok ? "build ok" : "build en echec");
    return lastBuild_.ok;
}

bool EditorCore::tickPlay(World &world, f32 dt, script::ScriptError *error)
{
    if (error != nullptr) {
        error->clear();
    }
    if (!playing() || playWorld_ != &world) {
        return false;
    }
    if (hotReload_.isWatching()) {
        script::ScriptError reloadError;
        const script::ScriptHotReload::PollResult reload = pollScriptHotReload(&reloadError);
        if (reload == script::ScriptHotReload::PollResult::Failed) {
            // Keep the previous program and state running; the error stays in
            // lastError and in the console message.
        }
    }
    if (!scriptLoaded_ || !vm_.isLoaded() || !vm_.hasFunction("on_update")) {
        return true;
    }
    script::Value result;
    std::vector<script::Value> args;
    args.push_back(script::Value::makeNumber(static_cast<f64>(dt)));
    script::ScriptError local;
    if (!vm_.call("on_update", args, result, &local)) {
        lastError_ = local;
        setMessage(local.format());
        if (error != nullptr) {
            *error = local;
        }
        return false;
    }
    return true;
}

} // namespace apex::editor
