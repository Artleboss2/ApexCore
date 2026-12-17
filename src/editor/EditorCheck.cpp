// ApexEditorCheck: headless checks for the editor core.
//
// Covers docking/layout save, hierarchy/inspector/multi-selection, gizmo
// translate/rotate/scale with snap, command undo/redo for every scene action,
// scene save/load, play-in-editor with state-preserving script hot reload and
// scene hot reload, and return from play to edit.

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "apex/Renderbud.h"
#include "assets/io.h"
#include "editor/EditorCore.h"
#include "editor/EditorLayout.h"

namespace {

using namespace apex;
using namespace apex::editor;

int gFailures = 0;

void check(bool condition, const char *what) noexcept
{
    if (!condition) {
        std::fprintf(stderr, "[editor check] FAIL: %s\n", what);
        ++gFailures;
    }
}

bool near(f32 a, f32 b, f32 tolerance = 1e-4f) noexcept
{
    return std::fabs(a - b) <= tolerance;
}

bool nearVec(Vec3 a, Vec3 b, f32 tolerance = 1e-4f) noexcept
{
    return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) &&
           near(a.z, b.z, tolerance);
}

bool contains(const std::string &text, const char *needle) noexcept
{
    return text.find(needle) != std::string::npos;
}

bool writeFile(const char *path, const char *text) noexcept
{
    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        return false;
    }
    const size_t length = std::strlen(text);
    const bool ok = std::fwrite(text, 1, length, file) == length;
    std::fclose(file);
    return ok;
}

bool writeFile(const std::string &path, const char *text) noexcept
{
    return writeFile(path.c_str(), text);
}

bool readFile(const std::string &path, std::string &out)
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    out.clear();
    char buffer[2048];
    usize read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        out.append(buffer, read);
    }
    const bool ok = std::ferror(file) == 0;
    std::fclose(file);
    return ok;
}

std::string join(const std::string &dir, const char *name)
{
    return dir + "/" + name;
}

bool makeTempDir(const char *name, std::string &out) noexcept
{
    out = name;
#ifdef _WIN32
    return _mkdir(out.c_str()) == 0 || errno == EEXIST;
#else
    return mkdir(out.c_str(), 0700) == 0 || errno == EEXIST;
#endif
}

void removeTempDir(const std::string &dir, const std::vector<std::string> &files) noexcept
{
    for (const std::string &file : files) {
        std::remove(join(dir, file.c_str()).c_str());
    }
#ifdef _WIN32
    (void)_rmdir(dir.c_str());
#else
    (void)rmdir(dir.c_str());
#endif
}

// ------------------------------------------------------------------ layout

void testLayout()
{
    EditorLayout layout = EditorLayout::defaultLayout();
    PanelId active = PanelId::Count;
    check(layout.activePanel(DockZone::Left, active) && active == PanelId::Hierarchy,
          "default layout left hierarchy active");
    check(layout.activePanel(DockZone::Right, active) && active == PanelId::Inspector,
          "default layout right inspector active");
    check(layout.activePanel(DockZone::Bottom, active) && active == PanelId::Console,
          "default layout bottom console active");
    check(layout.zoneOf(PanelId::Inspector) == static_cast<int>(DockZone::Right),
          "default inspector in right zone");
    check(layout.zoneOf(PanelId::Asset) == static_cast<int>(DockZone::Bottom),
          "default asset panel docked bottom");
    check(layout.zone(DockZone::Bottom).tabs.size() == 4u &&
              layout.zone(DockZone::Bottom).tabs[3] == PanelId::Asset,
          "default bottom tabs include asset last");
    check(layout.contains(PanelId::Asset), "default layout contains asset panel");
    check(layout.activeTabCount() == 3u, "default three active tabs");

    // Dock inspector as a tab on the left: right zone becomes empty, left has
    // two tabs and the newly docked panel is active.
    check(layout.dock(PanelId::Inspector, DockZone::Left), "dock inspector left");
    check(layout.zone(DockZone::Left).tabs.size() == 2u, "left has two tabs");
    check(layout.zone(DockZone::Left).tabs[0] == PanelId::Hierarchy &&
              layout.zone(DockZone::Left).tabs[1] == PanelId::Inspector,
          "tab order after dock");
    check(layout.zone(DockZone::Right).tabs.empty(), "right empty after move");
    check(layout.activePanel(DockZone::Left, active) && active == PanelId::Inspector,
          "docked tab becomes active");
    check(layout.zoneOf(PanelId::Inspector) == static_cast<int>(DockZone::Left),
          "inspector now in left zone");

    check(layout.activate(PanelId::Hierarchy), "activate hierarchy tab");
    check(layout.zone(DockZone::Left).active == 0u, "active index updated");
    check(!layout.setZoneActive(DockZone::Left, 9u), "invalid active index rejected");
    check(layout.activate(PanelId::Console), "activate existing bottom tab");

    // Move a tab to another zone and insert at a specific index.
    check(layout.dock(PanelId::Inspector, DockZone::Bottom, 0u), "dock inspector bottom first");
    check(layout.zone(DockZone::Bottom).tabs.size() == 5u &&
              layout.zone(DockZone::Bottom).tabs[0] == PanelId::Inspector &&
              layout.zone(DockZone::Bottom).tabs[1] == PanelId::Console &&
              layout.zone(DockZone::Bottom).tabs[2] == PanelId::Code &&
              layout.zone(DockZone::Bottom).tabs[3] == PanelId::Animation &&
              layout.zone(DockZone::Bottom).tabs[4] == PanelId::Asset,
          "tab inserted at index");
    check(layout.zone(DockZone::Bottom).active == 0u, "inserted tab active");
    check(layout.moveTab(DockZone::Bottom, 1u, DockZone::Right, 0u), "move console right");
    check(layout.zone(DockZone::Right).tabs.size() == 1u &&
              layout.zone(DockZone::Right).tabs[0] == PanelId::Console,
          "console moved right");
    check(layout.zone(DockZone::Bottom).tabs.size() == 4u &&
              layout.zone(DockZone::Bottom).tabs[0] == PanelId::Inspector &&
              layout.zone(DockZone::Bottom).tabs[1] == PanelId::Code &&
              layout.zone(DockZone::Bottom).tabs[2] == PanelId::Animation &&
              layout.zone(DockZone::Bottom).tabs[3] == PanelId::Asset,
          "inspector stays bottom");
    check(std::strcmp(panelName(PanelId::Code), "Code") == 0 &&
              std::strcmp(panelName(PanelId::Animation), "Animation") == 0 &&
              std::strcmp(panelName(PanelId::Asset), "Asset") == 0,
          "code animation and asset panel names");
    check(!layout.moveTab(DockZone::Bottom, 4u, DockZone::Left), "move invalid tab rejected");

    // Splitter clamping.
    layout.setLeftWidth(10.0f);
    check(near(layout.leftWidth, EditorLayout::kMinLeft), "left width min clamp");
    layout.setLeftWidth(9999.0f);
    check(near(layout.leftWidth, EditorLayout::kMaxLeft), "left width max clamp");
    layout.setRightWidth(1.0f);
    check(near(layout.rightWidth, EditorLayout::kMinRight), "right width min clamp");
    layout.setBottomHeight(9999.0f);
    check(near(layout.bottomHeight, EditorLayout::kMaxBottom), "bottom height max clamp");
    layout.resetDefault();
    layout.setLeftWidth(500.0f);
    layout.setRightWidth(500.0f);
    layout.clampToScreen(800.0f, 600.0f);
    check(layout.leftWidth + layout.rightWidth <= 800.0f - 260.0f + 0.1f,
          "screen clamp keeps viewport width");
    layout.setBottomHeight(500.0f);
    layout.clampToScreen(800.0f, 600.0f);
    check(layout.bottomHeight <= 600.0f - 150.0f + 0.1f, "screen clamp keeps viewport height");

    // Serialization round-trip and rejection of malformed text.
    layout.resetDefault();
    check(layout.dock(PanelId::Hierarchy, DockZone::Left), "layout dock hierarchy");
    check(layout.dock(PanelId::Inspector, DockZone::Left), "layout dock inspector");
    layout.setLeftWidth(310.0f);
    layout.setRightWidth(280.0f);
    layout.setBottomHeight(120.0f);
    check(layout.activate(PanelId::Inspector), "layout activate inspector");
    const std::string serialized = layout.serialize();
    EditorLayout parsed;
    check(parsed.deserialize(serialized.c_str()), "layout deserialize");
    check(parsed == layout, "layout round-trip equality");
    check(!parsed.deserialize("not a layout"),
          "layout rejects garbage");
    check(parsed == layout, "layout garbage does not alter current layout");
    check(!parsed.deserialize("sizes 9999 9999 9999\nleft 0 0\nright - 0\nbottom - 0\n"),
          "layout rejects out-of-range sizes");
    check(!parsed.deserialize("sizes 220 260 140\nleft 0,0 0\nright - 0\nbottom - 0\n"),
          "layout rejects duplicate panels");
    check(!parsed.deserialize("sizes 220 260 140\nleft 9 0\nright - 0\nbottom - 0\n"),
          "layout rejects invalid panel id");

    // Named layouts saved in one file.
    std::string dir;
    if (!makeTempDir(".apex_editor_check", dir)) {
        check(false, "layout temp dir");
        return;
    }
    const std::string file = join(dir, "layouts.cfg");
    LayoutStore store;
    check(store.count() >= 3u && store.find("Default") != nullptr &&
              store.find("Modeling") != nullptr && store.find("Compact") != nullptr,
          "layout store default presets");
    EditorLayout custom = EditorLayout::defaultLayout();
    check(custom.dock(PanelId::Inspector, DockZone::Left), "custom dock inspector");
    custom.setLeftWidth(330.0f);
    custom.setBottomHeight(110.0f);
    check(store.set("Custom", custom), "layout store add custom");
    check(!store.set("bad name", custom), "layout store rejects whitespace name");
    EditorLayout playLayout = EditorLayout::defaultLayout();
    check(playLayout.dock(PanelId::Console, DockZone::Right), "play layout dock console");
    playLayout.setRightWidth(340.0f);
    check(store.set("PlayMode", playLayout), "layout store add play");
    check(store.saveFile(file.c_str()), "layout store save file");

    LayoutStore loaded;
    check(loaded.loadFile(file.c_str()), "layout store load file");
    const EditorLayout *foundCustom = loaded.find("Custom");
    const EditorLayout *foundPlay = loaded.find("PlayMode");
    check(foundCustom != nullptr && *foundCustom == custom, "layout store custom restored");
    check(foundPlay != nullptr && *foundPlay == playLayout, "layout store play restored");
    check(loaded.find("Default") != nullptr, "layout store defaults kept in file");

    // savePreset updates one layout and preserves the others.
    EditorLayout updated = custom;
    updated.setLeftWidth(350.0f);
    check(LayoutStore::savePreset(file.c_str(), "Custom", updated), "layout savePreset");
    EditorLayout out;
    check(LayoutStore::loadPreset(file.c_str(), "Custom", out) && out == updated,
          "layout loadPreset updated");
    check(LayoutStore::loadPreset(file.c_str(), "PlayMode", out) && out == playLayout,
          "layout savePreset preserves other layouts");
    check(!LayoutStore::loadPreset(file.c_str(), "Missing", out),
          "layout loadPreset missing fails");
    const std::string bad = join(dir, "bad.cfg");
    check(writeFile(bad, "this is not a layout file"), "write bad layout file");
    LayoutStore corrupt;
    check(!corrupt.loadFile(bad.c_str()), "layout store rejects corrupt file");
    check(corrupt.find("Default") != nullptr, "layout corrupt load keeps defaults");

    // EditorCore layout wrappers.
    EditorCore core;
    check(core.layout() == EditorLayout::defaultLayout(), "core default layout");
    check(core.layout().dock(PanelId::Console, DockZone::Left), "core dock console");
    const std::string coreFile = join(dir, "core_layout.cfg");
    check(core.saveLayout(coreFile.c_str(), "Work"), "core save layout");
    EditorCore second;
    check(second.loadLayout(coreFile.c_str(), "Work"), "core load layout");
    check(second.layout() == core.layout(), "core layout round-trip");
    check(!second.loadLayout(coreFile.c_str(), "Nope"), "core load missing layout fails");

    removeTempDir(dir, {"layouts.cfg", "bad.cfg", "core_layout.cfg"});
}

// --------------------------------------------- hierarchy, selection, inspector

void testHierarchySelectionInspector()
{
    EditorCore core;
    check(core.scene().empty(), "new scene is empty");
    check(core.activeNode() == kNoNode && core.selection().empty(), "no initial selection");
    check(core.commands().undoCount() == 0u, "no initial commands");

    const NodeId ground = core.createNode("ground", kNoNode, renderer::MeshId::Quad,
                                          Vec3(0.0f, 0.0f, 0.0f), Vec3(20.0f, 1.0f, 20.0f));
    const NodeId box = core.createNode("box", kNoNode, renderer::MeshId::Box,
                                       Vec3(1.0f, 2.0f, 3.0f), Vec3(2.0f, 2.0f, 2.0f));
    const NodeId child = core.createNode("child", box, renderer::MeshId::Sphere,
                                         Vec3(0.5f, 0.0f, 0.0f), Vec3(1.0f, 1.0f, 1.0f));
    const NodeId other = core.createNode("other", box, renderer::MeshId::Cylinder,
                                         Vec3(-0.5f, 0.0f, 0.0f), Vec3(1.0f, 1.0f, 1.0f));
    check(ground != kNoNode && box != kNoNode && child != kNoNode && other != kNoNode,
          "create nodes returns stable ids");
    check(core.scene().size() == 4u, "four nodes created");
    check(core.commands().undoCount() == 4u, "each creation is a command");
    const SceneNode *childNode = core.node(child);
    check(childNode != nullptr && childNode->parent == box, "child parent set");
    check(core.node(box) != nullptr && core.node(box)->parent == kNoNode, "root parent none");

    // Hierarchy rows: depth-first with depths and child flags.
    std::vector<HierarchyRow> rows;
    core.scene().flatHierarchy(rows);
    check(rows.size() == 4u, "hierarchy row count");
    check(rows[0].id == ground && rows[0].depth == 0u && !rows[0].hasChildren,
          "hierarchy ground row");
    check(rows[1].id == box && rows[1].depth == 0u && rows[1].hasChildren,
          "hierarchy box row");
    check(rows[2].id == child && rows[2].depth == 1u && !rows[2].hasChildren,
          "hierarchy child depth");
    check(rows[3].id == other && rows[3].depth == 1u, "hierarchy other depth");

    // Multi-selection: replace, additive, toggle off, invalid, clear.
    core.clearSelection();
    core.select(box);
    check(core.selection().size() == 1u && core.activeNode() == box && core.isSelected(box),
          "single selection");
    core.select(child, true);
    core.select(other, true);
    check(core.selection().size() == 3u && core.activeNode() == other,
          "additive multi-selection");
    check(core.isSelected(box) && core.isSelected(child) && core.isSelected(other) &&
              !core.isSelected(ground),
          "multi-selection membership");
    core.select(child, true); // toggle off non-active
    check(core.selection().size() == 2u && !core.isSelected(child) &&
              core.activeNode() == other,
          "additive toggles non-active off");
    core.select(other, true); // toggle off active -> active falls back
    check(core.selection().size() == 1u && core.selection()[0] == box &&
              core.activeNode() == box,
          "additive toggles active off and falls back");
    core.select(99999u, true);
    check(core.selection().size() == 1u && core.isSelected(box),
          "invalid additive selection ignored");
    core.select(99999u, false);
    check(core.selection().empty() && core.activeNode() == kNoNode,
          "invalid plain selection clears");
    core.deselect(box);
    check(core.selection().empty(), "deselect removes");
    core.clearSelection();

    // Inspector properties: rename, transform, render, parent (commands).
    check(core.renameNode(box, "Hero"), "rename box");
    check(core.node(box)->name == "Hero", "rename applied");
    check(!core.renameNode(box, "Hero"), "same rename is not a command");
    check(core.commands().undoCount() == 5u, "same rename did not push");
    scene::TransformComponent transform = core.node(box)->transform;
    transform.position = Vec3(4.0f, 5.0f, 6.0f);
    transform.rotation = Vec3(0.1f, 0.2f, 0.3f);
    transform.scale = Vec3(3.0f, 4.0f, 5.0f);
    check(core.setNodeTransform(box, transform), "inspector set transform");
    check(nearVec(core.node(box)->transform.position, Vec3(4.0f, 5.0f, 6.0f)),
          "transform position applied");
    check(!core.setNodeTransform(box, transform), "same transform is not a command");
    scene::RenderComponent render = core.node(box)->render;
    render.mesh = renderer::MeshId::Sphere;
    render.texture = renderer::TextureId::Metal;
    render.color = 0x336699u;
    render.roughness = 0.25f;
    render.metallic = 0.8f;
    check(core.setNodeRender(box, render), "inspector set render");
    check(core.node(box)->render.mesh == renderer::MeshId::Sphere &&
              core.node(box)->render.texture == renderer::TextureId::Metal &&
              core.node(box)->render.color == 0x336699u,
          "render properties applied");
    check(!core.setNodeRender(box, render), "same render is not a command");
    check(core.setNodeParent(other, ground), "reparent other to ground");
    check(core.node(other)->parent == ground, "reparent applied");
    check(!core.setNodeParent(box, child), "reparent cycle rejected");
    check(!core.setNodeParent(box, box), "self parent rejected");
    check(!core.setNodeParent(box, 99999u), "missing parent rejected");
    check(core.node(other)->parent == ground, "rejected reparent leaves hierarchy");

    // Sync to World preserves names, transforms, render and hierarchy.
    memory::ArenaAllocator arena(4u * 1024u * 1024u);
    World world;
    check(world.init(arena, 64), "world init");
    core.syncWorld(world);
    check(world.aliveCount() == 4u, "world sync entity count");
    Entity heroEntity = Entity::invalid();
    Entity childEntity = Entity::invalid();
    Entity otherEntity = Entity::invalid();
    Entity groundEntity = Entity::invalid();
    for (u32 i = 0; i < world.count(); ++i) {
        if (!world.isAlive(i)) {
            continue;
        }
        const Entity entity = world.entityAt(i);
        if (std::strcmp(world.nameOf(entity), "Hero") == 0) {
            heroEntity = entity;
        } else if (std::strcmp(world.nameOf(entity), "child") == 0) {
            childEntity = entity;
        } else if (std::strcmp(world.nameOf(entity), "other") == 0) {
            otherEntity = entity;
        } else if (std::strcmp(world.nameOf(entity), "ground") == 0) {
            groundEntity = entity;
        }
    }
    check(heroEntity.valid() && childEntity.valid() && otherEntity.valid() &&
              groundEntity.valid(),
          "world sync names");
    if (heroEntity.valid()) {
        check(nearVec(world.localPosition(heroEntity), Vec3(4.0f, 5.0f, 6.0f)),
              "world sync transform");
        check(world.meshAt(heroEntity.index) == renderer::MeshId::Sphere &&
                  world.textureAt(heroEntity.index) == renderer::TextureId::Metal,
              "world sync render");
        check(world.parentOf(childEntity) == heroEntity, "world sync parent child");
        check(world.parentOf(otherEntity) == groundEntity,
              "world sync reparented other");
    }
}

// ------------------------------------------------------- commands undo / redo

void testCommands()
{
    EditorCore core;
    const NodeId root = core.createNode("root", kNoNode, renderer::MeshId::Box,
                                        Vec3(0.0f, 0.0f, 0.0f), Vec3(1.0f, 1.0f, 1.0f));
    const NodeId child = core.createNode("child", root, renderer::MeshId::Box,
                                         Vec3(1.0f, 0.0f, 0.0f), Vec3(1.0f, 1.0f, 1.0f));
    const NodeId leaf = core.createNode("leaf", child, renderer::MeshId::Box,
                                        Vec3(2.0f, 0.0f, 0.0f), Vec3(1.0f, 1.0f, 1.0f));
    check(core.scene().size() == 3u && core.commands().undoCount() == 3u,
          "command setup");
    check(std::strcmp(core.commands().undoName(), "Creer") == 0, "undo command name");

    // Undo/redo of create keeps the same stable id.
    check(core.undo() && core.scene().size() == 2u && core.node(leaf) == nullptr,
          "undo create removes leaf");
    check(core.selection().empty() && core.activeNode() == kNoNode,
          "undo create prunes selection");
    check(core.redo() && core.scene().size() == 3u && core.node(leaf) != nullptr,
          "redo create restores same id");
    check(core.commands().redoCount() == 0u, "redo stack consumed");
    check(!core.redo(), "nothing left to redo");

    // Rename undo/redo.
    check(core.renameNode(child, "branch"), "rename command");
    check(core.node(child)->name == "branch", "rename execute");
    check(core.undo() && core.node(child)->name == "child", "rename undo");
    check(core.redo() && core.node(child)->name == "branch", "rename redo");

    // Transform undo/redo.
    scene::TransformComponent before = core.node(child)->transform;
    scene::TransformComponent after = before;
    after.position = Vec3(3.0f, 4.0f, 5.0f);
    after.rotation = Vec3(0.5f, 0.0f, 0.0f);
    after.scale = Vec3(2.0f, 2.0f, 2.0f);
    check(core.setNodeTransform(child, after), "transform command");
    check(nearVec(core.node(child)->transform.position, Vec3(3.0f, 4.0f, 5.0f)),
          "transform execute");
    check(core.undo() && nearVec(core.node(child)->transform.position, before.position) &&
              nearVec(core.node(child)->transform.scale, before.scale),
          "transform undo");
    check(core.redo() && nearVec(core.node(child)->transform.position, after.position),
          "transform redo");
    check(core.undo(), "transform undo again");

    // Material undo/redo.
    scene::RenderComponent renderBefore = core.node(child)->render;
    scene::RenderComponent renderAfter = renderBefore;
    renderAfter.mesh = renderer::MeshId::Cylinder;
    renderAfter.texture = renderer::TextureId::Wood;
    renderAfter.color = 0x112233u;
    check(core.setNodeRender(child, renderAfter), "render command");
    check(core.node(child)->render.mesh == renderer::MeshId::Cylinder &&
              core.node(child)->render.color == 0x112233u,
          "render execute");
    check(core.undo() && core.node(child)->render.mesh == renderBefore.mesh &&
              core.node(child)->render.color == renderBefore.color,
          "render undo");
    check(core.redo() && core.node(child)->render.color == 0x112233u, "render redo");
    check(core.undo(), "render undo again");

    // Parent undo/redo.
    check(core.setNodeParent(leaf, kNoNode), "reparent leaf root");
    check(core.node(leaf)->parent == kNoNode, "reparent execute");
    check(core.undo() && core.node(leaf)->parent == child, "reparent undo");
    check(core.redo() && core.node(leaf)->parent == kNoNode, "reparent redo");
    check(core.undo() && core.node(leaf)->parent == child, "reparent undo again");

    // Duplicate subtree: selection of root copies root + descendants; undo
    // removes all copies and restores exact order; redo brings them back.
    const u32 sizeBefore = core.scene().size();
    core.select(root);
    const std::vector<NodeId> copies = core.duplicateSelected();
    check(copies.size() == 1u, "duplicate returns one root copy");
    check(core.scene().size() == sizeBefore + 3u, "duplicate copies subtree");
    const SceneNode *rootCopy = copies.empty() ? nullptr : core.node(copies[0]);
    check(rootCopy != nullptr && contains(rootCopy->name, "Copy") &&
              rootCopy->parent == kNoNode,
          "duplicate root name and parent");
    check(core.selection().size() == 1u && core.selection()[0] == copies[0],
          "duplicate selects new root");
    // Copied children keep their copied parent link.
    std::vector<HierarchyRow> rows;
    core.scene().flatHierarchy(rows);
    u32 copyChildren = 0;
    for (const HierarchyRow &row : rows) {
        if (row.depth > 0u) {
            const SceneNode *node = core.node(row.id);
            if (node != nullptr && node->parent == copies[0]) {
                ++copyChildren;
            }
        }
    }
    check(copyChildren == 1u, "duplicate child parent links");
    check(core.undo() && core.scene().size() == sizeBefore, "duplicate undo");
    check(core.node(copies[0]) == nullptr && core.selection().empty(),
          "duplicate undo removes copy and prunes selection");
    check(core.redo() && core.scene().size() == sizeBefore + 3u &&
              core.node(copies[0]) != nullptr,
          "duplicate redo restores copy ids");
    check(core.undo() && core.scene().size() == sizeBefore, "duplicate undo again");

    // Delete subtree: root + child + leaf removed in one command, undo exact.
    core.select(root);
    const u32 commandsBeforeDelete = core.commands().undoCount();
    check(core.deleteSelected(), "delete subtree command");
    check(core.scene().empty() && core.selection().empty() &&
              core.activeNode() == kNoNode,
          "delete subtree removes all and clears selection");
    check(core.commands().undoCount() == commandsBeforeDelete + 1u,
          "delete subtree is one command");
    check(core.undo() && core.scene().size() == 3u, "delete undo restores count");
    check(core.node(root) != nullptr && core.node(child) != nullptr &&
              core.node(leaf) != nullptr,
          "delete undo restores ids");
    check(core.node(child)->parent == root && core.node(leaf)->parent == child,
          "delete undo restores hierarchy");
    const std::vector<SceneNode> &restored = core.scene().nodes();
    check(restored.size() == 3u && restored[0].id == root && restored[1].id == child &&
              restored[2].id == leaf,
          "delete undo restores node order");
    check(core.redo() && core.scene().empty(), "delete redo");
    check(core.undo() && core.scene().size() == 3u, "delete undo final");

    // New action after undo drops the redo tail.
    core.select(root);
    check(core.deleteSelected(), "delete for redo tail");
    check(core.undo(), "undo delete for redo tail");
    check(core.commands().redoCount() == 1u, "redo tail exists");
    const NodeId fresh = core.createNode("fresh");
    check(fresh != kNoNode && core.commands().redoCount() == 0u,
          "new command clears redo tail");
    check(!core.redo(), "redo unavailable after new command");

    // Deleting a child only removes its subtree, parent stays.
    core.select(child);
    check(core.deleteSelected(), "delete child subtree");
    check(core.node(child) == nullptr && core.node(leaf) == nullptr &&
              core.node(root) != nullptr,
          "child delete leaves parent");
    check(core.undo() && core.node(child) != nullptr && core.node(leaf) != nullptr,
          "child delete undo");
}

// ---------------------------------------------------------------- gizmos

void testGizmos()
{
    EditorCore core;
    const NodeId a = core.createNode("a", kNoNode, renderer::MeshId::Box,
                                     Vec3(0.0f, 0.0f, 0.0f), Vec3(1.0f, 1.0f, 1.0f));
    const NodeId b = core.createNode("b", kNoNode, renderer::MeshId::Box,
                                     Vec3(2.0f, 0.0f, 0.0f), Vec3(1.0f, 1.0f, 1.0f));
    check(a != kNoNode && b != kNoNode, "gizmo nodes created");
    core.select(a);

    // Translate + snap: 0.74 -> 0.5, then 0.76 -> 1.0, one command on release.
    core.setGizmoMode(GizmoMode::Translate);
    core.setSnap(true);
    core.gizmoSettings().translateStep = 0.5f;
    const u32 undoBefore = core.commands().undoCount();
    check(core.beginGizmoDrag(GizmoAxis::X), "begin translate drag");
    check(core.gizmoDragging(), "gizmo drag active");
    check(core.updateGizmoDrag(0.74f), "translate preview snap down");
    check(near(core.node(a)->transform.position.x, 0.5f), "translate snapped to 0.5");
    check(core.updateGizmoDrag(0.76f), "translate preview snap up");
    check(near(core.node(a)->transform.position.x, 1.0f), "translate snapped to 1.0");
    check(core.updateGizmoDrag(0.0f), "translate preview back to zero");
    check(near(core.node(a)->transform.position.x, 0.0f), "preview is absolute from start");
    check(core.updateGizmoDrag(1.24f), "translate preview final");
    check(core.endGizmoDrag(), "end translate drag commits");
    check(near(core.node(a)->transform.position.x, 1.0f), "translate final snapped");
    check(core.commands().undoCount() == undoBefore + 1u, "one command per drag");
    check(std::strcmp(core.commands().undoName(), "Transform") == 0,
          "gizmo command name");
    check(core.undo() && near(core.node(a)->transform.position.x, 0.0f),
          "gizmo undo restores");
    check(core.redo() && near(core.node(a)->transform.position.x, 1.0f),
          "gizmo redo re-applies");
    check(core.undo(), "gizmo reset after redo");

    // Snap off: arbitrary delta and cancel restores without a command.
    core.setSnap(false);
    const u32 undoBeforeCancel = core.commands().undoCount();
    check(core.beginGizmoDrag(GizmoAxis::Z), "begin unsnapped drag");
    check(core.updateGizmoDrag(0.33f), "unsnapped preview");
    check(near(core.node(a)->transform.position.z, 0.33f), "unsnapped value");
    check(core.cancelGizmoDrag(), "cancel drag");
    check(near(core.node(a)->transform.position.z, 0.0f), "cancel restores position");
    check(!core.gizmoDragging() && core.commands().undoCount() == undoBeforeCancel,
          "cancel pushes no command");
    check(!core.endGizmoDrag(), "end after cancel does nothing");

    // Zero drag pushes no command.
    check(core.beginGizmoDrag(GizmoAxis::Y), "begin zero drag");
    check(core.endGizmoDrag() == false && core.commands().undoCount() == undoBeforeCancel,
          "zero drag pushes no command");

    // Multi-selection translate is one command for all nodes.
    core.clearSelection();
    core.select(a);
    core.select(b, true);
    check(core.selection().size() == 2u, "multi selection for gizmo");
    const Vec3 pivot = core.selectionPivot();
    check(nearVec(pivot, Vec3(1.0f, 0.0f, 0.0f)), "multi selection pivot average");
    core.setSnap(true);
    core.gizmoSettings().translateStep = 0.5f;
    const u32 undoBeforeMulti = core.commands().undoCount();
    check(core.beginGizmoDrag(GizmoAxis::Y), "begin multi translate");
    check(core.updateGizmoDrag(1.2f), "multi translate snap");
    check(core.endGizmoDrag(), "multi translate commit");
    check(near(core.node(a)->transform.position.y, 1.0f) &&
              near(core.node(b)->transform.position.y, 1.0f),
          "multi translate both moved");
    check(core.commands().undoCount() == undoBeforeMulti + 1u,
          "multi translate one command");
    check(core.undo() && near(core.node(a)->transform.position.y, 0.0f) &&
              near(core.node(b)->transform.position.y, 0.0f),
          "multi translate undo both");
    check(core.redo(), "multi translate redo");
    check(core.undo(), "multi translate reset");

    // Rotate single node with angle snap (15 degrees).
    core.clearSelection();
    core.select(a);
    core.setGizmoMode(GizmoMode::Rotate);
    core.setSnap(true);
    core.gizmoSettings().rotateStepDegrees = 15.0f;
    check(core.beginGizmoDrag(GizmoAxis::X), "begin rotate");
    check(core.updateGizmoDrag(0.30f), "rotate preview");
    const f32 expectedAngle = kPi / 12.0f; // 15 degrees
    check(near(core.node(a)->transform.rotation.x, expectedAngle, 0.002f),
          "rotate snapped to 15 degrees");
    check(nearVec(core.node(a)->transform.position, Vec3(0.0f, 0.0f, 0.0f)),
          "single rotation keeps position");
    check(core.endGizmoDrag(), "rotate commit");
    check(core.undo() && near(core.node(a)->transform.rotation.x, 0.0f, 0.001f),
          "rotate undo");

    // Multi-selection rotation around pivot keeps pivot and distances.
    core.select(b, true);
    check(core.beginGizmoDrag(GizmoAxis::Y), "begin multi rotate");
    check(core.updateGizmoDrag(kPi * 0.5f), "multi rotate 90 deg");
    check(core.endGizmoDrag(), "multi rotate commit");
    const Vec3 pa = core.node(a)->transform.position;
    const Vec3 pb = core.node(b)->transform.position;
    const Vec3 newPivot = core.selectionPivot();
    check(near(newPivot.x, 1.0f, 0.002f) && near(newPivot.z, 0.0f, 0.002f) &&
              near(newPivot.y, 0.0f, 0.002f),
          "multi rotate preserves pivot");
    check(near(std::fabs(pa.x - pb.x), 0.0f, 0.002f) &&
              near(std::fabs(pa.z - pb.z), 2.0f, 0.002f),
          "multi rotate rotates positions around pivot");
    check(core.undo(), "multi rotate undo");

    // Scale along an axis with snap.
    core.clearSelection();
    core.select(a);
    core.setGizmoMode(GizmoMode::Scale);
    core.setSnap(true);
    core.gizmoSettings().scaleStep = 0.25f;
    check(core.beginGizmoDrag(GizmoAxis::Z), "begin scale");
    check(core.updateGizmoDrag(0.6f), "scale preview snap");
    check(near(core.node(a)->transform.scale.z, 1.5f), "scale snapped to 1.5");
    check(core.endGizmoDrag(), "scale commit");
    check(core.undo() && near(core.node(a)->transform.scale.z, 1.0f), "scale undo");
    check(core.beginGizmoDrag(GizmoAxis::X), "begin scale clamp drag");
    check(core.updateGizmoDrag(-5.0f), "scale negative preview");
    check(near(core.node(a)->transform.scale.x, 0.01f), "scale clamped positive");
    check(core.cancelGizmoDrag(), "scale cancel");

    // Gizmo modes switch cleanly and no selection means no drag.
    core.setGizmoMode(GizmoMode::Translate);
    check(core.gizmoMode() == GizmoMode::Translate, "gizmo mode translate set");
    core.clearSelection();
    check(!core.beginGizmoDrag(GizmoAxis::X), "gizmo requires selection");
    check(near(core.gizmoSettings().translateStep, 0.5f), "gizmo settings persisted");
    check(!core.updateGizmoDrag(1.0f), "update without drag rejected");
    check(core.gizmoSettings().snap, "snap flag persisted");
}

// ------------------------------------------------------------ save and load

void testSaveLoad()
{
    std::string dir;
    if (!makeTempDir(".apex_editor_check", dir)) {
        check(false, "save temp dir");
        return;
    }
    const std::string scenePath = join(dir, "edited.apex");

    EditorCore core;
    const NodeId ground = core.createNode("ground", kNoNode, renderer::MeshId::Quad,
                                          Vec3(0.0f, 0.0f, 0.0f), Vec3(30.0f, 1.0f, 30.0f));
    (void)ground;
    const NodeId tower = core.createNode("tower", kNoNode, renderer::MeshId::Box,
                                         Vec3(2.0f, 3.0f, -4.0f), Vec3(2.0f, 6.0f, 2.0f));
    const NodeId roof = core.createNode("roof", tower, renderer::MeshId::Cylinder,
                                        Vec3(0.0f, 3.5f, 0.0f), Vec3(3.0f, 1.0f, 3.0f));
    scene::TransformComponent roofTransform = core.node(roof)->transform;
    roofTransform.rotation = Vec3(0.25f, 0.5f, 0.75f);
    check(core.setNodeTransform(roof, roofTransform), "save edit transform roof");
    scene::RenderComponent roofRender = core.node(roof)->render;
    roofRender.texture = renderer::TextureId::Wood;
    roofRender.metallic = 0.35f;
    roofRender.roughness = 0.4f;
    roofRender.color = 0xAA7733u;
    check(core.setNodeRender(roof, roofRender), "save edit render roof");
    check(core.renameNode(tower, "Tower"), "save edit rename tower");
    scene::SceneError error;
    check(core.saveSceneFile(scenePath.c_str(), "edited scene", &error),
          "save scene file");
    check(!core.dirty(), "save clears dirty flag");
    check(core.scenePath() == scenePath, "save remembers scene path");
    check(error.message[0] == '\0', "save clears error");

    std::string text;
    check(readFile(scenePath, text), "saved scene readable");
    check(contains(text, "scene \"edited scene\" version 2"), "saved scene header");
    check(contains(text, "entity 1 \"ground\" parent 0"), "saved entity ground");
    check(contains(text, "entity 2 \"Tower\" parent 0"), "saved renamed entity");
    check(contains(text, "entity 3 \"roof\" parent 2"), "saved child parent link");
    check(contains(text, "mesh cylinder material wood"), "saved render mesh/texture");
    check(contains(text, "rotation"), "saved transform rotation");

    EditorCore loaded;
    scene::SceneError loadError;
    check(loaded.loadSceneFile(scenePath.c_str(), &loadError), "load saved scene");
    check(loadError.message[0] == '\0', "load no error");
    check(!loaded.dirty(), "load is clean");
    check(loaded.scene().size() == 3u, "loaded node count");
    check(loaded.scenePath() == scenePath, "loaded remembers path");
    check(loaded.commands().undoCount() == 0u, "loaded starts with empty history");
    check(loaded.selection().empty(), "loaded has no selection");
    const SceneNode *loadedGround = nullptr;
    const SceneNode *loadedTower = nullptr;
    const SceneNode *loadedRoof = nullptr;
    for (const SceneNode &node : loaded.scene().nodes()) {
        if (node.name == "ground") {
            loadedGround = &node;
        } else if (node.name == "Tower") {
            loadedTower = &node;
        } else if (node.name == "roof") {
            loadedRoof = &node;
        }
    }
    check(loadedGround != nullptr && loadedTower != nullptr && loadedRoof != nullptr,
          "loaded names");
    if (loadedGround != nullptr && loadedTower != nullptr && loadedRoof != nullptr) {
        check(loadedGround->parent == kNoNode && loadedTower->parent == kNoNode,
              "loaded roots");
        check(loadedRoof->parent == loadedTower->id, "loaded hierarchy parent");
        check(nearVec(loadedTower->transform.position, Vec3(2.0f, 3.0f, -4.0f), 1e-3f) &&
                  nearVec(loadedTower->transform.scale, Vec3(2.0f, 6.0f, 2.0f), 1e-3f),
              "loaded transform position scale");
        check(nearVec(loadedRoof->transform.rotation, Vec3(0.25f, 0.5f, 0.75f), 1e-3f),
              "loaded rotation");
        check(loadedRoof->transform.position.y > 3.4f, "loaded child local position");
        check(loadedRoof->render.mesh == renderer::MeshId::Cylinder &&
                  loadedRoof->render.texture == renderer::TextureId::Wood &&
                  near(loadedRoof->render.metallic, 0.35f, 1e-3f) &&
                  near(loadedRoof->render.roughness, 0.4f, 1e-3f),
              "loaded render material");
    }

    // Save with edits after load round-trips again.
    if (loadedTower != nullptr) {
        check(loaded.renameNode(loadedTower->id, "Tower2"), "edit loaded scene");
        check(loaded.dirty(), "edit marks dirty");
        check(loaded.saveSceneFile(scenePath.c_str(), nullptr, &loadError),
              "resave loaded scene");
        EditorCore again;
        check(again.loadSceneFile(scenePath.c_str(), &loadError), "load resaved scene");
        bool found = false;
        for (const SceneNode &node : again.scene().nodes()) {
            if (node.name == "Tower2") {
                found = true;
            }
        }
        check(found, "resaved rename persisted");
        check(again.scene().size() == 3u, "resaved hierarchy count");
    }

    // Preserve components outside the editor setters through load/save.
    const std::string componentsPath = join(dir, "components.apex");
    const char *componentsText =
        "scene \"components\" version 2\n"
        "entity 1 \"lit\" parent 0\n"
        "  transform position 0 2 0 rotation 0 0 0 1 scale 1 1 1\n"
        "  mesh box material white color 0.8 0.8 0.8 roughness 0.5 metallic 0 emissive 1 0.5 0.25\n"
        "  collider box 1 2 3 trigger\n"
        "  light point 1 0.9 0.8 2 12\n"
        "  script \"spin\"\n";
    check(writeFile(componentsPath, componentsText), "write components scene");
    EditorCore withComponents;
    scene::SceneError compError;
    check(withComponents.loadSceneFile(componentsPath.c_str(), &compError),
          "load components scene");
    check(withComponents.scene().size() == 1u, "components scene count");
    if (withComponents.scene().size() == 1u) {
        const SceneNode &lit = withComponents.scene().nodes()[0];
        check(lit.hasCollider && lit.collider.shape == scene::ColliderComponent::Shape::Box &&
                  lit.collider.trigger && near(lit.collider.halfExtents.x, 1.0f) &&
                  near(lit.collider.halfExtents.z, 3.0f),
              "collider component loaded");
        check(lit.hasLight && lit.light.type == renderer::LightType::Point &&
                  near(lit.light.intensity, 2.0f) && near(lit.light.range, 12.0f),
              "light component loaded");
        check(lit.script == "spin", "script component loaded");
        check(near(lit.render.emissive.x, 1.0f) && near(lit.render.emissive.y, 0.5f),
              "emissive loaded");
    }
    const std::string componentsOut = join(dir, "components_out.apex");
    check(withComponents.saveSceneFile(componentsOut.c_str(), nullptr, &compError),
          "save components scene");
    EditorCore reloadedComponents;
    check(reloadedComponents.loadSceneFile(componentsOut.c_str(), &compError),
          "reload components scene");
    if (reloadedComponents.scene().size() == 1u) {
        const SceneNode &lit = reloadedComponents.scene().nodes()[0];
        check(lit.hasCollider && lit.hasLight && lit.script == "spin" &&
                  near(lit.light.range, 12.0f, 1e-3f),
              "components survive editor round-trip");
    }

    // Error paths.
    EditorCore missing;
    check(!missing.loadSceneFile(join(dir, "missing.apex").c_str(), &loadError),
          "load missing scene fails");
    check(loadError.message[0] != '\0', "missing scene error message");
    check(!core.saveSceneFile(join(dir, "no_such_dir/x.apex").c_str(), nullptr, &error),
          "save in missing directory fails");
    check(error.message[0] != '\0', "save failure error message");

    removeTempDir(dir, {"edited.apex", "components.apex", "components_out.apex"});
}

// ------------------------------------------------- play / hot reload / stop

void testPlayHotReload()
{
    std::string dir;
    if (!makeTempDir(".apex_editor_check", dir)) {
        check(false, "play temp dir");
        return;
    }
    const std::string scriptPath = join(dir, "game.apexscript");
    const char *v1 = R"APEX(
let state = { ticks: 0, score: 0 };
fn on_start() {
    state.started = true;
}
fn on_update(dt) {
    state.ticks += 1;
    state.score += 2;
    let hero = world.find("hero");
    if (hero != 0) {
        let p = world.get_pos(hero);
        world.set_pos(hero, p.x + 1.0, p.y, p.z);
    }
}
)APEX";
    const char *v2 = R"APEX(
let state = { ticks: 0, score: 0 };
fn on_start() {
    state.started = true;
}
fn on_update(dt) {
    state.ticks += 1;
    state.score += 5;
    let hero = world.find("hero");
    if (hero != 0) {
        let p = world.get_pos(hero);
        world.set_pos(hero, p.x + 2.0, p.y, p.z);
    }
}
)APEX";
    const char *broken = "fn on_update(dt) {\n    let x = ;\n}\n";
    const char *v3 = R"APEX(
let state = { ticks: 0, score: 0 };
fn on_start() {
    state.started = true;
}
fn on_update(dt) {
    state.ticks += 1;
    state.score += 10;
    let hero = world.find("hero");
    if (hero != 0) {
        let p = world.get_pos(hero);
        world.set_pos(hero, p.x + 3.0, p.y, p.z);
    }
}
)APEX";
    check(writeFile(scriptPath, v1), "write script v1");

    EditorCore core;
    const NodeId hero = core.createNode("hero", kNoNode, renderer::MeshId::Box,
                                        Vec3(0.0f, 1.0f, 0.0f), Vec3(1.0f, 1.0f, 1.0f));
    const NodeId prop = core.createNode("prop", kNoNode, renderer::MeshId::Box,
                                        Vec3(4.0f, 0.5f, 0.0f), Vec3(1.0f, 1.0f, 1.0f));
    scene::TransformComponent moved = core.node(hero)->transform;
    moved.position = Vec3(1.0f, 1.0f, 0.0f);
    check(core.setNodeTransform(hero, moved), "edit before play");
    core.select(hero);
    const u32 undoBeforePlay = core.commands().undoCount();
    const std::string messageBefore = core.lastMessage();
    const EditorLayout layoutBefore = core.layout();

    memory::ArenaAllocator arena(4u * 1024u * 1024u);
    World world;
    check(world.init(arena, 128), "play world init");
    core.setScriptPath(scriptPath.c_str());
    script::ScriptError error;
    check(core.play(world, nullptr, nullptr, nullptr, &error), "enter play mode");
    check(core.playing() && core.mode() == EditorMode::Playing, "play mode active");
    check(core.scriptLoaded() && !error.set, "play loads script");
    check(world.aliveCount() == 2u, "play world synced");
    bool heroFound = false;
    Entity heroEntity = Entity::invalid();
    for (u32 i = 0; i < world.count(); ++i) {
        if (world.isAlive(i) && std::strcmp(world.nameAt(i), "hero") == 0) {
            heroFound = true;
            heroEntity = world.entityAt(i);
        }
    }
    check(heroFound && heroEntity.valid(), "play world has hero");
    if (heroEntity.valid()) {
        check(near(world.localPosition(heroEntity).x, 1.0f, 1e-4f),
              "play starts from edited transform");
    }

    // Edits and gizmos are blocked while playing.
    check(!core.renameNode(hero, "blocked"), "rename blocked in play");
    check(core.createNode("blocked") == kNoNode, "create blocked in play");
    check(!core.deleteSelected(), "delete blocked in play");
    check(!core.undo() && !core.redo(), "undo/redo blocked in play");
    check(!core.beginGizmoDrag(GizmoAxis::X), "gizmo blocked in play");
    check(core.node(hero) != nullptr && core.node(hero)->name == "hero",
          "blocked edits leave scene");

    const f32 dt = 1.0f / 60.0f;
    for (int i = 0; i < 3; ++i) {
        check(core.tickPlay(world, dt, &error), "play tick v1");
    }
    check(world.aliveCount() == 2u, "play tick keeps entities");
    if (heroEntity.valid()) {
        check(near(world.localPosition(heroEntity).x, 4.0f, 1e-3f),
              "play script moves hero v1");
    }
    script::Value state;
    script::Value value;
    check(core.scriptVm()->getGlobal("state", state) &&
              core.scriptVm()->tableGet(state, "score", value) && near(value.number, 6.0),
          "play script state score after 3 ticks");
    check(core.scriptVm()->tableGet(state, "ticks", value) && near(value.number, 3.0),
          "play script state ticks after 3 ticks");
    check(core.scriptVm()->tableGet(state, "started", value) && value.boolean,
          "play script on_start ran");

    // Hot reload v2 during play: state preserved, new logic applied.
    check(writeFile(scriptPath, v2), "write script v2");
    error.clear();
    check(core.pollScriptHotReload(&error) == script::ScriptHotReload::PollResult::Reloaded &&
              !error.set,
          "hot reload v2 reloaded");
    check(core.scriptReloadCount() == 1u, "hot reload count after v2");
    check(contains(core.lastMessage(), "hot reload"), "hot reload message");
    check(core.tickPlay(world, dt, &error), "play tick after v2");
    if (heroEntity.valid()) {
        check(near(world.localPosition(heroEntity).x, 6.0f, 1e-3f),
              "new play logic applied after reload");
    }
    check(core.scriptVm()->getGlobal("state", state) &&
              core.scriptVm()->tableGet(state, "score", value) && near(value.number, 11.0),
          "script state preserved across reload");
    check(core.scriptVm()->tableGet(state, "ticks", value) && near(value.number, 4.0),
          "script ticks preserved across reload");
    check(core.scriptVm()->tableGet(state, "started", value) && value.boolean,
          "script started flag preserved");
    check(core.pollScriptHotReload(&error) ==
              script::ScriptHotReload::PollResult::Unchanged,
          "poll unchanged while playing");

    // Broken edit reports a localized error; old program keeps running.
    check(writeFile(scriptPath, broken), "write broken script");
    error.clear();
    check(core.pollScriptHotReload(&error) == script::ScriptHotReload::PollResult::Failed,
          "broken script reload fails");
    check(error.set && error.file == scriptPath && error.line == 2u &&
              error.column > 0 && contains(error.message, "unexpected"),
          "broken script localized error");
    check(core.scriptReloadCount() == 1u, "failed reload does not increase count");
    check(core.playing(), "still playing after broken script");
    check(core.pollScriptHotReload(&error) ==
              script::ScriptHotReload::PollResult::Unchanged,
          "same broken script not retried");
    check(core.tickPlay(world, dt, &error), "old program still ticks");
    if (heroEntity.valid()) {
        check(near(world.localPosition(heroEntity).x, 8.0f, 1e-3f),
              "old script logic still moves hero");
    }
    check(core.scriptVm()->getGlobal("state", state) &&
              core.scriptVm()->tableGet(state, "score", value) && near(value.number, 16.0),
          "old script state continues after broken edit");
    check(core.scriptVm()->tableGet(state, "ticks", value) && near(value.number, 5.0),
          "old script ticks continue after broken edit");

    // Fix v3: reload succeeds and new logic uses preserved state.
    check(writeFile(scriptPath, v3), "write script v3");
    error.clear();
    check(core.pollScriptHotReload(&error) == script::ScriptHotReload::PollResult::Reloaded &&
              !error.set && core.scriptReloadCount() == 2u,
          "hot reload v3 after fix");
    check(core.tickPlay(world, dt, &error), "play tick after v3");
    if (heroEntity.valid()) {
        check(near(world.localPosition(heroEntity).x, 11.0f, 1e-3f),
              "fixed script v3 moves hero");
    }
    check(core.scriptVm()->getGlobal("state", state) &&
              core.scriptVm()->tableGet(state, "score", value) && near(value.number, 26.0),
          "state preserved through fix");
    check(core.scriptVm()->tableGet(state, "ticks", value) && near(value.number, 6.0),
          "ticks preserved through fix");

    // Stop returns to edit: scene, selection, layout, history and world are
    // restored exactly; play-side world changes disappear.
    check(core.stop(world), "stop play mode");
    check(!core.playing() && core.mode() == EditorMode::Edit, "edit mode resumed");
    check(core.scene().size() == 2u && core.node(hero) != nullptr &&
              core.node(prop) != nullptr,
          "stop restores scene nodes");
    check(core.node(hero)->name == "hero" &&
              nearVec(core.node(hero)->transform.position, Vec3(1.0f, 1.0f, 0.0f)),
          "stop restores edited transform, not play changes");
    check(core.selection().size() == 1u && core.selection()[0] == hero &&
              core.activeNode() == hero,
          "stop restores selection");
    check(core.layout() == layoutBefore, "stop keeps layout");
    check(core.commands().undoCount() == undoBeforePlay &&
              core.commands().redoCount() == 0u,
          "stop keeps undo stack");
    check(world.aliveCount() == 2u, "stop resyncs world");
    if (heroEntity.valid()) {
        check(near(world.localPosition(heroEntity).x, 1.0f, 1e-4f),
              "stop restores world transform");
    }
    check(core.undo(), "undo works after play");
    const SceneNode *heroAfterUndo = core.node(hero);
    check(heroAfterUndo != nullptr &&
              nearVec(heroAfterUndo->transform.position, Vec3(0.0f, 1.0f, 0.0f)),
          "undo after play reverts pre-play edit");
    check(core.redo() && core.node(hero) != nullptr &&
              nearVec(core.node(hero)->transform.position, Vec3(1.0f, 1.0f, 0.0f)),
          "redo after play restores edited transform");
    check(!core.lastScriptError().set, "stop clears script error");
    (void)messageBefore;

    // Play with a missing script fails cleanly and stays in edit.
    EditorCore badScript;
    const NodeId badNode = badScript.createNode("bad", kNoNode, renderer::MeshId::Box,
                                                Vec3(0.0f, 0.0f, 0.0f),
                                                Vec3(1.0f, 1.0f, 1.0f));
    check(badNode != kNoNode, "bad script node");
    world.clear();
    error.clear();
    check(!badScript.play(world, join(dir, "missing.apexscript").c_str(), nullptr,
                          nullptr, &error),
          "play missing script fails");
    check(!badScript.playing() && error.set && error.message[0] != '\0',
          "missing script stays edit with error");
    check(world.aliveCount() == 1u, "failed play resyncs edit world");

    // Static play without script works and stop restores.
    EditorCore staticCore;
    check(staticCore.createNode("static") != kNoNode, "static node");
    staticCore.setScriptPath("");
    world.clear();
    check(staticCore.play(world, "", nullptr, nullptr, &error), "static play");
    check(staticCore.playing() && !staticCore.scriptLoaded(), "static play active");
    check(staticCore.tickPlay(world, dt, &error), "static play tick");
    check(staticCore.stop(world) && world.aliveCount() == 1u, "static play stop");

    removeTempDir(dir, {"game.apexscript"});
}

// --------------------------------------------------------- scene hot reload

void testSceneHotReload()
{
    std::string dir;
    if (!makeTempDir(".apex_editor_check", dir)) {
        check(false, "scene reload temp dir");
        return;
    }
    const std::string scenePath = join(dir, "live.apex");

    // Build a first file on disk.
    {
        memory::ArenaAllocator arena(4u * 1024u * 1024u);
        World world;
        check(world.init(arena, 64), "scene reload world init");
        const Entity first = world.spawnEntity(renderer::MeshId::Box, Vec3(1.0f, 2.0f, 3.0f),
                                               Vec3(1.0f, 1.0f, 1.0f));
        world.setName(first, "first");
        check(scene::saveSceneText(world, scenePath.c_str(), "live"), "write live scene v1");
    }
    EditorCore core;
    scene::SceneError error;
    check(core.loadSceneFile(scenePath.c_str(), &error), "load watched scene");
    check(core.scene().size() == 1u, "watched scene loaded");
    const NodeId firstId = core.scene().nodes()[0].id;
    check(core.renameNode(firstId, "edited"), "edit watched scene");
    check(core.pollSceneHotReload(&error) == EditorCore::SceneReload::Unchanged,
          "scene hot reload unchanged");
    check(core.node(firstId) != nullptr && core.node(firstId)->name == "edited",
          "edit kept before external change");

    // External rewrite: file now has two named entities.
    {
        memory::ArenaAllocator arena(4u * 1024u * 1024u);
        World world;
        check(world.init(arena, 64), "scene reload world2 init");
        const Entity a = world.spawnEntity(renderer::MeshId::Box, Vec3(0.0f, 0.0f, 0.0f),
                                           Vec3(1.0f, 1.0f, 1.0f));
        world.setName(a, "ground");
        const Entity b = world.spawnEntity(renderer::MeshId::Sphere, Vec3(0.0f, 2.0f, 0.0f),
                                           Vec3(1.0f, 1.0f, 1.0f));
        world.setName(b, "ball");
        check(world.setParent(b, a), "scene reload parent");
        check(scene::saveSceneText(world, scenePath.c_str(), "live"), "write live scene v2");
    }
    error = scene::SceneError{};
    check(core.pollSceneHotReload(&error) == EditorCore::SceneReload::Reloaded && error.column == 0u,
          "scene hot reload reloaded");
    check(core.scene().size() == 2u && contains(core.lastMessage(), "hot reload"),
          "scene hot reload applied");
    bool foundGround = false;
    bool foundBall = false;
    for (const SceneNode &node : core.scene().nodes()) {
        if (node.name == "ground") {
            foundGround = true;
        }
        if (node.name == "ball") {
            foundBall = true;
            check(node.parent != kNoNode, "scene hot reload keeps parent");
        }
    }
    check(foundGround && foundBall, "scene hot reload names");
    check(core.commands().undoCount() >= 2u, "scene hot reload is a command");
    check(core.pollSceneHotReload(&error) == EditorCore::SceneReload::Unchanged,
          "scene hot reload unchanged after apply");
    check(core.undo(), "scene hot reload undo");
    check(core.scene().size() == 1u && core.scene().nodes()[0].name == "edited",
          "scene hot reload undo restores edited scene");
    check(core.redo() && core.scene().size() == 2u, "scene hot reload redo");

    // Broken external file keeps the old scene and reports the line.
    check(writeFile(scenePath, "scene \"bad\" version 2\nentity 1 \"broken\" parent 0\n  transform position nope\n"),
          "write broken scene");
    error = scene::SceneError{};
    check(core.pollSceneHotReload(&error) == EditorCore::SceneReload::Failed,
          "scene hot reload rejects broken file");
    check(error.line > 0u && error.message[0] != '\0', "scene hot reload error localized");
    check(core.scene().size() == 2u, "broken scene keeps previous editor scene");
    check(core.pollSceneHotReload(&error) == EditorCore::SceneReload::Unchanged,
          "broken scene remembered");

    // A fixed file reloads again.
    check(writeFile(scenePath, "scene \"fixed\" version 2\nentity 1 \"ground\" parent 0\n"
                               "  transform position 0 0 0 rotation 0 0 0 1 scale 4 1 4\n"
                               "  mesh quad material grass color 0.5 0.7 0.4 roughness 0.6 metallic 0 emissive 0 0 0\n"),
          "write fixed scene");
    error = scene::SceneError{};
    check(core.pollSceneHotReload(&error) == EditorCore::SceneReload::Reloaded,
          "scene hot reload after fix");
    check(core.scene().size() == 1u, "fixed scene reloaded");
    if (core.scene().size() == 1u) {
        check(core.scene().nodes()[0].name == "ground" &&
                  core.scene().nodes()[0].render.mesh == renderer::MeshId::Quad &&
                  core.scene().nodes()[0].render.texture == renderer::TextureId::Grass,
              "fixed scene content");
    }

    // Scene hot reload is unavailable while playing.
    memory::ArenaAllocator arena(4u * 1024u * 1024u);
    World world;
    check(world.init(arena, 64), "scene reload play world");
    core.setScriptPath("");
    script::ScriptError playError;
    check(core.play(world, nullptr, nullptr, nullptr, &playError),
          "play before scene reload poll");
    check(core.pollSceneHotReload(&error) == EditorCore::SceneReload::Failed &&
              error.message[0] != '\0',
          "scene hot reload blocked while playing");
    check(core.stop(world), "stop after scene reload poll");

    // Saving the watched scene updates the watch hash (no self-reload).
    check(core.saveSceneFile(scenePath.c_str(), "fixed", &error), "save watched scene");
    check(core.pollSceneHotReload(&error) == EditorCore::SceneReload::Unchanged,
          "own save does not trigger reload");

    removeTempDir(dir, {"live.apex"});
}

// ------------------------------------------------------- code panel + animation

void testCodePanel()
{
    std::string dir;
    if (!makeTempDir(".apex_editor_check", dir)) {
        check(false, "code temp dir");
        return;
    }
    const std::string cppPath = join(dir, "main.cpp");
    const char *source = "int main() {\n    return 0;\n}\n";
    check(writeFile(cppPath, source), "code write file");

    CodeBuffer buffer;
    check(buffer.loadFile(cppPath.c_str()), "code load file");
    check(buffer.text() == source, "code text loaded");
    check(buffer.language() == CodeBuffer::Language::Cpp, "code language cpp");
    check(!buffer.dirty() && !buffer.hasSelection(), "code clean after load");
    check(CodeBuffer::languageForPath("scene.apex") == CodeBuffer::Language::ApexScene &&
              CodeBuffer::languageForPath("game.apexscript") == CodeBuffer::Language::ApexScript,
          "code language detection");
    std::vector<u8> kinds;
    CodeBuffer::classifyLine(CodeBuffer::Language::Cpp, "int main() { // hi", kinds);
    check(kinds.size() == 18u && kinds[0] == 1u && kinds[17] == 3u,
          "code colors keyword and comment");
    CodeBuffer::classifyLine(CodeBuffer::Language::Cpp, "#include <cmath>", kinds);
    check(kinds.size() == 16u && kinds[0] == 5u, "code colors preprocessor");
    CodeBuffer::classifyLine(CodeBuffer::Language::Cpp, "float x = 1.5f;", kinds);
    check(kinds.size() == 15u && kinds[0] == 1u && kinds[10] == 4u, "code colors number");
    CodeBuffer::classifyLine(CodeBuffer::Language::ApexScene, "entity 1 \"a\" parent 0", kinds);
    check(kinds.size() == 21u && kinds[0] == 1u && kinds[9] == 2u, "code colors scene string");
    CodeBuffer::classifyLine(CodeBuffer::Language::ApexScript, "let x = 1;", kinds);
    check(kinds.size() == 10u && kinds[0] == 1u && kinds[8] == 4u, "code colors script keyword and number");

    // Editing, selection, undo and redo.
    const std::string original = buffer.text();
    buffer.setCursor(buffer.text().size());
    check(buffer.insert('x') && buffer.dirty(), "code insert marks dirty");
    buffer.selectAll();
    check(buffer.hasSelection() && buffer.selectionStart() == 0u, "code select all");
    check(buffer.insertText("let x = 1;"), "code replaces selection");
    check(buffer.text() == "let x = 1;", "code replaced text");
    buffer.setCursor(buffer.text().size());
    check(buffer.insert('\n') && buffer.insertText("// end"), "code multi line edit");
    check(buffer.text() == "let x = 1;\n// end", "code line edit text");
    check(buffer.undo() && buffer.text() == "let x = 1;\n", "code undo last edit");
    check(buffer.undo() && buffer.text() == "let x = 1;", "code undo newline");
    check(buffer.undo() && buffer.text() == original + "x",
          "code undo selection replace");
    check(buffer.undo() && buffer.text() == original, "code undo back to loaded text");
    check(!buffer.canUndo(), "code history exhausted");
    check(buffer.redo() && buffer.text() == original + "x", "code redo insert");
    buffer.selectAll();
    check(buffer.backspace() && buffer.text().empty(), "code backspace deletes selection");
    check(buffer.undo() && buffer.text() == original + "x", "code undo delete selection");

    // Line and column navigation.
    buffer.setDocument("notes.txt", "ab\ncde\n");
    check(buffer.language() == CodeBuffer::Language::Plain, "code plain language");
    check(buffer.lineCount() == 3u, "code line count");
    check(buffer.lineStart(1u) == 3u && buffer.lineLength(1u) == 3u &&
              buffer.positionAt(1u, 2u) == 5u,
          "code line geometry");
    u32 line = 0;
    u32 col = 0;
    buffer.lineCol(5u, line, col);
    check(line == 1u && col == 2u, "code line col");
    buffer.setCursor(1u);
    check(buffer.moveVertical(1, false) && buffer.cursor() == 4u, "code move down keeps column");
    check(buffer.moveLineEnd(false) && buffer.cursor() == 6u, "code move line end");
    check(buffer.moveLineHome(false) && buffer.cursor() == 3u, "code move line home");
    check(buffer.moveHorizontal(-1, true) && buffer.hasSelection() &&
              buffer.selectionStart() == 2u && buffer.selectionEnd() == 3u,
          "code shift selection");

    // Save and dirty flag.
    buffer.setDocument(cppPath.c_str(), "int value = 2;\n");
    check(buffer.insert('!'), "code insert at start");
    check(buffer.dirty(), "code modified flag");
    check(buffer.saveFile() && !buffer.dirty(), "code save clears modified");
    std::string saved;
    check(readFile(cppPath, saved) && saved == buffer.text(), "code saved file content");

    // EditorCore: file tabs, rescan, F5 build and error output.
    EditorCore core;
    check(core.openCodeFile(cppPath.c_str()), "core open code file");
    check(core.codeFileCount() == 1u && core.activeCodeFile() != nullptr, "core code tab");
    CodeBuffer *active = core.activeCodeFile();
    active->insertText("// build test\n");
    check(active->dirty(), "core code dirty");
    core.setBuildCommand("echo build ok");
    check(core.buildActiveCode(), "core build success");
    check(core.lastBuildOk() && core.lastBuildExit() == 0 &&
              contains(core.lastBuildOutput(), "build ok"),
          "core build output");
    check(readFile(cppPath, saved) && contains(saved, "// build test"),
          "core build saves dirty code file");
    check(!active->dirty(), "core build clears code dirty");
    core.scanCodeFiles(dir.c_str(), 4u);
    check(core.codeFileCount() == 1u, "core scan does not duplicate open file");
    core.setBuildCommand("");
    check(!core.buildActiveCode() && !core.lastBuildOk(), "core build without command fails");

    // Creating a C++ file from the Code panel: writes the starter template,
    // opens a C++ tab, refuses to overwrite and reports the language name.
    EditorCore creator;
    const std::string newCpp = join(dir, "nouveau.cpp");
    const char *newSource = "int main() { return 0; }\n";
    check(creator.createCodeFile(newCpp.c_str(), newSource), "core create cpp file");
    check(creator.codeFileCount() == 1u && creator.activeCodeFile() != nullptr &&
              creator.activeCodeFile()->language() == CodeBuffer::Language::Cpp &&
              creator.activeCodeFile()->text() == newSource,
          "core created cpp tab and language");
    std::string newSaved;
    check(readFile(newCpp, newSaved) && newSaved == newSource, "core created cpp on disk");
    check(!creator.createCodeFile(newCpp.c_str(), newSource), "core create cpp refuses overwrite");
    check(std::strcmp(CodeBuffer::languageName(CodeBuffer::Language::Cpp), "C++") == 0,
          "code language name cpp");

    removeTempDir(dir, {"main.cpp", "nouveau.cpp"});
}

void testAnimationPanel()
{
    std::string dir;
    if (!makeTempDir(".apex_editor_check", dir)) {
        check(false, "anim temp dir");
        return;
    }
    EditorCore core;
    const NodeId node = core.createNode("hero", kNoNode, renderer::MeshId::Box,
                                        Vec3(0.0f, 0.0f, 0.0f), Vec3(1.0f));
    core.select(node);
    check(core.addAnimationClip(node, "Walk", 2.0f, true), "anim add clip");
    check(core.addAnimationClip(node, "Idle", 1.0f, false), "anim add second clip");
    check(!core.addAnimationClip(node, "Third", 1.0f, true), "anim clip limit enforced");
    check(core.node(node)->hasAnimation && core.node(node)->animation.clipCount == 2u &&
              contains(core.node(node)->animation.clips[0].name, "Walk"),
          "anim clips stored");
    check(!core.addAnimationClip(99999u, "bad", 1.0f, true), "anim clip missing node rejected");

    scene::TransformComponent a = core.node(node)->transform;
    scene::TransformComponent b = a;
    b.position = Vec3(2.0f, 0.0f, 0.0f);
    b.rotation = Vec3(0.0f, 1.0f, 0.0f);
    b.scale = Vec3(2.0f, 2.0f, 2.0f);
    check(core.addAnimationKey(node, 0, 1.0f, b), "anim add key late");
    check(core.addAnimationKey(node, 0, 0.0f, a), "anim add key early");
    check(!core.addAnimationKey(node, 0, -1.0f, a), "anim negative key time rejected");
    {
        const scene::AnimationClip &clip = core.node(node)->animation.clips[0];
        check(clip.keyCount == 2u && near(clip.keys[0].time, 0.0f) &&
                  near(clip.keys[1].time, 1.0f),
              "anim keys sorted by time");
        scene::TransformComponent mid;
        check(sampleAnimationClip(clip, 0.5f, mid) && near(mid.position.x, 1.0f, 1e-3f) &&
                  near(mid.scale.x, 1.5f, 1e-3f),
              "anim sample interpolates position and scale");
        scene::TransformComponent wrapped;
        check(sampleAnimationClip(clip, 2.5f, wrapped) &&
                  near(wrapped.position.x, 1.0f, 1e-3f),
              "anim loop wraps time");
    }
    check(core.addAnimationKey(node, 0, 2.0f, b), "anim add third key");
    for (u32 k = 3u; k < scene::kMaxAnimationKeys + 1u; ++k) {
        (void)core.addAnimationKey(node, 0, 2.0f + static_cast<f32>(k) * 0.05f, b);
    }
    check(core.node(node)->animation.clips[0].keyCount == scene::kMaxAnimationKeys,
          "anim key limit enforced");
    while (core.node(node)->animation.clips[0].keyCount > 2u) {
        check(core.removeAnimationKey(node, 0, core.node(node)->animation.clips[0].keyCount - 1u),
              "anim trim key");
    }

    // Move key, undo and redo through the command stack.
    check(core.moveAnimationKey(node, 0, 1, 1.5f), "anim move key");
    check(near(core.node(node)->animation.clips[0].keys[1].time, 1.5f, 1e-4f),
          "anim moved key time");
    check(core.undo() && near(core.node(node)->animation.clips[0].keys[1].time, 1.0f, 1e-4f),
          "anim move undo");
    check(core.redo() && near(core.node(node)->animation.clips[0].keys[1].time, 1.5f, 1e-4f),
          "anim move redo");
    check(core.removeAnimationKey(node, 0, 0), "anim remove key");
    check(core.node(node)->animation.clips[0].keyCount == 1u, "anim key removed");
    check(core.undo() && core.node(node)->animation.clips[0].keyCount == 2u, "anim remove key undo");
    check(core.setAnimationClipLoop(node, 0, false), "anim loop off");
    check(!core.node(node)->animation.clips[0].loop &&
              !core.setAnimationClipLoop(node, 0, false),
          "anim loop state stored");
    check(core.setAnimationClipLoop(node, 0, true), "anim loop on");
    check(core.setAnimationClipLoop(node, 0, false), "anim loop off for preview");
    check(core.setAnimationClipLoop(node, 0, true), "anim loop on again");

    // Preview samples the node transform, ticks without dirtying, and stop
    // restores the edit transform.
    const scene::TransformComponent editPose = core.node(node)->transform;
    const bool dirtyBeforePreview = core.dirty();
    check(core.startAnimationPreview(node, 0), "anim preview start");
    check(core.animationPreviewActive() && core.animationPreviewPlaying(),
          "anim preview active");
    check(core.tickAnimationPreview(0.75f), "anim preview tick");
    check(near(core.node(node)->transform.position.x, 1.0f, 1e-3f),
          "anim preview samples transform");
    check(core.dirty() == dirtyBeforePreview, "anim preview does not change dirty flag");
    check(core.setAnimationPreviewPlaying(false) && !core.tickAnimationPreview(0.1f),
          "anim preview pause stops ticks");
    check(core.setAnimationPreviewTime(1.5f), "anim preview scrub");
    check(near(core.node(node)->transform.position.x, 2.0f, 1e-3f),
          "anim preview scrub transform");
    check(core.stopAnimationPreview() && !core.animationPreviewActive(),
          "anim preview stop");
    check(nearVec(core.node(node)->transform.position, editPose.position) &&
              nearVec(core.node(node)->transform.scale, editPose.scale),
          "anim preview restores edit transform");

    // Preview with a World: the synced entity follows the sampled pose.
    memory::ArenaAllocator arena(16u * 1024u * 1024u);
    World world;
    check(world.init(arena, 64), "anim world init");
    core.syncWorld(world);
    Entity heroEntity = Entity::invalid();
    for (u32 i = 0; i < world.count(); ++i) {
        if (world.isAlive(i) && std::strcmp(world.nameAt(i), "hero") == 0) {
            heroEntity = world.entityAt(i);
        }
    }
    check(heroEntity.valid(), "anim world hero");
    if (heroEntity.valid()) {
        check(core.startAnimationPreview(node, 0), "anim world preview start");
        check(core.setAnimationPreviewTime(1.5f, &world), "anim world preview scrub");
        check(near(world.localPosition(heroEntity).x, 2.0f, 1e-3f),
              "anim preview updates synced world entity");
        check(core.stopAnimationPreview(), "anim world preview stop");
        core.syncWorld(world);
        check(near(world.localPosition(heroEntity).x, 0.0f, 1e-4f),
              "anim preview stop restores world entity");
    }

    // Scene file round trip keeps clips and keys; binary path strips the bit.
    const std::string scenePath = join(dir, "animated.apex");
    scene::SceneError error;
    check(core.saveSceneFile(scenePath.c_str(), "animated", &error), "anim save scene");
    std::string text;
    check(readFile(scenePath, text), "anim scene readable");
    check(contains(text, "animation clip \"Walk\" duration 2 loop 1"),
          "anim scene clip line");
    check(contains(text, "key 1.5 position 2 0 0"), "anim scene key line");
    EditorCore loaded;
    check(loaded.loadSceneFile(scenePath.c_str(), &error), "anim load scene");
    bool foundHero = false;
    for (const SceneNode &n : loaded.scene().nodes()) {
        if (n.name != "hero") {
            continue;
        }
        foundHero = true;
        check(n.hasAnimation && n.animation.clipCount == 2u &&
                  n.animation.clips[0].keyCount == 2u &&
                  std::strcmp(n.animation.clips[0].name, "Walk") == 0 &&
                  near(n.animation.clips[0].keys[1].time, 1.5f, 1e-3f) &&
                  near(n.animation.clips[0].keys[1].transform.position.x, 2.0f, 1e-3f),
              "anim scene round-trip clips and keys");
    }
    check(foundHero, "anim scene round-trip hero");
    check(!loaded.undo(), "anim loaded undo empty no-op");
    check(core.removeAnimationClip(node, 0), "anim remove clip");
    check(core.node(node)->animation.clipCount == 1u &&
              contains(core.node(node)->animation.clips[0].name, "Idle"),
          "anim clip removed");
    check(core.undo() && core.node(node)->animation.clipCount == 2u &&
              std::strcmp(core.node(node)->animation.clips[0].name, "Walk") == 0,
          "anim remove clip undo");
    check(core.node(node)->hasAnimation, "anim component present");
    check(core.removeAnimationClip(node, 0) && core.removeAnimationClip(node, 0) &&
              !core.node(node)->hasAnimation,
          "anim component cleared when last clip removed");

    removeTempDir(dir, {"animated.apex"});
}

void testAssets()
{
    std::string dir;
    if (!makeTempDir(".apex_editor_asset_check", dir)) {
        check(false, "asset temp dir");
        return;
    }
    std::string assetsDir;
    if (!makeTempDir(join(dir, "assets").c_str(), assetsDir)) {
        check(false, "asset temp assets dir");
        return;
    }
    const char *modelGltf = R"JSON({
  "asset": {"version": "2.0"},
  "buffers": [{"uri": "model.bin", "byteLength": 66}],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0, "byteLength": 36},
    {"buffer": 0, "byteOffset": 36, "byteLength": 24},
    {"buffer": 0, "byteOffset": 60, "byteLength": 6}
  ],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"},
    {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC2"},
    {"bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR"}
  ],
  "materials": [{"name": "Mat", "pbrMetallicRoughness": {"baseColorFactor": [0.8, 0.4, 0.2, 1.0], "metallicFactor": 0.25, "roughnessFactor": 0.75}}],
  "meshes": [{"name": "Tri", "primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_0": 1}, "indices": 2, "material": 0}]}],
  "nodes": [{"name": "Tri", "mesh": 0}],
  "scenes": [{"nodes": [0]}]
})JSON";
    const std::string binPath = join(assetsDir, "model.bin");
    std::vector<u8> bin;
    const f32 positions[9] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    const f32 uvs[6] = {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f};
    const u16 indices[3] = {0u, 1u, 2u};
    for (f32 value : positions) {
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        for (u32 b = 0; b < 4u; ++b) {
            bin.push_back(static_cast<u8>((bits >> (b * 8u)) & 0xFFu));
        }
    }
    for (f32 value : uvs) {
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        for (u32 b = 0; b < 4u; ++b) {
            bin.push_back(static_cast<u8>((bits >> (b * 8u)) & 0xFFu));
        }
    }
    for (u16 value : indices) {
        bin.push_back(static_cast<u8>(value & 0xFFu));
        bin.push_back(static_cast<u8>((value >> 8) & 0xFFu));
    }
    bool binWritten = false;
    {
        std::FILE *file = std::fopen(binPath.c_str(), "wb");
        if (file != nullptr) {
            binWritten = std::fwrite(bin.data(), 1, bin.size(), file) == bin.size();
            std::fclose(file);
        }
    }
    check(binWritten, "asset fixture model.bin written");
    check(writeFile(join(assetsDir, "good.gltf"), modelGltf), "asset fixture good.gltf");
    check(writeFile(join(assetsDir, "alt.gltf"), modelGltf), "asset fixture alt.gltf");
    check(writeFile(join(assetsDir, "bad.png"), "not a png"), "asset fixture bad.png");

    EditorCore core;
    check(!core.openProject(join(dir, "missing").c_str(), "assets"),
          "open missing project fails");
    check(core.openProject(dir.c_str(), "assets"), "open project with assets");
    check(core.assetSourceDir() == assetsDir, "project asset folder resolved");
    check(core.assetCacheDir() == join(dir, ".apex-cache"), "project cache folder resolved");
    check(core.assetCount() == 3u, "project scan finds three assets");
    auto findAsset = [&core](const char *relative) -> i32 {
        for (u32 i = 0; i < core.assetCount(); ++i) {
            const assets::ScannedAsset *asset = core.asset(i);
            if (asset != nullptr && asset->relative == relative) {
                return static_cast<i32>(i);
            }
        }
        return -1;
    };
    const i32 altIndex = findAsset("alt.gltf");
    const i32 badIndex = findAsset("bad.png");
    const i32 goodIndex = findAsset("good.gltf");
    check(altIndex >= 0 && badIndex >= 0 && goodIndex >= 0, "scan finds all asset types");
    if (goodIndex >= 0 && badIndex >= 0) {
        const assets::ScannedAsset *good = core.asset(static_cast<u32>(goodIndex));
        const assets::ScannedAsset *bad = core.asset(static_cast<u32>(badIndex));
        check(good != nullptr && good->kind == assets::AssetKind::Model &&
                  good->state == assets::CookedState::NotCooked,
              "scan reports model uncooked");
        check(bad != nullptr && bad->kind == assets::AssetKind::Texture &&
                  bad->state == assets::CookedState::NotCooked,
              "scan reports texture uncooked");
    }

    check(core.cookAsset(static_cast<u32>(goodIndex)), "cook selected model asset");
    check(core.lastAssetOk() && core.lastAssetError().empty() &&
              core.lastCookedCount() == 1u && core.lastFailedCount() == 0u,
          "single cook reports success");
    const i32 goodCookedIndex = findAsset("good.gltf");
    const assets::ScannedAsset *goodAsset =
        goodCookedIndex >= 0 ? core.asset(static_cast<u32>(goodCookedIndex)) : nullptr;
    check(goodAsset != nullptr && goodAsset->state == assets::CookedState::Cooked &&
              assets::fileExists(goodAsset->product.c_str()) &&
              assets::lowerExtension(goodAsset->product.c_str()) == ".apxb",
          "cooked model product exists and state updates");
    const std::string goodProduct = goodAsset != nullptr ? goodAsset->product : "";

    check(!core.cookAllAssets(), "folder cook reports broken asset");
    check(core.lastCookedCount() == 1u && core.lastFailedCount() == 1u &&
              !core.lastAssetOk(), "folder cook counts cooked and failed assets");
    check(contains(core.lastAssetError(), "bad.png") &&
              core.lastAssetError().size() > 4u,
          "folder cook exposes failure message");
    const i32 altCookedIndex = findAsset("alt.gltf");
    const assets::ScannedAsset *altAsset =
        altCookedIndex >= 0 ? core.asset(static_cast<u32>(altCookedIndex)) : nullptr;
    const assets::ScannedAsset *badAsset =
        badIndex >= 0 ? core.asset(static_cast<u32>(badIndex)) : nullptr;
    check(altAsset != nullptr && altAsset->state == assets::CookedState::Cooked,
          "second model cooked by folder cook");
    check(badAsset != nullptr && badAsset->state != assets::CookedState::Cooked,
          "broken texture not reported cooked");
    const std::string altProduct = altAsset != nullptr ? altAsset->product : "";
    check(core.cookAsset(static_cast<u32>(findAsset("good.gltf"))) &&
              core.lastCookedCount() == 1u,
          "recook unchanged model succeeds as up to date");
    check(core.refreshAssets() && core.assetCount() == 3u, "refresh rescans assets");

    // Place, undo, redo.
    const NodeId placed = core.placeModelAsset(goodProduct.c_str());
    check(placed != kNoNode && core.scene().size() == 1u, "place model creates node");
    check(core.activeNode() == placed && core.selection().size() == 1u &&
              core.selection()[0] == placed,
          "placed model is selected");
    const SceneNode *node = core.node(placed);
    check(node != nullptr && node->hasRender &&
              std::strcmp(node->render.assetPath, goodProduct.c_str()) == 0 &&
              node->render.assetToken == 0u && node->name == "good",
          "placed node carries asset reference");
    check(core.dirty(), "place marks scene dirty");
    check(core.commands().undoCount() >= 1u &&
              std::strcmp(core.commands().undoName(), "Placer un modele") == 0,
          "place command named in history");
    check(core.placeModelAsset("not_a_model.png") == kNoNode &&
              core.placeModelAsset("") == kNoNode,
          "place rejects non model asset");
    check(core.undo() && core.scene().size() == 0u && core.selection().empty(),
          "undo place removes node and selection");
    check(core.redo() && core.scene().size() == 1u &&
              core.scene().nodes()[0].id == placed &&
              std::strcmp(core.scene().nodes()[0].render.assetPath, goodProduct.c_str()) == 0,
          "redo place restores node with asset reference");

    // Replace the asset of the existing node, undo and redo.
    check(core.replaceNodeAsset(placed, altProduct.c_str()), "replace node asset");
    check(core.node(placed) != nullptr &&
              std::strcmp(core.node(placed)->render.assetPath, altProduct.c_str()) == 0,
          "replaced asset path updated");
    check(core.commands().undoName() != nullptr &&
              std::strcmp(core.commands().undoName(), "Remplacer asset") == 0,
          "replace command named in history");
    check(core.undo() &&
              std::strcmp(core.node(placed)->render.assetPath, goodProduct.c_str()) == 0,
          "undo replace restores previous asset");
    check(core.redo() &&
              std::strcmp(core.node(placed)->render.assetPath, altProduct.c_str()) == 0,
          "redo replace applies new asset");
    check(!core.replaceNodeAsset(placed, "bad.png") &&
              !core.replaceNodeAsset(placed, ""),
          "replace rejects invalid path");
    check(!core.replaceNodeAsset(kNoNode, altProduct.c_str()), "replace rejects missing node");

    // Save and reload the scene with the asset reference.
    const std::string scenePath = join(dir, "asset_scene.apex");
    scene::SceneError error;
    check(core.saveSceneFile(scenePath.c_str(), "asset scene", &error),
          "save scene with asset reference");
    std::string savedText;
    check(readFile(scenePath, savedText), "saved asset scene readable");
    check(contains(savedText, "asset \"") && contains(savedText, altProduct.c_str()),
          "saved scene text contains asset path");
    EditorCore loaded;
    check(loaded.loadSceneFile(scenePath.c_str(), &error), "reload scene with asset");
    check(loaded.scene().size() == 1u, "reloaded scene has one node");
    if (loaded.scene().size() == 1u) {
        const SceneNode &reloaded = loaded.scene().nodes()[0];
        check(reloaded.id == placed && reloaded.name == "good" && reloaded.hasRender &&
                  std::strcmp(reloaded.render.assetPath, altProduct.c_str()) == 0,
              "reloaded node keeps asset reference");
    }
    memory::ArenaAllocator arena(4u * 1024u * 1024u);
    World world;
    check(world.init(arena, 32u), "asset world init");
    loaded.syncWorld(world);
    bool worldAssetFound = false;
    for (u32 slot = 0u; slot < world.count(); ++slot) {
        if (world.isAlive(slot) && std::strcmp(world.assetPathAt(slot), altProduct.c_str()) == 0) {
            worldAssetFound = true;
        }
    }
    check(worldAssetFound, "synced world carries asset reference");

    check(loaded.openProject(dir.c_str(), "assets") && loaded.assetCount() == 3u,
          "reloaded project rescans assets");
    EditorCore emptyCore;
    check(!emptyCore.cookAsset(0u) && !emptyCore.lastAssetError().empty(),
          "cook without project reports error");

    removeTempDir(join(dir, "assets"),
                  {"model.bin", "good.gltf", "alt.gltf", "bad.png"});
    removeTempDir(join(dir, ".apex-cache"),
                  {"alt.apxb", "good.apxb", "bad.apxt", "manifest.txt"});
    removeTempDir(dir, {"asset_scene.apex"});
}

void testRigAnimation()
{
    std::string dir;
    if (!makeTempDir(".apex_editor_rig_check", dir)) {
        check(false, "rig temp dir");
        return;
    }
    EditorCore core;
    const NodeId node = core.createNode("hero", kNoNode, renderer::MeshId::Box,
                                        Vec3(0.0f, 0.0f, 0.0f), Vec3(1.0f, 1.0f, 1.0f));
    check(node != kNoNode, "rig node created");
    check(core.replaceNodeAsset(node, "assets/runtime_character.apxb"),
          "rig node references cooked glTF model");
    const std::string rigPath = join(dir, "hero.apexrig");
    check(core.importRigForNode(node, rigPath.c_str()), "import rig from cooked glTF model");
    const SceneNode *imported = core.node(node);
    check(imported != nullptr && imported->hasRig &&
              imported->rig.skeleton.joints.size() == 7u && imported->rig.clips.size() == 2u,
          "rig skeleton and clips imported");
    if (imported == nullptr || !imported->hasRig || imported->rig.clips.size() < 2u) {
        removeTempDir(dir, {"hero.apexrig"});
        return;
    }
    check(std::strcmp(imported->rig.clips[0].name, "Idle") == 0 &&
              std::strcmp(imported->rig.clips[1].name, "Walk") == 0,
          "rig clip names imported");
    check(imported->rig.states.size() == 2u && imported->rig.transitions.size() == 1u &&
              std::strcmp(imported->rig.transitions[0].trigger, "walk") == 0,
          "default rig state machine built");
    check(core.commands().undoName() != nullptr &&
              std::strcmp(core.commands().undoName(), "Importer rig") == 0,
          "rig import is undoable");
    animation::RigAsset loadedRig;
    animation::RigError rigError;
    check(animation::loadRigAsset(rigPath.c_str(), loadedRig, &rigError),
          "rig asset file loads");
    check(animation::rigAssetsEqual(loadedRig, imported->rig), "rig asset file round-trip");

    // Format round-trip with clip event, any-state transition and state speed.
    animation::RigAsset custom = imported->rig;
    custom.clips[0].addEvent(0.25f, "footstep");
    custom.states[0].speed = 1.25f;
    custom.transitions[0].from = animation::kAnyState;
    custom.transitions[0].to = 1u;
    custom.transitions[0].duration = 0.35f;
    std::string rigText;
    check(animation::saveRigAssetText(custom, rigText), "rig text serialize");
    check(contains(rigText, "event 0.25 \"footstep\"") &&
              contains(rigText, "transition any 1 duration 0.3") &&
              contains(rigText, "trigger \"walk\""),
          "rig text contains event and transition");
    animation::RigAsset parsed;
    check(animation::parseRigAssetText(rigText.c_str(), rigText.size(), parsed, &rigError),
          "rig text parse");
    check(animation::rigAssetsEqual(custom, parsed),
          "rig text round-trip with event and machine");
    check(!animation::parseRigAssetText("apexrig 1\nskeleton \"x\"\n", 24, parsed, &rigError),
          "rig rejects empty skeleton");

    // Key value edit, move, add, remove with undo/redo.
    const u32 clip = 1u;
    const u32 track = 0u;
    const animation::Track &sourceTrack = imported->rig.clips[clip].tracks[track];
    const u32 keyCountBefore = static_cast<u32>(sourceTrack.times.size());
    const f32 originalTime = sourceTrack.times[0];
    const u32 comps = sourceTrack.path == animation::TrackPath::Rotation ? 4u : 3u;
    f32 values[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (u32 c = 0u; c < comps; ++c) {
        values[c] = sourceTrack.values[c];
    }
    const f32 originalValue = values[0];
    values[0] += 0.25f;
    check(core.setRigKeyValue(node, clip, track, 0u, values, comps), "rig edit key value");
    check(core.node(node)->rig.clips[clip].tracks[track].values[0] == values[0],
          "rig key value updated");
    check(core.commands().undoName() != nullptr &&
              std::strcmp(core.commands().undoName(), "Valeur cle") == 0,
          "key edit command recorded");
    check(core.undo() && core.node(node)->rig.clips[clip].tracks[track].values[0] == originalValue,
          "undo key value");
    check(core.redo() && core.node(node)->rig.clips[clip].tracks[track].values[0] == values[0],
          "redo key value");
    const f32 movedTime = originalTime + 0.15f;
    check(core.moveRigKey(node, clip, track, 0u, movedTime), "rig move key time");
    check(near(core.node(node)->rig.clips[clip].tracks[track].times[0], movedTime, 1e-4f),
          "rig key time moved");
    check(core.undo() &&
              near(core.node(node)->rig.clips[clip].tracks[track].times[0], originalTime, 1e-4f),
          "undo move key");
    check(core.redo() &&
              near(core.node(node)->rig.clips[clip].tracks[track].times[0], movedTime, 1e-4f),
          "redo move key");
    f32 addedValues[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (u32 c = 0u; c < comps; ++c) {
        addedValues[c] = values[c];
    }
    addedValues[0] += 0.1f;
    check(core.addRigKey(node, clip, track, 0.9f, addedValues, comps), "rig add key");
    check(core.node(node)->rig.clips[clip].tracks[track].times.size() == keyCountBefore + 1u,
          "rig key added");
    check(core.commands().undoName() != nullptr &&
              std::strcmp(core.commands().undoName(), "Ajouter cle") == 0,
          "add key command recorded");
    check(core.undo() &&
              core.node(node)->rig.clips[clip].tracks[track].times.size() == keyCountBefore,
          "undo add key");
    check(core.redo() &&
              core.node(node)->rig.clips[clip].tracks[track].times.size() == keyCountBefore + 1u,
          "redo add key");
    const u32 lastKey =
        static_cast<u32>(core.node(node)->rig.clips[clip].tracks[track].times.size()) - 1u;
    check(core.removeRigKey(node, clip, track, lastKey), "rig remove key");
    check(core.node(node)->rig.clips[clip].tracks[track].times.size() == keyCountBefore,
          "rig key removed");
    check(core.undo() &&
              core.node(node)->rig.clips[clip].tracks[track].times.size() == keyCountBefore + 1u,
          "undo remove key");
    check(core.redo() &&
              core.node(node)->rig.clips[clip].tracks[track].times.size() == keyCountBefore,
          "redo remove key");
    check(core.addRigTrack(node, clip, 0u, animation::TrackPath::Translation),
          "rig add track");
    const u32 addedTrack =
        static_cast<u32>(core.node(node)->rig.clips[clip].tracks.size()) - 1u;
    check(core.removeRigTrack(node, clip, addedTrack), "rig remove track");

    // State machine edits: state, transition, initial state, undo/redo.
    check(core.addRigState(node, "Run", 1u), "rig add state");
    check(core.node(node)->rig.states.size() == 3u, "rig state added");
    check(core.setRigState(node, 2u, "Run", 1u, true, 1.5f), "rig edit state");
    check(core.node(node)->rig.states[2].speed == 1.5f, "rig state speed updated");
    check(core.addRigTransition(node, 1u, 2u, 0.3f, "run"), "rig add transition");
    check(core.node(node)->rig.transitions.size() == 2u, "rig transition added");
    check(core.setRigTransition(node, 1u, 1u, 2u, 0.45f, "sprint"), "rig edit transition");
    check(std::strcmp(core.node(node)->rig.transitions[1].trigger, "sprint") == 0 &&
              near(core.node(node)->rig.transitions[1].duration, 0.45f, 1e-4f),
          "rig transition updated");
    check(core.setRigInitialState(node, 1u), "rig set initial state");
    check(core.node(node)->rig.initialState == 1u, "rig initial state updated");
    check(core.undo() && core.node(node)->rig.initialState == 0u, "undo initial state");
    check(core.redo() && core.node(node)->rig.initialState == 1u, "redo initial state");

    // Clip preview: pose changes, scene stays clean, stop restores edit pose.
    core.setDirty(false);
    const animation::RigAsset rigBeforePreview = core.node(node)->rig;
    const scene::TransformComponent transformBefore = core.node(node)->transform;
    check(core.startRigPreview(node, clip), "rig preview start");
    check(core.rigPreviewActive() && core.rigPreviewPlaying() &&
              core.rigPreviewPose() != nullptr &&
              core.rigPreviewPose()->joints.size() == 7u,
          "rig preview pose sampled");
    check(core.setRigPreviewPlaying(false), "rig preview pause");
    check(core.setRigPreviewTime(0.5f), "rig preview scrub first");
    const animation::Pose poseA = *core.rigPreviewPose();
    check(core.setRigPreviewTime(0.9f), "rig preview scrub second");
    const animation::Pose poseB = *core.rigPreviewPose();
    bool poseDiffers = false;
    for (usize j = 0u; j < poseA.joints.size() && j < poseB.joints.size(); ++j) {
        if (std::fabs(poseA.joints[j].rotation.x - poseB.joints[j].rotation.x) > 1e-4f ||
            std::fabs(poseA.joints[j].rotation.y - poseB.joints[j].rotation.y) > 1e-4f ||
            std::fabs(poseA.joints[j].rotation.z - poseB.joints[j].rotation.z) > 1e-4f ||
            std::fabs(poseA.joints[j].rotation.w - poseB.joints[j].rotation.w) > 1e-4f) {
            poseDiffers = true;
            break;
        }
    }
    check(poseDiffers, "rig preview pose changes with time");
    check(!core.dirty(), "rig preview does not dirty scene");
    check(animation::rigAssetsEqual(core.node(node)->rig, rigBeforePreview),
          "rig preview does not edit rig");
    check(core.stopRigPreview() && !core.rigPreviewActive() &&
              core.rigPreviewPose() == nullptr,
          "rig preview stop");
    check(animation::rigAssetsEqual(core.node(node)->rig, rigBeforePreview) &&
              core.node(node)->transform.position.x == transformBefore.position.x,
          "rig preview stop restores edit pose");

    // Machine preview: trigger a transition and reach the target state.
    check(core.startRigMachinePreview(node), "machine preview start");
    check(core.rigPreviewMachine() && core.rigPreviewState() == 1u,
          "machine preview initial state");
    check(core.triggerRigPreview("sprint"), "machine preview trigger");
    check(core.tickRigPreview(0.05f), "machine preview tick");
    check(core.rigPreviewTransitioning() && core.rigPreviewState() == 1u,
          "machine preview transition active");
    check(core.tickRigPreview(0.5f), "machine preview transition finish tick");
    check(!core.rigPreviewTransitioning() && core.rigPreviewState() == 2u,
          "machine preview transition reaches target");
    check(core.stopRigPreview(), "machine preview stop");

    // Scene save/reload with rig sidecar and explicit rig file round-trip.
    const std::string scenePath = join(dir, "rig_scene.apex");
    scene::SceneError error;
    check(core.saveSceneFile(scenePath.c_str(), "rig scene", &error), "rig save scene");
    std::string rigSidecar;
    check(readFile(scenePath + ".rig", rigSidecar), "rig sidecar written");
    check(contains(rigSidecar, "apexrigscene 1") && contains(rigSidecar, "node \"hero\"") &&
              contains(rigSidecar, "state \"Run\""),
          "rig sidecar content");
    EditorCore loaded;
    check(loaded.loadSceneFile(scenePath.c_str(), &error), "rig load scene");
    check(loaded.scene().size() == 1u, "rig loaded scene size");
    const SceneNode *loadedNode = loaded.scene().size() == 1u ? &loaded.scene().nodes()[0] : nullptr;
    check(loadedNode != nullptr && loadedNode->hasRig &&
              animation::rigAssetsEqual(loadedNode->rig, core.node(node)->rig),
          "rig sidecar restores rig and state machine");
    check(loadedNode != nullptr &&
              loadedNode->rig.clips[clip].tracks[track].times.size() == keyCountBefore,
          "rig loaded key edits preserved");
    const std::string savedRigPath = join(dir, "saved.apexrig");
    check(core.saveNodeRig(node, savedRigPath.c_str()), "save node rig file");
    EditorCore other;
    const NodeId otherNode = other.createNode("hero2");
    check(other.loadNodeRig(otherNode, savedRigPath.c_str()), "load node rig file");
    check(other.node(otherNode) != nullptr && other.node(otherNode)->hasRig &&
              animation::rigAssetsEqual(other.node(otherNode)->rig, core.node(node)->rig),
          "node rig file round-trip");

    // Invalid edits are rejected.
    check(!core.addRigKey(node, clip, track, -1.0f, values, comps),
          "rig rejects negative key time");
    check(!core.setRigState(node, 99u, "bad", 0u, true, 1.0f),
          "rig rejects invalid state");
    check(!core.addRigTransition(node, 0u, 99u, 0.2f, "x"),
          "rig rejects invalid transition");

    removeTempDir(dir, {"hero.apexrig", "rig_scene.apex", "rig_scene.apex.rig", "saved.apexrig"});
}

void testTerrainTools()
{
    EditorCore core;
    check(core.terrain() == nullptr && !core.terrainSelected(), "terrain absent initially");
    terrain::TerrainDesc desc;
    desc.size = 16.0f;
    desc.resolution = 17u;
    desc.layerCount = 2u;
    desc.material = renderer::TextureId::Grass;
    check(core.createTerrain(desc), "terrain created by command");
    check(core.terrain() != nullptr && core.terrainSelected() && core.scene().hasTerrain,
          "terrain created and selected");
    check(core.dirty(), "terrain creation marks the scene dirty");
    const f32 baseHeight = core.terrain()->heightAt(0.0f, 0.0f);
    core.setTerrainTool(terrain::BrushMode::Raise);
    core.setTerrainBrushRadius(4.0f);
    core.setTerrainBrushStrength(1.0f);
    check(core.applyTerrainTool(0.0f, 0.0f), "terrain raise command");
    check(core.terrain()->heightAt(0.0f, 0.0f) > baseHeight + 0.5f, "terrain raise height");
    check(core.undo(), "terrain raise undo");
    check(near(core.terrain()->heightAt(0.0f, 0.0f), baseHeight), "terrain undo restores height");
    check(core.redo(), "terrain raise redo");
    check(core.terrain()->heightAt(0.0f, 0.0f) > baseHeight + 0.5f, "terrain redo restores height");

    core.setTerrainTool(terrain::BrushMode::Lower);
    const f32 raised = core.terrain()->heightAt(0.0f, 0.0f);
    check(core.applyTerrainTool(0.0f, 0.0f), "terrain lower command");
    check(core.terrain()->heightAt(0.0f, 0.0f) < raised - 0.5f, "terrain lower height");
    core.setTerrainTool(terrain::BrushMode::Raise);
    check(core.applyTerrainTool(0.0f, 0.0f), "terrain raise before smooth");
    core.setTerrainTool(terrain::BrushMode::Smooth);
    check(core.applyTerrainTool(0.0f, 0.0f), "terrain smooth command");

    const f32 paintBefore = core.terrain()->layerAt(0.0f, 0.0f, 1u);
    core.setTerrainTool(terrain::BrushMode::Paint);
    core.setTerrainPaintLayer(1u);
    core.setTerrainBrushStrength(0.8f);
    check(core.applyTerrainTool(0.0f, 0.0f), "terrain paint command");
    check(core.terrain()->layerAt(0.0f, 0.0f, 1u) > paintBefore + 0.4f,
          "terrain paint layer weight");
    check(core.undo() && near(core.terrain()->layerAt(0.0f, 0.0f, 1u), paintBefore, 1e-3f),
          "terrain paint undo");
    check(core.redo() && core.terrain()->layerAt(0.0f, 0.0f, 1u) > paintBefore + 0.4f,
          "terrain paint redo");

    check(core.setTerrainMaterial(renderer::TextureId::Asphalt), "terrain material command");
    check(core.terrain()->material() == renderer::TextureId::Asphalt, "terrain material updated");
    check(core.undo() && core.terrain()->material() == renderer::TextureId::Grass,
          "terrain material undo");
    check(core.redo() && core.terrain()->material() == renderer::TextureId::Asphalt,
          "terrain material redo");

    const NodeId node = core.createNode("box");
    check(node != kNoNode, "node created next to terrain");
    core.select(node);
    check(!core.terrainSelected(), "node selection clears terrain selection");
    check(core.selectTerrain() && core.terrainSelected() && core.selection().empty(),
          "select terrain clears node selection");
    core.clearSelection();
    check(!core.terrainSelected(), "clear selection clears terrain selection");

    std::string dir;
    if (makeTempDir(".apex_editor_terrain_check", dir)) {
        const std::string scenePath = join(dir, "terrain_scene.apex");
        const std::vector<f32> savedHeights = core.terrain()->heights();
        const std::vector<u8> savedLayers = core.terrain()->layers();
        scene::SceneError error;
        check(core.saveSceneFile(scenePath.c_str(), "terrain editor", &error),
              "terrain scene save");
        EditorCore loaded;
        check(loaded.loadSceneFile(scenePath.c_str(), &error), "terrain scene load");
        const terrain::Terrain *t = loaded.terrain();
        bool same = t != nullptr && t->resolution() == 17u &&
                    t->material() == renderer::TextureId::Asphalt &&
                    t->heights().size() == savedHeights.size() &&
                    t->layers() == savedLayers;
        if (same) {
            for (usize i = 0u; i < savedHeights.size(); ++i) {
                if (!near(t->heights()[i], savedHeights[i], 1e-4f)) {
                    same = false;
                    break;
                }
            }
        }
        check(same, "terrain scene round-trips through the editor");
        removeTempDir(dir, {"terrain_scene.apex"});
    }
}

// ------------------------------------------------------- showcase scene

void testShowcaseScene()
{
    EditorCore core;
    scene::SceneError error;
    check(core.loadSceneFile("scenes/showcase.apex", &error),
          "showcase scene opens in the editor");
    check(core.scene().hasTerrain && core.terrain() != nullptr &&
              core.terrain()->resolution() == 33u,
          "showcase terrain is present and editable");
    NodeId hero = kNoNode;
    for (const SceneNode &node : core.scene().nodes()) {
        if (node.name == "hero" && node.hasRender &&
            std::strcmp(node.render.assetPath, "assets/runtime_character.apxb") == 0) {
            hero = node.id;
            break;
        }
    }
    check(hero != kNoNode, "showcase hero node references the cooked glTF character");
    const SceneNode *heroNode = hero != kNoNode ? core.node(hero) : nullptr;
    check(heroNode != nullptr && heroNode->hasRig && heroNode->rig.clips.size() >= 2u &&
              heroNode->rig.states.size() == 2u && heroNode->rig.transitions.size() == 2u,
          "showcase rig sidecar carries skeleton, clips and idle/walk states");

    // Edit the character transform.
    if (heroNode != nullptr) {
        scene::TransformComponent moved = heroNode->transform;
        moved.position.x += 1.5f;
        moved.position.z -= 0.75f;
        check(core.setNodeTransform(hero, moved), "showcase hero transform edit");
    }
    check(core.renameNode(hero, "hero_edited"), "showcase hero rename edit");

    // Sculpt the terrain.
    f32 before = 0.0f;
    if (core.terrain() != nullptr) {
        before = core.terrain()->heightAt(2.0f, 2.0f);
        check(core.applyTerrainBrush(2.0f, 2.0f, 8.0f, 2.0f, terrain::BrushMode::Raise),
              "showcase terrain raise edit");
        check(core.terrain()->heightAt(2.0f, 2.0f) > before + 0.05f,
              "showcase terrain height changed");
    }
    check(core.dirty(), "showcase edits mark the scene dirty");

    std::string dir;
    if (makeTempDir(".apex_showcase_edit_check", dir)) {
        const std::string scenePath = join(dir, "showcase_edit.apex");
        const std::string rigPath = scenePath + ".rig";
        check(core.saveSceneFile(scenePath.c_str(), "showcase edited", &error),
              "showcase edited scene saves");
        std::string rigText;
        check(readFile(rigPath, rigText) && contains(rigText, "apexrigscene 1") &&
                  contains(rigText, "node \"hero_edited\""),
              "showcase edited scene writes the rig sidecar");

        EditorCore loaded;
        check(loaded.loadSceneFile(scenePath.c_str(), &error),
              "showcase edited scene reloads");
        const NodeId loadedHero = [&loaded]() {
            for (const SceneNode &node : loaded.scene().nodes()) {
                if (node.name == "hero_edited") {
                    return node.id;
                }
            }
            return kNoNode;
        }();
        const SceneNode *reloadedHero = loadedHero != kNoNode ? loaded.node(loadedHero) : nullptr;
        check(reloadedHero != nullptr && near(reloadedHero->transform.position.x, 1.5f, 0.001f) &&
                  near(reloadedHero->transform.position.z, -0.75f, 0.001f),
              "showcase hero edit persists after save and reload");
        check(reloadedHero != nullptr && reloadedHero->hasRig &&
                  reloadedHero->rig.states.size() == 2u &&
                  reloadedHero->rig.transitions.size() == 2u,
              "showcase rig survives save and reload");
        check(loaded.scene().hasTerrain && loaded.terrain() != nullptr &&
                  loaded.terrain()->heightAt(2.0f, 2.0f) > before + 0.05f,
              "showcase terrain edit persists after save and reload");
        const std::string rigFile = "showcase_edit.apex.rig";
        removeTempDir(dir, {"showcase_edit.apex", rigFile});
    }
}

} // namespace

int main()
{
    testLayout();
    testHierarchySelectionInspector();
    testCommands();
    testGizmos();
    testSaveLoad();
    testPlayHotReload();
    testSceneHotReload();
    testCodePanel();
    testAnimationPanel();
    testAssets();
    testRigAnimation();
    testTerrainTools();
    testShowcaseScene();
    if (gFailures != 0) {
        std::fprintf(stderr, "[editor check] %d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("[editor check] docking/layouts, hierarchy/inspector/multi-select, gizmos+snap, "
                "undo/redo commands, save/load, play/edit return, script+scene hot reload, "
                "asset panel/cook/place/replace, rig/clips/state machine/preview, "
                "showcase scene edit/save/reload: all rules ok\n");
    return 0;
}
