#pragma once

// Immediate-mode UI with flexbox layout and SDF text.
//
// The context owns persistent widget state keyed by stable IDs, lays widgets
// out in rows and columns (grow, shrink, padding, gap) and renders directly
// into a 0x00RRGGBB frame buffer through the CPU overlay primitives. No OS
// toolkit, no font library, no allocation in the frame callbacks.
//
// Typical frame:
//   ui.beginFrame(pixels, width, height, input);
//   ui.begin("menu", panel);
//   if (ui.button("Play")) ...
//   ui.end();
//   ui.endFrame();
//
// Widgets are hit-tested with the layout of the previous frame (the standard
// immediate-mode contract), so the layout is stable before the first click.

#include "core/math.h"
#include "core/types.h"

namespace apex::ui {

using Id = u64;
inline constexpr Id kNoId = 0;

// Stable ID from text (FNV-1a 64-bit). Same text, same ID across runs.
[[nodiscard]] Id hashId(const char *text) noexcept;
[[nodiscard]] Id hashId(const char *text, u64 seed) noexcept;

struct Color {
    u8 r = 255;
    u8 g = 255;
    u8 b = 255;
    u8 a = 255;

    constexpr Color() = default;
    constexpr Color(u8 rr, u8 gg, u8 bb, u8 aa = 255) : r(rr), g(gg), b(bb), a(aa) {}

    static constexpr Color rgb(u32 hex, u8 alpha = 255) noexcept
    {
        return Color(static_cast<u8>((hex >> 16) & 0xFFu), static_cast<u8>((hex >> 8) & 0xFFu),
                     static_cast<u8>(hex & 0xFFu), alpha);
    }
    static constexpr Color clear() noexcept { return Color(0, 0, 0, 0); }
};

struct Rect {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 w = 0.0f;
    f32 h = 0.0f;

    [[nodiscard]] bool contains(Vec2 p) const noexcept
    {
        return p.x >= x && p.y >= y && p.x < x + w && p.y < y + h;
    }
    [[nodiscard]] f32 right() const noexcept { return x + w; }
    [[nodiscard]] f32 bottom() const noexcept { return y + h; }
};

enum class Dir : u8 { Row, Column };
enum class Align : u8 { Start, Center, End, Stretch };
enum class Justify : u8 { Start, Center, End, SpaceBetween };

// Flex item properties, relative to the parent row/column.
struct ItemOptions {
    f32 width = 0.0f;  // explicit outer width, 0 = content size
    f32 height = 0.0f; // explicit outer height, 0 = content size
    f32 grow = 0.0f;   // share of the remaining main-axis space
    f32 shrink = 1.0f; // share of the main-axis overflow to absorb
    f32 basis = 0.0f;  // preferred main size, 0 = content size
    f32 minWidth = 0.0f;
    f32 minHeight = 0.0f;
    bool enabled = true;
};

struct PanelOptions {
    Dir direction = Dir::Column;
    Align align = Align::Stretch;
    Justify justify = Justify::Start;
    f32 padding = 0.0f;
    f32 gap = 0.0f;
    f32 radius = 0.0f;
    f32 borderWidth = 0.0f;
    Color background = Color::clear();
    Color border = Color::clear();
    bool clip = false;
    ItemOptions item{};
};

struct LabelOptions {
    i32 fontSize = 0; // 0 = theme.fontSize
    Color color{};    // alpha 0 = theme.text
    bool bold = false;
    Align align = Align::Start;
    ItemOptions item{};
};

struct ButtonOptions {
    Id id = 0;
    bool primary = false;
    i32 fontSize = 0;
    f32 paddingX = 14.0f;
    ItemOptions item{};
};

struct CheckboxOptions {
    Id id = 0;
    i32 fontSize = 0;
    ItemOptions item{};
};

struct TextFieldOptions {
    Id id = 0;
    const char *placeholder = nullptr;
    i32 fontSize = 0;
    usize maxLength = 0; // 0 = capacity - 1
    ItemOptions item{};
};

struct SliderOptions {
    Id id = 0;
    const char *label = nullptr;
    f32 step = 0.0f; // 0 = (max - min) / 100
    i32 fontSize = 0;
    ItemOptions item{};
};

struct ListOptions {
    Id id = 0;
    i32 visibleRows = 4;
    f32 rowHeight = 24.0f;
    i32 fontSize = 0;
    ItemOptions item{};
};

struct TabsOptions {
    Id id = 0;
    f32 tabPadding = 12.0f;
    f32 tabMinWidth = 64.0f;
    i32 fontSize = 0;
    ItemOptions item{};
};

struct Gamepad {
    bool connected = false;
    f32 leftX = 0.0f;
    f32 leftY = 0.0f;
    // Digital buttons; the UI also accepts the left stick beyond 0.5.
    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;
    bool confirm = false; // A / Cross
    bool cancel = false;  // B / Circle
};

struct Input {
    Vec2 mouse{};
    Vec2 mouseClick{}; // position where the last press happened
    bool mouseDown = false;
    bool mousePressed = false; // one frame edge, like Window::mouseClicked
    f32 wheel = 0.0f;
    bool keys[256]{};
    // Text source for the focused field. Returns 0 when empty.
    char (*nextChar)(void *user) = nullptr;
    void *charUser = nullptr;
    Gamepad gamepad{};
};

struct Theme {
    Color panelBg = Color::rgb(0x1d202b, 238);
    Color panelBorder = Color::rgb(0x4a5168);
    Color text = Color::rgb(0xe6e9f2);
    Color textDim = Color::rgb(0x9299ad);
    Color accent = Color::rgb(0x4fa3ff);
    Color accentHover = Color::rgb(0x74b8ff);
    Color accentPressed = Color::rgb(0x2f7fd6);
    Color button = Color::rgb(0x2e3446);
    Color buttonHover = Color::rgb(0x3e4760);
    Color buttonPressed = Color::rgb(0x262b3b);
    Color buttonBorder = Color::rgb(0x5b6480);
    Color field = Color::rgb(0x14161f);
    Color fieldFocused = Color::rgb(0x1c2231);
    Color track = Color::rgb(0x353c52);
    Color knob = Color::rgb(0xe8ecf8);
    Color focusRing = Color::rgb(0x4fa3ff);
    Color separator = Color::rgb(0x3a4158);
    Color danger = Color::rgb(0xe66a6a);
    f32 fontSize = 14.0f;
    f32 smallFont = 12.0f;
    f32 largeFont = 20.0f;
    f32 controlHeight = 30.0f;
    f32 radius = 5.0f;
    f32 padding = 12.0f;
    f32 gap = 8.0f;
};

class Context {
public:
    Context() noexcept;
    ~Context();

    Context(const Context &) = delete;
    Context &operator=(const Context &) = delete;

    // Builds the SDF font atlas and the state tables. Called lazily by the
    // frame functions, exposed so the engine can fail early on OOM.
    [[nodiscard]] bool init() noexcept;
    void shutdown() noexcept;
    [[nodiscard]] bool ready() const noexcept;

    void setTheme(const Theme &theme) noexcept;
    [[nodiscard]] const Theme &theme() const noexcept;

    // ---- Frame ----
    void beginFrame(u32 *pixels, u32 width, u32 height, const Input &input) noexcept;
    void endFrame() noexcept;

    [[nodiscard]] f32 width() const noexcept;
    [[nodiscard]] f32 height() const noexcept;
    [[nodiscard]] const Input &input() const noexcept;
    [[nodiscard]] bool keyDown(u32 virtualKey) const noexcept;
    [[nodiscard]] bool keyPressed(u32 virtualKey) const noexcept;

    // ---- Containers ----
    void begin(const char *id, const PanelOptions &options = {}) noexcept;
    void beginId(Id id, const PanelOptions &options = {}) noexcept;
    // Absolute panel: fixed rectangle in screen pixels, independent of the
    // parent flex flow. Children lay out inside it; used for docked editor
    // panels and toolbars.
    void beginRect(const char *id, Rect rect, const PanelOptions &options = {}) noexcept;
    void beginRectId(Id id, Rect rect, const PanelOptions &options = {}) noexcept;
    void end() noexcept;
    void spacer(const ItemOptions &options = {}) noexcept;

    // ---- Widgets ----
    void label(const char *text, const LabelOptions &options = {}) noexcept;

    [[nodiscard]] bool button(const char *text, const ButtonOptions &options = {}) noexcept;
    [[nodiscard]] bool buttonId(Id id, const char *text,
                                const ButtonOptions &options = {}) noexcept;

    // Updates value from the persistent state and returns true on toggle.
    [[nodiscard]] bool checkbox(const char *label, bool &value,
                                const CheckboxOptions &options = {}) noexcept;
    [[nodiscard]] bool checkboxId(Id id, const char *label, bool &value,
                                  const CheckboxOptions &options = {}) noexcept;

    // Edits the caller-owned buffer in place; returns true when the text changes.
    [[nodiscard]] bool textField(const char *id, char *buffer, usize capacity,
                                 const TextFieldOptions &options = {}) noexcept;
    [[nodiscard]] bool textFieldId(Id id, char *buffer, usize capacity,
                                   const TextFieldOptions &options = {}) noexcept;

    // Updates value from the persistent state and returns true on change.
    [[nodiscard]] bool slider(const char *id, f32 &value, f32 minValue, f32 maxValue,
                              const SliderOptions &options = {}) noexcept;
    [[nodiscard]] bool sliderId(Id id, f32 &value, f32 minValue, f32 maxValue,
                                const SliderOptions &options = {}) noexcept;

    // Selection widgets: selected is refreshed from the persistent state.
    [[nodiscard]] bool list(const char *id, const char *const *items, u32 count,
                            i32 &selected, const ListOptions &options = {}) noexcept;
    [[nodiscard]] bool listId(Id id, const char *const *items, u32 count, i32 &selected,
                              const ListOptions &options = {}) noexcept;
    [[nodiscard]] bool tabs(const char *id, const char *const *labels, u32 count,
                            u32 &selected, const TabsOptions &options = {}) noexcept;
    [[nodiscard]] bool tabsId(Id id, const char *const *labels, u32 count, u32 &selected,
                              const TabsOptions &options = {}) noexcept;

    // ---- Inspection ----
    [[nodiscard]] Id focusedId() const noexcept;
    [[nodiscard]] Id activeId() const noexcept;
    [[nodiscard]] bool isFocused(Id id) const noexcept;
    [[nodiscard]] bool isChecked(Id id) const noexcept;
    [[nodiscard]] f32 stateValue(Id id) const noexcept;
    [[nodiscard]] i32 stateSelection(Id id) const noexcept;
    [[nodiscard]] const Rect *widgetRect(Id id) const noexcept;

    // ---- Text ----
    // Monospace metrics of the SDF font: advance = 0.6 * pixelSize.
    [[nodiscard]] f32 measureText(const char *text, i32 pixelSize) const noexcept;
    [[nodiscard]] i32 textWidth(const char *text, i32 pixelSize) const noexcept;
    // Direct software text for the legacy overlay API (portable HUD helpers).
    void drawTextPixels(u32 *pixels, u32 width, u32 height, i32 x, i32 y, const char *text,
                        i32 pixelSize, u32 rgb, u8 alpha = 255, bool bold = false) const noexcept;

private:
    struct Impl;
    Impl *impl_ = nullptr;
};

} // namespace apex::ui
