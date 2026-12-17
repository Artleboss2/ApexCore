// Renderbud Editor: portable docked scene editor.
//
// Layout: left/right/bottom dock zones with tabs, the central 3D viewport and
// a top toolbar. Panels can be moved with the Layout menu or dragged by their
// tab onto a screen zone. Layouts are saved in a text file (named presets plus
// the current "Current" layout), so the editor behaves the same on Windows,
// Linux and macOS. All scene edits go through EditorCore commands, so every
// transform, rename, material, create, delete, duplicate and parent change is
// undoable. F5 enters/exits play-in-editor; while playing, script edits are
// hot-reloaded and the edit scene/selection are restored exactly on stop.
//
// Shortcuts: F5 play/stop, Ctrl+S save, Ctrl+Z/Y undo/redo, Ctrl+D duplicate,
// Delete deletes selection, W/E/R translate/rotate/scale, X toggles snap,
// Escape cancels a gizmo drag or closes the layout menu.

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "apex/Renderbud.h"
#include "editor/EditorCore.h"
#include "editor/EditorLayout.h"
#include "editor/SceneParser.h"

namespace {

using namespace apex;
using namespace apex::editor;

constexpr f32 kGizmoAxisLength = 1.75f;
constexpr f32 kGizmoRingRadius = 1.85f;
constexpr i32 kTopBarHeight = 36;
constexpr i32 kStatusHeight = 26;
constexpr i32 kPanelHeaderHeight = 24;
constexpr i32 kHierarchyFooterHeight = 30;
constexpr i32 kRowHeight = 18;
constexpr u32 kMaxConsole = 64;
constexpr u32 kUiTextSlots = 160;

Vec3 toColor(u32 rgb) noexcept
{
    return Vec3(static_cast<f32>((rgb >> 16) & 0xFFu) / 255.0f,
                static_cast<f32>((rgb >> 8) & 0xFFu) / 255.0f,
                static_cast<f32>(rgb & 0xFFu) / 255.0f);
}

const char *baseName(const char *path) noexcept
{
    if (path == nullptr) {
        return "";
    }
    const char *slash = std::strrchr(path, '/');
    const char *backslash = std::strrchr(path, '\\');
    if (slash == nullptr || (backslash != nullptr && backslash > slash)) {
        slash = backslash;
    }
    return slash != nullptr ? slash + 1 : path;
}

bool endsWith(const char *text, const char *suffix) noexcept
{
    if (text == nullptr || suffix == nullptr) {
        return false;
    }
    const size_t length = std::strlen(text);
    const size_t suffixLength = std::strlen(suffix);
    if (suffixLength > length) {
        return false;
    }
    return std::strcmp(text + length - suffixLength, suffix) == 0;
}

bool fileExists(const std::string &path) noexcept
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    std::fclose(file);
    return true;
}

f32 distance(Vec2 a, Vec2 b) noexcept
{
    const f32 dx = a.x - b.x;
    const f32 dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

f32 pointSegmentDistance(Vec2 p, Vec2 a, Vec2 b) noexcept
{
    const f32 abx = b.x - a.x;
    const f32 aby = b.y - a.y;
    const f32 lengthSq = abx * abx + aby * aby;
    if (lengthSq <= 1e-8f) {
        return distance(p, a);
    }
    f32 t = ((p.x - a.x) * abx + (p.y - a.y) * aby) / lengthSq;
    t = clampf(t, 0.0f, 1.0f);
    const Vec2 closest{a.x + abx * t, a.y + aby * t};
    return distance(p, closest);
}

void drawLine(Engine &engine, Vec2 a, Vec2 b, u32 color) noexcept
{
    const f32 dx = b.x - a.x;
    const f32 dy = b.y - a.y;
    const f32 steps = std::fmax(std::fabs(dx), std::fabs(dy));
    const i32 count = static_cast<i32>(steps);
    const i32 limit = count > 240 ? 240 : count;
    if (limit <= 0) {
        engine.fillRect(static_cast<i32>(a.x), static_cast<i32>(a.y), 2, 2, toColor(color));
        return;
    }
    for (i32 i = 0; i <= limit; ++i) {
        const f32 t = static_cast<f32>(i) / static_cast<f32>(limit);
        engine.fillRect(static_cast<i32>(a.x + dx * t), static_cast<i32>(a.y + dy * t), 2, 2,
                        toColor(color));
    }
}

struct TabHit {
    ui::Rect rect{};
    DockZone zone = DockZone::Left;
    PanelId panel = PanelId::Hierarchy;
};

struct RowHit {
    ui::Rect rect{};
    NodeId id = kNoNode;
};

class Editor final : public Game {
public:
    void onStart(Engine &engine) noexcept override;
    void onFixedUpdate(Engine &engine, f32 fixedDelta) noexcept override;
    void onOverlay(Engine &engine) noexcept override;
    void onShutdown(Engine &engine) noexcept override;

    void setStartupScene(const char *path) noexcept;
    void setStartupScript(const char *path) noexcept;

private:
    // ---- geometry / input helpers ----------------------------------------
    void computeLayout(f32 screenWidth, f32 screenHeight) noexcept;
    void buildTabHits(Engine &engine) noexcept;
    void rebuildHierarchyRows() noexcept;
    ui::Rect zoneRect(DockZone zone) const noexcept;
    ui::Rect zoneContentRect(DockZone zone) const noexcept;
    bool activePanelRect(PanelId panel, ui::Rect &outContent) const noexcept;
    ui::Rect layoutMenuRect(f32 screenWidth) const noexcept;
    bool pressed(Engine &engine, int virtualKey) noexcept;
    const char *uiText(const char *format, ...) noexcept;

    // ---- actions ----------------------------------------------------------
    void appendLog(const char *format, ...) noexcept;
    void syncCoreMessages() noexcept;
    void saveScene(Engine &engine) noexcept;
    void buildCode(Engine &engine) noexcept;
    void handleCodeKeys(Engine &engine) noexcept;
    bool handleCodeClick(Engine &engine, const Vec2 &click) noexcept;
    bool handleAnimationClick(Engine &engine, const Vec2 &click, bool leftDown,
                              bool leftClicked) noexcept;
    void drawCodeContent(Engine &engine, const ui::Rect &content) noexcept;
    void drawAnimationContent(Engine &engine, const ui::Rect &content) noexcept;
    void togglePlay(Engine &engine) noexcept;
    void applyLayoutPreset(const char *name) noexcept;
    void saveLayoutFile() noexcept;
    void undoAction() noexcept;
    void redoAction() noexcept;
    void nudgeActive(int kind, int axis, f32 sign) noexcept;
    void cycleRender(int property) noexcept;
    void handleShortcuts(Engine &engine) noexcept;
    void handleRawInput(Engine &engine) noexcept;

    // ---- gizmo ------------------------------------------------------------
    bool projectPoint(Engine &engine, Vec3 world, Vec2 &screen) const noexcept;
    bool hitGizmoAxis(Engine &engine, Vec2 click, GizmoAxis &axis) const noexcept;
    void beginScreenGizmo(Engine &engine, GizmoAxis axis, Vec2 click) noexcept;
    f32 screenGizmoDelta(Engine &engine) const noexcept;
    void drawGizmo(Engine &engine) noexcept;

    // ---- drawing ----------------------------------------------------------
    void drawRawPanels(Engine &engine) noexcept;
    void drawZone(Engine &engine, DockZone zone, const ui::Rect &rect) noexcept;
    void drawHierarchyContent(Engine &engine, const ui::Rect &content) noexcept;
    void drawConsoleContent(Engine &engine, const ui::Rect &content) noexcept;
    void drawStatusBar(Engine &engine) noexcept;
    void drawToolbarUi(Engine &engine) noexcept;
    void drawHierarchyFooterUi(Engine &engine) noexcept;
    void drawInspectorUi(Engine &engine, const ui::Rect &content) noexcept;
    void drawLayoutMenuUi(Engine &engine) noexcept;

    void createSampleScene(Engine &engine) noexcept;

    EditorCore core_;
    LayoutStore layoutStore_;
    std::string layoutPath_ = "editor_layout.cfg";
    std::string startupScene_;
    std::string startupScript_;
    std::string scenePath_;
    std::string scriptPath_;

    std::vector<std::string> console_;
    std::string lastCoreMessage_;
    u32 lastReloadCount_ = 0;
    std::string lastSceneReloadError_;
    std::string lastRuntimeError_;
    bool keys_[256]{};
    bool sceneNeedsSync_ = false;
    bool layoutMenuOpen_ = false;

    ui::Rect leftRect_{};
    ui::Rect rightRect_{};
    ui::Rect bottomRect_{};
    ui::Rect viewportRect_{};
    ui::Rect splitterLeft_{};
    ui::Rect splitterRight_{};
    ui::Rect splitterBottom_{};
    i32 codeScrollLine_ = 0;
    std::string codeClipboard_;
    i32 animSelectedClip_ = 0;
    i32 animSelectedKey_ = -1;
    bool animScrubbing_ = false;
    TabHit tabHits_[12]{};
    u32 tabHitCount_ = 0;
    std::vector<HierarchyRow> hierarchyRows_;
    std::vector<RowHit> rowHits_;
    i32 viewportWidth_ = 0;
    i32 viewportHeight_ = 0;

    enum class DragKind : u8 { None, Panel, ResizeLeft, ResizeRight, ResizeBottom };
    DragKind dragKind_ = DragKind::None;
    PanelId draggedPanel_ = PanelId::Hierarchy;
    Vec2 dragStart_{};
    bool dragMoved_ = false;

    NodeId inspectorNode_ = kNoNode;
    char renameBuf_[64]{};
    std::string uiTextPool_[kUiTextSlots];
    u32 uiTextCursor_ = 0;

    // Gizmo screen drag state captured when the mouse press hits a handle.
    Vec2 gizmoStartMouse_{};
    Vec2 gizmoAxisDir_{1.0f, 0.0f};
    Vec2 gizmoTangentDir_{0.0f, 1.0f};
    f32 gizmoPixelsPerUnit_ = 1.0f;
};

void Editor::setStartupScene(const char *path) noexcept
{
    startupScene_ = path != nullptr ? path : "";
}

void Editor::setStartupScript(const char *path) noexcept
{
    startupScript_ = path != nullptr ? path : "";
}

void Editor::appendLog(const char *format, ...) noexcept
{
    char buffer[320];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    console_.push_back(std::string(buffer));
    if (console_.size() > kMaxConsole) {
        console_.erase(console_.begin());
    }
}

void Editor::syncCoreMessages() noexcept
{
    const std::string &message = core_.lastMessage();
    if (!message.empty() && message != lastCoreMessage_) {
        appendLog("%s", message.c_str());
        lastCoreMessage_ = message;
    }
    if (core_.scriptReloadCount() != lastReloadCount_) {
        lastReloadCount_ = core_.scriptReloadCount();
        appendLog("hot reload script #%u", static_cast<unsigned>(lastReloadCount_));
    }
}

const char *Editor::uiText(const char *format, ...) noexcept
{
    if (uiTextCursor_ >= kUiTextSlots) {
        return "";
    }
    char buffer[200];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    uiTextPool_[uiTextCursor_] = buffer;
    return uiTextPool_[uiTextCursor_++].c_str();
}

bool Editor::pressed(Engine &engine, int virtualKey) noexcept
{
    if (virtualKey < 0 || virtualKey >= 256) {
        return false;
    }
    const bool down = engine.isKeyDown(static_cast<Key>(virtualKey));
    const bool edge = down && !keys_[virtualKey];
    keys_[virtualKey] = down;
    return edge;
}

void Editor::createSampleScene(Engine &engine) noexcept
{
    core_.newScene();
    (void)core_.createNode("ground", kNoNode, renderer::MeshId::Quad, Vec3(0.0f, 0.0f, 0.0f),
                           Vec3(26.0f, 1.0f, 26.0f));
    (void)core_.createNode("wall", kNoNode, renderer::MeshId::Box, Vec3(0.0f, 1.5f, -8.0f),
                           Vec3(10.0f, 3.0f, 1.0f));
    (void)core_.createNode("pillar", kNoNode, renderer::MeshId::Cylinder, Vec3(5.0f, 2.0f, 1.0f),
                           Vec3(1.2f, 4.0f, 1.2f));
    const NodeId pedestal = core_.createNode("pedestal", kNoNode, renderer::MeshId::Box,
                                             Vec3(-3.0f, 0.75f, 1.0f),
                                             Vec3(2.0f, 1.5f, 2.0f));
    (void)core_.createNode("orb", pedestal, renderer::MeshId::Sphere, Vec3(0.0f, 1.6f, 0.0f),
                           Vec3(1.0f, 1.0f, 1.0f));
    core_.commands().clear();
    core_.clearSelection();
    core_.setScenePath("scene.apex");
    core_.setDirty(false);
    core_.syncWorld(engine.world());
    sceneNeedsSync_ = false;
}

void Editor::onStart(Engine &engine) noexcept
{
    engine.setClearColor(Vec3(0.11f, 0.12f, 0.16f));
    engine.camera().setPerspective(45.0f);
    engine.camera().lookFrom(Vec3(0.0f, 9.0f, 18.0f), Vec3(0.0f, 1.5f, -2.0f));

    if (const char *env = std::getenv("APEX_EDITOR_LAYOUT")) {
        if (env[0] != '\0') {
            layoutPath_ = env;
        }
    }
    (void)layoutStore_.loadFile(layoutPath_.c_str());
    if (const EditorLayout *current = layoutStore_.find("Current")) {
        core_.layout() = *current;
    } else if (const EditorLayout *fallback = layoutStore_.find("Default")) {
        core_.layout() = *fallback;
    }

    if (startupScene_.empty()) {
        if (const char *env = std::getenv("APEX_SCENE")) {
            startupScene_ = env;
        }
    }
    if (startupScript_.empty()) {
        if (const char *env = std::getenv("APEX_SCRIPT")) {
            startupScript_ = env;
        }
    }
    scenePath_ = startupScene_;
    bool loaded = false;
    if (!scenePath_.empty()) {
        scene::SceneError error;
        loaded = core_.loadSceneFile(scenePath_.c_str(), &error);
        if (!loaded) {
            appendLog("ouverture impossible: %s", error.message);
        }
    }
    if (!loaded) {
        createSampleScene(engine);
        scenePath_ = core_.scenePath();
    } else {
        core_.syncWorld(engine.world());
        sceneNeedsSync_ = false;
        appendLog("scene chargee: %s", baseName(scenePath_.c_str()));
    }

    if (!startupScript_.empty()) {
        scriptPath_ = startupScript_;
    } else if (!scenePath_.empty()) {
        std::string candidate = scenePath_;
        const usize dot = candidate.find_last_of('.');
        if (dot != std::string::npos) {
            candidate.resize(dot);
        }
        candidate += ".apexscript";
        if (fileExists(candidate)) {
            scriptPath_ = candidate;
        }
    }
    core_.setScriptPath(scriptPath_.c_str());
    if (const char *buildCmd = std::getenv("APEX_BUILD_CMD")) {
        core_.setBuildCommand(buildCmd);
    } else {
        core_.setBuildCommand("cmake --build build");
    }
    core_.scanCodeFiles(".", 8u);
    if (!scenePath_.empty()) {
        (void)core_.openCodeFile(scenePath_.c_str());
    }
    lastCoreMessage_ = core_.lastMessage();
    appendLog("editeur pret: %s%s", core_.sceneName().c_str(),
              core_.dirty() ? " *" : "");
    if (!scriptPath_.empty()) {
        appendLog("script PIE: %s", baseName(scriptPath_.c_str()));
    }
}

void Editor::onFixedUpdate(Engine &engine, f32 fixedDelta) noexcept
{
    if (!core_.playing()) {
        if (core_.tickAnimationPreview(fixedDelta)) {
            sceneNeedsSync_ = true;
        }
        return;
    }
    script::ScriptError error;
    if (!core_.tickPlay(engine.world(), fixedDelta, &error) && error.set) {
        const std::string formatted = error.format();
        if (formatted != lastRuntimeError_) {
            lastRuntimeError_ = formatted;
        }
    }
}

// -------------------------------------------------------------- geometry

void Editor::computeLayout(f32 screenWidth, f32 screenHeight) noexcept
{
    EditorLayout &layout = core_.layout();
    layout.clampToScreen(screenWidth, screenHeight);
    const f32 workspaceTop = static_cast<f32>(kTopBarHeight);
    const f32 workspaceBottom = screenHeight - static_cast<f32>(kStatusHeight);
    const f32 workspaceHeight = workspaceBottom - workspaceTop;
    const bool hasLeft = !layout.zone(DockZone::Left).tabs.empty();
    const bool hasRight = !layout.zone(DockZone::Right).tabs.empty();
    const bool hasBottom = !layout.zone(DockZone::Bottom).tabs.empty();
    const f32 leftWidth = hasLeft ? layout.leftWidth : 0.0f;
    const f32 rightWidth = hasRight ? layout.rightWidth : 0.0f;
    const f32 bottomHeight = hasBottom ? layout.bottomHeight : 0.0f;
    leftRect_ = ui::Rect{0.0f, workspaceTop, leftWidth, workspaceHeight};
    rightRect_ = ui::Rect{screenWidth - rightWidth, workspaceTop, rightWidth, workspaceHeight};
    bottomRect_ = ui::Rect{leftWidth, workspaceBottom - bottomHeight,
                           screenWidth - leftWidth - rightWidth, bottomHeight};
    viewportRect_ = ui::Rect{leftWidth, workspaceTop, screenWidth - leftWidth - rightWidth,
                             workspaceHeight - bottomHeight};
    if (viewportRect_.w < 1.0f) {
        viewportRect_.w = 1.0f;
    }
    if (viewportRect_.h < 1.0f) {
        viewportRect_.h = 1.0f;
    }
    splitterLeft_ = hasLeft ? ui::Rect{leftWidth - 2.0f, workspaceTop, 4.0f, workspaceHeight}
                            : ui::Rect{};
    splitterRight_ = hasRight ? ui::Rect{screenWidth - rightWidth - 2.0f, workspaceTop, 4.0f,
                                         workspaceHeight}
                              : ui::Rect{};
    splitterBottom_ = hasBottom ? ui::Rect{leftWidth, workspaceBottom - bottomHeight - 2.0f,
                                           screenWidth - leftWidth - rightWidth, 4.0f}
                                : ui::Rect{};
}

ui::Rect Editor::zoneRect(DockZone zone) const noexcept
{
    switch (zone) {
    case DockZone::Left:
        return leftRect_;
    case DockZone::Right:
        return rightRect_;
    case DockZone::Bottom:
        return bottomRect_;
    default:
        return ui::Rect{};
    }
}

ui::Rect Editor::zoneContentRect(DockZone zone) const noexcept
{
    const ui::Rect rect = zoneRect(zone);
    ui::Rect out{rect.x, rect.y + static_cast<f32>(kPanelHeaderHeight), rect.w,
                 rect.h - static_cast<f32>(kPanelHeaderHeight)};
    if (out.h < 0.0f) {
        out.h = 0.0f;
    }
    return out;
}

bool Editor::activePanelRect(PanelId panel, ui::Rect &outContent) const noexcept
{
    const EditorLayout &layout = core_.layout();
    for (u32 z = 0; z < kDockZoneCount; ++z) {
        PanelId active = PanelId::Count;
        if (layout.activePanel(static_cast<DockZone>(z), active) && active == panel) {
            outContent = zoneContentRect(static_cast<DockZone>(z));
            return true;
        }
    }
    return false;
}

ui::Rect Editor::layoutMenuRect(f32 screenWidth) const noexcept
{
    return ui::Rect{screenWidth - 258.0f, static_cast<f32>(kTopBarHeight) + 4.0f, 250.0f, 292.0f};
}

void Editor::buildTabHits(Engine &engine) noexcept
{
    tabHitCount_ = 0;
    const EditorLayout &layout = core_.layout();
    for (u32 z = 0; z < kDockZoneCount; ++z) {
        const DockZone zone = static_cast<DockZone>(z);
        const ui::Rect rect = zoneRect(zone);
        if (rect.w <= 1.0f || rect.h <= 1.0f || layout.zone(zone).tabs.empty()) {
            continue;
        }
        f32 x = rect.x + 4.0f;
        for (PanelId panel : layout.zone(zone).tabs) {
            if (tabHitCount_ >= 12u) {
                break;
            }
            const char *name = panelName(panel);
            f32 width = static_cast<f32>(engine.textWidth(name, 12)) + 22.0f;
            if (width < 68.0f) {
                width = 68.0f;
            }
            if (x + width > rect.right() - 3.0f) {
                width = rect.right() - 3.0f - x;
            }
            if (width < 24.0f) {
                break;
            }
            TabHit &hit = tabHits_[tabHitCount_++];
            hit.rect = ui::Rect{x, rect.y + 2.0f, width, 20.0f};
            hit.zone = zone;
            hit.panel = panel;
            x += width + 2.0f;
        }
    }
}

void Editor::rebuildHierarchyRows() noexcept
{
    hierarchyRows_.clear();
    rowHits_.clear();
    core_.scene().flatHierarchy(hierarchyRows_);
    ui::Rect content;
    if (!activePanelRect(PanelId::Hierarchy, content)) {
        return;
    }
    const f32 startY = content.y + 3.0f;
    const f32 available = content.h - static_cast<f32>(kHierarchyFooterHeight) - 6.0f;
    const i32 maxRows = static_cast<i32>(available) / kRowHeight;
    if (maxRows <= 0) {
        return;
    }
    const u32 count = std::min<u32>(static_cast<u32>(maxRows),
                                    static_cast<u32>(hierarchyRows_.size()));
    for (u32 i = 0; i < count; ++i) {
        RowHit hit;
        hit.rect = ui::Rect{content.x + 4.0f, startY + static_cast<f32>(i) * kRowHeight,
                            content.w - 8.0f, static_cast<f32>(kRowHeight)};
        hit.id = hierarchyRows_[i].id;
        rowHits_.push_back(hit);
    }
}

// --------------------------------------------------------------- actions

void Editor::saveScene(Engine &engine) noexcept
{
    (void)engine;
    if (core_.playing()) {
        return;
    }
    if (scenePath_.empty()) {
        scenePath_ = "scene.apex";
    }
    scene::SceneError error;
    if (core_.saveSceneFile(scenePath_.c_str(), nullptr, &error)) {
        scenePath_ = core_.scenePath();
        appendLog("scene sauvee: %s", scenePath_.c_str());
        syncCoreMessages();
    } else {
        appendLog("sauvegarde impossible: %s", error.message);
    }
}

void Editor::togglePlay(Engine &engine) noexcept
{
    if (core_.playing()) {
        (void)core_.stop(engine.world());
        lastRuntimeError_.clear();
        sceneNeedsSync_ = false;
        syncCoreMessages();
        return;
    }
    sceneNeedsSync_ = false;
    script::ScriptError error;
    if (!core_.play(engine.world(), nullptr, &engine.audio(), &engine.ui(), &error)) {
        appendLog("play impossible: %s", error.set ? error.format().c_str()
                                                   : "script invalide");
        syncCoreMessages();
    } else {
        syncCoreMessages();
    }
}

void Editor::applyLayoutPreset(const char *name) noexcept
{
    const EditorLayout *preset = layoutStore_.find(name);
    if (preset != nullptr) {
        core_.layout() = *preset;
        appendLog("layout: %s", name);
    }
    layoutMenuOpen_ = false;
}

void Editor::saveLayoutFile() noexcept
{
    (void)layoutStore_.set("Current", core_.layout());
    if (layoutStore_.saveFile(layoutPath_.c_str())) {
        appendLog("layout sauve: %s", layoutPath_.c_str());
    } else {
        appendLog("layout non sauve");
    }
}

void Editor::undoAction() noexcept
{
    if (core_.undo()) {
        sceneNeedsSync_ = true;
        syncCoreMessages();
    }
}

void Editor::redoAction() noexcept
{
    if (core_.redo()) {
        sceneNeedsSync_ = true;
        syncCoreMessages();
    }
}

void Editor::nudgeActive(int kind, int axis, f32 sign) noexcept
{
    const NodeId active = core_.activeNode();
    const SceneNode *node = core_.node(active);
    if (node == nullptr || core_.playing()) {
        return;
    }
    scene::TransformComponent transform = node->transform;
    f32 step = 0.25f;
    if (kind == 1) {
        step = (core_.snapEnabled() ? core_.gizmoSettings().rotateStepDegrees : 15.0f) *
               (kPi / 180.0f);
    } else if (kind == 0) {
        step = core_.snapEnabled() ? core_.gizmoSettings().translateStep : 0.25f;
    } else {
        step = core_.snapEnabled() ? core_.gizmoSettings().scaleStep : 0.25f;
    }
    f32 *value = nullptr;
    if (kind == 0) {
        value = axis == 0 ? &transform.position.x : (axis == 1 ? &transform.position.y
                                                               : &transform.position.z);
        *value += sign * step;
    } else if (kind == 1) {
        value = axis == 0 ? &transform.rotation.x : (axis == 1 ? &transform.rotation.y
                                                               : &transform.rotation.z);
        *value += sign * step;
    } else {
        value = axis == 0 ? &transform.scale.x : (axis == 1 ? &transform.scale.y
                                                            : &transform.scale.z);
        *value += sign * step;
        if (*value < 0.01f) {
            *value = 0.01f;
        }
    }
    if (core_.setNodeTransform(active, transform)) {
        sceneNeedsSync_ = true;
        syncCoreMessages();
    }
}

void Editor::cycleRender(int property) noexcept
{
    const NodeId active = core_.activeNode();
    const SceneNode *node = core_.node(active);
    if (node == nullptr || core_.playing()) {
        return;
    }
    scene::RenderComponent render = node->render;
    if (property == 0) {
        static const renderer::MeshId kMeshes[] = {
            renderer::MeshId::Box, renderer::MeshId::Sphere, renderer::MeshId::Cylinder,
            renderer::MeshId::Quad};
        usize index = 0;
        for (usize i = 0; i < 4u; ++i) {
            if (kMeshes[i] == render.mesh) {
                index = (i + 1u) % 4u;
                break;
            }
        }
        render.mesh = kMeshes[index];
    } else if (property == 1) {
        static const renderer::TextureId kTextures[] = {
            renderer::TextureId::White,  renderer::TextureId::Checker,
            renderer::TextureId::Brick,  renderer::TextureId::Grass,
            renderer::TextureId::Asphalt, renderer::TextureId::Metal,
            renderer::TextureId::Target, renderer::TextureId::Wood};
        usize index = 0;
        for (usize i = 0; i < 8u; ++i) {
            if (kTextures[i] == render.texture) {
                index = (i + 1u) % 8u;
                break;
            }
        }
        render.texture = kTextures[index];
    } else {
        static const u32 kColors[] = {0xCCCCCCu, 0xE05A5Au, 0x65D06Au, 0x5A8CFFu,
                                      0xFFD24Au, 0xAA7733u, 0x9B6BFFu};
        usize index = 0;
        for (usize i = 0; i < 7u; ++i) {
            if (kColors[i] == render.color) {
                index = (i + 1u) % 7u;
                break;
            }
        }
        render.color = kColors[index];
    }
    if (core_.setNodeRender(active, render)) {
        sceneNeedsSync_ = true;
        syncCoreMessages();
    }
}

void Editor::handleShortcuts(Engine &engine) noexcept
{
    const bool control = engine.isKeyDown(Key::Control);
    const bool textFocused = engine.ui().focusedId() == ui::hashId("editor.inspector.name");

    // The active Code tab owns the keyboard: typing edits the file, F5 builds
    // and Ctrl+S saves the code file. Other tabs keep the scene shortcuts.
    ui::Rect codeContent;
    if (!core_.playing() && !textFocused && activePanelRect(PanelId::Code, codeContent)) {
        handleCodeKeys(engine);
        return;
    }

    if (pressed(engine, static_cast<int>(Key::F5))) {
        togglePlay(engine);
        return;
    }
    if (pressed(engine, static_cast<int>(Key::Escape))) {
        if (core_.gizmoDragging()) {
            (void)core_.cancelGizmoDrag();
            sceneNeedsSync_ = true;
        }
        if (layoutMenuOpen_) {
            layoutMenuOpen_ = false;
        }
    }
    if (textFocused) {
        return;
    }
    if (control && pressed(engine, static_cast<int>(Key::S))) {
        saveScene(engine);
    }
    if (control && pressed(engine, static_cast<int>(Key::Z))) {
        undoAction();
    }
    if (control && pressed(engine, static_cast<int>(Key::Y))) {
        redoAction();
    }
    if (control && pressed(engine, 'D')) {
        const std::vector<NodeId> copies = core_.duplicateSelected();
        if (!copies.empty()) {
            sceneNeedsSync_ = true;
            syncCoreMessages();
        }
    }
    if (pressed(engine, static_cast<int>(Key::Delete))) {
        if (core_.deleteSelected()) {
            sceneNeedsSync_ = true;
            syncCoreMessages();
        }
    }
    if (!core_.playing() && !core_.gizmoDragging()) {
        if (pressed(engine, 'W')) {
            core_.setGizmoMode(GizmoMode::Translate);
            appendLog("gizmo: deplacement");
        }
        if (pressed(engine, 'E')) {
            core_.setGizmoMode(GizmoMode::Rotate);
            appendLog("gizmo: rotation");
        }
        if (pressed(engine, 'R')) {
            core_.setGizmoMode(GizmoMode::Scale);
            appendLog("gizmo: echelle");
        }
    }
    if (pressed(engine, 'X')) {
        core_.setSnap(!core_.snapEnabled());
        appendLog("snap: %s", core_.snapEnabled() ? "actif" : "inactif");
    }
}

void Editor::handleRawInput(Engine &engine) noexcept
{
    const f32 screenWidth = static_cast<f32>(engine.config().renderWidth);
    const f32 screenHeight = static_cast<f32>(engine.config().renderHeight);
    const Vec2 mouse = engine.mousePosition();
    const Vec2 click = engine.mouseClickPosition();
    const bool leftDown = engine.isMouseDown(MouseButton::Left);
    const bool leftClicked = engine.mouseClicked(MouseButton::Left);

    if (handleAnimationClick(engine, click, leftDown, leftClicked)) {
        return;
    }
    const bool insideMenu = layoutMenuOpen_ &&
                            layoutMenuRect(screenWidth).contains(click) && leftClicked;

    // Active panel-tab drag: release decides the destination dock zone.
    if (dragKind_ == DragKind::Panel) {
        if (leftDown) {
            if (distance(mouse, dragStart_) > 4.0f) {
                dragMoved_ = true;
            }
        } else {
            if (dragMoved_) {
                DockZone target = DockZone::Left;
                bool hasTarget = false;
                if (mouse.x < screenWidth * 0.25f) {
                    target = DockZone::Left;
                    hasTarget = true;
                } else if (mouse.x > screenWidth * 0.75f) {
                    target = DockZone::Right;
                    hasTarget = true;
                } else if (mouse.y > screenHeight * 0.66f) {
                    target = DockZone::Bottom;
                    hasTarget = true;
                }
                if (hasTarget) {
                    (void)core_.layout().dock(draggedPanel_, target);
                    appendLog("panneau %s -> %s", panelName(draggedPanel_),
                              zoneName(target));
                    (void)layoutStore_.set("Current", core_.layout());
                }
            }
            dragKind_ = DragKind::None;
            dragMoved_ = false;
        }
        return;
    }

    // Splitter resize drag.
    if (dragKind_ == DragKind::ResizeLeft || dragKind_ == DragKind::ResizeRight ||
        dragKind_ == DragKind::ResizeBottom) {
        if (!leftDown) {
            dragKind_ = DragKind::None;
        } else {
            if (dragKind_ == DragKind::ResizeLeft) {
                core_.layout().setLeftWidth(mouse.x);
            } else if (dragKind_ == DragKind::ResizeRight) {
                core_.layout().setRightWidth(screenWidth - mouse.x);
            } else {
                core_.layout().setBottomHeight(screenHeight - static_cast<f32>(kStatusHeight) -
                                               mouse.y);
            }
        }
        return;
    }

    // Gizmo drag in progress.
    if (core_.gizmoDragging()) {
        if (leftDown) {
            const f32 delta = screenGizmoDelta(engine);
            if (core_.updateGizmoDrag(delta)) {
                sceneNeedsSync_ = true;
            }
        } else {
            const bool committed = core_.endGizmoDrag();
            sceneNeedsSync_ = true;
            if (committed) {
                syncCoreMessages();
            }
        }
        return;
    }

    if (leftClicked && !insideMenu) {
        // Start splitter resize.
        if (insideMenu == false && splitterLeft_.contains(click) && leftRect_.w > 1.0f) {
            dragKind_ = DragKind::ResizeLeft;
            return;
        }
        if (splitterRight_.contains(click) && rightRect_.w > 1.0f) {
            dragKind_ = DragKind::ResizeRight;
            return;
        }
        if (splitterBottom_.contains(click) && bottomRect_.h > 1.0f) {
            dragKind_ = DragKind::ResizeBottom;
            return;
        }
        // Tab click + potential drag start.
        for (u32 i = 0; i < tabHitCount_; ++i) {
            const TabHit &hit = tabHits_[i];
            if (!hit.rect.contains(click)) {
                continue;
            }
            (void)core_.layout().activate(hit.panel);
            dragKind_ = DragKind::Panel;
            draggedPanel_ = hit.panel;
            dragStart_ = click;
            dragMoved_ = false;
            return;
        }
        // Hierarchy row selection (Ctrl/Shift toggles multi-selection).
        for (const RowHit &row : rowHits_) {
            if (!row.rect.contains(click)) {
                continue;
            }
            const bool additive = engine.isKeyDown(Key::Control) || engine.isKeyDown(Key::Shift);
            core_.select(row.id, additive);
            return;
        }
        // Code panel: file tabs and text cursor.
        if (handleCodeClick(engine, click)) {
            return;
        }
        // Gizmo handle hit in the viewport.
        if (!core_.playing() && viewportRect_.contains(click) && !core_.selection().empty()) {
            GizmoAxis axis = GizmoAxis::X;
            if (hitGizmoAxis(engine, click, axis)) {
                if (core_.beginGizmoDrag(axis)) {
                    beginScreenGizmo(engine, axis, click);
                }
            }
        }
    }

    // Keep the key edge state fresh for keys used only by shortcuts.
    (void)pressed(engine, 'G');
}

// ---------------------------------------------------------------- gizmo

bool Editor::projectPoint(Engine &engine, Vec3 world, Vec2 &screen) const noexcept
{
    const Mat4 &viewProjection = engine.camera().viewProjection();
    const Vec4 clip = transform(viewProjection, Vec4(world.x, world.y, world.z, 1.0f));
    if (clip.w <= 1e-5f) {
        return false;
    }
    const f32 ndcX = clip.x / clip.w;
    const f32 ndcY = clip.y / clip.w;
    screen.x = viewportRect_.x + (ndcX * 0.5f + 0.5f) * viewportRect_.w;
    screen.y = viewportRect_.y + (0.5f - ndcY * 0.5f) * viewportRect_.h;
    return true;
}

bool Editor::hitGizmoAxis(Engine &engine, Vec2 click, GizmoAxis &axis) const noexcept
{
    const Vec3 pivot = core_.selectionPivot();
    Vec2 pivotScreen{};
    if (!projectPoint(engine, pivot, pivotScreen)) {
        return false;
    }
    const GizmoMode mode = core_.gizmoMode();
    f32 best = 1e9f;
    bool found = false;
    for (u32 a = 0; a < 3u; ++a) {
        const GizmoAxis candidate = static_cast<GizmoAxis>(a);
        const Vec3 axisVector = gizmoAxisVector(candidate);
        f32 bestForAxis = 1e9f;
        if (mode == GizmoMode::Rotate) {
            const Vec3 u = gizmoAxisVector(static_cast<GizmoAxis>((a + 1u) % 3u));
            const Vec3 v = gizmoAxisVector(static_cast<GizmoAxis>((a + 2u) % 3u));
            Vec2 previous{};
            bool havePrevious = false;
            for (u32 step = 0; step <= 20u; ++step) {
                const f32 angle = (static_cast<f32>(step) / 20.0f) * 2.0f * kPi;
                const Vec3 point =
                    pivot + (u * std::cos(angle) + v * std::sin(angle)) * kGizmoRingRadius;
                Vec2 screen{};
                if (!projectPoint(engine, point, screen)) {
                    havePrevious = false;
                    continue;
                }
                if (havePrevious) {
                    const f32 d = pointSegmentDistance(click, previous, screen);
                    if (d < bestForAxis) {
                        bestForAxis = d;
                    }
                }
                previous = screen;
                havePrevious = true;
            }
        } else {
            Vec2 end{};
            if (projectPoint(engine, pivot + axisVector * kGizmoAxisLength, end)) {
                bestForAxis = pointSegmentDistance(click, pivotScreen, end);
            }
        }
        if (bestForAxis < best) {
            best = bestForAxis;
            axis = candidate;
            found = true;
        }
    }
    const f32 threshold = mode == GizmoMode::Rotate ? 9.0f : 12.0f;
    return found && best <= threshold;
}

void Editor::beginScreenGizmo(Engine &engine, GizmoAxis axis, Vec2 click) noexcept
{
    const Vec3 pivot = core_.selectionPivot();
    const Vec3 axisVector = gizmoAxisVector(axis);
    Vec2 p0{};
    Vec2 p1{};
    if (projectPoint(engine, pivot, p0) &&
        projectPoint(engine, pivot + axisVector, p1)) {
        const f32 dx = p1.x - p0.x;
        const f32 dy = p1.y - p0.y;
        const f32 len = std::sqrt(dx * dx + dy * dy);
        if (len > 0.001f) {
            gizmoAxisDir_ = Vec2{dx / len, dy / len};
            gizmoPixelsPerUnit_ = len;
        } else {
            gizmoAxisDir_ = Vec2{1.0f, 0.0f};
            gizmoPixelsPerUnit_ = 1.0f;
        }
    } else {
        gizmoAxisDir_ = Vec2{1.0f, 0.0f};
        gizmoPixelsPerUnit_ = 1.0f;
    }
    gizmoTangentDir_ = Vec2{-gizmoAxisDir_.y, gizmoAxisDir_.x};
    gizmoStartMouse_ = click;
}

f32 Editor::screenGizmoDelta(Engine &engine) const noexcept
{
    const Vec2 mouse = engine.mousePosition();
    const f32 dx = mouse.x - gizmoStartMouse_.x;
    const f32 dy = mouse.y - gizmoStartMouse_.y;
    const f32 alongPixels = dx * gizmoAxisDir_.x + dy * gizmoAxisDir_.y;
    switch (core_.gizmoMode()) {
    case GizmoMode::Translate:
        return alongPixels / (gizmoPixelsPerUnit_ > 0.001f ? gizmoPixelsPerUnit_ : 1.0f);
    case GizmoMode::Rotate: {
        const f32 tangentPixels = dx * gizmoTangentDir_.x + dy * gizmoTangentDir_.y;
        return tangentPixels * 0.01f;
    }
    case GizmoMode::Scale:
        return alongPixels * 0.01f;
    default:
        return 0.0f;
    }
}

void Editor::drawGizmo(Engine &engine) noexcept
{
    if (core_.playing() || core_.selection().empty()) {
        return;
    }
    const Vec3 pivot = core_.selectionPivot();
    Vec2 pivotScreen{};
    if (!projectPoint(engine, pivot, pivotScreen)) {
        return;
    }
    static const u32 kAxisColors[3] = {0xE05A5Au, 0x65D06Au, 0x5A8CFFu};
    const GizmoMode mode = core_.gizmoMode();
    for (u32 a = 0; a < 3u; ++a) {
        const Vec3 axisVector = gizmoAxisVector(static_cast<GizmoAxis>(a));
        if (mode == GizmoMode::Rotate) {
            const Vec3 u = gizmoAxisVector(static_cast<GizmoAxis>((a + 1u) % 3u));
            const Vec3 v = gizmoAxisVector(static_cast<GizmoAxis>((a + 2u) % 3u));
            Vec2 previous{};
            bool havePrevious = false;
            for (u32 step = 0; step <= 20u; ++step) {
                const f32 angle = (static_cast<f32>(step) / 20.0f) * 2.0f * kPi;
                const Vec3 point =
                    pivot + (u * std::cos(angle) + v * std::sin(angle)) * kGizmoRingRadius;
                Vec2 screen{};
                if (!projectPoint(engine, point, screen)) {
                    havePrevious = false;
                    continue;
                }
                if (havePrevious) {
                    drawLine(engine, previous, screen, kAxisColors[a]);
                }
                previous = screen;
                havePrevious = true;
            }
        } else {
            Vec2 end{};
            if (projectPoint(engine, pivot + axisVector * kGizmoAxisLength, end)) {
                drawLine(engine, pivotScreen, end, kAxisColors[a]);
                const i32 size = mode == GizmoMode::Scale ? 10 : 8;
                engine.fillRect(static_cast<i32>(end.x) - size / 2,
                                static_cast<i32>(end.y) - size / 2, size, size,
                                toColor(kAxisColors[a]));
            }
        }
    }
    engine.fillRect(static_cast<i32>(pivotScreen.x) - 5, static_cast<i32>(pivotScreen.y) - 5,
                    10, 10, toColor(0xFFD24Au));
}

// -------------------------------------------------------------- drawing

void Editor::drawHierarchyContent(Engine &engine, const ui::Rect &content) noexcept
{
    if (hierarchyRows_.empty()) {
        engine.drawText(static_cast<i32>(content.x) + 10, static_cast<i32>(content.y) + 8,
                        toColor(0x7A7A88), "Scene vide", 12, false);
        return;
    }
    for (usize i = 0; i < rowHits_.size(); ++i) {
        const RowHit &hit = rowHits_[i];
        const HierarchyRow &row = hierarchyRows_[i];
        const SceneNode *node = core_.node(hit.id);
        if (node == nullptr) {
            continue;
        }
        const bool selected = core_.isSelected(hit.id);
        if (selected) {
            engine.fillRect(static_cast<i32>(hit.rect.x), static_cast<i32>(hit.rect.y),
                            static_cast<i32>(hit.rect.w), static_cast<i32>(hit.rect.h),
                            toColor(0x2F4668));
        }
        const f32 indent = static_cast<f32>(row.depth) * 12.0f;
        const i32 x = static_cast<i32>(hit.rect.x + 6.0f + indent);
        const i32 y = static_cast<i32>(hit.rect.y) + 2;
        if (row.hasChildren) {
            engine.fillRect(x, y + 4, 5, 5, toColor(0x9299AD));
        }
        char label[52];
        std::snprintf(label, sizeof(label), "%.40s%s", node->name.c_str(),
                      hit.id == core_.activeNode() ? "  *" : "");
        const i32 maxChars = static_cast<i32>(hit.rect.w - indent - 18.0f) / 7;
        if (maxChars > 0 && static_cast<i32>(std::strlen(label)) > maxChars) {
            label[maxChars > 50 ? 50 : maxChars] = '\0';
        }
        engine.drawText(x + 10, y, toColor(selected ? 0xF0F4FF : 0xD2D2DC), label, 12, selected);
    }
}

void Editor::drawConsoleContent(Engine &engine, const ui::Rect &content) noexcept
{
    const i32 lineHeight = 15;
    i32 maxLines = static_cast<i32>(content.h - 8.0f) / lineHeight;
    if (maxLines <= 0) {
        return;
    }
    const i32 total = static_cast<i32>(console_.size());
    const i32 first = total > maxLines ? total - maxLines : 0;
    i32 y = static_cast<i32>(content.y) + 4;
    const i32 maxChars = static_cast<i32>(content.w - 20.0f) / 7;
    for (i32 i = first; i < total; ++i) {
        const std::string &line = console_[static_cast<usize>(i)];
        char clipped[140];
        std::snprintf(clipped, sizeof(clipped), "%.130s", line.c_str());
        if (maxChars > 0 && static_cast<i32>(std::strlen(clipped)) > maxChars) {
            clipped[maxChars > 128 ? 128 : maxChars] = '\0';
        }
        engine.drawText(static_cast<i32>(content.x) + 8, y,
                        toColor(i == total - 1 ? 0xD2D2DC : 0x8E96AA), clipped, 12, false);
        y += lineHeight;
    }
    if (console_.empty()) {
        engine.drawText(static_cast<i32>(content.x) + 8, static_cast<i32>(content.y) + 4,
                        toColor(0x7A7A88), "Aucun message", 12, false);
    }
}

void Editor::buildCode(Engine &engine) noexcept
{
    (void)engine;
    const bool ok = core_.buildActiveCode();
    const std::string &output = core_.lastBuildOutput();
    usize start = 0;
    while (start < output.size()) {
        const usize end = output.find('\n', start);
        std::string line = output.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            appendLog("%s", line.c_str());
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1u;
    }
    appendLog("build: %s (code %d)", ok ? "ok" : "echec", core_.lastBuildExit());
    syncCoreMessages();
}

void Editor::handleCodeKeys(Engine &engine) noexcept
{
    const bool control = engine.isKeyDown(Key::Control);
    const bool shift = engine.isKeyDown(Key::Shift);
    CodeBuffer *buffer = core_.activeCodeFile();
    if (pressed(engine, static_cast<int>(Key::F5))) {
        buildCode(engine);
        return;
    }
    if (pressed(engine, static_cast<int>(Key::Escape))) {
        if (buffer != nullptr) {
            buffer->clearSelection();
        }
        return;
    }
    if (control && pressed(engine, static_cast<int>(Key::S))) {
        (void)core_.saveActiveCodeFile();
        syncCoreMessages();
        return;
    }
    if (buffer == nullptr) {
        return;
    }
    if (control && pressed(engine, static_cast<int>(Key::Z))) {
        if (shift) {
            (void)buffer->redo();
        } else {
            (void)buffer->undo();
        }
        return;
    }
    if (control && pressed(engine, static_cast<int>(Key::Y))) {
        (void)buffer->redo();
        return;
    }
    if (control && pressed(engine, static_cast<int>(Key::A))) {
        buffer->selectAll();
        return;
    }
    auto selectedText = [&buffer]() -> std::string {
        if (!buffer->hasSelection()) {
            return std::string();
        }
        return buffer->text().substr(buffer->selectionStart(),
                                      buffer->selectionEnd() - buffer->selectionStart());
    };
    if (control && pressed(engine, 'C')) {
        if (buffer->hasSelection()) {
            codeClipboard_ = selectedText();
        }
        return;
    }
    if (control && pressed(engine, 'X')) {
        if (buffer->hasSelection()) {
            codeClipboard_ = selectedText();
            (void)buffer->deleteSelection();
        }
        return;
    }
    if (control && pressed(engine, 'V')) {
        if (!codeClipboard_.empty()) {
            (void)buffer->insertText(codeClipboard_.c_str());
        }
        return;
    }
    if (pressed(engine, 0x08)) {
        (void)buffer->backspace();
        return;
    }
    if (pressed(engine, static_cast<int>(Key::Delete))) {
        (void)buffer->deleteForward();
        return;
    }
    if (pressed(engine, static_cast<int>(Key::Enter))) {
        (void)buffer->insert('\n');
        return;
    }
    if (pressed(engine, static_cast<int>(Key::Tab))) {
        (void)buffer->insertText("    ");
        return;
    }
    if (pressed(engine, static_cast<int>(Key::Left))) {
        (void)buffer->moveHorizontal(-1, shift);
        return;
    }
    if (pressed(engine, static_cast<int>(Key::Right))) {
        (void)buffer->moveHorizontal(1, shift);
        return;
    }
    if (pressed(engine, static_cast<int>(Key::Up))) {
        (void)buffer->moveVertical(-1, shift);
        return;
    }
    if (pressed(engine, static_cast<int>(Key::Down))) {
        (void)buffer->moveVertical(1, shift);
        return;
    }
    if (pressed(engine, static_cast<int>(Key::Home))) {
        (void)buffer->moveLineHome(shift);
        return;
    }
    if (pressed(engine, static_cast<int>(Key::End))) {
        (void)buffer->moveLineEnd(shift);
        return;
    }
    char typed = engine.nextChar();
    while (typed != '\0') {
        if (static_cast<unsigned char>(typed) >= 0x20u) {
            (void)buffer->insert(typed);
        }
        typed = engine.nextChar();
    }
}

bool Editor::handleCodeClick(Engine &engine, const Vec2 &click) noexcept
{
    ui::Rect content;
    if (core_.playing() || !activePanelRect(PanelId::Code, content)) {
        return false;
    }
    const u32 count = core_.codeFileCount();
    const u32 maxTabs = content.w > 8.0f ? static_cast<u32>((content.w - 8.0f) / 112.0f) : 0u;
    if (click.y >= content.y && click.y <= content.y + 24.0f) {
        for (u32 i = 0; i < count && i < maxTabs; ++i) {
            const ui::Rect tab{content.x + 4.0f + static_cast<f32>(i) * 112.0f,
                               content.y + 2.0f, 108.0f, 20.0f};
            if (tab.contains(click)) {
                (void)core_.setActiveCodeFile(i);
                return true;
            }
        }
        return true;
    }
    CodeBuffer *buffer = core_.activeCodeFile();
    if (buffer == nullptr) {
        return false;
    }
    const f32 textTop = content.y + 26.0f;
    if (click.y < textTop) {
        return false;
    }
    const i32 lineH = 15;
    const i32 lineIdx = codeScrollLine_ +
                        static_cast<i32>(click.y - textTop) / lineH;
    const u32 lines = buffer->lineCount();
    u32 line = 0;
    if (lineIdx <= 0) {
        line = 0;
    } else if (static_cast<u32>(lineIdx) >= lines) {
        line = lines - 1u;
    } else {
        line = static_cast<u32>(lineIdx);
    }
    const f32 textLeft = content.x + 48.0f;
    const i32 col = click.x < textLeft ? 0 : static_cast<i32>((click.x - textLeft) / 7.0f);
    const usize pos = buffer->positionAt(line, col < 0 ? 0u : static_cast<u32>(col));
    buffer->setCursor(pos, engine.isKeyDown(Key::Shift));
    return true;
}

bool Editor::handleAnimationClick(Engine &engine, const Vec2 &click, bool leftDown,
                                  bool leftClicked) noexcept
{
    (void)engine;
    if (animScrubbing_ && !leftDown) {
        animScrubbing_ = false;
    }
    ui::Rect content;
    if (core_.playing() || !activePanelRect(PanelId::Animation, content)) {
        return false;
    }
    if (!leftClicked && !(animScrubbing_ && leftDown)) {
        return false;
    }
    const NodeId active = core_.activeNode();
    SceneNode *node = core_.node(active);
    if (node == nullptr) {
        return false;
    }
    const u32 clipCount = node->hasAnimation ? node->animation.clipCount : 0u;
    u32 clip = 0;
    if (clipCount > 0u) {
        if (animSelectedClip_ < 0) {
            animSelectedClip_ = 0;
        }
        if (static_cast<u32>(animSelectedClip_) >= clipCount) {
            animSelectedClip_ = static_cast<i32>(clipCount) - 1;
        }
        clip = static_cast<u32>(animSelectedClip_);
    }
    const f32 rowY = content.y + 26.0f;
    const f32 btnY = rowY + 24.0f;
    if (leftClicked && click.y >= rowY && click.y <= rowY + 20.0f) {
        for (u32 c = 0; c < clipCount; ++c) {
            const ui::Rect tab{content.x + 6.0f + static_cast<f32>(c) * 100.0f, rowY, 96.0f,
                               20.0f};
            if (tab.contains(click)) {
                animSelectedClip_ = static_cast<i32>(c);
                animSelectedKey_ = -1;
                return true;
            }
        }
    }
    const f32 timelineWidth = content.w - 108.0f > 40.0f ? content.w - 108.0f : 40.0f;
    const ui::Rect timeline{content.x + 92.0f, btnY + 28.0f, timelineWidth, 18.0f};
    auto buttonRect = [&](f32 offset, f32 width) {
        return ui::Rect{content.x + 6.0f + offset, btnY, width, 18.0f};
    };
    auto nudgeKey = [&](f32 delta) {
        if (clipCount == 0u || animSelectedKey_ < 0) {
            return;
        }
        const scene::AnimationClip &target = node->animation.clips[clip];
        if (static_cast<u32>(animSelectedKey_) >= target.keyCount) {
            return;
        }
        f32 time = target.keys[animSelectedKey_].time + delta;
        if (time < 0.0f) {
            time = 0.0f;
        }
        if (core_.moveAnimationKey(active, clip, static_cast<u32>(animSelectedKey_), time)) {
            sceneNeedsSync_ = true;
            syncCoreMessages();
        }
    };
    if (leftClicked) {
        if (buttonRect(0.0f, 48.0f).contains(click)) {
            if (core_.addAnimationClip(active, nullptr, 1.0f, true)) {
                const SceneNode *fresh = core_.node(active);
                animSelectedClip_ = fresh != nullptr ? static_cast<i32>(fresh->animation.clipCount) - 1 : 0;
                animSelectedKey_ = -1;
                sceneNeedsSync_ = true;
                syncCoreMessages();
            }
            return true;
        }
        if (buttonRect(52.0f, 44.0f).contains(click)) {
            if (clipCount > 0u && core_.removeAnimationClip(active, clip)) {
                animSelectedKey_ = -1;
                sceneNeedsSync_ = true;
                syncCoreMessages();
            }
            return true;
        }
        if (buttonRect(100.0f, 50.0f).contains(click)) {
            if (clipCount == 0u) {
                return true;
            }
            if (core_.animationPreviewActive() && core_.animationPreviewNode() == active &&
                core_.animationPreviewClip() == clip) {
                (void)core_.setAnimationPreviewPlaying(!core_.animationPreviewPlaying());
            } else if (core_.startAnimationPreview(active, clip)) {
                sceneNeedsSync_ = true;
            }
            return true;
        }
        if (buttonRect(154.0f, 62.0f).contains(click)) {
            if (clipCount > 0u) {
                const bool loop = node->animation.clips[clip].loop;
                if (core_.setAnimationClipLoop(active, clip, !loop)) {
                    sceneNeedsSync_ = true;
                    syncCoreMessages();
                }
            }
            return true;
        }
        if (buttonRect(220.0f, 48.0f).contains(click)) {
            if (clipCount > 0u) {
                const bool previewHere = core_.animationPreviewActive() &&
                                         core_.animationPreviewNode() == active &&
                                         core_.animationPreviewClip() == clip;
                const f32 time = previewHere ? core_.animationPreviewTime() : 0.0f;
                if (core_.addAnimationKey(active, clip, time, node->transform)) {
                    sceneNeedsSync_ = true;
                    syncCoreMessages();
                }
            }
            return true;
        }
        if (buttonRect(272.0f, 46.0f).contains(click)) {
            if (clipCount > 0u && animSelectedKey_ >= 0 &&
                core_.removeAnimationKey(active, clip, static_cast<u32>(animSelectedKey_))) {
                animSelectedKey_ = -1;
                sceneNeedsSync_ = true;
                syncCoreMessages();
            }
            return true;
        }
        if (buttonRect(322.0f, 26.0f).contains(click)) {
            nudgeKey(-0.1f);
            return true;
        }
        if (buttonRect(352.0f, 26.0f).contains(click)) {
            nudgeKey(0.1f);
            return true;
        }
    }
    if ((leftClicked && timeline.contains(click)) || (animScrubbing_ && leftDown)) {
        if (clipCount == 0u) {
            return true;
        }
        if (leftClicked) {
            if (!(core_.animationPreviewActive() && core_.animationPreviewNode() == active &&
                  core_.animationPreviewClip() == clip)) {
                if (!core_.startAnimationPreview(active, clip)) {
                    return true;
                }
            }
            (void)core_.setAnimationPreviewPlaying(false);
            animScrubbing_ = true;
        }
        const f32 denominator = timeline.w > 1.0f ? timeline.w : 1.0f;
        const f32 fraction = clampf((click.x - timeline.x) / denominator, 0.0f, 1.0f);
        const f32 duration = node->animation.clips[clip].duration > 0.0f
                                 ? node->animation.clips[clip].duration
                                 : 1.0f;
        (void)core_.setAnimationPreviewTime(fraction * duration);
        sceneNeedsSync_ = true;
        return true;
    }
    if (leftClicked && click.y > timeline.y + timeline.h) {
        const f32 keysTop = timeline.y + timeline.h + 6.0f;
        if (clipCount > 0u) {
            const u32 keyCount = node->animation.clips[clip].keyCount;
            for (u32 k = 0; k < keyCount; ++k) {
                const ui::Rect row{content.x + 6.0f, keysTop + static_cast<f32>(k) * 15.0f,
                                   content.w - 12.0f, 14.0f};
                if (row.contains(click)) {
                    animSelectedKey_ = static_cast<i32>(k);
                    return true;
                }
            }
        }
        return false;
    }
    return false;
}

void Editor::drawCodeContent(Engine &engine, const ui::Rect &content) noexcept
{
    const u32 count = core_.codeFileCount();
    const u32 maxTabs = content.w > 8.0f ? static_cast<u32>((content.w - 8.0f) / 112.0f) : 0u;
    for (u32 i = 0; i < count && i < maxTabs; ++i) {
        const CodeBuffer *buffer = core_.codeFile(i);
        if (buffer == nullptr) {
            continue;
        }
        const bool active = i == core_.activeCodeIndex();
        const i32 x = static_cast<i32>(content.x) + 4 + static_cast<i32>(i) * 112;
        const i32 y = static_cast<i32>(content.y) + 2;
        engine.fillRect(x, y, 106, 19, toColor(active ? 0x2F2F3D : 0x24242F));
        if (active) {
            engine.fillRect(x, y + 17, 106, 2, toColor(0x4FA3FF));
        }
        char title[40];
        std::snprintf(title, sizeof(title), "%.13s%s", baseName(buffer->path().c_str()),
                      buffer->dirty() ? "*" : "");
        engine.drawText(x + 6, y + 3, toColor(active ? 0xE6E9F2 : 0x8E96AA), title, 11, active);
    }
    const CodeBuffer *buffer = core_.activeCodeFile();
    if (buffer == nullptr) {
        engine.drawText(static_cast<i32>(content.x) + 8, static_cast<i32>(content.y) + 32,
                        toColor(0x7A7A88), "Aucun fichier ouvert", 12, false);
        return;
    }
    const i32 lineH = 15;
    const i32 textTop = static_cast<i32>(content.y) + 26;
    const i32 textLeft = static_cast<i32>(content.x) + 48;
    i32 maxLines = static_cast<i32>(content.h - 28.0f) / lineH;
    if (maxLines < 1) {
        maxLines = 1;
    }
    u32 cursorLine = 0;
    u32 cursorCol = 0;
    buffer->lineCol(buffer->cursor(), cursorLine, cursorCol);
    if (static_cast<i32>(cursorLine) < codeScrollLine_) {
        codeScrollLine_ = static_cast<i32>(cursorLine);
    }
    if (static_cast<i32>(cursorLine) >= codeScrollLine_ + maxLines) {
        codeScrollLine_ = static_cast<i32>(cursorLine) - maxLines + 1;
    }
    if (codeScrollLine_ < 0) {
        codeScrollLine_ = 0;
    }
    i32 maxCols = static_cast<i32>(content.w - 56.0f) / 7;
    if (maxCols < 1) {
        maxCols = 1;
    }
    const bool hasSelection = buffer->hasSelection();
    const usize selStart = hasSelection ? buffer->selectionStart() : 0u;
    const usize selEnd = hasSelection ? buffer->selectionEnd() : 0u;
    const u32 lineTotal = buffer->lineCount();
    static const u32 kKindColors[6] = {0xD2D2DCu, 0x7FB4FFu, 0xE6B86Au,
                                       0x6E8B6Eu, 0xB9E08Au, 0xC792EAu};
    std::vector<u8> kinds;
    for (i32 row = 0; row < maxLines; ++row) {
        const i32 lineIndex = codeScrollLine_ + row;
        if (lineIndex < 0 || static_cast<u32>(lineIndex) >= lineTotal) {
            break;
        }
        const u32 line = static_cast<u32>(lineIndex);
        const i32 y = textTop + row * lineH;
        engine.drawText(static_cast<i32>(content.x) + 6, y + 1, toColor(0x5A6070),
                        uiText("%u", static_cast<unsigned>(line + 1u)), 11, false);
        const usize start = buffer->lineStart(line);
        usize length = buffer->lineLength(line);
        if (length > static_cast<usize>(maxCols)) {
            length = static_cast<usize>(maxCols);
        }
        if (hasSelection && length > 0u) {
            const usize lineEnd = start + length;
            const usize from = selStart > start ? selStart : start;
            const usize to = selEnd < lineEnd ? selEnd : lineEnd;
            if (to > from) {
                engine.fillRect(textLeft + static_cast<i32>(from - start) * 7, y,
                                static_cast<i32>(to - from) * 7, lineH, toColor(0x2F4668));
            }
        }
        const std::string clipped = buffer->text().substr(start, length);
        CodeBuffer::classifyLine(buffer->language(), clipped, kinds);
        usize col = 0;
        while (col < clipped.size()) {
            const u8 kind = col < kinds.size() ? kinds[col] : 0u;
            char chunk[48];
            usize used = 0;
            while (col < clipped.size() && (col >= kinds.size() ? 0u : kinds[col]) == kind &&
                   used + 1u < sizeof(chunk)) {
                const char c = clipped[col];
                chunk[used++] = c == '\t' ? ' ' : c;
                ++col;
            }
            chunk[used] = '\0';
            const u32 colorIndex = kind < 6u ? kind : 0u;
            engine.drawText(textLeft + static_cast<i32>(col - used) * 7, y + 1,
                            toColor(kKindColors[colorIndex]), chunk, 12, false);
        }
    }
    if (static_cast<u32>(codeScrollLine_) <= cursorLine &&
        cursorLine < static_cast<u32>(codeScrollLine_ + maxLines)) {
        const i32 row = static_cast<i32>(cursorLine) - codeScrollLine_;
        i32 col = static_cast<i32>(cursorCol);
        if (col > maxCols) {
            col = maxCols;
        }
        engine.fillRect(textLeft + col * 7, textTop + row * lineH + 1, 2, lineH - 2,
                        toColor(0xF0F4FF));
    }
}

void Editor::drawAnimationContent(Engine &engine, const ui::Rect &content) noexcept
{
    const NodeId active = core_.activeNode();
    const SceneNode *node = core_.node(active);
    if (node == nullptr) {
        engine.drawText(static_cast<i32>(content.x) + 8, static_cast<i32>(content.y) + 6,
                        toColor(0x7A7A88), "Selectionnez une entite pour editer ses animations",
                        12, false);
        return;
    }
    engine.drawText(static_cast<i32>(content.x) + 6, static_cast<i32>(content.y) + 4,
                    toColor(0xE6E9F2), uiText("Animation - %.32s", node->name.c_str()), 12,
                    true);
    const u32 clipCount = node->hasAnimation ? node->animation.clipCount : 0u;
    u32 clip = 0;
    if (clipCount > 0u) {
        if (animSelectedClip_ < 0) {
            animSelectedClip_ = 0;
        }
        if (static_cast<u32>(animSelectedClip_) >= clipCount) {
            animSelectedClip_ = static_cast<i32>(clipCount) - 1;
        }
        clip = static_cast<u32>(animSelectedClip_);
    }
    const f32 rowY = content.y + 26.0f;
    const i32 rowYI = static_cast<i32>(rowY);
    for (u32 c = 0; c < clipCount; ++c) {
        const bool selected = c == clip;
        const i32 x = static_cast<i32>(content.x) + 6 + static_cast<i32>(c) * 100;
        engine.fillRect(x, rowYI, 96, 20, toColor(selected ? 0x2F2F3D : 0x24242F));
        if (selected) {
            engine.fillRect(x, rowYI + 18, 96, 2, toColor(0x4FA3FF));
        }
        engine.drawText(x + 6, rowYI + 4, toColor(selected ? 0xE6E9F2 : 0x8E96AA),
                        node->animation.clips[c].name, 11, selected);
    }
    const f32 btnY = rowY + 24.0f;
    const i32 btnYI = static_cast<i32>(btnY);
    auto button = [&](f32 offset, f32 width, const char *label, bool highlight) {
        const i32 x = static_cast<i32>(content.x) + 6 + static_cast<i32>(offset);
        engine.fillRect(x, btnYI, static_cast<i32>(width), 18,
                        toColor(highlight ? 0x2F4668 : 0x2A2A36));
        engine.drawText(x + 4, btnYI + 3, toColor(0xD2D2DC), label, 11, false);
    };
    const bool previewHere = clipCount > 0u && core_.animationPreviewActive() &&
                             core_.animationPreviewNode() == active &&
                             core_.animationPreviewClip() == clip;
    button(0.0f, 48.0f, "+ Clip", false);
    button(52.0f, 44.0f, "- Clip", false);
    button(100.0f, 50.0f,
           previewHere && core_.animationPreviewPlaying() ? "Pause" : "Play", previewHere);
    button(154.0f, 62.0f,
           clipCount > 0u && node->animation.clips[clip].loop ? "Loop: on" : "Loop: off",
           clipCount > 0u && node->animation.clips[clip].loop);
    button(220.0f, 48.0f, "+ Key", false);
    button(272.0f, 46.0f, "- Key", false);
    button(322.0f, 26.0f, "T-", false);
    button(352.0f, 26.0f, "T+", false);
    const f32 timelineWidth = content.w - 108.0f > 40.0f ? content.w - 108.0f : 40.0f;
    const ui::Rect timeline{content.x + 92.0f, btnY + 28.0f, timelineWidth, 18.0f};
    engine.drawText(static_cast<i32>(content.x) + 6, static_cast<i32>(timeline.y) + 3,
                    toColor(0x8E96AA), "Timeline", 11, false);
    if (clipCount == 0u) {
        engine.drawText(static_cast<i32>(content.x) + 8, static_cast<i32>(timeline.y) + 26,
                        toColor(0x7A7A88),
                        "Aucune animation. Cliquez + Clip pour creer une clip de transformation.",
                        12, false);
        return;
    }
    const scene::AnimationClip &clipData = node->animation.clips[clip];
    const f32 duration = clipData.duration > 0.0f ? clipData.duration : 1.0f;
    engine.fillRect(static_cast<i32>(timeline.x), static_cast<i32>(timeline.y),
                    static_cast<i32>(timeline.w), static_cast<i32>(timeline.h),
                    toColor(0x1B1B24));
    for (u32 k = 0; k < clipData.keyCount; ++k) {
        const f32 fraction = clampf(clipData.keys[k].time / duration, 0.0f, 1.0f);
        const i32 x = static_cast<i32>(timeline.x + fraction * timeline.w);
        const bool selected = static_cast<i32>(k) == animSelectedKey_;
        engine.fillRect(x - 1, static_cast<i32>(timeline.y) + 2, 3, 14,
                        toColor(selected ? 0xFFFFFF : 0xFFD24A));
    }
    if (previewHere) {
        const f32 fraction = clampf(core_.animationPreviewTime() / duration, 0.0f, 1.0f);
        const i32 x = static_cast<i32>(timeline.x + fraction * timeline.w);
        engine.fillRect(x - 1, static_cast<i32>(timeline.y) - 2, 2, 22, toColor(0xE05A5A));
    }
    const f32 keysTop = timeline.y + timeline.h + 6.0f;
    for (u32 k = 0; k < clipData.keyCount; ++k) {
        const f32 y = keysTop + static_cast<f32>(k) * 15.0f;
        if (y + 14.0f > content.y + content.h) {
            break;
        }
        const bool selected = static_cast<i32>(k) == animSelectedKey_;
        if (selected) {
            engine.fillRect(static_cast<i32>(content.x) + 6, static_cast<i32>(y),
                            static_cast<i32>(content.w - 12.0f), 14, toColor(0x2F4668));
        }
        const scene::TransformComponent &t = clipData.keys[k].transform;
        engine.drawText(static_cast<i32>(content.x) + 10, static_cast<i32>(y) + 1,
                        toColor(selected ? 0xF0F4FF : 0xC8CCD8),
                        uiText("t=%.2f pos %.2f %.2f %.2f rot %.2f %.2f %.2f scl %.2f %.2f %.2f",
                               static_cast<double>(clipData.keys[k].time),
                               static_cast<double>(t.position.x),
                               static_cast<double>(t.position.y),
                               static_cast<double>(t.position.z),
                               static_cast<double>(t.rotation.x),
                               static_cast<double>(t.rotation.y),
                               static_cast<double>(t.rotation.z),
                               static_cast<double>(t.scale.x),
                               static_cast<double>(t.scale.y),
                               static_cast<double>(t.scale.z)),
                        11, selected);
    }
}

void Editor::drawZone(Engine &engine, DockZone zone, const ui::Rect &rect) noexcept
{
    if (rect.w <= 1.0f || rect.h <= 1.0f) {
        return;
    }
    engine.fillRect(static_cast<i32>(rect.x), static_cast<i32>(rect.y),
                    static_cast<i32>(rect.w), static_cast<i32>(rect.h), toColor(0x22222C));
    engine.fillRect(static_cast<i32>(rect.x), static_cast<i32>(rect.y),
                    static_cast<i32>(rect.w), kPanelHeaderHeight, toColor(0x1B1B24));
    PanelId active = PanelId::Count;
    const EditorLayout &layout = core_.layout();
    (void)layout.activePanel(zone, active);
    for (u32 i = 0; i < tabHitCount_; ++i) {
        const TabHit &hit = tabHits_[i];
        if (hit.zone != zone) {
            continue;
        }
        const bool isActive = hit.panel == active;
        engine.fillRect(static_cast<i32>(hit.rect.x), static_cast<i32>(hit.rect.y),
                        static_cast<i32>(hit.rect.w), static_cast<i32>(hit.rect.h),
                        toColor(isActive ? 0x2F2F3D : 0x24242F));
        if (isActive) {
            engine.fillRect(static_cast<i32>(hit.rect.x),
                            static_cast<i32>(hit.rect.y + hit.rect.h) - 2,
                            static_cast<i32>(hit.rect.w), 2, toColor(0x4FA3FF));
        }
        engine.drawText(static_cast<i32>(hit.rect.x) + 8, static_cast<i32>(hit.rect.y) + 3,
                        toColor(isActive ? 0xE6E9F2 : 0x8E96AA), panelName(hit.panel), 12,
                        isActive);
    }
    const ui::Rect content = zoneContentRect(zone);
    if (active == PanelId::Hierarchy) {
        drawHierarchyContent(engine, content);
    } else if (active == PanelId::Console) {
        drawConsoleContent(engine, content);
    } else if (active == PanelId::Code) {
        drawCodeContent(engine, content);
    } else if (active == PanelId::Animation) {
        drawAnimationContent(engine, content);
    }
}

void Editor::drawStatusBar(Engine &engine) noexcept
{
    const i32 screenWidth = static_cast<i32>(engine.config().renderWidth);
    const i32 screenHeight = static_cast<i32>(engine.config().renderHeight);
    const i32 y = screenHeight - kStatusHeight;
    engine.fillRect(0, y, screenWidth, kStatusHeight, toColor(0x1B1B24));
    engine.fillRect(0, y, screenWidth, 2, toColor(0x2F2F3D));
    const char *mode = core_.playing() ? "PLAY" : "EDIT";
    const char *gizmo = core_.gizmoMode() == GizmoMode::Translate
                            ? "Deplacer"
                            : (core_.gizmoMode() == GizmoMode::Rotate ? "Tourner" : "Echelle");
    char left[220];
    std::snprintf(left, sizeof(left), "%s | %s%s | %u ent. | sel %u | undo %u/%u | %s | snap %s",
                  mode, baseName(scenePath_.c_str()), core_.dirty() ? " *" : "",
                  static_cast<unsigned>(core_.scene().size()),
                  static_cast<unsigned>(core_.selection().size()),
                  static_cast<unsigned>(core_.commands().undoCount()),
                  static_cast<unsigned>(core_.commands().redoCount()), gizmo,
                  core_.snapEnabled() ? "on" : "off");
    engine.drawText(10, y + 7, toColor(0xD2D2DC), left, 12, false);
    const char *hint = "F5 play/stop | Ctrl+S | Ctrl+Z/Y | Ctrl+D | W/E/R | X snap";
    engine.drawText(screenWidth - 370, y + 7, toColor(0x7A7A88), hint, 12, false);
}

void Editor::drawRawPanels(Engine &engine) noexcept
{
    const f32 screenWidth = static_cast<f32>(engine.config().renderWidth);
    const i32 width = static_cast<i32>(screenWidth);
    engine.fillRect(0, 0, width, kTopBarHeight, toColor(0x1B1B24));
    engine.fillRect(0, kTopBarHeight - 2, width, 2, toColor(0x2F2F3D));
    engine.fillRect(14, 12, 12, 12, toColor(0x4FA3FF));
    engine.drawText(34, 10, toColor(0xE6E9F2), "Renderbud Editor", 15, true);

    drawZone(engine, DockZone::Left, leftRect_);
    drawZone(engine, DockZone::Right, rightRect_);
    drawZone(engine, DockZone::Bottom, bottomRect_);

    // Splitters between the viewport and the panels.
    if (leftRect_.w > 1.0f) {
        engine.fillRect(static_cast<i32>(splitterLeft_.x), static_cast<i32>(splitterLeft_.y),
                        4, static_cast<i32>(splitterLeft_.h), toColor(0x3A4158));
    }
    if (rightRect_.w > 1.0f) {
        engine.fillRect(static_cast<i32>(splitterRight_.x), static_cast<i32>(splitterRight_.y),
                        4, static_cast<i32>(splitterRight_.h), toColor(0x3A4158));
    }
    if (bottomRect_.h > 1.0f) {
        engine.fillRect(static_cast<i32>(splitterBottom_.x), static_cast<i32>(splitterBottom_.y),
                        static_cast<i32>(splitterBottom_.w), 4, toColor(0x3A4158));
    }

    // Drag destination highlight.
    if (dragKind_ == DragKind::Panel && dragMoved_) {
        const Vec2 mouse = engine.mousePosition();
        u32 color = 0;
        if (mouse.x < screenWidth * 0.25f) {
            color = 0x4FA3FF;
        } else if (mouse.x > screenWidth * 0.75f) {
            color = 0x4FA3FF;
        } else if (mouse.y > static_cast<f32>(engine.config().renderHeight) * 0.66f) {
            color = 0x4FA3FF;
        }
        if (color != 0u) {
            if (mouse.x < screenWidth * 0.25f) {
                engine.fillRect(0, kTopBarHeight, 4,
                                static_cast<i32>(engine.config().renderHeight) - kTopBarHeight -
                                    kStatusHeight,
                                toColor(color));
            } else if (mouse.x > screenWidth * 0.75f) {
                engine.fillRect(static_cast<i32>(screenWidth) - 4, kTopBarHeight, 4,
                                static_cast<i32>(engine.config().renderHeight) - kTopBarHeight -
                                    kStatusHeight,
                                toColor(color));
            } else {
                engine.fillRect(0,
                                static_cast<i32>(engine.config().renderHeight) - kStatusHeight - 4,
                                static_cast<i32>(screenWidth), 4, toColor(color));
            }
        }
    }

    if (core_.playing()) {
        engine.drawText(34, 29, toColor(0x8EE08E), "PLAY", 11, true);
    }
    drawGizmo(engine);
    drawStatusBar(engine);
}

void Editor::drawToolbarUi(Engine &engine) noexcept
{
    ui::Context &ui = engine.ui();
    const f32 width = static_cast<f32>(engine.config().renderWidth);
    ui::PanelOptions bar;
    bar.direction = ui::Dir::Row;
    bar.align = ui::Align::Center;
    bar.gap = 5.0f;
    bar.padding = 0.0f;
    bar.background = ui::Color::clear();
    ui.beginRectId(ui::hashId("editor.toolbar"), ui::Rect{190.0f, 4.0f, width - 200.0f, 28.0f},
                   bar);
    ui::ButtonOptions button;
    button.fontSize = 12;
    button.item.height = 24.0f;
    button.paddingX = 8.0f;
    if (ui.buttonId(ui::hashId("editor.play"), core_.playing() ? "Stop" : "Play", button)) {
        togglePlay(engine);
    }
    if (ui.buttonId(ui::hashId("editor.save"), "Sauver", button)) {
        saveScene(engine);
    }
    button.item.enabled = !core_.playing() && core_.commands().canUndo();
    if (ui.buttonId(ui::hashId("editor.undo"), "Annuler", button)) {
        undoAction();
    }
    button.item.enabled = !core_.playing() && core_.commands().canRedo();
    if (ui.buttonId(ui::hashId("editor.redo"), "Retablir", button)) {
        redoAction();
    }
    button.item.enabled = !core_.playing();
    ui::ButtonOptions modeButton;
    modeButton = button;
    modeButton.primary = core_.gizmoMode() == GizmoMode::Translate;
    if (ui.buttonId(ui::hashId("editor.mode.t"), "Deplacer", modeButton)) {
        core_.setGizmoMode(GizmoMode::Translate);
    }
    modeButton.primary = core_.gizmoMode() == GizmoMode::Rotate;
    if (ui.buttonId(ui::hashId("editor.mode.r"), "Tourner", modeButton)) {
        core_.setGizmoMode(GizmoMode::Rotate);
    }
    modeButton.primary = core_.gizmoMode() == GizmoMode::Scale;
    if (ui.buttonId(ui::hashId("editor.mode.s"), "Echelle", modeButton)) {
        core_.setGizmoMode(GizmoMode::Scale);
    }
    modeButton.primary = false;
    if (ui.buttonId(ui::hashId("editor.snap"), core_.snapEnabled() ? "Snap: ON" : "Snap: OFF",
                    modeButton)) {
        core_.setSnap(!core_.snapEnabled());
    }
    modeButton.primary = layoutMenuOpen_;
    if (ui.buttonId(ui::hashId("editor.layout"), "Layout", modeButton)) {
        layoutMenuOpen_ = !layoutMenuOpen_;
    }
    ui::ItemOptions spacer;
    spacer.grow = 1.0f;
    ui.spacer(spacer);
    ui::LabelOptions status;
    status.fontSize = 12;
    status.bold = true;
    status.color = core_.playing() ? ui.theme().accent : ui.theme().textDim;
    ui.label(core_.playing() ? "PLAY" : "EDIT", status);
    ui.end();
}

void Editor::drawHierarchyFooterUi(Engine &engine) noexcept
{
    ui::Context &ui = engine.ui();
    ui::Rect content;
    if (!activePanelRect(PanelId::Hierarchy, content)) {
        return;
    }
    ui::PanelOptions row;
    row.direction = ui::Dir::Row;
    row.align = ui::Align::Center;
    row.gap = 4.0f;
    row.padding = 0.0f;
    row.background = ui::Color::clear();
    const f32 bottom = content.y + content.h - 4.0f;
    ui.beginRectId(ui::hashId("editor.hier.actions"),
                   ui::Rect{content.x + 6.0f, bottom - 24.0f, content.w - 12.0f, 24.0f}, row);
    ui::ButtonOptions button;
    button.fontSize = 11;
    button.paddingX = 6.0f;
    button.item.height = 22.0f;
    button.item.grow = 1.0f;
    button.item.enabled = !core_.playing();
    if (ui.buttonId(ui::hashId("editor.hier.new"), "Nouveau", button)) {
        if (core_.createNode(nullptr) != kNoNode) {
            sceneNeedsSync_ = true;
            syncCoreMessages();
        }
    }
    if (ui.buttonId(ui::hashId("editor.hier.del"), "Suppr.", button)) {
        if (core_.deleteSelected()) {
            sceneNeedsSync_ = true;
            syncCoreMessages();
        }
    }
    if (ui.buttonId(ui::hashId("editor.hier.dup"), "Dupl.", button)) {
        if (!core_.duplicateSelected().empty()) {
            sceneNeedsSync_ = true;
            syncCoreMessages();
        }
    }
    ui.end();
}

void Editor::drawInspectorUi(Engine &engine, const ui::Rect &content) noexcept
{
    ui::Context &ui = engine.ui();
    const ui::Theme &th = ui.theme();
    const NodeId active = core_.activeNode();
    const SceneNode *node = core_.node(active);
    const ui::Id nameId = ui::hashId("editor.inspector.name");
    const bool nameFocused = ui.focusedId() == nameId;
    if (active != inspectorNode_) {
        inspectorNode_ = active;
        if (node != nullptr) {
            std::snprintf(renameBuf_, sizeof(renameBuf_), "%s", node->name.c_str());
        } else {
            renameBuf_[0] = '\0';
        }
    } else if (!nameFocused && node != nullptr &&
               std::strcmp(renameBuf_, node->name.c_str()) != 0) {
        std::snprintf(renameBuf_, sizeof(renameBuf_), "%s", node->name.c_str());
        node = core_.node(active);
    }

    ui::PanelOptions panel;
    panel.direction = ui::Dir::Column;
    panel.align = ui::Align::Stretch;
    panel.gap = 4.0f;
    panel.padding = 8.0f;
    panel.background = ui::Color::clear();
    panel.clip = true;
    panel.item.enabled = true;
    ui.beginRectId(ui::hashId("editor.inspector.panel"), content, panel);

    ui::LabelOptions title;
    title.fontSize = 12;
    title.bold = true;
    ui.label(uiText("Inspecteur - %u selection%s",
                    static_cast<unsigned>(core_.selection().size()),
                    core_.selection().size() == 1u ? "" : "s"),
             title);
    if (node == nullptr) {
        ui::LabelOptions dim;
        dim.fontSize = 11;
        dim.color = th.textDim;
        ui.label("Cliquez une entite dans la hierarchie", dim);
        ui.end();
        return;
    }

    ui::TextFieldOptions nameOptions;
    nameOptions.placeholder = "Nom";
    nameOptions.fontSize = 12;
    nameOptions.item.height = 24.0f;
    nameOptions.item.width = content.w - 16.0f;
    nameOptions.item.enabled = !core_.playing();
    if (ui.textFieldId(nameId, renameBuf_, sizeof(renameBuf_), nameOptions)) {
        const std::string typed = renameBuf_;
        if (core_.renameNode(active, typed.c_str())) {
            sceneNeedsSync_ = true;
            syncCoreMessages();
        }
    }

    const scene::TransformComponent transform = node->transform;
    const f32 values[3][3] = {
        {transform.position.x, transform.position.y, transform.position.z},
        {transform.rotation.x * (180.0f / kPi), transform.rotation.y * (180.0f / kPi),
         transform.rotation.z * (180.0f / kPi)},
        {transform.scale.x, transform.scale.y, transform.scale.z}};
    static const char *const kGroupNames[3] = {"Position", "Rotation (deg)", "Echelle"};
    static const char *const kAxisNames[3] = {"X", "Y", "Z"};

    for (int kind = 0; kind < 3; ++kind) {
        ui::LabelOptions group;
        group.fontSize = 11;
        group.bold = true;
        group.color = th.textDim;
        group.item.height = 14.0f;
        ui.label(kGroupNames[kind], group);
        for (int axis = 0; axis < 3; ++axis) {
            char rowKey[40];
            std::snprintf(rowKey, sizeof(rowKey), "insp.row.%d.%d", kind, axis);
            ui::PanelOptions row;
            row.direction = ui::Dir::Row;
            row.align = ui::Align::Center;
            row.gap = 4.0f;
            row.item.height = 20.0f;
            ui.beginId(ui::hashId(rowKey, active), row);
            ui::LabelOptions axisLabel;
            axisLabel.fontSize = 11;
            axisLabel.color = th.textDim;
            axisLabel.item.width = 12.0f;
            ui.label(kAxisNames[axis], axisLabel);
            ui::LabelOptions valueLabel;
            valueLabel.fontSize = 11;
            valueLabel.align = ui::Align::End;
            valueLabel.item.width = 52.0f;
            ui.label(uiText("%.2f", static_cast<double>(values[kind][axis])), valueLabel);
            char minusKey[48];
            char plusKey[48];
            std::snprintf(minusKey, sizeof(minusKey), "insp.minus.%d.%d", kind, axis);
            std::snprintf(plusKey, sizeof(plusKey), "insp.plus.%d.%d", kind, axis);
            const ui::Id minusId = ui::hashId(minusKey, active);
            const ui::Id plusId = ui::hashId(plusKey, active);
            ui::ButtonOptions step;
            step.fontSize = 11;
            step.paddingX = 4.0f;
            step.item.width = 24.0f;
            step.item.height = 18.0f;
            step.item.enabled = !core_.playing();
            if (ui.buttonId(minusId, "-", step)) {
                nudgeActive(kind, axis, -1.0f);
            }
            if (ui.buttonId(plusId, "+", step)) {
                nudgeActive(kind, axis, 1.0f);
            }
            ui.end();
        }
    }

    ui::ButtonOptions cycle;
    cycle.fontSize = 11;
    cycle.paddingX = 6.0f;
    cycle.item.height = 22.0f;
    cycle.item.width = content.w - 22.0f;
    cycle.item.enabled = !core_.playing();
    if (ui.buttonId(ui::hashId("editor.insp.mesh", active),
                    uiText("Mesh: %s", editor::meshName(node->render.mesh)), cycle)) {
        cycleRender(0);
    }
    if (ui.buttonId(ui::hashId("editor.insp.tex", active),
                    uiText("Texture: %s", editor::textureName(node->render.texture)), cycle)) {
        cycleRender(1);
    }
    if (ui.buttonId(ui::hashId("editor.insp.color", active),
                    uiText("Couleur: #%06X", static_cast<unsigned>(node->render.color)),
                    cycle)) {
        cycleRender(2);
    }

    char parentName[52] = "-";
    if (node->parent != kNoNode) {
        const SceneNode *parent = core_.node(node->parent);
        if (parent != nullptr) {
            std::snprintf(parentName, sizeof(parentName), "%.40s", parent->name.c_str());
        }
    }
    ui::LabelOptions parentLabel;
    parentLabel.fontSize = 11;
    parentLabel.color = th.textDim;
    ui.label(uiText("Parent: %s", parentName), parentLabel);
    ui.end();
}

void Editor::drawLayoutMenuUi(Engine &engine) noexcept
{
    if (!layoutMenuOpen_) {
        return;
    }
    ui::Context &ui = engine.ui();
    const ui::Theme &th = ui.theme();
    const f32 screenWidth = static_cast<f32>(engine.config().renderWidth);
    ui::PanelOptions card;
    card.direction = ui::Dir::Column;
    card.align = ui::Align::Stretch;
    card.gap = 5.0f;
    card.padding = 8.0f;
    card.radius = 6.0f;
    card.background = th.panelBg;
    card.border = th.panelBorder;
    card.borderWidth = 1.0f;
    card.clip = true;
    ui.beginRectId(ui::hashId("editor.layout.menu"), layoutMenuRect(screenWidth), card);

    ui::LabelOptions heading;
    heading.fontSize = 12;
    heading.bold = true;
    ui.label("Layouts", heading);
    ui::PanelOptions row;
    row.direction = ui::Dir::Row;
    row.align = ui::Align::Center;
    row.gap = 4.0f;
    row.item.height = 24.0f;
    ui.beginId(ui::hashId("editor.layout.presets"), row);
    ui::ButtonOptions preset;
    preset.fontSize = 11;
    preset.paddingX = 6.0f;
    preset.item.height = 22.0f;
    preset.item.grow = 1.0f;
    if (ui.buttonId(ui::hashId("editor.layout.default"), "Default", preset)) {
        applyLayoutPreset("Default");
    }
    if (ui.buttonId(ui::hashId("editor.layout.modeling"), "Modeling", preset)) {
        applyLayoutPreset("Modeling");
    }
    if (ui.buttonId(ui::hashId("editor.layout.compact"), "Compact", preset)) {
        applyLayoutPreset("Compact");
    }
    ui.end();

    ui::LabelOptions dockTitle;
    dockTitle.fontSize = 11;
    dockTitle.bold = true;
    dockTitle.color = th.textDim;
    ui.label("Dock des panneaux", dockTitle);
    for (u32 p = 0; p < kPanelCount; ++p) {
        const PanelId panel = static_cast<PanelId>(p);
        char rowKey[32];
        std::snprintf(rowKey, sizeof(rowKey), "editor.layout.dockrow.%u",
                      static_cast<unsigned>(p));
        ui.beginId(ui::hashId(rowKey), row);
        ui::LabelOptions nameLabel;
        nameLabel.fontSize = 11;
        nameLabel.item.grow = 1.0f;
        ui.label(panelName(panel), nameLabel);
        ui::ButtonOptions dockButton;
        dockButton.fontSize = 11;
        dockButton.paddingX = 4.0f;
        dockButton.item.width = 30.0f;
        dockButton.item.height = 20.0f;
        if (ui.buttonId(ui::hashId("editor.layout.dockleft", p), "G", dockButton)) {
            (void)core_.layout().dock(panel, DockZone::Left);
        }
        if (ui.buttonId(ui::hashId("editor.layout.dockright", p), "D", dockButton)) {
            (void)core_.layout().dock(panel, DockZone::Right);
        }
        if (ui.buttonId(ui::hashId("editor.layout.dockbottom", p), "B", dockButton)) {
            (void)core_.layout().dock(panel, DockZone::Bottom);
        }
        ui.end();
    }

    ui.beginId(ui::hashId("editor.layout.buttons"), row);
    ui::ButtonOptions action;
    action.fontSize = 11;
    action.paddingX = 6.0f;
    action.item.height = 22.0f;
    action.item.grow = 1.0f;
    if (ui.buttonId(ui::hashId("editor.layout.save"), "Sauver layout", action)) {
        saveLayoutFile();
    }
    action.item.grow = 0.0f;
    action.item.width = 74.0f;
    if (ui.buttonId(ui::hashId("editor.layout.close"), "Fermer", action)) {
        layoutMenuOpen_ = false;
    }
    ui.end();
    ui.end();
}

void Editor::onOverlay(Engine &engine) noexcept
{
    const f32 screenWidth = static_cast<f32>(engine.config().renderWidth);
    const f32 screenHeight = static_cast<f32>(engine.config().renderHeight);

    uiTextCursor_ = 0;
    computeLayout(screenWidth, screenHeight);
    buildTabHits(engine);
    rebuildHierarchyRows();

    // Scene file hot reload in edit mode; report a broken file only once.
    if (!core_.playing()) {
        scene::SceneError sceneError;
        const EditorCore::SceneReload reload = core_.pollSceneHotReload(&sceneError);
        if (reload == EditorCore::SceneReload::Reloaded) {
            sceneNeedsSync_ = true;
            lastSceneReloadError_.clear();
        } else if (reload == EditorCore::SceneReload::Failed && sceneError.message[0] != '\0') {
            const std::string message = sceneError.message;
            if (message != lastSceneReloadError_) {
                lastSceneReloadError_ = message;
                appendLog("hot reload scene: %s", message.c_str());
            }
        }
    }
    syncCoreMessages();

    // Resize the 3D viewport and keep a square camera before projecting the
    // gizmo handles for this frame's input.
    viewportWidth_ = static_cast<i32>(viewportRect_.w);
    viewportHeight_ = static_cast<i32>(viewportRect_.h);
    engine.setViewport(static_cast<i32>(viewportRect_.x), static_cast<i32>(viewportRect_.y),
                       viewportWidth_, viewportHeight_);
    engine.camera().setAspect(viewportRect_.w / (viewportRect_.h > 1.0f ? viewportRect_.h
                                                                        : 1.0f));

    handleShortcuts(engine);
    handleRawInput(engine);

    if (!core_.playing() && sceneNeedsSync_) {
        core_.syncWorld(engine.world());
        sceneNeedsSync_ = false;
    }

    drawRawPanels(engine);

    drawToolbarUi(engine);
    drawHierarchyFooterUi(engine);
    ui::Rect inspectorContent;
    if (activePanelRect(PanelId::Inspector, inspectorContent)) {
        drawInspectorUi(engine, inspectorContent);
    }
    drawLayoutMenuUi(engine);

}

void Editor::onShutdown(Engine &engine) noexcept
{
    (void)engine;
    (void)layoutStore_.set("Current", core_.layout());
    (void)layoutStore_.saveFile(layoutPath_.c_str());
}

} // namespace

int main(int argc, char **argv)
{
    Config config;
    config.title = "Renderbud Editor";
    config.width = 1280;
    config.height = 720;
    config.renderWidth = 1280;
    config.renderHeight = 720;
    config.entityCapacity = 2048;
    config.arenaBytes = 48u * 1024u * 1024u;

    Engine engine;
    if (!engine.init(config)) {
        return 1;
    }

    Editor editor;
    for (int i = 1; i < argc; ++i) {
        if (endsWith(argv[i], ".apexscript")) {
            editor.setStartupScript(argv[i]);
        } else {
            editor.setStartupScene(argv[i]);
        }
    }
    const bool ran = engine.run(editor);
    engine.shutdown();
    return ran ? 0 : 1;
}
