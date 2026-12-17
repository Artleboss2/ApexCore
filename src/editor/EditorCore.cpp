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

#include "animation/gltf_anim.h"
#include "animation/rig_asset.h"
#include "assets/cooked.h"
#include "assets/io.h"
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

void appendQuoted(std::string &out, const char *text) noexcept
{
    out.push_back('"');
    if (text != nullptr) {
        for (const char *p = text; *p != '\0'; ++p) {
            if (*p == '"' || *p == '\\') {
                out.push_back('\\');
            }
            out.push_back(*p);
        }
    }
    out.push_back('"');
}

std::string rigSidecarPath(const std::string &scenePath)
{
    return scenePath + ".rig";
}

bool saveRigSidecarFor(const EditorScene &scene, const std::string &scenePath)
{
    const std::string sidecar = rigSidecarPath(scenePath);
    bool any = false;
    std::string out = "apexrigscene 1\n";
    for (const SceneNode &node : scene.nodes()) {
        if (!node.hasRig) {
            continue;
        }
        any = true;
        out += "node ";
        appendQuoted(out, node.name.c_str());
        out.push_back('\n');
        std::string rigText;
        if (animation::saveRigAssetText(node.rig, rigText)) {
            out += rigText;
        }
        out += "endnode\n";
    }
    if (!any) {
        (void)std::remove(sidecar.c_str());
        return true;
    }
    return assets::writeFile(sidecar.c_str(), reinterpret_cast<const u8 *>(out.data()),
                             out.size());
}

bool parseSidecarNodeName(const char *line, std::string &name)
{
    const char *p = line;
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (std::strncmp(p, "node", 4) != 0) {
        return false;
    }
    p += 4;
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p != '"') {
        return false;
    }
    ++p;
    name.clear();
    while (*p != '\0' && *p != '"') {
        if (*p == '\\' && p[1] != '\0') {
            ++p;
        }
        name.push_back(*p);
        ++p;
    }
    return *p == '"';
}

void loadRigSidecarFor(EditorScene &scene, const std::string &scenePath)
{
    std::string text;
    if (!readTextFile(rigSidecarPath(scenePath), text)) {
        return;
    }
    usize position = 0u;
    while (position < text.size()) {
        const usize lineStart = position;
        while (position < text.size() && text[position] != '\n') {
            ++position;
        }
        const usize lineEnd = position;
        if (position < text.size()) {
            ++position;
        }
        std::string line = text.substr(lineStart, lineEnd - lineStart);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::string nodeName;
        if (!parseSidecarNodeName(line.c_str(), nodeName)) {
            continue;
        }
        const usize blockStart = position;
        usize blockEnd = text.size();
        while (position < text.size()) {
            const usize start = position;
            while (position < text.size() && text[position] != '\n') {
                ++position;
            }
            const usize end = position;
            if (position < text.size()) {
                ++position;
            }
            if (end - start >= 7u && std::strncmp(text.c_str() + start, "endnode", 7) == 0) {
                blockEnd = start;
                break;
            }
        }
        animation::RigAsset rig;
        animation::RigError rigError;
        if (!animation::parseRigAssetText(text.c_str() + blockStart, blockEnd - blockStart, rig,
                                          &rigError)) {
            continue;
        }
        for (SceneNode &node : scene.nodes()) {
            if (node.name == nodeName) {
                node.rig = rig;
                node.hasRig = true;
                break;
            }
        }
    }
}

u32 rigTrackComponents(animation::TrackPath path) noexcept
{
    return path == animation::TrackPath::Rotation ? 4u : 3u;
}

u32 rigTrackStride(const animation::Track &track) noexcept
{
    return rigTrackComponents(track.path) *
           (track.interpolation == animation::Interpolation::CubicSpline ? 3u : 1u);
}

bool finiteValues(const f32 *values, u32 count) noexcept
{
    if (values == nullptr) {
        return false;
    }
    for (u32 i = 0u; i < count; ++i) {
        if (!std::isfinite(values[i])) {
            return false;
        }
    }
    return true;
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
    if (terrainSelected_ && !scene_.hasTerrain) {
        terrainSelected_ = false;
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
    terrainSelected_ = false;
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
    loadRigSidecarFor(scene_, path);
    commands_.clear();
    selection_.clear();
    active_ = kNoNode;
    terrainSelected_ = false;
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
    if (!saveRigSidecarFor(scene_, path)) {
        if (error != nullptr) {
            *error = localError(0, 0, "rig sidecar write failed");
        }
        setMessage("rig sidecar write failed");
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
    loadRigSidecarFor(loaded, sceneWatchPath_);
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
    terrainSelected_ = false;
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
    terrainSelected_ = false;
}

bool EditorCore::selectTerrain()
{
    if (!scene_.hasTerrain || playing()) {
        return false;
    }
    selection_.clear();
    active_ = kNoNode;
    terrainSelected_ = true;
    return true;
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

// ------------------------------------------------------------ project assets

bool EditorCore::rescanAssets() noexcept
{
    std::vector<assets::ScannedAsset> scanned;
    if (!cooker_.scanAssets(scanned)) {
        return false;
    }
    assets_.swap(scanned);
    return true;
}

bool EditorCore::openProject(const char *root, const char *assetSubdir)
{
    std::string projectRoot = root != nullptr && root[0] != '\0' ? root : ".";
    if (!assets::directoryExists(projectRoot.c_str())) {
        lastAssetOk_ = false;
        lastAssetError_ = "projet introuvable: " + projectRoot;
        setMessage(lastAssetError_);
        return false;
    }
    std::string source = projectRoot;
    if (assetSubdir != nullptr && assetSubdir[0] != '\0') {
        const std::string candidate = assets::joinPath(projectRoot.c_str(), assetSubdir);
        if (assets::directoryExists(candidate.c_str())) {
            source = candidate;
        }
    }
    projectRoot_ = projectRoot;
    assetSourceDir_ = source;
    assetCacheDir_ = assets::joinPath(projectRoot.c_str(), ".apex-cache");
    assets::CookOptions options;
    options.cacheDir = assetCacheDir_;
    if (!cooker_.init(assetSourceDir_.c_str(), options)) {
        lastAssetOk_ = false;
        lastAssetError_ = "initialisation du cooker impossible";
        setMessage(lastAssetError_);
        return false;
    }
    lastAssetError_.clear();
    lastAssetOk_ = false;
    lastCooked_ = 0u;
    lastFailed_ = 0u;
    if (!rescanAssets()) {
        lastAssetError_ = "scan des assets impossible: " + assetSourceDir_;
        setMessage(lastAssetError_);
        return false;
    }
    setMessage("projet ouvert: " + projectRoot_ + " (" + std::to_string(assets_.size()) +
               " assets)");
    return true;
}

bool EditorCore::refreshAssets()
{
    if (!rescanAssets()) {
        lastAssetOk_ = false;
        lastAssetError_ = "scan des assets impossible";
        setMessage(lastAssetError_);
        return false;
    }
    lastAssetError_.clear();
    return true;
}

const assets::ScannedAsset *EditorCore::asset(u32 index) const noexcept
{
    return index < assets_.size() ? &assets_[index] : nullptr;
}

bool EditorCore::cookAsset(u32 index)
{
    if (playing()) {
        lastAssetOk_ = false;
        lastAssetError_ = "cuisson impossible en mode play";
        return false;
    }
    if (index >= assets_.size()) {
        lastAssetOk_ = false;
        lastAssetError_ = "aucun asset selectionne";
        return false;
    }
    const std::string source = assets_[index].source;
    assets::CookFileResult result;
    const bool ok = cooker_.cookFile(source.c_str(), result);
    (void)rescanAssets();
    lastCooked_ = ok ? 1u : 0u;
    lastFailed_ = ok ? 0u : 1u;
    if (!ok) {
        lastAssetOk_ = false;
        std::string detail = result.error.message[0] != '\0' ? result.error.message
                                                             : "cuisson echouee";
        lastAssetError_ = std::string(baseName(source)) + ": " + detail;
        setMessage("cuisson echouee: " + lastAssetError_);
        return false;
    }
    lastAssetOk_ = true;
    lastAssetError_.clear();
    setMessage(std::string("asset cuit: ") + baseName(source) +
               (result.skipped ? " (deja a jour)" : ""));
    return true;
}

bool EditorCore::cookAllAssets()
{
    if (playing()) {
        lastAssetOk_ = false;
        lastAssetError_ = "cuisson impossible en mode play";
        return false;
    }
    const assets::CookReport report = cooker_.cookDirectory();
    (void)rescanAssets();
    lastCooked_ = report.cooked;
    lastFailed_ = report.failed;
    if (report.total == 0u) {
        lastAssetOk_ = false;
        lastAssetError_ = "aucun asset a cuire dans " + assetSourceDir_;
        setMessage(lastAssetError_);
        return false;
    }
    if (report.failed > 0u) {
        lastAssetOk_ = false;
        lastAssetError_.clear();
        for (const assets::CookFileResult &file : report.files) {
            if (!file.ok) {
                std::string detail = file.error.message[0] != '\0' ? file.error.message
                                                                     : "cuisson echouee";
                lastAssetError_ = std::string(baseName(file.source)) + ": " + detail;
                break;
            }
        }
        if (lastAssetError_.empty()) {
            lastAssetError_ = "cuisson du dossier echouee";
        }
        setMessage("cuisson dossier: " + std::to_string(report.failed) + " echec(s)");
        return false;
    }
    lastAssetOk_ = true;
    lastAssetError_.clear();
    setMessage("dossier cuit: " + std::to_string(report.cooked) + " asset(s), " +
               std::to_string(report.skipped) + " deja a jour");
    return true;
}

NodeId EditorCore::placeModelAsset(const char *assetPath, Vec3 position, const char *name)
{
    if (!canEdit() || assetPath == nullptr || assetPath[0] == '\0') {
        return kNoNode;
    }
    const usize length = std::strlen(assetPath);
    if (length >= scene::kMaxAssetPath || assets::lowerExtension(assetPath) != ".apxb") {
        return kNoNode;
    }
    std::string nodeName;
    if (name != nullptr && name[0] != '\0') {
        nodeName = name;
    } else {
        std::string derived = baseName(assetPath);
        const usize dot = derived.find_last_of('.');
        if (dot != std::string::npos) {
            derived.resize(dot);
        }
        if (derived.empty()) {
            derived = "modele";
        }
        if (derived.size() > 47u) {
            derived.resize(47u);
        }
        nodeName = derived;
    }
    SceneNode node = scene_.makeNode(kNoNode, nodeName.c_str(), renderer::MeshId::Box,
                                     renderer::TextureId::White, position,
                                     Vec3(1.0f, 1.0f, 1.0f));
    node.hasRender = true;
    std::snprintf(node.render.assetPath, sizeof(node.render.assetPath), "%s", assetPath);
    node.render.assetToken = 0u;
    const NodeId id = node.id;
    const u32 index = scene_.size();
    auto command = std::make_unique<PlaceAssetCommand>(NodeEntry{index, node});
    if (!executeCommand(std::move(command))) {
        return kNoNode;
    }
    selection_.clear();
    selection_.push_back(id);
    active_ = id;
    setMessage("modele place: " + nodeName);
    return id;
}

bool EditorCore::replaceNodeAsset(NodeId id, const char *assetPath)
{
    if (!canEdit() || assetPath == nullptr || assetPath[0] == '\0') {
        return false;
    }
    const usize length = std::strlen(assetPath);
    if (length >= scene::kMaxAssetPath || assets::lowerExtension(assetPath) != ".apxb") {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr) {
        return false;
    }
    if (node->hasRender && std::strcmp(node->render.assetPath, assetPath) == 0) {
        return false;
    }
    scene::RenderComponent before = node->render;
    const bool beforeHasRender = node->hasRender;
    scene::RenderComponent after = before;
    std::snprintf(after.assetPath, sizeof(after.assetPath), "%s", assetPath);
    after.assetToken = 0u;
    auto command = std::make_unique<ReplaceAssetCommand>(id, before, beforeHasRender, after);
    if (!executeCommand(std::move(command))) {
        return false;
    }
    setMessage("asset remplace: " + node->name);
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

bool EditorCore::createTerrain(const terrain::TerrainDesc &desc)
{
    if (!canEdit() || scene_.hasTerrain) {
        return false;
    }
    terrain::Terrain created;
    if (!created.init(desc)) {
        return false;
    }
    const bool beforeHas = scene_.hasTerrain;
    terrain::Terrain before = scene_.terrain;
    auto command = std::make_unique<TerrainCommand>(beforeHas, std::move(before), true,
                                                    std::move(created), "Creer terrain");
    if (!executeCommand(std::move(command))) {
        return false;
    }
    (void)selectTerrain();
    setMessage("terrain cree");
    return true;
}

bool EditorCore::applyTerrainBrush(f32 worldX, f32 worldZ, f32 radius, f32 strength,
                                   terrain::BrushMode mode, u32 layer)
{
    if (!canEdit() || !scene_.hasTerrain) {
        return false;
    }
    terrain::Terrain before = scene_.terrain;
    terrain::Terrain after = before;
    bool changed = false;
    if (mode == terrain::BrushMode::Paint) {
        changed = after.paint(worldX, worldZ, radius, layer, strength);
    } else {
        changed = after.sculpt(worldX, worldZ, radius, strength, mode);
    }
    if (!changed) {
        return false;
    }
    const char *label = "Sculpter";
    if (mode == terrain::BrushMode::Lower) {
        label = "Baisser terrain";
    } else if (mode == terrain::BrushMode::Smooth) {
        label = "Lisser terrain";
    } else if (mode == terrain::BrushMode::Paint) {
        label = "Peindre terrain";
    }
    auto command = std::make_unique<TerrainCommand>(true, std::move(before), true,
                                                    std::move(after), label);
    if (!executeCommand(std::move(command))) {
        return false;
    }
    setMessage(label);
    return true;
}

bool EditorCore::applyTerrainTool(f32 worldX, f32 worldZ)
{
    if (terrainTool_ == terrain::BrushMode::Paint) {
        return applyTerrainBrush(worldX, worldZ, terrainBrushRadius_, terrainBrushStrength_,
                                 terrain::BrushMode::Paint, terrainPaintLayer_);
    }
    return applyTerrainBrush(worldX, worldZ, terrainBrushRadius_, terrainBrushStrength_,
                             terrainTool_, 0u);
}

bool EditorCore::setTerrainMaterial(renderer::TextureId material)
{
    if (!canEdit() || !scene_.hasTerrain || scene_.terrain.material() == material) {
        return false;
    }
    terrain::Terrain before = scene_.terrain;
    terrain::Terrain after = before;
    after.setMaterial(material);
    auto command = std::make_unique<TerrainCommand>(true, std::move(before), true,
                                                    std::move(after), "Materiau terrain");
    if (!executeCommand(std::move(command))) {
        return false;
    }
    setMessage("materiau terrain modifie");
    return true;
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

// ------------------------------------------------------------- skeletal rig

bool EditorCore::commitRig(NodeId id, const animation::RigAsset &before, bool beforeHas,
                           animation::RigAsset after, const char *label)
{
    if (!canEdit() || scene_.find(id) == nullptr) {
        return false;
    }
    auto command = std::make_unique<RigNodeCommand>(id, beforeHas, before, true, std::move(after),
                                                    label);
    if (!executeCommand(std::move(command))) {
        return false;
    }
    if (rigPreviewActive_ && rigPreviewNode_ == id) {
        (void)stopRigPreview();
    }
    return true;
}

bool EditorCore::setNodeRig(NodeId id, const animation::RigAsset &rig, const char *label)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr) {
        return false;
    }
    if (node->hasRig && animation::rigAssetsEqual(node->rig, rig)) {
        return false;
    }
    animation::RigAsset before;
    const bool beforeHas = node->hasRig;
    if (beforeHas) {
        before = node->rig;
    }
    const std::string nodeName = node->name;
    if (!commitRig(id, before, beforeHas, rig, label)) {
        return false;
    }
    setMessage(std::string(label != nullptr ? label : "Rig") + ": " + nodeName);
    return true;
}

bool EditorCore::importRigForNode(NodeId id, const char *rigPath)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr) {
        return false;
    }
    if (!node->hasRender || node->render.assetPath[0] == '\0') {
        setMessage("rig: entite sans modele importe");
        return false;
    }
    assets::ModelData model;
    assets::AssetError assetError;
    if (!assets::loadCookedModel(node->render.assetPath, model, &assetError)) {
        setMessage(std::string("rig: modele illisible: ") + assetError.message);
        return false;
    }
    animation::ImportedAnimation imported;
    if (!animation::importGltfAnimation(model, imported)) {
        setMessage("rig: modele sans skin importable");
        return false;
    }
    animation::RigAsset rig;
    if (!animation::buildRigFromImported(imported, rig)) {
        setMessage("rig: import impossible");
        return false;
    }
    if (rigPath != nullptr && rigPath[0] != '\0') {
        animation::RigError rigError;
        if (!animation::saveRigAsset(rig, rigPath, &rigError)) {
            setMessage(std::string("rig: sauvegarde impossible: ") + rigError.message);
            return false;
        }
    }
    const std::string nodeName = node->name;
    if (!setNodeRig(id, rig, "Importer rig")) {
        return false;
    }
    setMessage("rig importe: " + nodeName);
    return true;
}

bool EditorCore::saveNodeRig(NodeId id, const char *path)
{
    const SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || path == nullptr || path[0] == '\0') {
        return false;
    }
    animation::RigError rigError;
    if (!animation::saveRigAsset(node->rig, path, &rigError)) {
        setMessage(std::string("rig: sauvegarde impossible: ") + rigError.message);
        return false;
    }
    setMessage(std::string("rig sauve: ") + path);
    return true;
}

bool EditorCore::loadNodeRig(NodeId id, const char *path)
{
    if (!canEdit() || path == nullptr || path[0] == '\0') {
        return false;
    }
    animation::RigAsset rig;
    animation::RigError rigError;
    if (!animation::loadRigAsset(path, rig, &rigError)) {
        setMessage(std::string("rig: chargement impossible: ") + rigError.message);
        return false;
    }
    return setNodeRig(id, rig, "Charger rig");
}

bool EditorCore::addRigTrack(NodeId id, u32 clip, u32 joint, animation::TrackPath path)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || clip >= node->rig.clips.size() ||
        joint >= node->rig.skeleton.joints.size()) {
        return false;
    }
    const u32 pathValue = static_cast<u32>(path);
    if (pathValue > static_cast<u32>(animation::TrackPath::Scale)) {
        return false;
    }
    animation::RigAsset before = node->rig;
    animation::AnimationClip &target = before.clips[clip];
    for (const animation::Track &track : target.tracks) {
        if (track.joint == joint && track.path == path) {
            return false;
        }
    }
    animation::Track track;
    track.joint = joint;
    track.path = path;
    track.interpolation = animation::Interpolation::Linear;
    target.tracks.push_back(track);
    if (!commitRig(id, node->rig, true, std::move(before), "Ajouter piste")) {
        return false;
    }
    setMessage("piste ajoutee");
    return true;
}

bool EditorCore::removeRigTrack(NodeId id, u32 clip, u32 track)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || clip >= node->rig.clips.size() ||
        track >= node->rig.clips[clip].tracks.size()) {
        return false;
    }
    animation::RigAsset before = node->rig;
    animation::AnimationClip &target = before.clips[clip];
    target.tracks.erase(target.tracks.begin() + static_cast<std::ptrdiff_t>(track));
    if (!commitRig(id, node->rig, true, std::move(before), "Supprimer piste")) {
        return false;
    }
    setMessage("piste supprimee");
    return true;
}

bool EditorCore::addRigKey(NodeId id, u32 clip, u32 track, f32 time, const f32 *values,
                           u32 valueCount)
{
    if (!canEdit() || !std::isfinite(time) || time < 0.0f) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || clip >= node->rig.clips.size()) {
        return false;
    }
    animation::AnimationClip &sourceClip = node->rig.clips[clip];
    if (track >= sourceClip.tracks.size()) {
        return false;
    }
    const animation::Track &sourceTrack = sourceClip.tracks[track];
    const u32 comps = rigTrackComponents(sourceTrack.path);
    if (valueCount != comps || !finiteValues(values, comps)) {
        return false;
    }
    animation::RigAsset before = node->rig;
    animation::AnimationClip &targetClip = before.clips[clip];
    animation::Track &target = targetClip.tracks[track];
    const u32 stride = rigTrackStride(target);
    std::vector<f32> keyValues(static_cast<usize>(stride), 0.0f);
    if (target.interpolation == animation::Interpolation::CubicSpline) {
        for (u32 c = 0u; c < comps; ++c) {
            keyValues[c] = values[c];
            keyValues[comps + c] = values[c];
            keyValues[2u * comps + c] = values[c];
        }
    } else {
        for (u32 c = 0u; c < comps; ++c) {
            keyValues[c] = values[c];
        }
    }
    usize insertAt = target.times.size();
    while (insertAt > 0u && target.times[insertAt - 1u] > time) {
        --insertAt;
    }
    target.times.insert(target.times.begin() + static_cast<std::ptrdiff_t>(insertAt), time);
    target.values.insert(target.values.begin() + static_cast<std::ptrdiff_t>(insertAt * stride),
                         keyValues.begin(), keyValues.end());
    if (time > targetClip.duration) {
        targetClip.duration = time;
    }
    if (!commitRig(id, node->rig, true, std::move(before), "Ajouter cle")) {
        return false;
    }
    setMessage("cle ajoutee");
    return true;
}

bool EditorCore::removeRigKey(NodeId id, u32 clip, u32 track, u32 key)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || clip >= node->rig.clips.size()) {
        return false;
    }
    if (track >= node->rig.clips[clip].tracks.size() ||
        key >= node->rig.clips[clip].tracks[track].times.size()) {
        return false;
    }
    animation::RigAsset before = node->rig;
    animation::Track &target = before.clips[clip].tracks[track];
    const u32 stride = rigTrackStride(target);
    target.times.erase(target.times.begin() + static_cast<std::ptrdiff_t>(key));
    target.values.erase(target.values.begin() + static_cast<std::ptrdiff_t>(key * stride),
                        target.values.begin() + static_cast<std::ptrdiff_t>((key + 1u) * stride));
    if (!commitRig(id, node->rig, true, std::move(before), "Supprimer cle")) {
        return false;
    }
    setMessage("cle supprimee");
    return true;
}

bool EditorCore::moveRigKey(NodeId id, u32 clip, u32 track, u32 key, f32 time)
{
    if (!canEdit() || !std::isfinite(time) || time < 0.0f) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || clip >= node->rig.clips.size()) {
        return false;
    }
    if (track >= node->rig.clips[clip].tracks.size() ||
        key >= node->rig.clips[clip].tracks[track].times.size()) {
        return false;
    }
    if (node->rig.clips[clip].tracks[track].times[key] == time) {
        return false;
    }
    animation::RigAsset before = node->rig;
    animation::AnimationClip &targetClip = before.clips[clip];
    animation::Track &target = targetClip.tracks[track];
    const u32 stride = rigTrackStride(target);
    const usize count = target.times.size();
    target.times[key] = time;
    std::vector<u32> order(count);
    for (usize i = 0u; i < count; ++i) {
        order[i] = static_cast<u32>(i);
    }
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) {
        if (target.times[a] != target.times[b]) {
            return target.times[a] < target.times[b];
        }
        return a < b;
    });
    std::vector<f32> newTimes;
    std::vector<f32> newValues;
    newTimes.reserve(count);
    newValues.reserve(target.values.size());
    for (u32 index : order) {
        newTimes.push_back(target.times[index]);
        for (u32 c = 0u; c < stride; ++c) {
            newValues.push_back(target.values[static_cast<usize>(index) * stride + c]);
        }
    }
    target.times.swap(newTimes);
    target.values.swap(newValues);
    if (time > targetClip.duration) {
        targetClip.duration = time;
    }
    if (!commitRig(id, node->rig, true, std::move(before), "Deplacer cle")) {
        return false;
    }
    setMessage("cle deplacee");
    return true;
}

bool EditorCore::setRigKeyValue(NodeId id, u32 clip, u32 track, u32 key, const f32 *values,
                                u32 valueCount)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || clip >= node->rig.clips.size()) {
        return false;
    }
    if (track >= node->rig.clips[clip].tracks.size() ||
        key >= node->rig.clips[clip].tracks[track].times.size()) {
        return false;
    }
    const animation::Track &sourceTrack = node->rig.clips[clip].tracks[track];
    const u32 comps = rigTrackComponents(sourceTrack.path);
    if (valueCount != comps || !finiteValues(values, comps)) {
        return false;
    }
    animation::RigAsset before = node->rig;
    animation::Track &target = before.clips[clip].tracks[track];
    const u32 stride = rigTrackStride(target);
    const usize base = static_cast<usize>(key) * stride +
                       (target.interpolation == animation::Interpolation::CubicSpline ? comps : 0u);
    if (base + comps > target.values.size()) {
        return false;
    }
    bool changed = false;
    for (u32 c = 0u; c < comps; ++c) {
        if (target.values[base + c] != values[c]) {
            changed = true;
        }
        target.values[base + c] = values[c];
    }
    if (!changed) {
        return false;
    }
    if (!commitRig(id, node->rig, true, std::move(before), "Valeur cle")) {
        return false;
    }
    setMessage("valeur de cle modifiee");
    return true;
}

bool EditorCore::setRigClipLoop(NodeId id, u32 clip, bool loop)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || clip >= node->rig.clips.size() ||
        node->rig.clips[clip].loop == loop) {
        return false;
    }
    animation::RigAsset before = node->rig;
    before.clips[clip].loop = loop;
    if (!commitRig(id, node->rig, true, std::move(before), "Boucle clip")) {
        return false;
    }
    setMessage(loop ? "clip en boucle" : "clip sans boucle");
    return true;
}

bool EditorCore::addRigState(NodeId id, const char *name, u32 clip)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || clip >= node->rig.clips.size()) {
        return false;
    }
    char stateName[32];
    if (name != nullptr && name[0] != '\0') {
        if (std::strlen(name) >= sizeof(stateName)) {
            return false;
        }
        std::snprintf(stateName, sizeof(stateName), "%s", name);
    } else {
        std::snprintf(stateName, sizeof(stateName), "State %u",
                      static_cast<unsigned>(node->rig.states.size() + 1u));
    }
    animation::RigAsset before = node->rig;
    animation::StateDef state;
    std::snprintf(state.name, sizeof(state.name), "%s", stateName);
    state.clip = clip;
    state.loop = before.clips[clip].loop;
    state.speed = 1.0f;
    before.states.push_back(state);
    if (!commitRig(id, node->rig, true, std::move(before), "Ajouter etat")) {
        return false;
    }
    setMessage("etat ajoute");
    return true;
}

bool EditorCore::removeRigState(NodeId id, u32 state)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || state >= node->rig.states.size()) {
        return false;
    }
    animation::RigAsset before = node->rig;
    before.states.erase(before.states.begin() + static_cast<std::ptrdiff_t>(state));
    std::vector<animation::TransitionDef> kept;
    for (animation::TransitionDef transition : before.transitions) {
        if (transition.from == state || transition.to == state) {
            continue;
        }
        if (transition.from != animation::kAnyState && transition.from > state) {
            --transition.from;
        }
        if (transition.to > state) {
            --transition.to;
        }
        kept.push_back(transition);
    }
    before.transitions.swap(kept);
    if (before.states.empty()) {
        before.initialState = 0u;
    } else if (before.initialState == state) {
        before.initialState = 0u;
    } else if (before.initialState > state) {
        --before.initialState;
    }
    if (!commitRig(id, node->rig, true, std::move(before), "Supprimer etat")) {
        return false;
    }
    setMessage("etat supprime");
    return true;
}

bool EditorCore::setRigState(NodeId id, u32 state, const char *name, u32 clip, bool loop,
                             f32 speed)
{
    if (!canEdit() || name == nullptr || name[0] == '\0' || std::strlen(name) >= 32u ||
        !std::isfinite(speed) || speed < 0.0f) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || state >= node->rig.states.size() ||
        clip >= node->rig.clips.size()) {
        return false;
    }
    const animation::StateDef &current = node->rig.states[state];
    if (std::strcmp(current.name, name) == 0 && current.clip == clip && current.loop == loop &&
        current.speed == speed) {
        return false;
    }
    char nameCopy[32];
    std::snprintf(nameCopy, sizeof(nameCopy), "%s", name);
    animation::RigAsset before = node->rig;
    animation::StateDef &target = before.states[state];
    std::snprintf(target.name, sizeof(target.name), "%s", nameCopy);
    target.clip = clip;
    target.loop = loop;
    target.speed = speed;
    if (!commitRig(id, node->rig, true, std::move(before), "Modifier etat")) {
        return false;
    }
    setMessage("etat modifie");
    return true;
}

bool EditorCore::addRigTransition(NodeId id, u32 from, u32 to, f32 duration, const char *trigger)
{
    if (!canEdit() || !std::isfinite(duration) || duration < 0.0f) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || node->rig.states.empty() ||
        to >= node->rig.states.size() ||
        (from != animation::kAnyState && from >= node->rig.states.size())) {
        return false;
    }
    const char *triggerText = trigger != nullptr ? trigger : "";
    if (std::strlen(triggerText) >= 32u) {
        return false;
    }
    animation::RigAsset before = node->rig;
    animation::TransitionDef transition;
    transition.from = from;
    transition.to = to;
    transition.duration = duration;
    transition.hasExitTime = false;
    transition.exitTime = 0.0f;
    std::snprintf(transition.trigger, sizeof(transition.trigger), "%s", triggerText);
    before.transitions.push_back(transition);
    if (!commitRig(id, node->rig, true, std::move(before), "Ajouter transition")) {
        return false;
    }
    setMessage("transition ajoutee");
    return true;
}

bool EditorCore::removeRigTransition(NodeId id, u32 transition)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || transition >= node->rig.transitions.size()) {
        return false;
    }
    animation::RigAsset before = node->rig;
    before.transitions.erase(before.transitions.begin() + static_cast<std::ptrdiff_t>(transition));
    if (!commitRig(id, node->rig, true, std::move(before), "Supprimer transition")) {
        return false;
    }
    setMessage("transition supprimee");
    return true;
}

bool EditorCore::setRigTransition(NodeId id, u32 transition, u32 from, u32 to, f32 duration,
                                  const char *trigger)
{
    if (!canEdit() || !std::isfinite(duration) || duration < 0.0f) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || transition >= node->rig.transitions.size() ||
        node->rig.states.empty() || to >= node->rig.states.size() ||
        (from != animation::kAnyState && from >= node->rig.states.size())) {
        return false;
    }
    const char *triggerText = trigger != nullptr ? trigger : "";
    if (std::strlen(triggerText) >= 32u) {
        return false;
    }
    const animation::TransitionDef &current = node->rig.transitions[transition];
    if (current.from == from && current.to == to && current.duration == duration &&
        std::strcmp(current.trigger, triggerText) == 0) {
        return false;
    }
    char triggerCopy[32];
    std::snprintf(triggerCopy, sizeof(triggerCopy), "%s", triggerText);
    animation::RigAsset before = node->rig;
    animation::TransitionDef &target = before.transitions[transition];
    target.from = from;
    target.to = to;
    target.duration = duration;
    std::snprintf(target.trigger, sizeof(target.trigger), "%s", triggerCopy);
    if (!commitRig(id, node->rig, true, std::move(before), "Modifier transition")) {
        return false;
    }
    setMessage("transition modifiee");
    return true;
}

bool EditorCore::setRigInitialState(NodeId id, u32 state)
{
    if (!canEdit()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || state >= node->rig.states.size() ||
        node->rig.initialState == state) {
        return false;
    }
    animation::RigAsset before = node->rig;
    before.initialState = state;
    if (!commitRig(id, node->rig, true, std::move(before), "Etat initial")) {
        return false;
    }
    setMessage("etat initial modifie");
    return true;
}

void EditorCore::sampleRigPreview() noexcept
{
    if (!rigPreviewActive_ || rigPreviewMachineActive_) {
        return;
    }
    if (rigPreviewClip_ >= rigPreviewRig_.clips.size()) {
        rigPreviewPose_.joints.clear();
        return;
    }
    const animation::AnimationClip &clip = rigPreviewRig_.clips[rigPreviewClip_];
    animation::sampleClip(clip, rigPreviewRig_.skeleton, rigPreviewTime_, clip.loop,
                          rigPreviewPose_);
}

bool EditorCore::startRigPreview(NodeId id, u32 clip)
{
    if (playing()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || clip >= node->rig.clips.size()) {
        return false;
    }
    if (rigPreviewActive_) {
        (void)stopRigPreview();
    }
    rigPreviewRig_ = node->rig;
    rigPreviewNode_ = id;
    rigPreviewClip_ = clip;
    rigPreviewTime_ = 0.0f;
    rigPreviewPlaying_ = true;
    rigPreviewActive_ = true;
    rigPreviewMachineActive_ = false;
    sampleRigPreview();
    return true;
}

bool EditorCore::startRigMachinePreview(NodeId id)
{
    if (playing()) {
        return false;
    }
    SceneNode *node = scene_.find(id);
    if (node == nullptr || !node->hasRig || !node->rig.hasStateMachine()) {
        return false;
    }
    if (rigPreviewActive_) {
        (void)stopRigPreview();
    }
    rigPreviewRig_ = node->rig;
    rigPreviewNode_ = id;
    rigPreviewClip_ = 0u;
    rigPreviewTime_ = 0.0f;
    rigPreviewPlaying_ = true;
    rigPreviewActive_ = true;
    rigPreviewMachineActive_ = true;
    rigPreviewRoot_ = animation::RootMotion{};
    if (!rigPreviewMachine_.init(&rigPreviewRig_.skeleton, &rigPreviewRig_.clips,
                                 rigPreviewRig_.states, rigPreviewRig_.transitions,
                                 rigPreviewRig_.initialState)) {
        rigPreviewActive_ = false;
        rigPreviewPlaying_ = false;
        rigPreviewMachineActive_ = false;
        rigPreviewRig_ = animation::RigAsset{};
        rigPreviewNode_ = kNoNode;
        return false;
    }
    rigPreviewMachine_.setRootMotionEnabled(false);
    rigPreviewMachine_.update(0.0f, rigPreviewPose_, rigPreviewRoot_);
    return true;
}

bool EditorCore::setRigPreviewPlaying(bool playing)
{
    if (!rigPreviewActive_) {
        return false;
    }
    rigPreviewPlaying_ = playing;
    return true;
}

bool EditorCore::setRigPreviewTime(f32 time, World *world)
{
    (void)world;
    if (!rigPreviewActive_ || !std::isfinite(time) || rigPreviewMachineActive_) {
        return false;
    }
    if (rigPreviewClip_ >= rigPreviewRig_.clips.size()) {
        return false;
    }
    const animation::AnimationClip &clip = rigPreviewRig_.clips[rigPreviewClip_];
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
    rigPreviewTime_ = local;
    sampleRigPreview();
    return true;
}

bool EditorCore::tickRigPreview(f32 dt, World *world)
{
    (void)world;
    if (!rigPreviewActive_ || !rigPreviewPlaying_ || dt <= 0.0f) {
        return false;
    }
    if (rigPreviewMachineActive_) {
        rigPreviewMachine_.update(dt, rigPreviewPose_, rigPreviewRoot_);
        rigPreviewTime_ = rigPreviewMachine_.currentTime();
        return true;
    }
    if (rigPreviewClip_ >= rigPreviewRig_.clips.size()) {
        return false;
    }
    const animation::AnimationClip &clip = rigPreviewRig_.clips[rigPreviewClip_];
    const f32 duration = clip.duration > 0.0f ? clip.duration : 0.0f;
    f32 next = rigPreviewTime_ + dt;
    if (duration > 0.0f) {
        if (clip.loop) {
            next = std::fmod(next, duration);
            if (next < 0.0f) {
                next += duration;
            }
        } else if (next >= duration) {
            next = duration;
            rigPreviewPlaying_ = false;
        }
    } else {
        next = 0.0f;
    }
    rigPreviewTime_ = next;
    sampleRigPreview();
    return true;
}

bool EditorCore::triggerRigPreview(const char *trigger)
{
    if (!rigPreviewActive_ || !rigPreviewMachineActive_) {
        return false;
    }
    rigPreviewMachine_.setTrigger(trigger != nullptr ? trigger : "");
    return true;
}

bool EditorCore::setRigPreviewState(u32 state, f32 fade)
{
    if (!rigPreviewActive_ || !rigPreviewMachineActive_ || state >= rigPreviewRig_.states.size()) {
        return false;
    }
    rigPreviewMachine_.setState(state, fade);
    return true;
}

bool EditorCore::stopRigPreview()
{
    if (!rigPreviewActive_) {
        return false;
    }
    rigPreviewActive_ = false;
    rigPreviewPlaying_ = false;
    rigPreviewMachineActive_ = false;
    rigPreviewNode_ = kNoNode;
    rigPreviewClip_ = 0u;
    rigPreviewTime_ = 0.0f;
    rigPreviewPose_.joints.clear();
    rigPreviewRig_ = animation::RigAsset{};
    rigPreviewMachine_ = animation::StateMachine{};
    rigPreviewRoot_ = animation::RootMotion{};
    return true;
}

u32 EditorCore::rigPreviewState() const noexcept
{
    if (!rigPreviewActive_ || !rigPreviewMachineActive_) {
        return 0u;
    }
    return rigPreviewMachine_.currentState();
}

bool EditorCore::rigPreviewTransitioning() const noexcept
{
    return rigPreviewActive_ && rigPreviewMachineActive_ && rigPreviewMachine_.inTransition();
}

f32 EditorCore::rigPreviewTransitionProgress() const noexcept
{
    if (!rigPreviewActive_ || !rigPreviewMachineActive_) {
        return 1.0f;
    }
    return rigPreviewMachine_.transitionProgress();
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

bool EditorCore::createCodeFile(const char *path, const char *text)
{
    if (path == nullptr || path[0] == '\0') {
        setMessage("nom de fichier vide");
        return false;
    }
    if (std::FILE *existing = std::fopen(path, "rb")) {
        std::fclose(existing);
        setMessage(std::string("fichier deja present: ") + path);
        return false;
    }
    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        setMessage(std::string("creation impossible: ") + path);
        return false;
    }
    const std::string content = text != nullptr ? text : "";
    const bool written = std::fwrite(content.data(), 1, content.size(), file) == content.size();
    if (std::fclose(file) != 0 || !written) {
        setMessage(std::string("ecriture impossible: ") + path);
        return false;
    }
    return openCodeFile(path);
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
