#pragma once

// Docked editor layout: panels live in left, right or bottom dock zones, each
// zone holds tabs and one active tab. Splits are saved with named layouts in a
// plain text file, so a layout survives restarts on every platform.

#include <string>
#include <vector>

#include "core/types.h"

namespace apex::editor {

enum class PanelId : u8 {
    Hierarchy = 0,
    Inspector,
    Console,
    Code,
    Animation,
    Asset,
    Count,
};

enum class DockZone : u8 {
    Left = 0,
    Right,
    Bottom,
    Count,
};

inline constexpr u32 kPanelCount = static_cast<u32>(PanelId::Count);
inline constexpr u32 kDockZoneCount = static_cast<u32>(DockZone::Count);

[[nodiscard]] const char *panelName(PanelId panel) noexcept;
[[nodiscard]] const char *zoneName(DockZone zone) noexcept;
[[nodiscard]] bool isPanelId(u32 value) noexcept;
[[nodiscard]] bool isDockZone(u32 value) noexcept;

struct DockZoneState {
    std::vector<PanelId> tabs;
    u32 active = 0;
};

struct EditorLayout {
    static constexpr f32 kMinLeft = 150.0f;
    static constexpr f32 kMaxLeft = 620.0f;
    static constexpr f32 kMinRight = 170.0f;
    static constexpr f32 kMaxRight = 680.0f;
    static constexpr f32 kMinBottom = 70.0f;
    static constexpr f32 kMaxBottom = 460.0f;

    DockZoneState zones[kDockZoneCount]{};
    f32 leftWidth = 220.0f;
    f32 rightWidth = 260.0f;
    f32 bottomHeight = 140.0f;

    [[nodiscard]] static EditorLayout defaultLayout();
    void resetDefault();

    // Moves a panel into `zone` (as a tab), activates it. An optional tab index
    // places it at a given position; kInvalidTab appends at the end.
    static constexpr u32 kInvalidTab = 0xFFFFFFFFu;
    [[nodiscard]] bool dock(PanelId panel, DockZone zone, u32 tabIndex = kInvalidTab);
    [[nodiscard]] bool activate(PanelId panel);
    [[nodiscard]] bool setZoneActive(DockZone zone, u32 index);
    [[nodiscard]] bool moveTab(DockZone from, u32 index, DockZone to, u32 toIndex = kInvalidTab);
    [[nodiscard]] bool contains(PanelId panel) const noexcept;
    [[nodiscard]] int zoneOf(PanelId panel) const noexcept;
    [[nodiscard]] bool activePanel(DockZone zone, PanelId &out) const noexcept;
    [[nodiscard]] const DockZoneState &zone(DockZone z) const noexcept;
    [[nodiscard]] DockZoneState &zone(DockZone z) noexcept;
    [[nodiscard]] u32 activeTabCount() const noexcept;

    void setLeftWidth(f32 width) noexcept;
    void setRightWidth(f32 width) noexcept;
    void setBottomHeight(f32 height) noexcept;
    // Clamps splits so the central viewport keeps a usable size.
    void clampToScreen(f32 screenWidth, f32 screenHeight) noexcept;

    // Single-layout text form; used by LayoutStore and tests.
    [[nodiscard]] std::string serialize() const;
    [[nodiscard]] bool deserialize(const char *text);

    friend bool operator==(const EditorLayout &a, const EditorLayout &b) noexcept;
    friend bool operator!=(const EditorLayout &a, const EditorLayout &b) noexcept
    {
        return !(a == b);
    }
};

// Named layout collection stored in one file. Layouts "Default", "Modeling"
// and "Compact" always exist after resetDefaults(); user layouts can be added.
struct NamedLayout {
    std::string name;
    EditorLayout layout;
};

class LayoutStore {
public:
    LayoutStore();

    void resetDefaults();
    [[nodiscard]] bool set(const char *name, const EditorLayout &layout);
    [[nodiscard]] bool remove(const char *name);
    [[nodiscard]] const EditorLayout *find(const char *name) const;
    [[nodiscard]] const std::vector<NamedLayout> &layouts() const noexcept { return layouts_; }
    [[nodiscard]] u32 count() const noexcept { return static_cast<u32>(layouts_.size()); }

    [[nodiscard]] std::string serialize() const;
    [[nodiscard]] bool deserialize(const char *text);

    [[nodiscard]] bool saveFile(const char *path) const;
    [[nodiscard]] bool loadFile(const char *path);

    // Convenience used by the editor: update one named layout in a file and
    // read one named layout back without touching the others.
    [[nodiscard]] static bool savePreset(const char *path, const char *name,
                                         const EditorLayout &layout);
    [[nodiscard]] static bool loadPreset(const char *path, const char *name,
                                         EditorLayout &out);

private:
    std::vector<NamedLayout> layouts_;
};

} // namespace apex::editor
