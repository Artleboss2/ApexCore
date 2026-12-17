// Immediate-mode UI: layout, state, widgets, SDF text and software drawing.
//
// No allocation happens during a frame: nodes, states and the focus list are
// fixed arrays allocated once by init(). The font atlas is generated at init
// from the built-in 6x10 glyphs as a signed distance field, so the same glyphs
// stay sharp from 9 px to 72 px without a font library.

#include "ui/ui.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

#include "backend_cpu/cpu_raster.h"

namespace apex::ui {

namespace {

constexpr u64 kFnvOffset = 1469598103934665603ull;
constexpr u64 kFnvPrime = 1099511628211ull;

// 6x10 monospace glyphs for ASCII 32..126, one byte per row, bit 5 is the
// leftmost column. Same built-in font as the old X11 overlay.
const u8 kFont[95][10] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x08, 0x08, 0x08, 0x08, 0x08, 0x00, 0x08, 0x00, 0x00},
    {0x00, 0x14, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x08, 0x14, 0x3e, 0x14, 0x3e, 0x14, 0x14, 0x00, 0x00},
    {0x00, 0x04, 0x1e, 0x18, 0x18, 0x0e, 0x0a, 0x3c, 0x08, 0x00},
    {0x00, 0x3a, 0x2a, 0x3c, 0x08, 0x0e, 0x16, 0x26, 0x00, 0x00},
    {0x00, 0x1c, 0x14, 0x14, 0x18, 0x3e, 0x26, 0x1e, 0x00, 0x00},
    {0x00, 0x08, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x04, 0x08, 0x08, 0x18, 0x10, 0x18, 0x08, 0x0c, 0x04},
    {0x00, 0x10, 0x08, 0x04, 0x04, 0x04, 0x04, 0x04, 0x08, 0x10},
    {0x00, 0x08, 0x1c, 0x1c, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x08, 0x08, 0x3e, 0x08, 0x08, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x0c, 0x08, 0x18},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x08, 0x00, 0x00},
    {0x00, 0x02, 0x04, 0x04, 0x08, 0x08, 0x18, 0x10, 0x10, 0x00},
    {0x00, 0x00, 0x1c, 0x12, 0x3e, 0x3a, 0x12, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x1c, 0x0c, 0x0c, 0x0c, 0x1e, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x16, 0x04, 0x0c, 0x18, 0x1e, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x06, 0x1c, 0x06, 0x02, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x0c, 0x0c, 0x14, 0x34, 0x3e, 0x04, 0x00, 0x00},
    {0x00, 0x00, 0x1e, 0x10, 0x1c, 0x06, 0x06, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x0e, 0x10, 0x1e, 0x32, 0x12, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x3e, 0x02, 0x04, 0x0c, 0x08, 0x18, 0x00, 0x00},
    {0x00, 0x00, 0x1e, 0x16, 0x1c, 0x16, 0x12, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x32, 0x36, 0x1e, 0x06, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x08, 0x08, 0x00, 0x08, 0x08, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x08, 0x08, 0x00, 0x08, 0x0c, 0x08, 0x18},
    {0x00, 0x00, 0x00, 0x04, 0x08, 0x10, 0x08, 0x04, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x1e, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x10, 0x0c, 0x06, 0x0c, 0x10, 0x00, 0x00},
    {0x00, 0x1c, 0x04, 0x06, 0x0c, 0x08, 0x00, 0x08, 0x00, 0x00},
    {0x00, 0x0e, 0x12, 0x20, 0x2d, 0x36, 0x3e, 0x20, 0x30, 0x1c},
    {0x00, 0x00, 0x0c, 0x04, 0x14, 0x12, 0x3e, 0x22, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x16, 0x1c, 0x12, 0x12, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x0e, 0x10, 0x30, 0x30, 0x10, 0x1e, 0x00, 0x00},
    {0x00, 0x00, 0x3c, 0x36, 0x32, 0x32, 0x36, 0x3c, 0x00, 0x00},
    {0x00, 0x00, 0x1e, 0x10, 0x1e, 0x10, 0x10, 0x1e, 0x00, 0x00},
    {0x00, 0x00, 0x1e, 0x10, 0x1e, 0x10, 0x10, 0x10, 0x00, 0x00},
    {0x00, 0x00, 0x1e, 0x10, 0x26, 0x22, 0x12, 0x1e, 0x00, 0x00},
    {0x00, 0x00, 0x32, 0x32, 0x3e, 0x32, 0x32, 0x32, 0x00, 0x00},
    {0x00, 0x00, 0x1e, 0x08, 0x08, 0x08, 0x08, 0x1e, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x04, 0x04, 0x04, 0x04, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x16, 0x14, 0x18, 0x18, 0x14, 0x16, 0x00, 0x00},
    {0x00, 0x00, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1e, 0x00, 0x00},
    {0x00, 0x00, 0x32, 0x36, 0x2e, 0x2a, 0x22, 0x22, 0x00, 0x00},
    {0x00, 0x00, 0x32, 0x3a, 0x3a, 0x3e, 0x36, 0x36, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x32, 0x22, 0x22, 0x32, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x12, 0x12, 0x1c, 0x10, 0x10, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x32, 0x22, 0x22, 0x32, 0x1c, 0x08, 0x06},
    {0x00, 0x00, 0x1c, 0x16, 0x16, 0x1c, 0x14, 0x12, 0x00, 0x00},
    {0x00, 0x00, 0x1e, 0x10, 0x18, 0x06, 0x02, 0x3c, 0x00, 0x00},
    {0x00, 0x00, 0x3e, 0x08, 0x08, 0x08, 0x08, 0x08, 0x00, 0x00},
    {0x00, 0x00, 0x32, 0x32, 0x32, 0x32, 0x32, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x22, 0x32, 0x12, 0x14, 0x1c, 0x0c, 0x00, 0x00},
    {0x00, 0x00, 0x22, 0x22, 0x2a, 0x2e, 0x36, 0x36, 0x00, 0x00},
    {0x00, 0x00, 0x32, 0x1c, 0x0c, 0x0c, 0x16, 0x32, 0x00, 0x00},
    {0x00, 0x00, 0x22, 0x12, 0x1c, 0x0c, 0x08, 0x08, 0x00, 0x00},
    {0x00, 0x00, 0x3e, 0x04, 0x04, 0x08, 0x10, 0x1e, 0x00, 0x00},
    {0x00, 0x0c, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0c},
    {0x00, 0x10, 0x10, 0x08, 0x08, 0x04, 0x04, 0x04, 0x02, 0x00},
    {0x00, 0x1c, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x1c},
    {0x00, 0x00, 0x0c, 0x14, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3f},
    {0x10, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x1c, 0x02, 0x1e, 0x16, 0x1e, 0x00, 0x00},
    {0x00, 0x10, 0x10, 0x1c, 0x12, 0x12, 0x12, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x0e, 0x10, 0x10, 0x10, 0x1e, 0x00, 0x00},
    {0x00, 0x02, 0x02, 0x1e, 0x12, 0x32, 0x16, 0x1e, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x1c, 0x12, 0x3e, 0x10, 0x1e, 0x00, 0x00},
    {0x00, 0x0e, 0x08, 0x3e, 0x08, 0x08, 0x08, 0x08, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x1e, 0x16, 0x1c, 0x10, 0x1e, 0x32, 0x1e},
    {0x00, 0x10, 0x10, 0x1c, 0x12, 0x12, 0x12, 0x12, 0x00, 0x00},
    {0x00, 0x08, 0x00, 0x18, 0x08, 0x08, 0x08, 0x1e, 0x00, 0x00},
    {0x00, 0x04, 0x00, 0x1c, 0x04, 0x04, 0x04, 0x04, 0x04, 0x1c},
    {0x00, 0x10, 0x10, 0x16, 0x1c, 0x18, 0x14, 0x16, 0x00, 0x00},
    {0x00, 0x18, 0x08, 0x08, 0x08, 0x08, 0x08, 0x1e, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x3e, 0x3e, 0x2a, 0x2a, 0x2a, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x1c, 0x12, 0x12, 0x12, 0x12, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x1c, 0x12, 0x22, 0x12, 0x1c, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x1c, 0x12, 0x12, 0x12, 0x1c, 0x10, 0x10},
    {0x00, 0x00, 0x00, 0x1e, 0x12, 0x32, 0x16, 0x1e, 0x02, 0x02},
    {0x00, 0x00, 0x00, 0x1e, 0x12, 0x10, 0x10, 0x10, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x1c, 0x10, 0x0c, 0x06, 0x1c, 0x00, 0x00},
    {0x00, 0x08, 0x08, 0x3e, 0x08, 0x08, 0x08, 0x0e, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x12, 0x12, 0x12, 0x16, 0x1e, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x32, 0x12, 0x14, 0x04, 0x0c, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x22, 0x2a, 0x2e, 0x16, 0x16, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x12, 0x1c, 0x0c, 0x14, 0x12, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x32, 0x12, 0x14, 0x0c, 0x08, 0x08, 0x30},
    {0x00, 0x00, 0x00, 0x1e, 0x04, 0x08, 0x00, 0x1e, 0x00, 0x00},
    {0x00, 0x04, 0x08, 0x08, 0x08, 0x18, 0x08, 0x08, 0x08, 0x0e},
    {0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08},
    {0x00, 0x18, 0x08, 0x08, 0x0c, 0x06, 0x0c, 0x08, 0x08, 0x18},
    {0x00, 0x00, 0x00, 0x00, 0x1a, 0x2e, 0x00, 0x00, 0x00, 0x00},
};

constexpr u32 kMaxNodes = 768;
constexpr u32 kMaxStates = 512;
constexpr u32 kMaxFocus = 256;
constexpr u32 kMaxPanelDepth = 64;

constexpr u32 kGlyphSourceW = 6;
constexpr u32 kGlyphSourceH = 10;
constexpr u32 kAtlasScale = 3;
constexpr u32 kGlyphPixelW = kGlyphSourceW * kAtlasScale; // 18
constexpr u32 kGlyphPixelH = kGlyphSourceH * kAtlasScale; // 30
constexpr u32 kCellPad = 4;
constexpr u32 kCellW = kGlyphPixelW + 2u * kCellPad; // 26
constexpr u32 kCellH = kGlyphPixelH + 2u * kCellPad; // 38
constexpr u32 kAtlasCols = 16;
constexpr u32 kAtlasRows = 6;
constexpr u32 kAtlasW = kAtlasCols * kCellW; // 416
constexpr u32 kAtlasH = kAtlasRows * kCellH; // 228
constexpr f32 kSdfSpread = 4.0f;

enum NodeKind : u8 {
    kNodePanel = 0,
    kNodeLabel = 1,
    kNodeButton = 2,
    kNodeCheckbox = 3,
    kNodeTextField = 4,
    kNodeSlider = 5,
    kNodeList = 6,
    kNodeTabs = 7,
    kNodeSpacer = 8,
};

inline u32 rgbOf(Color c) noexcept
{
    return (static_cast<u32>(c.r) << 16) | (static_cast<u32>(c.g) << 8) | static_cast<u32>(c.b);
}

inline f32 maxf(f32 a, f32 b) noexcept
{
    return a > b ? a : b;
}

inline f32 minf(f32 a, f32 b) noexcept
{
    return a < b ? a : b;
}

Rect insetRect(const Rect &r, f32 pad) noexcept
{
    if (pad < 0.0f) {
        pad = 0.0f;
    }
    Rect out;
    out.x = r.x + pad;
    out.y = r.y + pad;
    out.w = r.w - 2.0f * pad;
    out.h = r.h - 2.0f * pad;
    if (out.w < 0.0f) {
        out.w = 0.0f;
    }
    if (out.h < 0.0f) {
        out.h = 0.0f;
    }
    return out;
}

Rect intersectRect(const Rect &a, const Rect &b) noexcept
{
    const f32 x0 = maxf(a.x, b.x);
    const f32 y0 = maxf(a.y, b.y);
    const f32 x1 = minf(a.x + a.w, b.x + b.w);
    const f32 y1 = minf(a.y + a.h, b.y + b.h);
    return Rect{x0, y0, x1 > x0 ? x1 - x0 : 0.0f, y1 > y0 ? y1 - y0 : 0.0f};
}

backend::overlay::Clip overlayClip(const Rect &r) noexcept
{
    const i32 x0 = static_cast<i32>(std::floor(r.x));
    const i32 y0 = static_cast<i32>(std::floor(r.y));
    const i32 x1 = static_cast<i32>(std::ceil(r.x + r.w));
    const i32 y1 = static_cast<i32>(std::ceil(r.y + r.h));
    return backend::overlay::Clip{x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0};
}

struct Node {
    u8 kind = kNodePanel;
    Id id = kNoId;
    i32 parent = -1;
    i32 firstChild = -1;
    i32 lastChild = -1;
    i32 nextSibling = -1;
    Rect rect{};
    Rect clip{};
    f32 desiredW = 0.0f;
    f32 desiredH = 0.0f;
    ItemOptions item{};
    PanelOptions panel{};
    const char *text = nullptr;
    char *buffer = nullptr;
    usize capacity = 0;
    const char *const *items = nullptr;
    u32 itemCount = 0;
    i32 fontSize = 0;
    bool bold = false;
    Align textAlign = Align::Start;
    Color color{};
    bool checked = false;
    f32 value = 0.0f;
    f32 minValue = 0.0f;
    f32 maxValue = 1.0f;
    i32 selected = 0;
    i32 scroll = 0;
    i32 cursor = 0;
    f32 rowHeight = 24.0f;
    u32 visibleRows = 4;
    f32 paddingX = 14.0f;
    f32 tabPadding = 12.0f;
    f32 tabMinWidth = 64.0f;
    bool primary = false;
    bool absolute = false; // fixed rect, skipped by parent flex flow
    bool enabled = true;
    bool focusable = false;
    bool clickable = false;
    bool focused = false;
    bool hovered = false;
    bool pressed = false;
};

struct WidgetState {
    Id id = 0;
    bool used = false;
    bool present = false;
    bool hasRect = false;
    bool initialized = false;
    Rect rect{};
    u8 kind = kNodeLabel;
    bool focusable = false;
    bool clickable = false;
    u32 order = 0;
    bool checked = false;
    f32 value = 0.0f;
    i32 selected = 0;
    i32 scroll = 0;
    i32 cursor = 0;
};

inline f32 tabWidthFor(const char *text, i32 fontSize, f32 tabPadding, f32 tabMinWidth) noexcept
{
    const f32 tw = text != nullptr ? static_cast<f32>(std::strlen(text)) * 0.6f *
                                             static_cast<f32>(fontSize > 0 ? fontSize : 14)
                                   : 0.0f;
    return maxf(tabMinWidth, tw + 2.0f * maxf(tabPadding, 0.0f));
}

const Theme &fallbackTheme() noexcept
{
    static const Theme theme{};
    return theme;
}

} // namespace

// -------------------------------------------------------------------- Impl

struct Context::Impl {
    Theme theme{};
    bool initialized = false;
    u8 *atlas = nullptr;
    Node *nodes = nullptr;
    WidgetState *states = nullptr;
    u32 stateCount = 0;
    Id *prevFocus = nullptr;
    u32 prevFocusCount = 0;
    Id *curFocus = nullptr;
    u32 curFocusCount = 0;

    u32 *target = nullptr;
    u32 targetW = 0;
    u32 targetH = 0;
    f32 screenW = 0.0f;
    f32 screenH = 0.0f;
    Input input{};
    bool pressedKeys[256]{};
    bool prevKeys[256]{};
    bool prevMouseDown = false;
    bool released = false;
    u32 frame = 0;

    u32 nodeCount = 0;
    i32 stack[kMaxPanelDepth]{};
    u32 depth = 0;
    u32 orderCounter = 0;

    Id focused = kNoId;
    Id active = kNoId;
    Id clicked = kNoId;
    Id pressed = kNoId;

    bool gpUp = false;
    bool gpDown = false;
    bool gpLeft = false;
    bool gpRight = false;
    bool gpConfirm = false;
    bool gpPrevUp = false;
    bool gpPrevDown = false;
    bool gpPrevLeft = false;
    bool gpPrevRight = false;
    bool gpPrevConfirm = false;
    bool gpPressUp = false;
    bool gpPressDown = false;
    bool gpPressLeft = false;
    bool gpPressRight = false;
    bool gpPressConfirm = false;

    bool init() noexcept;
    void shutdown() noexcept;
    void buildAtlas() noexcept;
    WidgetState *findState(Id id) noexcept;
    WidgetState *getState(Id id, u8 kind, bool focusable, bool clickable) noexcept;
    Node *addNode(u8 kind, Id id, const ItemOptions &item) noexcept;
    Id hitTest(Vec2 p) const noexcept;
    f32 textAdvance(i32 pixelSize) const noexcept;
    void drawTextRaw(u32 *pixels, u32 width, u32 height, f32 x, f32 topY, const char *text,
                     i32 pixelSize, u32 rgb, u8 alpha, const Rect &clip, bool bold) const noexcept;
    void drawTextAligned(const Rect &r, const char *text, i32 pixelSize, u32 rgb, u8 alpha,
                         Align align, bool bold, const Rect &clip) const noexcept;
    f32 measure(const char *text, i32 pixelSize) const noexcept;
    void computeDesired(u32 idx) noexcept;
    f32 baseMain(const Node &n, Dir dir) const noexcept;
    f32 minMain(const Node &n, Dir dir) const noexcept;
    void layoutChildren(u32 parentIdx, const Rect &content, const Rect &inheritedClip) noexcept;
    void drawNode(const Node &n) noexcept;
    void focusRing(const Node &n) noexcept;
    void beginFrame(u32 *pixels, u32 width, u32 height, const Input &in) noexcept;
    void endFrame() noexcept;
    void navFocus(bool prev) noexcept;
};

bool Context::Impl::init() noexcept
{
    if (initialized) {
        return true;
    }
    atlas = new (std::nothrow) u8[kAtlasW * kAtlasH];
    nodes = new (std::nothrow) Node[kMaxNodes];
    states = new (std::nothrow) WidgetState[kMaxStates];
    prevFocus = new (std::nothrow) Id[kMaxFocus];
    curFocus = new (std::nothrow) Id[kMaxFocus];
    if (atlas == nullptr || nodes == nullptr || states == nullptr || prevFocus == nullptr ||
        curFocus == nullptr) {
        shutdown();
        return false;
    }
    stateCount = 0;
    prevFocusCount = 0;
    curFocusCount = 0;
    buildAtlas();
    initialized = true;
    return true;
}

void Context::Impl::shutdown() noexcept
{
    delete[] atlas;
    delete[] nodes;
    delete[] states;
    delete[] prevFocus;
    delete[] curFocus;
    atlas = nullptr;
    nodes = nullptr;
    states = nullptr;
    prevFocus = nullptr;
    curFocus = nullptr;
    initialized = false;
    stateCount = 0;
    prevFocusCount = 0;
    curFocusCount = 0;
    nodeCount = 0;
    depth = 0;
    target = nullptr;
    focused = kNoId;
    active = kNoId;
    clicked = kNoId;
    pressed = kNoId;
    prevMouseDown = false;
    released = false;
    for (u32 k = 0; k < 256u; ++k) {
        prevKeys[k] = false;
        pressedKeys[k] = false;
    }
    gpPrevUp = gpPrevDown = gpPrevLeft = gpPrevRight = gpPrevConfirm = false;
    gpPressUp = gpPressDown = gpPressLeft = gpPressRight = gpPressConfirm = false;
}

void Context::Impl::buildAtlas() noexcept
{
    std::memset(atlas, 0, static_cast<usize>(kAtlasW) * kAtlasH);
    bool inside[kCellH][kCellW]{};
    for (u32 g = 0; g < 95u; ++g) {
        const u32 cellX = (g % kAtlasCols) * kCellW;
        const u32 cellY = (g / kAtlasCols) * kCellH;
        for (u32 ay = 0; ay < kCellH; ++ay) {
            for (u32 ax = 0; ax < kCellW; ++ax) {
                bool filled = false;
                if (ax >= kCellPad && ax < kCellPad + kGlyphPixelW && ay >= kCellPad &&
                    ay < kCellPad + kGlyphPixelH) {
                    const u32 srcCol = (ax - kCellPad) / kAtlasScale;
                    const u32 srcRow = (ay - kCellPad) / kAtlasScale;
                    if (srcCol < kGlyphSourceW && srcRow < kGlyphSourceH) {
                        const u8 bits = kFont[g][srcRow];
                        if ((bits & (1u << (5 - srcCol))) != 0u) {
                            filled = true;
                        }
                    }
                }
                inside[ay][ax] = filled;
            }
        }
        for (u32 ay = 0; ay < kCellH; ++ay) {
            for (u32 ax = 0; ax < kCellW; ++ax) {
                const bool self = inside[ay][ax];
                f32 best = 1.0e9f;
                for (i32 dy = -4; dy <= 4; ++dy) {
                    for (i32 dx = -4; dx <= 4; ++dx) {
                        if (dx == 0 && dy == 0) {
                            continue;
                        }
                        const i32 nx = static_cast<i32>(ax) + dx;
                        const i32 ny = static_cast<i32>(ay) + dy;
                        bool other = false;
                        if (nx >= 0 && ny >= 0 && nx < static_cast<i32>(kCellW) &&
                            ny < static_cast<i32>(kCellH)) {
                            other = inside[ny][nx];
                        }
                        if (other != self) {
                            const f32 d2 = static_cast<f32>(dx * dx + dy * dy);
                            if (d2 < best) {
                                best = d2;
                            }
                        }
                    }
                }
                f32 signedDist = self ? kSdfSpread : -kSdfSpread;
                if (best < 1.0e8f) {
                    const f32 d = std::sqrt(best) - 0.5f;
                    signedDist = self ? d : -d;
                }
                if (signedDist < -kSdfSpread) {
                    signedDist = -kSdfSpread;
                }
                if (signedDist > kSdfSpread) {
                    signedDist = kSdfSpread;
                }
                f32 value = 0.5f + signedDist / (2.0f * kSdfSpread);
                value = clampf(value, 0.0f, 1.0f);
                atlas[static_cast<usize>(cellY + ay) * kAtlasW + cellX + ax] =
                    static_cast<u8>(value * 255.0f + 0.5f);
            }
        }
    }
}

WidgetState *Context::Impl::findState(Id id) noexcept
{
    if (id == kNoId || states == nullptr) {
        return nullptr;
    }
    for (u32 i = 0; i < stateCount; ++i) {
        if (states[i].used && states[i].id == id) {
            return &states[i];
        }
    }
    return nullptr;
}

WidgetState *Context::Impl::getState(Id id, u8 kind, bool focusable, bool clickable) noexcept
{
    if (id == kNoId || states == nullptr) {
        return nullptr;
    }
    WidgetState *st = findState(id);
    if (st == nullptr) {
        if (stateCount >= kMaxStates) {
            return nullptr;
        }
        st = &states[stateCount++];
        *st = WidgetState{};
        st->used = true;
        st->id = id;
    }
    st->kind = kind;
    st->focusable = focusable;
    st->clickable = clickable;
    st->order = orderCounter++;
    st->present = true;
    return st;
}

Node *Context::Impl::addNode(u8 kind, Id id, const ItemOptions &item) noexcept
{
    if (nodes == nullptr || nodeCount >= kMaxNodes || depth == 0 || depth > kMaxPanelDepth) {
        return nullptr;
    }
    const i32 idx = static_cast<i32>(nodeCount++);
    Node &n = nodes[idx];
    n = Node{};
    n.kind = kind;
    n.id = id;
    n.item = item;
    n.enabled = item.enabled;
    const i32 parent = stack[depth - 1u];
    n.parent = parent;
    if (parent >= 0 && parent < static_cast<i32>(nodeCount)) {
        Node &p = nodes[parent];
        if (p.lastChild >= 0) {
            nodes[p.lastChild].nextSibling = idx;
        } else {
            p.firstChild = idx;
        }
        p.lastChild = idx;
    }
    return &n;
}

Id Context::Impl::hitTest(Vec2 p) const noexcept
{
    Id best = kNoId;
    u32 bestOrder = 0;
    for (u32 i = 0; i < stateCount; ++i) {
        const WidgetState &st = states[i];
        if (!st.used || !st.present || !st.hasRect) {
            continue;
        }
        if (!st.clickable && !st.focusable) {
            continue;
        }
        if (!st.rect.contains(p)) {
            continue;
        }
        if (best == kNoId || st.order >= bestOrder) {
            best = st.id;
            bestOrder = st.order;
        }
    }
    return best;
}

f32 Context::Impl::textAdvance(i32 pixelSize) const noexcept
{
    if (pixelSize <= 0) {
        return 0.0f;
    }
    return static_cast<f32>(pixelSize) * 0.6f;
}

f32 Context::Impl::measure(const char *text, i32 pixelSize) const noexcept
{
    if (text == nullptr || pixelSize <= 0) {
        return 0.0f;
    }
    return static_cast<f32>(std::strlen(text)) * textAdvance(pixelSize);
}

void Context::Impl::drawTextRaw(u32 *pixels, u32 width, u32 height, f32 x, f32 topY,
                                const char *text, i32 pixelSize, u32 rgb, u8 alpha,
                                const Rect &clip, bool bold) const noexcept
{
    if (atlas == nullptr || pixels == nullptr || text == nullptr || pixelSize <= 0 || alpha == 0u) {
        return;
    }
    const backend::overlay::Clip oc = overlayClip(clip);
    if (oc.w <= 0 || oc.h <= 0) {
        return;
    }
    const f32 scale = static_cast<f32>(pixelSize) / static_cast<f32>(kGlyphSourceH);
    const f32 padDest = static_cast<f32>(kCellPad) / static_cast<f32>(kAtlasScale) * scale;
    const f32 cellDestW = static_cast<f32>(kCellW) / static_cast<f32>(kAtlasScale) * scale;
    const f32 cellDestH = static_cast<f32>(kCellH) / static_cast<f32>(kAtlasScale) * scale;
    const f32 advance = static_cast<f32>(kGlyphSourceW) * scale;
    const f32 sdfScale = scale / static_cast<f32>(kAtlasScale);
    f32 cursorX = x;
    for (const char *p = text; *p != '\0'; ++p) {
        const u8 ch = static_cast<u8>(*p);
        if (ch >= 32u && ch <= 126u) {
            const u32 g = ch - 32u;
            const u32 cellX = (g % kAtlasCols) * kCellW;
            const u32 cellY = (g / kAtlasCols) * kCellH;
            const f32 x0 = cursorX - padDest;
            const f32 y0 = topY - padDest;
            backend::overlay::drawSdfGlyph(pixels, width, height, oc, x0, y0, x0 + cellDestW,
                                           y0 + cellDestH, atlas, kAtlasW, kAtlasH, cellX, cellY,
                                           kCellW, kCellH, kSdfSpread, sdfScale, rgb, alpha, bold);
        }
        cursorX += advance;
    }
}

void Context::Impl::drawTextAligned(const Rect &r, const char *text, i32 pixelSize, u32 rgb,
                                    u8 alpha, Align align, bool bold,
                                    const Rect &clip) const noexcept
{
    if (text == nullptr || pixelSize <= 0) {
        return;
    }
    const f32 tw = measure(text, pixelSize);
    f32 x = r.x;
    if (align == Align::Center) {
        x = r.x + (r.w - tw) * 0.5f;
    } else if (align == Align::End) {
        x = r.x + r.w - tw;
    }
    const f32 y = r.y + (r.h - static_cast<f32>(pixelSize)) * 0.5f;
    drawTextRaw(target, targetW, targetH, x, y, text, pixelSize, rgb, alpha, clip, bold);
}

void Context::Impl::computeDesired(u32 idx) noexcept
{
    if (idx >= nodeCount) {
        return;
    }
    Node &n = nodes[idx];
    if (n.kind == kNodePanel) {
        for (i32 c = n.firstChild; c >= 0; c = nodes[c].nextSibling) {
            computeDesired(static_cast<u32>(c));
        }
        const bool row = n.panel.direction == Dir::Row;
        const f32 gap = n.panel.gap > 0.0f ? n.panel.gap : 0.0f;
        const f32 pad = n.panel.padding > 0.0f ? n.panel.padding : 0.0f;
        f32 sumMain = 0.0f;
        f32 maxCross = 0.0f;
        u32 count = 0;
        for (i32 c = n.firstChild; c >= 0; c = nodes[c].nextSibling) {
            const Node &child = nodes[c];
            if (child.absolute) {
                continue;
            }
            f32 main = row ? child.desiredW : child.desiredH;
            if (child.item.basis > 0.0f) {
                main = child.item.basis;
            }
            const f32 minSize = row ? child.item.minWidth : child.item.minHeight;
            if (main < minSize) {
                main = minSize;
            }
            const f32 cross = row ? child.desiredH : child.desiredW;
            sumMain += main;
            if (cross > maxCross) {
                maxCross = cross;
            }
            ++count;
        }
        if (count > 1u) {
            sumMain += gap * static_cast<f32>(count - 1u);
        }
        f32 intrinsicW = 0.0f;
        f32 intrinsicH = 0.0f;
        if (row) {
            intrinsicW = sumMain + 2.0f * pad;
            intrinsicH = maxCross + 2.0f * pad;
        } else {
            intrinsicW = maxCross + 2.0f * pad;
            intrinsicH = sumMain + 2.0f * pad;
        }
        n.desiredW = n.item.width > 0.0f ? n.item.width : intrinsicW;
        n.desiredH = n.item.height > 0.0f ? n.item.height : intrinsicH;
    }
    if (n.desiredW < n.item.minWidth) {
        n.desiredW = n.item.minWidth;
    }
    if (n.desiredH < n.item.minHeight) {
        n.desiredH = n.item.minHeight;
    }
    if (n.desiredW < 0.0f) {
        n.desiredW = 0.0f;
    }
    if (n.desiredH < 0.0f) {
        n.desiredH = 0.0f;
    }
}

f32 Context::Impl::baseMain(const Node &n, Dir dir) const noexcept
{
    f32 base = dir == Dir::Row ? n.desiredW : n.desiredH;
    if (n.item.basis > 0.0f) {
        base = n.item.basis;
    }
    const f32 minSize = minMain(n, dir);
    if (base < minSize) {
        base = minSize;
    }
    return base;
}

f32 Context::Impl::minMain(const Node &n, Dir dir) const noexcept
{
    const f32 minSize = dir == Dir::Row ? n.item.minWidth : n.item.minHeight;
    return minSize > 0.0f ? minSize : 0.0f;
}

void Context::Impl::layoutChildren(u32 parentIdx, const Rect &content,
                                   const Rect &inheritedClip) noexcept
{
    Node &parent = nodes[parentIdx];
    const Dir dir = parent.panel.direction;
    const bool row = dir == Dir::Row;
    const f32 gap = parent.panel.gap > 0.0f ? parent.panel.gap : 0.0f;
    const f32 available = row ? content.w : content.h;
    f32 totalBase = 0.0f;
    f32 totalGrow = 0.0f;
    f32 totalShrink = 0.0f;
    u32 count = 0;
    for (i32 c = parent.firstChild; c >= 0; c = nodes[c].nextSibling) {
        const Node &child = nodes[c];
        if (child.absolute) {
            continue;
        }
        const f32 base = baseMain(child, dir);
        totalBase += base;
        if (child.item.grow > 0.0f) {
            totalGrow += child.item.grow;
        }
        if (child.item.shrink > 0.0f) {
            totalShrink += child.item.shrink * base;
        }
        ++count;
    }
    const f32 gaps = count > 1u ? gap * static_cast<f32>(count - 1u) : 0.0f;
    const f32 freeMain = available - gaps - totalBase;

    auto finalMain = [&](const Node &child) noexcept -> f32 {
        const f32 base = baseMain(child, dir);
        if (freeMain > 0.0f && totalGrow > 0.0f && child.item.grow > 0.0f) {
            return base + freeMain * (child.item.grow / totalGrow);
        }
        if (freeMain < 0.0f && totalShrink > 0.0f && child.item.shrink > 0.0f) {
            const f32 cut = (-freeMain) * (child.item.shrink * base / totalShrink);
            const f32 size = base - cut;
            const f32 minSize = minMain(child, dir);
            return size < minSize ? minSize : size;
        }
        return base;
    };

    f32 usedMain = gaps;
    for (i32 c = parent.firstChild; c >= 0; c = nodes[c].nextSibling) {
        if (!nodes[c].absolute) {
            usedMain += finalMain(nodes[c]);
        }
    }
    const f32 remaining = available - usedMain;
    f32 start = 0.0f;
    f32 extraGap = 0.0f;
    if (remaining > 0.0f) {
        switch (parent.panel.justify) {
        case Justify::Center:
            start = remaining * 0.5f;
            break;
        case Justify::End:
            start = remaining;
            break;
        case Justify::SpaceBetween:
            if (count > 1u) {
                extraGap = remaining / static_cast<f32>(count - 1u);
            }
            break;
        case Justify::Start:
        default:
            break;
        }
    }

    const f32 contentCross = row ? content.h : content.w;
    f32 pos = start;
    for (i32 c = parent.firstChild; c >= 0; c = nodes[c].nextSibling) {
        Node &child = nodes[c];
        if (child.absolute) {
            continue;
        }
        const f32 mainSize = finalMain(child);
        const bool explicitCross = row ? child.item.height > 0.0f : child.item.width > 0.0f;
        const f32 desiredCross = row ? child.desiredH : child.desiredW;
        f32 crossSize = desiredCross;
        if (explicitCross) {
            if (crossSize < 0.0f) {
                crossSize = 0.0f;
            }
        } else if (parent.panel.align == Align::Stretch) {
            crossSize = contentCross;
        } else {
            crossSize = minf(desiredCross, contentCross);
            if (crossSize < 0.0f) {
                crossSize = 0.0f;
            }
        }
        f32 crossOffset = 0.0f;
        if (!(parent.panel.align == Align::Stretch && !explicitCross)) {
            if (parent.panel.align == Align::Center) {
                crossOffset = (contentCross - crossSize) * 0.5f;
            } else if (parent.panel.align == Align::End) {
                crossOffset = contentCross - crossSize;
            }
        }
        if (row) {
            child.rect = Rect{content.x + pos, content.y + crossOffset, mainSize, crossSize};
        } else {
            child.rect = Rect{content.x + crossOffset, content.y + pos, crossSize, mainSize};
        }
        child.clip = inheritedClip;
        if (child.kind == kNodePanel) {
            const Rect childContent = insetRect(child.rect, child.panel.padding);
            const Rect childClip = child.panel.clip ? intersectRect(inheritedClip, child.rect)
                                                    : inheritedClip;
            const u32 childIdx = static_cast<u32>(c);
            layoutChildren(childIdx, childContent, childClip);
        }
        pos += mainSize + gap + extraGap;
    }
    // Absolute children keep the rect set by beginRect and lay their own
    // children inside it, regardless of the parent's direction.
    for (i32 c = parent.firstChild; c >= 0; c = nodes[c].nextSibling) {
        Node &child = nodes[c];
        if (!child.absolute) {
            continue;
        }
        child.clip = inheritedClip;
        if (child.kind == kNodePanel) {
            const Rect childContent = insetRect(child.rect, child.panel.padding);
            const Rect childClip = child.panel.clip ? intersectRect(inheritedClip, child.rect)
                                                    : inheritedClip;
            layoutChildren(static_cast<u32>(c), childContent, childClip);
        }
    }
}

void Context::Impl::focusRing(const Node &n) noexcept
{
    if (!n.focused || !n.enabled || target == nullptr) {
        return;
    }
    const Theme &th = theme;
    const Rect r{n.rect.x - 2.0f, n.rect.y - 2.0f, n.rect.w + 4.0f, n.rect.h + 4.0f};
    const backend::overlay::Clip oc = overlayClip(n.clip);
    backend::overlay::fillRoundedRect(target, targetW, targetH, oc, r.x, r.y, r.w, r.h,
                                      th.radius + 2.0f, 0u, 0u, rgbOf(th.focusRing), 235u, 2.0f);
}

void Context::Impl::drawNode(const Node &n) noexcept
{
    if (target == nullptr || targetW == 0u || targetH == 0u) {
        return;
    }
    const Theme &th = theme;
    const backend::overlay::Clip oc = overlayClip(n.clip);
    if (oc.w <= 0 || oc.h <= 0) {
        return;
    }
    switch (n.kind) {
    case kNodePanel: {
        if (n.panel.background.a != 0u ||
            (n.panel.border.a != 0u && n.panel.borderWidth > 0.0f)) {
            backend::overlay::fillRoundedRect(
                target, targetW, targetH, oc, n.rect.x, n.rect.y, n.rect.w, n.rect.h,
                n.panel.radius, rgbOf(n.panel.background), n.panel.background.a,
                rgbOf(n.panel.border), n.panel.border.a, n.panel.borderWidth);
        }
        break;
    }
    case kNodeSpacer:
        break;
    case kNodeLabel: {
        const Color color = n.color.a != 0u ? n.color : th.text;
        drawTextAligned(n.rect, n.text, n.fontSize > 0 ? n.fontSize : static_cast<i32>(th.fontSize),
                        rgbOf(color), color.a, n.textAlign, n.bold, n.clip);
        break;
    }
    case kNodeButton: {
        Color fill = th.button;
        if (n.primary) {
            fill = n.pressed ? th.accentPressed : (n.hovered ? th.accentHover : th.accent);
        } else {
            fill = n.pressed ? th.buttonPressed : (n.hovered ? th.buttonHover : th.button);
        }
        u8 fillAlpha = fill.a;
        u8 borderAlpha = th.buttonBorder.a;
        if (!n.enabled) {
            fillAlpha = 130u;
            borderAlpha = 110u;
        }
        backend::overlay::fillRoundedRect(target, targetW, targetH, oc, n.rect.x, n.rect.y,
                                          n.rect.w, n.rect.h, th.radius, rgbOf(fill), fillAlpha,
                                          rgbOf(th.buttonBorder), borderAlpha, 1.0f);
        const Color textColor = n.enabled ? th.text : Color::rgb(0x9299ad);
        const i32 fs = n.fontSize > 0 ? n.fontSize : static_cast<i32>(th.fontSize);
        drawTextAligned(n.rect, n.text, fs, rgbOf(textColor), n.enabled ? 255u : 150u,
                        Align::Center, false, n.clip);
        focusRing(n);
        break;
    }
    case kNodeCheckbox: {
        const f32 box = 16.0f;
        f32 boxY = n.rect.y + (n.rect.h - box) * 0.5f;
        if (boxY < n.rect.y) {
            boxY = n.rect.y;
        }
        const Color boxFill = n.checked ? th.accent : th.field;
        const Color boxBorder = n.focused ? th.focusRing : th.buttonBorder;
        backend::overlay::fillRoundedRect(target, targetW, targetH, oc, n.rect.x, boxY, box, box,
                                          3.0f, rgbOf(boxFill), n.enabled ? 255u : 140u,
                                          rgbOf(boxBorder), 255u, 1.5f);
        if (n.checked) {
            const u32 white = 0xFFFFFFFFu & 0x00FFFFFFu;
            backend::overlay::fillSegment(target, targetW, targetH, oc, n.rect.x + 4.0f,
                                          boxY + 8.0f, n.rect.x + 7.0f, boxY + 11.0f, 2.0f,
                                          white, 255u);
            backend::overlay::fillSegment(target, targetW, targetH, oc, n.rect.x + 7.0f,
                                          boxY + 11.0f, n.rect.x + 12.0f, boxY + 4.5f, 2.0f,
                                          white, 255u);
        }
        const f32 labelX = n.rect.x + box + 8.0f;
        const Rect lr{labelX, n.rect.y, maxf(0.0f, n.rect.x + n.rect.w - labelX), n.rect.h};
        const i32 fs = n.fontSize > 0 ? n.fontSize : static_cast<i32>(th.fontSize);
        const Color tc = n.enabled ? th.text : th.textDim;
        drawTextAligned(lr, n.text, fs, rgbOf(tc), 255u, Align::Start, false, n.clip);
        focusRing(n);
        break;
    }
    case kNodeTextField: {
        const Color bg = n.focused ? th.fieldFocused : th.field;
        const Color border = n.focused ? th.focusRing : th.buttonBorder;
        backend::overlay::fillRoundedRect(target, targetW, targetH, oc, n.rect.x, n.rect.y,
                                          n.rect.w, n.rect.h, th.radius, rgbOf(bg), 255u,
                                          rgbOf(border), 255u, n.focused ? 1.8f : 1.0f);
        const Rect inner{n.rect.x + 8.0f, n.rect.y + 2.0f, maxf(0.0f, n.rect.w - 16.0f),
                         maxf(0.0f, n.rect.h - 4.0f)};
        const Rect textClip = intersectRect(n.clip, inner);
        const i32 fs = n.fontSize > 0 ? n.fontSize : static_cast<i32>(th.fontSize);
        const f32 advance = textAdvance(fs);
        const usize len = n.buffer != nullptr && n.capacity > 0u ? std::strlen(n.buffer) : 0u;
        i32 cursor = n.cursor;
        if (cursor < 0) {
            cursor = 0;
        }
        if (static_cast<usize>(cursor) > len) {
            cursor = static_cast<i32>(len);
        }
        const f32 caretPx = static_cast<f32>(cursor) * advance;
        const f32 innerW = maxf(0.0f, inner.w - 4.0f);
        const f32 totalPx = static_cast<f32>(len) * advance;
        f32 offset = 0.0f;
        if (caretPx > innerW) {
            offset = caretPx - innerW;
        }
        if (offset > totalPx - innerW && totalPx > innerW) {
            offset = maxf(0.0f, totalPx - innerW);
        }
        const f32 textY = inner.y + (inner.h - static_cast<f32>(fs)) * 0.5f;
        if (len > 0u) {
            const Color tc = n.enabled ? th.text : th.textDim;
            drawTextRaw(target, targetW, targetH, inner.x - offset, textY, n.buffer, fs, rgbOf(tc),
                        255u, textClip, false);
        } else if (n.text != nullptr && n.text[0] != '\0') {
            drawTextRaw(target, targetW, targetH, inner.x, textY, n.text, fs, rgbOf(th.textDim),
                        190u, textClip, false);
        }
        if (n.focused && n.enabled) {
            const backend::overlay::Clip cc = overlayClip(textClip);
            backend::overlay::fillRect(target, targetW, targetH, cc, inner.x + caretPx - offset,
                                       inner.y + 2.0f, 1.5f, maxf(2.0f, inner.h - 4.0f),
                                       rgbOf(th.text), 255u);
        }
        break;
    }
    case kNodeSlider: {
        const i32 fs = n.fontSize > 0 ? n.fontSize : static_cast<i32>(th.fontSize);
        const bool hasLabel = n.text != nullptr && n.text[0] != '\0';
        const f32 labelH = hasLabel ? static_cast<f32>(fs) + 4.0f : 0.0f;
        const f32 range = n.maxValue - n.minValue;
        const f32 t = range > 1.0e-6f ? clampf((n.value - n.minValue) / range, 0.0f, 1.0f) : 0.0f;
        if (hasLabel) {
            const Rect lr{n.rect.x, n.rect.y, n.rect.w * 0.65f, static_cast<f32>(fs) + 2.0f};
            drawTextAligned(lr, n.text, fs, rgbOf(th.textDim), 255u, Align::Start, false, n.clip);
        }
        char valueText[32];
        if (std::fabs(n.minValue) < 1.0e-6f && std::fabs(n.maxValue - 1.0f) < 1.0e-6f) {
            std::snprintf(valueText, sizeof(valueText), "%d%%", static_cast<int>(t * 100.0f + 0.5f));
        } else {
            std::snprintf(valueText, sizeof(valueText), "%.2f", static_cast<double>(n.value));
        }
        const f32 vw = measure(valueText, fs);
        const f32 vx = n.rect.x + maxf(0.0f, n.rect.w - vw);
        drawTextRaw(target, targetW, targetH, vx, n.rect.y, valueText, fs, rgbOf(th.text), 255u,
                    n.clip, false);
        const f32 areaTop = n.rect.y + labelH;
        const f32 areaH = maxf(8.0f, n.rect.y + n.rect.h - areaTop);
        const f32 cy = areaTop + areaH * 0.5f;
        const f32 knobR = 7.0f;
        const f32 trackX = n.rect.x + knobR;
        const f32 trackW = maxf(1.0f, n.rect.w - 2.0f * knobR);
        const f32 trackH = 5.0f;
        backend::overlay::fillRoundedRect(target, targetW, targetH, oc, trackX, cy - trackH * 0.5f,
                                          trackW, trackH, trackH * 0.5f, rgbOf(th.track), 255u, 0u,
                                          0u, 0.0f);
        const f32 fillW = trackW * t;
        if (fillW > 0.5f) {
            const f32 drawnW = fillW < trackH ? trackH : fillW;
            backend::overlay::fillRoundedRect(target, targetW, targetH, oc, trackX,
                                              cy - trackH * 0.5f, drawnW, trackH, trackH * 0.5f,
                                              rgbOf(th.accent), 255u, 0u, 0u, 0.0f);
        }
        const f32 knobX = trackX + fillW;
        backend::overlay::fillCircle(target, targetW, targetH, oc, knobX, cy, knobR + 2.0f,
                                     rgbOf(n.focused ? th.focusRing : th.buttonBorder), 255u);
        backend::overlay::fillCircle(target, targetW, targetH, oc, knobX, cy, knobR,
                                     rgbOf(th.knob), 255u);
        focusRing(n);
        break;
    }
    case kNodeList: {
        backend::overlay::fillRoundedRect(target, targetW, targetH, oc, n.rect.x, n.rect.y,
                                          n.rect.w, n.rect.h, th.radius, rgbOf(th.field), 255u,
                                          rgbOf(th.buttonBorder), 255u, 1.0f);
        const f32 fs = static_cast<f32>(n.fontSize > 0 ? n.fontSize : static_cast<i32>(th.fontSize));
        const f32 pad = 4.0f;
        const u32 rows = n.visibleRows > 0u ? n.visibleRows : 4u;
        const bool hasBar = n.itemCount > rows;
        const f32 barW = hasBar ? 10.0f : 0.0f;
        const Rect listClip = intersectRect(n.clip, n.rect);
        for (u32 i = 0; i < rows; ++i) {
            const i32 idx = n.scroll + static_cast<i32>(i);
            if (idx < 0 || static_cast<u32>(idx) >= n.itemCount || n.items == nullptr) {
                break;
            }
            const f32 rowY = n.rect.y + pad + static_cast<f32>(i) * n.rowHeight;
            const Rect row{n.rect.x + pad, rowY, maxf(0.0f, n.rect.w - 2.0f * pad - barW),
                           n.rowHeight};
            if (idx == n.selected) {
                backend::overlay::fillRoundedRect(target, targetW, targetH, overlayClip(listClip),
                                                  row.x, row.y, row.w, row.h, 3.0f,
                                                  rgbOf(th.accent), 70u, 0u, 0u, 0.0f);
            } else if (row.contains(input.mouse) && n.hovered) {
                backend::overlay::fillRoundedRect(target, targetW, targetH, overlayClip(listClip),
                                                  row.x, row.y, row.w, row.h, 3.0f,
                                                  rgbOf(th.buttonHover), 120u, 0u, 0u, 0.0f);
            }
            const char *itemText = n.items[idx] != nullptr ? n.items[idx] : "";
            const Rect rr{row.x + 8.0f, row.y, maxf(0.0f, row.w - 16.0f), row.h};
            const Color tc = idx == n.selected ? th.text : th.textDim;
            drawTextAligned(rr, itemText, static_cast<i32>(fs), rgbOf(tc), 255u, Align::Start,
                            idx == n.selected, intersectRect(listClip, row));
        }
        if (hasBar) {
            const f32 trackX = n.rect.x + n.rect.w - 9.0f;
            const f32 trackY = n.rect.y + 4.0f;
            const f32 trackH = maxf(8.0f, n.rect.h - 8.0f);
            backend::overlay::fillRoundedRect(target, targetW, targetH, oc, trackX, trackY, 5.0f,
                                              trackH, 2.5f, rgbOf(th.track), 255u, 0u, 0u, 0.0f);
            const f32 thumbH = maxf(14.0f, trackH * static_cast<f32>(rows) /
                                               static_cast<f32>(n.itemCount));
            const i32 maxScroll = static_cast<i32>(n.itemCount) - static_cast<i32>(rows);
            const f32 frac = maxScroll > 0
                                 ? static_cast<f32>(n.scroll) / static_cast<f32>(maxScroll)
                                 : 0.0f;
            const f32 thumbY = trackY + (trackH - thumbH) * clampf(frac, 0.0f, 1.0f);
            backend::overlay::fillRoundedRect(target, targetW, targetH, oc, trackX, thumbY, 5.0f,
                                              thumbH, 2.5f, rgbOf(th.accent), 230u, 0u, 0u,
                                              0.0f);
        }
        focusRing(n);
        break;
    }
    case kNodeTabs: {
        const i32 fs = n.fontSize > 0 ? n.fontSize : static_cast<i32>(th.fontSize);
        backend::overlay::fillRect(target, targetW, targetH, oc, n.rect.x, n.rect.y + n.rect.h - 1.0f,
                                   n.rect.w, 1.0f, rgbOf(th.separator), 255u);
        f32 x = n.rect.x;
        for (u32 i = 0; i < n.itemCount && n.items != nullptr; ++i) {
            const char *label = n.items[i] != nullptr ? n.items[i] : "";
            const f32 w = tabWidthFor(label, fs, n.tabPadding, n.tabMinWidth);
            if (x >= n.rect.x + n.rect.w) {
                break;
            }
            const f32 drawnW = minf(w, n.rect.x + n.rect.w - x);
            const Rect tab{x, n.rect.y, drawnW, maxf(0.0f, n.rect.h - 2.0f)};
            const bool active = static_cast<i32>(i) == n.selected;
            const bool hov = tab.contains(input.mouse) && n.hovered;
            const Color fill = active ? th.button : (hov ? th.buttonHover : Color::clear());
            if (fill.a != 0u) {
                backend::overlay::fillRoundedRect(target, targetW, targetH, oc, tab.x, tab.y,
                                                  tab.w, tab.h, th.radius, rgbOf(fill), fill.a,
                                                  0u, 0u, 0.0f);
            }
            const Color tc = active ? th.text : th.textDim;
            drawTextAligned(tab, label, fs, rgbOf(tc), 255u, Align::Center, active,
                            intersectRect(n.clip, tab));
            if (active) {
                backend::overlay::fillRect(target, targetW, targetH, oc, tab.x + 6.0f,
                                           tab.y + tab.h - 2.0f, maxf(0.0f, tab.w - 12.0f), 2.0f,
                                           rgbOf(th.accent), 255u);
            }
            x += w;
        }
        focusRing(n);
        break;
    }
    default:
        break;
    }
}

void Context::Impl::navFocus(bool prev) noexcept
{
    if (prevFocusCount == 0u || prevFocus == nullptr) {
        return;
    }
    i32 index = -1;
    for (u32 i = 0; i < prevFocusCount; ++i) {
        if (prevFocus[i] == focused) {
            index = static_cast<i32>(i);
            break;
        }
    }
    if (index < 0) {
        focused = prev ? prevFocus[prevFocusCount - 1u] : prevFocus[0];
        return;
    }
    const i32 count = static_cast<i32>(prevFocusCount);
    if (prev) {
        index = (index + count - 1) % count;
    } else {
        index = (index + 1) % count;
    }
    focused = prevFocus[index];
}

void Context::Impl::beginFrame(u32 *pixels, u32 width, u32 height, const Input &in) noexcept
{
    if (!initialized && !init()) {
        return;
    }
    target = pixels;
    targetW = width;
    targetH = height;
    screenW = static_cast<f32>(width);
    screenH = static_cast<f32>(height);
    input = in;
    ++frame;

    for (u32 k = 0; k < 256u; ++k) {
        pressedKeys[k] = input.keys[k] && !prevKeys[k];
        prevKeys[k] = input.keys[k];
    }
    gpUp = input.gamepad.connected && (input.gamepad.up || input.gamepad.leftY < -0.5f);
    gpDown = input.gamepad.connected && (input.gamepad.down || input.gamepad.leftY > 0.5f);
    gpLeft = input.gamepad.connected && (input.gamepad.left || input.gamepad.leftX < -0.5f);
    gpRight = input.gamepad.connected && (input.gamepad.right || input.gamepad.leftX > 0.5f);
    gpConfirm = input.gamepad.connected && input.gamepad.confirm;
    gpPressUp = gpUp && !gpPrevUp;
    gpPressDown = gpDown && !gpPrevDown;
    gpPressLeft = gpLeft && !gpPrevLeft;
    gpPressRight = gpRight && !gpPrevRight;
    gpPressConfirm = gpConfirm && !gpPrevConfirm;
    gpPrevUp = gpUp;
    gpPrevDown = gpDown;
    gpPrevLeft = gpLeft;
    gpPrevRight = gpRight;
    gpPrevConfirm = gpConfirm;

    released = prevMouseDown && !input.mouseDown;
    prevMouseDown = input.mouseDown;

    nodeCount = 0;
    depth = 1;
    stack[0] = 0;
    orderCounter = 0;
    clicked = kNoId;
    pressed = kNoId;

    if (nodes == nullptr) {
        return;
    }
    Node &root = nodes[0];
    root = Node{};
    root.kind = kNodePanel;
    root.id = kNoId;
    root.parent = -1;
    root.panel.direction = Dir::Column;
    root.panel.align = Align::Stretch;
    root.panel.justify = Justify::Start;
    root.panel.padding = 0.0f;
    root.panel.gap = 0.0f;
    root.rect = Rect{0.0f, 0.0f, screenW, screenH};
    root.clip = root.rect;
    root.desiredW = screenW;
    root.desiredH = screenH;
    root.enabled = true;
    nodeCount = 1;

    // Keyboard and gamepad focus navigation uses the focusables of the
    // previous frame, so dispatching the arrows only needs their kind.
    const WidgetState *focusedState = findState(focused);
    const u8 focusedKind = focusedState != nullptr ? focusedState->kind
                                                   : static_cast<u8>(kNodeLabel);
    const bool shift = input.keys[0x10];
    const bool consumeVertical = focusedKind == kNodeList;
    const bool consumeHorizontal = focusedKind == kNodeSlider || focusedKind == kNodeTabs ||
                                   focusedKind == kNodeTextField;
    const bool navPrev = (pressedKeys[0x09] && shift) ||
                         (!consumeVertical && (pressedKeys[0x26] || gpPressUp)) ||
                         (!consumeHorizontal && (pressedKeys[0x25] || gpPressLeft));
    const bool navNext = (pressedKeys[0x09] && !shift) ||
                         (!consumeVertical && (pressedKeys[0x28] || gpPressDown)) ||
                         (!consumeHorizontal && (pressedKeys[0x27] || gpPressRight));
    if (navPrev && !navNext) {
        navFocus(true);
    } else if (navNext && !navPrev) {
        navFocus(false);
    }

    // Mouse focus and press/release routing against the previous layout.
    Vec2 pressPoint = input.mouseClick;
    if (pressPoint.x == 0.0f && pressPoint.y == 0.0f) {
        pressPoint = input.mouse;
    }
    if (pressedKeys[0x1B] && focused != kNoId) {
        focused = kNoId;
    }
    if (input.mousePressed) {
        const Id hit = hitTest(pressPoint);
        if (hit != kNoId) {
            active = hit;
            pressed = hit;
            const WidgetState *st = findState(hit);
            if (st != nullptr && st->focusable) {
                focused = hit;
            }
        } else {
            active = kNoId;
            focused = kNoId;
        }
    }
    if (active != kNoId && !input.mouseDown) {
        if (released || input.mousePressed) {
            const Id hit = hitTest(input.mouse);
            if (hit == active) {
                clicked = active;
            }
        }
        active = kNoId;
    }

    // Widgets not visited this frame stop receiving clicks.
    for (u32 i = 0; i < stateCount; ++i) {
        states[i].present = false;
    }
}

void Context::Impl::endFrame() noexcept
{
    if (!initialized || nodes == nullptr) {
        return;
    }
    while (depth > 1u) {
        --depth;
    }
    if (nodeCount == 0u) {
        return;
    }
    Node &root = nodes[0];
    computeDesired(0);
    root.desiredW = screenW;
    root.desiredH = screenH;
    root.rect = Rect{0.0f, 0.0f, screenW, screenH};
    root.clip = root.rect;
    layoutChildren(0, insetRect(root.rect, root.panel.padding), root.clip);

    curFocusCount = 0;
    for (u32 i = 0; i < nodeCount; ++i) {
        Node &n = nodes[i];
        if (n.id != kNoId) {
            WidgetState *st = findState(n.id);
            if (st != nullptr) {
                st->rect = n.rect;
                st->hasRect = true;
                st->present = true;
            }
        }
        if (n.kind != kNodePanel && n.kind != kNodeLabel && n.kind != kNodeSpacer) {
            n.focused = n.enabled && focused == n.id;
            n.hovered = n.enabled && n.rect.contains(input.mouse);
            n.pressed = n.enabled && active == n.id && input.mouseDown;
        }
        if (n.focusable && n.enabled && n.id != kNoId && curFocus != nullptr &&
            curFocusCount < kMaxFocus) {
            bool duplicate = false;
            for (u32 j = 0; j < curFocusCount; ++j) {
                if (curFocus[j] == n.id) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate) {
                curFocus[curFocusCount++] = n.id;
            }
        }
    }
    bool focusStillPresent = false;
    for (u32 i = 0; i < curFocusCount; ++i) {
        if (curFocus[i] == focused) {
            focusStillPresent = true;
            break;
        }
    }
    if (!focusStillPresent) {
        focused = kNoId;
    }
    if (prevFocus != nullptr) {
        prevFocusCount = curFocusCount;
        for (u32 i = 0; i < curFocusCount; ++i) {
            prevFocus[i] = curFocus[i];
        }
    }
    if (target != nullptr && targetW > 0u && targetH > 0u) {
        for (u32 i = 0; i < nodeCount; ++i) {
            drawNode(nodes[i]);
        }
    }
}

// ---------------------------------------------------------------- public API

Id hashId(const char *text) noexcept
{
    return hashId(text, kFnvOffset);
}

Id hashId(const char *text, u64 seed) noexcept
{
    u64 h = seed != 0u ? seed : kFnvOffset;
    if (text != nullptr) {
        const auto *bytes = reinterpret_cast<const unsigned char *>(text);
        while (*bytes != 0u) {
            h ^= static_cast<u64>(*bytes++);
            h *= kFnvPrime;
        }
    }
    if (h == 0u) {
        h = 1u;
    }
    return static_cast<Id>(h);
}

Context::Context() noexcept
{
    impl_ = new (std::nothrow) Impl();
}

Context::~Context()
{
    if (impl_ != nullptr) {
        impl_->shutdown();
        delete impl_;
        impl_ = nullptr;
    }
}

bool Context::init() noexcept
{
    return impl_ != nullptr && impl_->init();
}

void Context::shutdown() noexcept
{
    if (impl_ != nullptr) {
        impl_->shutdown();
    }
}

bool Context::ready() const noexcept
{
    return impl_ != nullptr && impl_->initialized;
}

void Context::setTheme(const Theme &theme) noexcept
{
    if (impl_ != nullptr) {
        impl_->theme = theme;
    }
}

const Theme &Context::theme() const noexcept
{
    return impl_ != nullptr ? impl_->theme : fallbackTheme();
}

void Context::beginFrame(u32 *pixels, u32 width, u32 height, const Input &input) noexcept
{
    if (impl_ != nullptr) {
        impl_->beginFrame(pixels, width, height, input);
    }
}

void Context::endFrame() noexcept
{
    if (impl_ != nullptr) {
        impl_->endFrame();
    }
}

f32 Context::width() const noexcept
{
    return impl_ != nullptr ? impl_->screenW : 0.0f;
}

f32 Context::height() const noexcept
{
    return impl_ != nullptr ? impl_->screenH : 0.0f;
}

const Input &Context::input() const noexcept
{
    static const Input empty{};
    return impl_ != nullptr ? impl_->input : empty;
}

bool Context::keyDown(u32 virtualKey) const noexcept
{
    return impl_ != nullptr && virtualKey < 256u && impl_->input.keys[virtualKey];
}

bool Context::keyPressed(u32 virtualKey) const noexcept
{
    return impl_ != nullptr && virtualKey < 256u && impl_->pressedKeys[virtualKey];
}

void Context::begin(const char *id, const PanelOptions &options) noexcept
{
    beginId(hashId(id != nullptr ? id : ""), options);
}

void Context::beginId(Id id, const PanelOptions &options) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    if (impl_->depth >= kMaxPanelDepth) {
        return;
    }
    Node *n = impl_->addNode(kNodePanel, id, options.item);
    impl_->stack[impl_->depth] =
        n != nullptr ? static_cast<i32>(impl_->nodeCount - 1u) : impl_->stack[impl_->depth - 1u];
    ++impl_->depth;
    if (n != nullptr) {
        n->panel = options;
        if (id != kNoId) {
            (void)impl_->getState(id, kNodePanel, false, false);
        }
    }
}

void Context::beginRect(const char *id, Rect rect, const PanelOptions &options) noexcept
{
    beginRectId(hashId(id != nullptr ? id : ""), rect, options);
}

void Context::beginRectId(Id id, Rect rect, const PanelOptions &options) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    if (impl_->depth >= kMaxPanelDepth) {
        return;
    }
    Node *n = impl_->addNode(kNodePanel, id, options.item);
    impl_->stack[impl_->depth] =
        n != nullptr ? static_cast<i32>(impl_->nodeCount - 1u) : impl_->stack[impl_->depth - 1u];
    ++impl_->depth;
    if (n != nullptr) {
        n->panel = options;
        n->absolute = true;
        n->rect = rect;
        n->desiredW = rect.w;
        n->desiredH = rect.h;
        if (id != kNoId) {
            (void)impl_->getState(id, kNodePanel, false, false);
        }
    }
}

void Context::end() noexcept
{
    if (impl_ != nullptr && impl_->depth > 1u) {
        --impl_->depth;
    }
}

void Context::spacer(const ItemOptions &options) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    Node *n = impl_->addNode(kNodeSpacer, kNoId, options);
    if (n == nullptr) {
        return;
    }
    n->desiredW = options.width > 0.0f ? options.width : 0.0f;
    n->desiredH = options.height > 0.0f ? options.height : 0.0f;
    if (n->desiredW < options.minWidth) {
        n->desiredW = options.minWidth;
    }
    if (n->desiredH < options.minHeight) {
        n->desiredH = options.minHeight;
    }
}

void Context::label(const char *text, const LabelOptions &options) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    const i32 fs = options.fontSize > 0 ? options.fontSize : static_cast<i32>(impl_->theme.fontSize);
    Node *n = impl_->addNode(kNodeLabel, kNoId, options.item);
    if (n == nullptr) {
        return;
    }
    n->text = text;
    n->fontSize = fs;
    n->bold = options.bold;
    n->textAlign = options.align;
    n->color = options.color;
    n->desiredW = options.item.width > 0.0f ? options.item.width : impl_->measure(text, fs) + 2.0f;
    n->desiredH = options.item.height > 0.0f ? options.item.height : static_cast<f32>(fs) + 2.0f;
    if (n->desiredW < options.item.minWidth) {
        n->desiredW = options.item.minWidth;
    }
    if (n->desiredH < options.item.minHeight) {
        n->desiredH = options.item.minHeight;
    }
}

bool Context::button(const char *text, const ButtonOptions &options) noexcept
{
    Id id = options.id != 0u ? options.id : hashId(text != nullptr ? text : "");
    return buttonId(id, text, options);
}

bool Context::buttonId(Id id, const char *text, const ButtonOptions &options) noexcept
{
    if (impl_ == nullptr || id == kNoId) {
        return false;
    }
    const Theme &th = impl_->theme;
    const i32 fs = options.fontSize > 0 ? options.fontSize : static_cast<i32>(th.fontSize);
    Node *n = impl_->addNode(kNodeButton, id, options.item);
    if (n == nullptr) {
        return false;
    }
    const bool enabled = options.item.enabled;
    n->text = text;
    n->fontSize = fs;
    n->primary = options.primary;
    n->paddingX = options.paddingX > 0.0f ? options.paddingX : 14.0f;
    n->focusable = enabled;
    n->clickable = enabled;
    const f32 tw = impl_->measure(text, fs);
    n->desiredW = options.item.width > 0.0f ? options.item.width : tw + 2.0f * n->paddingX;
    n->desiredH = options.item.height > 0.0f ? options.item.height : th.controlHeight;
    if (n->desiredW < options.item.minWidth) {
        n->desiredW = options.item.minWidth;
    }
    if (n->desiredH < options.item.minHeight) {
        n->desiredH = options.item.minHeight;
    }
    WidgetState *st = impl_->getState(id, kNodeButton, n->focusable, n->clickable);
    (void)st;
    const bool keyActivate = enabled && impl_->focused == id &&
                             (impl_->pressedKeys[0x0D] || impl_->pressedKeys[0x20] ||
                              impl_->gpPressConfirm);
    const bool click = enabled && impl_->clicked == id;
    return click || keyActivate;
}

bool Context::checkbox(const char *label, bool &value, const CheckboxOptions &options) noexcept
{
    Id id = options.id != 0u ? options.id : hashId(label != nullptr ? label : "");
    return checkboxId(id, label, value, options);
}

bool Context::checkboxId(Id id, const char *label, bool &value,
                         const CheckboxOptions &options) noexcept
{
    if (impl_ == nullptr || id == kNoId) {
        return false;
    }
    const Theme &th = impl_->theme;
    const i32 fs = options.fontSize > 0 ? options.fontSize : static_cast<i32>(th.fontSize);
    Node *n = impl_->addNode(kNodeCheckbox, id, options.item);
    if (n == nullptr) {
        return false;
    }
    const bool enabled = options.item.enabled;
    const f32 box = 16.0f;
    const f32 gap = 8.0f;
    n->text = label;
    n->fontSize = fs;
    n->focusable = enabled;
    n->clickable = enabled;
    const f32 tw = impl_->measure(label, fs);
    n->desiredW = options.item.width > 0.0f ? options.item.width : box + gap + tw;
    n->desiredH = options.item.height > 0.0f ? options.item.height
                                             : maxf(th.controlHeight, box + 4.0f);
    if (n->desiredW < options.item.minWidth) {
        n->desiredW = options.item.minWidth;
    }
    if (n->desiredH < options.item.minHeight) {
        n->desiredH = options.item.minHeight;
    }
    WidgetState *st = impl_->getState(id, kNodeCheckbox, n->focusable, n->clickable);
    bool toggled = false;
    if (st != nullptr) {
        if (!st->initialized) {
            st->checked = value;
            st->initialized = true;
        }
        const bool keyActivate = enabled && impl_->focused == id &&
                                 (impl_->pressedKeys[0x0D] || impl_->pressedKeys[0x20] ||
                                  impl_->gpPressConfirm);
        if (keyActivate || (enabled && impl_->clicked == id)) {
            st->checked = !st->checked;
            toggled = true;
        }
        value = st->checked;
        n->checked = st->checked;
    } else {
        n->checked = value;
    }
    return toggled;
}

bool Context::textField(const char *id, char *buffer, usize capacity,
                        const TextFieldOptions &options) noexcept
{
    const Id widgetId = options.id != 0u ? options.id
                                         : hashId(id != nullptr ? id : "textfield");
    return textFieldId(widgetId, buffer, capacity, options);
}

bool Context::textFieldId(Id id, char *buffer, usize capacity,
                          const TextFieldOptions &options) noexcept
{
    if (impl_ == nullptr || id == kNoId) {
        return false;
    }
    const Theme &th = impl_->theme;
    const i32 fs = options.fontSize > 0 ? options.fontSize : static_cast<i32>(th.fontSize);
    Node *n = impl_->addNode(kNodeTextField, id, options.item);
    if (n == nullptr) {
        return false;
    }
    const bool enabled = options.item.enabled;
    n->text = options.placeholder;
    n->buffer = buffer;
    n->capacity = capacity;
    n->fontSize = fs;
    n->focusable = enabled;
    n->clickable = enabled;
    n->desiredW = options.item.width > 0.0f ? options.item.width : 180.0f;
    n->desiredH = options.item.height > 0.0f ? options.item.height : th.controlHeight;
    if (n->desiredW < options.item.minWidth) {
        n->desiredW = options.item.minWidth;
    }
    if (n->desiredH < options.item.minHeight) {
        n->desiredH = options.item.minHeight;
    }
    WidgetState *st = impl_->getState(id, kNodeTextField, n->focusable, n->clickable);
    bool changed = false;
    if (st == nullptr || buffer == nullptr || capacity == 0u) {
        return false;
    }
    usize len = std::strlen(buffer);
    if (len >= capacity) {
        len = capacity - 1u;
        buffer[len] = '\0';
    }
    if (!st->initialized) {
        st->cursor = static_cast<i32>(len);
        st->initialized = true;
    }
    if (st->cursor < 0) {
        st->cursor = 0;
    }
    if (static_cast<usize>(st->cursor) > len) {
        st->cursor = static_cast<i32>(len);
    }
    i32 cursor = st->cursor;
    if (enabled && impl_->focused == id) {
        if (impl_->pressedKeys[0x1B] || impl_->pressedKeys[0x0D]) {
            impl_->focused = kNoId;
        } else {
            if (impl_->pressedKeys[0x25] && cursor > 0) {
                --cursor;
            }
            if (impl_->pressedKeys[0x27] && static_cast<usize>(cursor) < len) {
                ++cursor;
            }
            if (impl_->pressedKeys[0x24]) {
                cursor = 0;
            }
            if (impl_->pressedKeys[0x23]) {
                cursor = static_cast<i32>(len);
            }
            if (impl_->pressedKeys[0x08] && cursor > 0 && len > 0u) {
                for (usize i = static_cast<usize>(cursor) - 1u; i < len; ++i) {
                    buffer[i] = buffer[i + 1u];
                }
                --cursor;
                --len;
                changed = true;
            }
            if (impl_->pressedKeys[0x2E] && static_cast<usize>(cursor) < len) {
                for (usize i = static_cast<usize>(cursor); i < len; ++i) {
                    buffer[i] = buffer[i + 1u];
                }
                --len;
                changed = true;
            }
            usize limit = options.maxLength > 0u ? options.maxLength : capacity - 1u;
            if (limit > capacity - 1u) {
                limit = capacity - 1u;
            }
            if (impl_->input.nextChar != nullptr) {
                u32 guard = 0;
                while (guard++ < 128u) {
                    const char c = impl_->input.nextChar(impl_->input.charUser);
                    if (c == 0) {
                        break;
                    }
                    if (c < 32 || c > 126) {
                        continue;
                    }
                    if (len < limit && cursor >= 0 &&
                        static_cast<usize>(cursor) <= len) {
                        const usize at = static_cast<usize>(cursor);
                        for (usize i = len; i > at; --i) {
                            buffer[i] = buffer[i - 1u];
                        }
                        buffer[at] = c;
                        ++cursor;
                        ++len;
                        buffer[len] = '\0';
                        changed = true;
                    }
                }
            }
        }
    }
    st->cursor = cursor;
    n->cursor = cursor;
    return changed;
}

bool Context::slider(const char *id, f32 &value, f32 minValue, f32 maxValue,
                     const SliderOptions &options) noexcept
{
    const Id widgetId = options.id != 0u ? options.id : hashId(id != nullptr ? id : "slider");
    return sliderId(widgetId, value, minValue, maxValue, options);
}

bool Context::sliderId(Id id, f32 &value, f32 minValue, f32 maxValue,
                       const SliderOptions &options) noexcept
{
    if (impl_ == nullptr || id == kNoId) {
        return false;
    }
    if (maxValue < minValue) {
        const f32 tmp = minValue;
        minValue = maxValue;
        maxValue = tmp;
    }
    const Theme &th = impl_->theme;
    const i32 fs = options.fontSize > 0 ? options.fontSize : static_cast<i32>(th.fontSize);
    Node *n = impl_->addNode(kNodeSlider, id, options.item);
    if (n == nullptr) {
        return false;
    }
    const bool enabled = options.item.enabled;
    const bool hasLabel = options.label != nullptr && options.label[0] != '\0';
    const f32 labelH = hasLabel ? static_cast<f32>(fs) + 4.0f : 0.0f;
    n->text = options.label;
    n->fontSize = fs;
    n->minValue = minValue;
    n->maxValue = maxValue;
    n->focusable = enabled;
    n->clickable = enabled;
    const f32 intrinsicW = maxf(160.0f, hasLabel ? impl_->measure(options.label, fs) + 70.0f : 160.0f);
    n->desiredW = options.item.width > 0.0f ? options.item.width : intrinsicW;
    n->desiredH = options.item.height > 0.0f ? options.item.height : labelH + 24.0f;
    if (n->desiredW < options.item.minWidth) {
        n->desiredW = options.item.minWidth;
    }
    if (n->desiredH < options.item.minHeight) {
        n->desiredH = options.item.minHeight;
    }
    WidgetState *st = impl_->getState(id, kNodeSlider, n->focusable, n->clickable);
    if (st == nullptr) {
        n->value = clampf(value, minValue, maxValue);
        value = n->value;
        return false;
    }
    if (!st->initialized) {
        st->value = clampf(value, minValue, maxValue);
        st->initialized = true;
    } else {
        st->value = clampf(st->value, minValue, maxValue);
    }
    const f32 oldValue = st->value;
    f32 v = oldValue;
    if (enabled && impl_->focused == id && maxValue > minValue) {
        const f32 step = options.step > 0.0f ? options.step : (maxValue - minValue) / 100.0f;
        if (impl_->pressedKeys[0x25] || impl_->gpPressLeft) {
            v -= step;
        }
        if (impl_->pressedKeys[0x27] || impl_->gpPressRight) {
            v += step;
        }
        if (impl_->pressedKeys[0x24]) {
            v = minValue;
        }
        if (impl_->pressedKeys[0x23]) {
            v = maxValue;
        }
    }
    if (enabled && impl_->active == id && impl_->input.mouseDown && maxValue > minValue &&
        st->hasRect) {
        const f32 knobR = 7.0f;
        const f32 trackX = st->rect.x + knobR;
        const f32 trackW = st->rect.w - 2.0f * knobR;
        if (trackW > 0.5f) {
            const f32 t = clampf((impl_->input.mouse.x - trackX) / trackW, 0.0f, 1.0f);
            v = minValue + t * (maxValue - minValue);
        }
    }
    v = clampf(v, minValue, maxValue);
    st->value = v;
    value = v;
    n->value = v;
    return v != oldValue;
}

bool Context::list(const char *id, const char *const *items, u32 count, i32 &selected,
                   const ListOptions &options) noexcept
{
    const Id widgetId = options.id != 0u ? options.id : hashId(id != nullptr ? id : "list");
    return listId(widgetId, items, count, selected, options);
}

bool Context::listId(Id id, const char *const *items, u32 count, i32 &selected,
                     const ListOptions &options) noexcept
{
    if (impl_ == nullptr || id == kNoId) {
        return false;
    }
    const Theme &th = impl_->theme;
    const i32 fs = options.fontSize > 0 ? options.fontSize : static_cast<i32>(th.fontSize);
    const u32 rows = options.visibleRows > 0 ? static_cast<u32>(options.visibleRows) : 4u;
    const f32 rowH = options.rowHeight > 0.0f ? options.rowHeight : 24.0f;
    Node *n = impl_->addNode(kNodeList, id, options.item);
    if (n == nullptr) {
        return false;
    }
    const bool enabled = options.item.enabled;
    n->items = items;
    n->itemCount = count;
    n->fontSize = fs;
    n->rowHeight = rowH;
    n->visibleRows = rows;
    n->focusable = enabled;
    n->clickable = enabled;
    f32 maxTextW = 0.0f;
    if (items != nullptr) {
        for (u32 i = 0; i < count; ++i) {
            const f32 w = impl_->measure(items[i], fs);
            if (w > maxTextW) {
                maxTextW = w;
            }
        }
    }
    n->desiredW = options.item.width > 0.0f ? options.item.width
                                            : maxf(160.0f, maxTextW + 36.0f);
    n->desiredH = options.item.height > 0.0f ? options.item.height
                                             : static_cast<f32>(rows) * rowH + 8.0f;
    if (n->desiredW < options.item.minWidth) {
        n->desiredW = options.item.minWidth;
    }
    if (n->desiredH < options.item.minHeight) {
        n->desiredH = options.item.minHeight;
    }
    WidgetState *st = impl_->getState(id, kNodeList, n->focusable, n->clickable);
    bool changed = false;
    if (st == nullptr) {
        selected = count > 0u ? (selected < 0 ? 0 : (static_cast<u32>(selected) >= count
                                                        ? static_cast<i32>(count) - 1
                                                        : selected))
                              : -1;
        n->selected = selected;
        return false;
    }
    if (count == 0u) {
        st->selected = -1;
        st->scroll = 0;
    } else {
        if (!st->initialized) {
            st->selected = selected;
            st->initialized = true;
        }
        if (st->selected < 0) {
            st->selected = 0;
        }
        if (static_cast<u32>(st->selected) >= count) {
            st->selected = static_cast<i32>(count) - 1;
        }
    }
    const i32 oldSelected = st->selected;
    if (enabled && count > 0u && impl_->focused == id) {
        if (impl_->pressedKeys[0x26] || impl_->gpPressUp) {
            if (st->selected > 0) {
                --st->selected;
            }
        }
        if (impl_->pressedKeys[0x28] || impl_->gpPressDown) {
            if (static_cast<u32>(st->selected) + 1u < count) {
                ++st->selected;
            }
        }
        if (impl_->pressedKeys[0x24]) {
            st->selected = 0;
        }
        if (impl_->pressedKeys[0x23]) {
            st->selected = static_cast<i32>(count) - 1;
        }
    }
    if (enabled && count > 0u && impl_->clicked == id && st->hasRect) {
        const f32 rel = impl_->input.mouse.y - (st->rect.y + 4.0f);
        const i32 row = static_cast<i32>(std::floor(rel / rowH));
        const i32 idx = st->scroll + row;
        if (row >= 0 && static_cast<u32>(row) < rows && idx >= 0 &&
            static_cast<u32>(idx) < count) {
            st->selected = idx;
        }
    }
    const i32 maxScroll = count > rows ? static_cast<i32>(count - rows) : 0;
    if (enabled && st->hasRect && st->rect.contains(impl_->input.mouse) &&
        impl_->input.wheel != 0.0f) {
        st->scroll -= impl_->input.wheel > 0.0f ? 1 : -1;
    }
    if (st->selected >= 0) {
        if (st->selected < st->scroll) {
            st->scroll = st->selected;
        }
        if (static_cast<u32>(st->selected) >= static_cast<u32>(st->scroll) + rows) {
            st->scroll = st->selected - static_cast<i32>(rows) + 1;
        }
    }
    st->scroll = st->scroll < 0 ? 0 : (st->scroll > maxScroll ? maxScroll : st->scroll);
    changed = st->selected != oldSelected;
    selected = count > 0u ? st->selected : -1;
    n->selected = st->selected;
    n->scroll = st->scroll;
    return changed;
}

bool Context::tabs(const char *id, const char *const *labels, u32 count, u32 &selected,
                   const TabsOptions &options) noexcept
{
    const Id widgetId = options.id != 0u ? options.id : hashId(id != nullptr ? id : "tabs");
    return tabsId(widgetId, labels, count, selected, options);
}

bool Context::tabsId(Id id, const char *const *labels, u32 count, u32 &selected,
                     const TabsOptions &options) noexcept
{
    if (impl_ == nullptr || id == kNoId) {
        return false;
    }
    const Theme &th = impl_->theme;
    const i32 fs = options.fontSize > 0 ? options.fontSize : static_cast<i32>(th.fontSize);
    const f32 tabPadding = options.tabPadding > 0.0f ? options.tabPadding : 12.0f;
    const f32 tabMinWidth = options.tabMinWidth > 0.0f ? options.tabMinWidth : 64.0f;
    Node *n = impl_->addNode(kNodeTabs, id, options.item);
    if (n == nullptr) {
        return false;
    }
    const bool enabled = options.item.enabled;
    n->items = labels;
    n->itemCount = count;
    n->fontSize = fs;
    n->tabPadding = tabPadding;
    n->tabMinWidth = tabMinWidth;
    n->focusable = enabled;
    n->clickable = enabled;
    f32 sumW = 0.0f;
    if (labels != nullptr) {
        for (u32 i = 0; i < count; ++i) {
            sumW += tabWidthFor(labels[i], fs, tabPadding, tabMinWidth);
        }
    }
    n->desiredW = options.item.width > 0.0f ? options.item.width : sumW;
    n->desiredH = options.item.height > 0.0f ? options.item.height
                                             : maxf(30.0f, static_cast<f32>(fs) + 16.0f);
    if (n->desiredW < options.item.minWidth) {
        n->desiredW = options.item.minWidth;
    }
    if (n->desiredH < options.item.minHeight) {
        n->desiredH = options.item.minHeight;
    }
    WidgetState *st = impl_->getState(id, kNodeTabs, n->focusable, n->clickable);
    bool changed = false;
    if (st == nullptr) {
        selected = count > 0u && selected >= count ? count - 1u : (count > 0u ? selected : 0u);
        n->selected = count > 0u ? static_cast<i32>(selected) : 0;
        return false;
    }
    if (count == 0u) {
        st->selected = 0;
        selected = 0u;
        n->selected = 0;
        return false;
    }
    if (!st->initialized) {
        st->selected = selected >= count ? static_cast<i32>(count) - 1u : static_cast<i32>(selected);
        st->initialized = true;
    }
    if (st->selected < 0) {
        st->selected = 0;
    }
    if (static_cast<u32>(st->selected) >= count) {
        st->selected = static_cast<i32>(count) - 1u;
    }
    const i32 oldSelected = st->selected;
    if (enabled && impl_->focused == id) {
        if (impl_->pressedKeys[0x25] || impl_->gpPressLeft) {
            if (st->selected > 0) {
                --st->selected;
            }
        }
        if (impl_->pressedKeys[0x27] || impl_->gpPressRight) {
            if (static_cast<u32>(st->selected) + 1u < count) {
                ++st->selected;
            }
        }
        if (impl_->pressedKeys[0x24]) {
            st->selected = 0;
        }
        if (impl_->pressedKeys[0x23]) {
            st->selected = static_cast<i32>(count) - 1;
        }
    }
    if (enabled && impl_->clicked == id && st->hasRect && labels != nullptr) {
        const f32 rel = impl_->input.mouse.x - st->rect.x;
        f32 x = 0.0f;
        for (u32 i = 0; i < count; ++i) {
            const f32 w = tabWidthFor(labels[i], fs, tabPadding, tabMinWidth);
            if (rel >= x && rel < x + w) {
                st->selected = static_cast<i32>(i);
                break;
            }
            x += w;
        }
    }
    changed = st->selected != oldSelected;
    selected = static_cast<u32>(st->selected);
    n->selected = st->selected;
    return changed;
}

Id Context::focusedId() const noexcept
{
    return impl_ != nullptr ? impl_->focused : kNoId;
}

Id Context::activeId() const noexcept
{
    return impl_ != nullptr ? impl_->active : kNoId;
}

bool Context::isFocused(Id id) const noexcept
{
    return impl_ != nullptr && id != kNoId && impl_->focused == id;
}

bool Context::isChecked(Id id) const noexcept
{
    if (impl_ == nullptr) {
        return false;
    }
    const WidgetState *st = impl_->findState(id);
    return st != nullptr ? st->checked : false;
}

f32 Context::stateValue(Id id) const noexcept
{
    if (impl_ == nullptr) {
        return 0.0f;
    }
    const WidgetState *st = impl_->findState(id);
    return st != nullptr ? st->value : 0.0f;
}

i32 Context::stateSelection(Id id) const noexcept
{
    if (impl_ == nullptr) {
        return 0;
    }
    const WidgetState *st = impl_->findState(id);
    return st != nullptr ? st->selected : 0;
}

const Rect *Context::widgetRect(Id id) const noexcept
{
    if (impl_ == nullptr) {
        return nullptr;
    }
    const WidgetState *st = impl_->findState(id);
    if (st == nullptr || !st->hasRect) {
        return nullptr;
    }
    return &st->rect;
}

f32 Context::measureText(const char *text, i32 pixelSize) const noexcept
{
    if (impl_ == nullptr) {
        return text != nullptr && pixelSize > 0
                   ? static_cast<f32>(std::strlen(text)) * static_cast<f32>(pixelSize) * 0.6f
                   : 0.0f;
    }
    return impl_->measure(text, pixelSize);
}

i32 Context::textWidth(const char *text, i32 pixelSize) const noexcept
{
    return static_cast<i32>(measureText(text, pixelSize) + 0.5f);
}

void Context::drawTextPixels(u32 *pixels, u32 width, u32 height, i32 x, i32 y, const char *text,
                             i32 pixelSize, u32 rgb, u8 alpha, bool bold) const noexcept
{
    if (impl_ == nullptr || impl_->atlas == nullptr) {
        return;
    }
    const Rect clip{0.0f, 0.0f, static_cast<f32>(width), static_cast<f32>(height)};
    impl_->drawTextRaw(pixels, width, height, static_cast<f32>(x), static_cast<f32>(y), text,
                       pixelSize, rgb, alpha, clip, bold);
}

} // namespace apex::ui
