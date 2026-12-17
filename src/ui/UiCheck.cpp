// Headless check of the immediate UI.
//
// Exercises the full menu (tabs, list, text field, slider, checkbox, buttons),
// flexbox grow/shrink/padding/gap, persistent state by stable ID, keyboard,
// mouse and gamepad focus, and the SDF font. With APEX_UI_SHOT_DIR set it also
// writes BMP captures of the menu in several states.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "apex/Renderbud.h"

namespace {

using namespace apex;

constexpr u32 kWidth = 960;
constexpr u32 kHeight = 540;

u32 gPixels[kWidth * kHeight]{};

struct CharQueue {
    const char *text = nullptr;
    usize at = 0;
};

char popChar(void *user) noexcept
{
    auto *queue = static_cast<CharQueue *>(user);
    if (queue == nullptr || queue->text == nullptr) {
        return 0;
    }
    const char c = queue->text[queue->at];
    if (c == '\0') {
        return 0;
    }
    ++queue->at;
    return c;
}

bool saveBmp(const char *path, const u32 *pixels, u32 width, u32 height) noexcept
{
    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        return false;
    }
    const u32 rowBytes = width * 3u;
    const u32 padding = (4u - (rowBytes % 4u)) % 4u;
    const u32 imageBytes = (rowBytes + padding) * height;
    const u32 fileBytes = 54u + imageBytes;
    apex::u8 header[54]{};
    header[0] = 'B';
    header[1] = 'M';
    header[2] = static_cast<apex::u8>(fileBytes);
    header[3] = static_cast<apex::u8>(fileBytes >> 8);
    header[4] = static_cast<apex::u8>(fileBytes >> 16);
    header[5] = static_cast<apex::u8>(fileBytes >> 24);
    header[10] = 54u;
    header[14] = 40u;
    header[18] = static_cast<apex::u8>(width);
    header[19] = static_cast<apex::u8>(width >> 8);
    header[20] = static_cast<apex::u8>(width >> 16);
    header[21] = static_cast<apex::u8>(width >> 24);
    header[22] = static_cast<apex::u8>(height);
    header[23] = static_cast<apex::u8>(height >> 8);
    header[24] = static_cast<apex::u8>(height >> 16);
    header[25] = static_cast<apex::u8>(height >> 24);
    header[26] = 1u;
    header[28] = 24u;
    header[34] = static_cast<apex::u8>(imageBytes);
    header[35] = static_cast<apex::u8>(imageBytes >> 8);
    header[36] = static_cast<apex::u8>(imageBytes >> 16);
    header[37] = static_cast<apex::u8>(imageBytes >> 24);
    bool ok = std::fwrite(header, 1, sizeof(header), file) == sizeof(header);
    const apex::u8 pad[3] = {0, 0, 0};
    for (u32 y = height; ok && y > 0; --y) {
        const u32 *row = pixels + static_cast<apex::usize>(y - 1u) * width;
        for (u32 x = 0; ok && x < width; ++x) {
            const u32 texel = row[x];
            const apex::u8 bgr[3] = {static_cast<apex::u8>(texel), static_cast<apex::u8>(texel >> 8),
                                     static_cast<apex::u8>(texel >> 16)};
            ok = std::fwrite(bgr, 1, 3, file) == 3;
        }
        if (ok && padding > 0) {
            ok = std::fwrite(pad, 1, padding, file) == padding;
        }
    }
    std::fclose(file);
    return ok;
}

int gFailures = 0;

void check(bool condition, const char *what) noexcept
{
    if (!condition) {
        std::fprintf(stderr, "[ui check] FAIL: %s\n", what);
        ++gFailures;
    }
}

void checkNear(f32 actual, f32 expected, f32 tolerance, const char *what) noexcept
{
    if (std::fabs(actual - expected) > tolerance) {
        std::fprintf(stderr, "[ui check] FAIL: %s (got %.2f, expected %.2f)\n", what,
                     static_cast<double>(actual), static_cast<double>(expected));
        ++gFailures;
    }
}

struct MenuState {
    u32 tab = 0;
    i32 listSelected = 0;
    f32 volume = 0.5f;
    bool fullscreen = true;
    bool vsync = false;
    char name[48] = "Player";
    int clicks = 0;
    int applyClicks = 0;
    int quitClicks = 0;
};

const char *const kTabs[] = {"Game", "Video", "Audio"};
const char *const kMaps[] = {"Courtyard", "Arena", "Track", "Tower", "Cavern", "Harbor"};

void buildMenu(ui::Context &ctx, MenuState &state, const ui::Input &input) noexcept
{
    ctx.beginFrame(gPixels, kWidth, kHeight, input);
    const ui::Theme &th = ctx.theme();

    ui::PanelOptions screen;
    screen.item.width = ctx.width();
    screen.item.height = ctx.height();
    screen.direction = ui::Dir::Column;
    screen.align = ui::Align::Center;
    screen.justify = ui::Justify::Center;
    screen.background = ui::Color::rgb(0x0b0e16, 190);
    ctx.beginId(ui::hashId("screen"), screen);

    ui::PanelOptions card;
    card.item.width = 440.0f;
    card.padding = 18.0f;
    card.gap = 10.0f;
    card.radius = 10.0f;
    card.background = th.panelBg;
    card.border = th.panelBorder;
    card.borderWidth = 1.0f;
    ctx.beginId(ui::hashId("card"), card);

    ui::LabelOptions title;
    title.fontSize = 24;
    title.bold = true;
    title.align = ui::Align::Center;
    ctx.label("Renderbud Menu", title);

    bool tabChanged = ctx.tabs("menu.tabs", kTabs, 3u, state.tab);
    (void)tabChanged;

    if (state.tab == 0u) {
        ui::ListOptions lo;
        lo.visibleRows = 3;
        lo.rowHeight = 24.0f;
        (void)ctx.list("menu.maps", kMaps, 6u, state.listSelected, lo);
        ui::TextFieldOptions fo;
        fo.placeholder = "Player name";
        (void)ctx.textField("menu.name", state.name, sizeof(state.name), fo);
        ui::CheckboxOptions co;
        co.id = ui::hashId("menu.vsync");
        (void)ctx.checkbox("Vertical sync", state.vsync, co);
    } else if (state.tab == 1u) {
        ui::SliderOptions so;
        so.label = "Brightness";
        f32 brightness = state.volume;
        if (ctx.slider("menu.brightness", brightness, 0.0f, 1.0f, so)) {
            state.volume = brightness;
        }
        ui::CheckboxOptions co;
        co.id = ui::hashId("menu.fullscreen");
        (void)ctx.checkbox("Fullscreen", state.fullscreen, co);
        ui::LabelOptions dim;
        dim.color = th.textDim;
        ctx.label("Resolution 1280 x 720", dim);
    } else {
        ui::SliderOptions so;
        so.label = "Volume";
        f32 volume = state.volume;
        if (ctx.slider("menu.volume", volume, 0.0f, 1.0f, so)) {
            state.volume = volume;
        }
        ui::CheckboxOptions co;
        co.id = ui::hashId("menu.vsync");
        (void)ctx.checkbox("Vertical sync", state.vsync, co);
        co.id = ui::hashId("menu.fullscreen");
        (void)ctx.checkbox("Fullscreen", state.fullscreen, co);
    }

    // Buttons in a row: grow=1 on the primary button, fixed width on Quit,
    // gap and padding keep them inside the card.
    ui::PanelOptions row;
    row.direction = ui::Dir::Row;
    row.align = ui::Align::Center;
    row.gap = 8.0f;
    ctx.beginId(ui::hashId("card.buttons"), row);

    ui::ButtonOptions primary;
    primary.primary = true;
    primary.item.grow = 1.0f;
    if (ctx.button("Apply", primary)) {
        ++state.applyClicks;
    }
    ui::ButtonOptions quit;
    quit.item.width = 96.0f;
    if (ctx.button("Quit", quit)) {
        ++state.quitClicks;
    }
    ctx.end();
    ctx.end();
    ctx.end();

    ctx.endFrame();
}

struct ProbeLayout {
    f32 grow1W = 0.0f;
    f32 grow2W = 0.0f;
    f32 cardX = 0.0f;
    f32 cardY = 0.0f;
    f32 cardW = 0.0f;
};

// The probe strip is not visible; read the two spacers through a dedicated
// stateful widget pair instead (same layout engine, observable rectangles).
void buildLayoutProbe(ui::Context &ctx, const ui::Input &input, ProbeLayout &out) noexcept
{
    ctx.beginFrame(gPixels, kWidth, kHeight, input);
    ui::PanelOptions row;
    row.item.width = 300.0f;
    row.item.height = 30.0f;
    row.direction = ui::Dir::Row;
    row.gap = 10.0f;
    row.padding = 5.0f;
    ctx.beginId(ui::hashId("probe.row"), row);
    // Use buttons with explicit IDs and read widgetRect.
    ui::ButtonOptions b1;
    b1.id = ui::hashId("probe.a");
    b1.item.grow = 1.0f;
    b1.item.basis = 40.0f;
    b1.item.height = 20.0f;
    (void)ctx.buttonId(b1.id, "A", b1);
    ui::ButtonOptions b2;
    b2.id = ui::hashId("probe.b");
    b2.item.grow = 2.0f;
    b2.item.basis = 40.0f;
    b2.item.height = 20.0f;
    (void)ctx.buttonId(b2.id, "B", b2);
    ui::ButtonOptions b3;
    b3.id = ui::hashId("probe.c");
    b3.item.width = 100.0f;
    b3.item.shrink = 1.0f;
    b3.item.height = 20.0f;
    (void)ctx.buttonId(b3.id, "C", b3);
    ctx.end();

    // Shrink: two 100 px items in a 150 px row with gap 10 => 100 each shrink
    // to 70 each.
    ui::PanelOptions shrinkRow;
    shrinkRow.item.width = 150.0f;
    shrinkRow.item.height = 30.0f;
    shrinkRow.direction = ui::Dir::Row;
    shrinkRow.gap = 10.0f;
    shrinkRow.padding = 5.0f;
    ctx.beginId(ui::hashId("probe.shrink"), shrinkRow);
    ui::ButtonOptions s1;
    s1.id = ui::hashId("probe.s1");
    s1.item.width = 100.0f;
    s1.item.shrink = 1.0f;
    s1.item.height = 20.0f;
    (void)ctx.buttonId(s1.id, "S1", s1);
    ui::ButtonOptions s2;
    s2.id = ui::hashId("probe.s2");
    s2.item.width = 100.0f;
    s2.item.shrink = 1.0f;
    s2.item.height = 20.0f;
    (void)ctx.buttonId(s2.id, "S2", s2);
    ctx.end();
    ctx.endFrame();

    const ui::Rect *r1 = ctx.widgetRect(b1.id);
    const ui::Rect *r2 = ctx.widgetRect(b2.id);
    const ui::Rect *r3 = ctx.widgetRect(b3.id);
    if (r1 != nullptr) {
        out.grow1W = r1->w;
        out.cardX = r1->x;
        out.cardY = r1->y;
    }
    if (r2 != nullptr) {
        out.grow2W = r2->w;
    }
    if (r1 != nullptr && r3 != nullptr) {
        // Row content = 300 - 10 padding = 290; fixed C 100, gaps 20 => 170 for
        // A and B, split 1:2 by grow after a 40 px basis each: A = 40 + 30 = 70,
        // B = 40 + 60 = 100.
        checkNear(r1->w, 70.0f, 0.6f, "grow 1 width");
        checkNear(r2->w, 100.0f, 0.6f, "grow 2 width");
        checkNear(r3->x, r1->x + r1->w + r2->w + 20.0f, 0.6f, "grow gap placement");
        checkNear(r1->x, 5.0f, 0.6f, "row padding left");
        checkNear(r1->y, 5.0f, 0.6f, "row padding top");
    }
    const ui::Rect *sr1 = ctx.widgetRect(ui::hashId("probe.s1"));
    const ui::Rect *sr2 = ctx.widgetRect(ui::hashId("probe.s2"));
    if (sr1 != nullptr && sr2 != nullptr) {
        // Row width 150, padding 5 => 140 content; two 100 items + 10 gap = 210,
        // overflow 70 shared equally => each 65.
        checkNear(sr1->w, 65.0f, 0.6f, "shrink 1 width");
        checkNear(sr2->w, 65.0f, 0.6f, "shrink 2 width");
        checkNear(sr2->x, sr1->x + sr1->w + 10.0f, 0.6f, "shrink gap placement");
    }
}

// Absolute panels: fixed screen rect, skipped by the parent flow; children
// lay out inside the fixed rect. Used by the docked editor panels.
void buildAbsoluteProbe(ui::Context &ctx, const ui::Input &input) noexcept
{
    ctx.beginFrame(gPixels, kWidth, kHeight, input);
    ui::PanelOptions root;
    root.direction = ui::Dir::Column;
    root.padding = 10.0f;
    root.gap = 5.0f;
    ctx.beginId(ui::hashId("probe.abs.root"), root);

    ui::ButtonOptions top;
    top.id = ui::hashId("probe.abs.top");
    top.item.width = 100.0f;
    top.item.height = 20.0f;
    (void)ctx.buttonId(top.id, "Top", top);

    ui::PanelOptions absPanel;
    absPanel.direction = ui::Dir::Column;
    absPanel.padding = 8.0f;
    absPanel.background = ui::Color::rgb(0x203040);
    ctx.beginRectId(ui::hashId("probe.abs.panel"), ui::Rect{300.0f, 120.0f, 200.0f, 80.0f},
                    absPanel);
    ui::ButtonOptions inside;
    inside.id = ui::hashId("probe.abs.inside");
    inside.item.width = 80.0f;
    inside.item.height = 22.0f;
    (void)ctx.buttonId(inside.id, "Inside", inside);
    ctx.end();

    ui::ButtonOptions after;
    after.id = ui::hashId("probe.abs.after");
    after.item.width = 100.0f;
    after.item.height = 20.0f;
    (void)ctx.buttonId(after.id, "After", after);
    ctx.end();
    ctx.endFrame();

    const ui::Rect *absRect = ctx.widgetRect(ui::hashId("probe.abs.panel"));
    const ui::Rect *topRect = ctx.widgetRect(ui::hashId("probe.abs.top"));
    const ui::Rect *insideRect = ctx.widgetRect(ui::hashId("probe.abs.inside"));
    const ui::Rect *afterRect = ctx.widgetRect(ui::hashId("probe.abs.after"));
    check(absRect != nullptr, "absolute panel rect exists");
    if (absRect != nullptr) {
        checkNear(absRect->x, 300.0f, 0.1f, "absolute panel x");
        checkNear(absRect->y, 120.0f, 0.1f, "absolute panel y");
        checkNear(absRect->w, 200.0f, 0.1f, "absolute panel width");
        checkNear(absRect->h, 80.0f, 0.1f, "absolute panel height");
    }
    if (insideRect != nullptr) {
        check(insideRect->x >= 300.0f && insideRect->x < 500.0f &&
                  insideRect->y >= 120.0f && insideRect->y < 200.0f,
              "absolute panel children inside fixed rect");
        checkNear(insideRect->x, 308.0f, 0.6f, "absolute panel padding x");
        checkNear(insideRect->y, 128.0f, 0.6f, "absolute panel padding y");
    }
    check(topRect != nullptr && afterRect != nullptr, "absolute probe flow rects");
    if (topRect != nullptr && afterRect != nullptr) {
        checkNear(afterRect->y, topRect->y + topRect->h + 5.0f, 0.6f,
                  "absolute panel skipped by parent flow");
    }
}

} // namespace

int main()
{
    ui::Context ctx;
    check(ctx.init(), "init");
    check(ctx.ready(), "ready");

    const char *shotDir = std::getenv("APEX_UI_SHOT_DIR");
    auto shot = [&](const char *name) {
        if (shotDir == nullptr) {
            return;
        }
        char path[512];
        std::snprintf(path, sizeof(path), "%s/%s", shotDir, name);
        check(saveBmp(path, gPixels, kWidth, kHeight), "bmp capture");
    };

    ui::Input input;
    CharQueue chars;
    input.nextChar = &popChar;
    input.charUser = &chars;

    // Warm-up frames: first layout establishes the hit rectangles.
    MenuState state;
    buildMenu(ctx, state, input);
    buildMenu(ctx, state, input);
    shot("ui_menu_game.bmp");

    // SDF text: advance is 0.6 * size, glyphs render with antialiased edges.
    checkNear(ctx.measureText("HELLO", 20), 60.0f, 0.01f, "text width metric");
    check(ctx.textWidth("HELLO", 20) == 60, "textWidth rounding");
    {
        std::memset(gPixels, 0, sizeof(gPixels));
        ui::Input blank;
        ctx.beginFrame(gPixels, kWidth, kHeight, blank);
        ui::PanelOptions clear;
        clear.item.width = kWidth;
        clear.item.height = kHeight;
        clear.background = ui::Color::rgb(0x000000);
        ctx.beginId(ui::hashId("test.clear"), clear);
        ui::LabelOptions lo;
        lo.fontSize = 32;
        lo.color = ui::Color::rgb(0xFFFFFF);
        ctx.label("A", lo);
        ctx.end();
        ctx.endFrame();
        int solid = 0;
        int partial = 0;
        for (u32 i = 0; i < kWidth * kHeight; ++i) {
            const u32 v = gPixels[i] & 0xFFu;
            if (v == 255u) {
                ++solid;
            } else if (v > 0u) {
                ++partial;
            }
        }
        check(solid > 20, "SDF glyph has solid pixels");
        check(partial > 20, "SDF glyph has antialiased edge pixels");
    }

    // Layout probe (grow/shrink/padding/gap).
    ProbeLayout probe;
    ui::Input probeInput;
    buildLayoutProbe(ctx, probeInput, probe);
    buildLayoutProbe(ctx, probeInput, probe);

    // Absolute panel probe (docked panels/toolbar building block).
    buildAbsoluteProbe(ctx, probeInput);
    buildAbsoluteProbe(ctx, probeInput);

    // Focus cards and buttons: warm up the menu once more after the probe.
    buildMenu(ctx, state, input);

    // Check layout of the menu row and card by ID.
    const ui::Rect *card = ctx.widgetRect(ui::hashId("card"));
    check(card != nullptr, "card rect exists");
    if (card != nullptr) {
        checkNear(card->w, 440.0f, 0.5f, "card width");
        checkNear(card->x, (kWidth - 440.0f) * 0.5f, 0.5f, "card centered horizontally");
        checkNear(card->y + card->h * 0.5f, kHeight * 0.5f, 1.0f, "card centered vertically");
    }
    const ui::Rect *applyRect = ctx.widgetRect(ui::hashId("Apply"));
    const ui::Rect *quitRect = ctx.widgetRect(ui::hashId("Quit"));
    check(applyRect != nullptr && quitRect != nullptr, "button rects exist");
    if (applyRect != nullptr && quitRect != nullptr && card != nullptr) {
        checkNear(applyRect->w + quitRect->w + 8.0f,
                  card->w - 36.0f, 0.8f, "grow fills the button row");
        checkNear(quitRect->w, 96.0f, 0.5f, "fixed quit width");
        check(std::fabs(applyRect->y - quitRect->y) < 0.5f, "buttons share a row");
    }

    // Persistent state + keyboard navigation:
    // Tab focuses the first tab; Tab again moves to the Apply button (row).
    input = ui::Input{};
    input.nextChar = &popChar;
    input.charUser = &chars;
    buildMenu(ctx, state, input);
    check(ctx.focusedId() == ui::kNoId, "no focus before navigation");

    auto keyFrame = [&](u32 key, MenuState &st) {
        input = ui::Input{};
        input.nextChar = &popChar;
        input.charUser = &chars;
        input.keys[key] = true;
        buildMenu(ctx, st, input);
        input.keys[key] = false;
        buildMenu(ctx, st, input);
    };

    keyFrame(0x09, state); // Tab -> tabs widget
    check(ctx.focusedId() == ui::hashId("menu.tabs"), "Tab focuses tabs");
    keyFrame(0x27, state); // Right -> next tab (Video)
    check(state.tab == 1u, "Right arrow changes tab");
    keyFrame(0x28, state); // Down -> focus slider on Video tab
    check(ctx.focusedId() == ui::hashId("menu.brightness"), "Down focuses slider");
    const f32 beforeSlider = state.volume;
    keyFrame(0x27, state); // Right on slider increases value
    check(state.volume > beforeSlider + 0.001f, "Right arrow moves slider");
    shot("ui_menu_video.bmp");
    keyFrame(0x28, state); // Down -> focus fullscreen checkbox
    check(ctx.focusedId() == ui::hashId("menu.fullscreen"), "Down focuses checkbox");
    const bool beforeFull = state.fullscreen;
    keyFrame(0x20, state); // Space toggles checkbox
    check(state.fullscreen != beforeFull, "Space toggles checkbox");
    keyFrame(0x09, state); // Tab -> Apply
    check(ctx.focusedId() == ui::hashId("Apply"), "Tab focuses Apply");
    const int beforeApply = state.applyClicks;
    keyFrame(0x0D, state); // Enter activates Apply
    check(state.applyClicks == beforeApply + 1, "Enter activates focused button");
    keyFrame(0x09, state); // Tab -> Quit
    check(ctx.focusedId() == ui::hashId("Quit"), "Tab focuses Quit");
    shot("ui_menu_video_focus.bmp");

    // State persists across frames: slider value and checkbox stay changed.
    buildMenu(ctx, state, input);
    check(std::fabs(state.volume - beforeSlider) > 0.001f, "slider state persists");
    check(state.fullscreen != beforeFull, "checkbox state persists");

    // Gamepad: D-pad left/right on tabs -> Audio tab, down to volume slider,
    // confirm on checkbox and button; verify no keyboard is pressed.
    input = ui::Input{};
    input.nextChar = &popChar;
    input.charUser = &chars;
    input.gamepad.connected = true;
    buildMenu(ctx, state, input);
    // Focus the tabs through the same navigation order: jump with Tab.
    keyFrame(0x09, state);
    // If focus landed on Apply first (focus order starts at first focusable
    // in creation order: tabs), confirm and use gamepad Right to switch tab.
    input = ui::Input{};
    input.gamepad.connected = true;
    input.gamepad.right = true;
    buildMenu(ctx, state, input);
    input.gamepad.right = false;
    buildMenu(ctx, state, input);
    // From Video tab, right goes to Audio (tab 2).
    check(state.tab == 2u, "gamepad right changes tab");
    input.gamepad.down = true;
    buildMenu(ctx, state, input);
    input.gamepad.down = false;
    buildMenu(ctx, state, input);
    check(ctx.focusedId() == ui::hashId("menu.volume"), "gamepad down focuses slider");
    const f32 beforePadVolume = state.volume;
    input.gamepad.left = true;
    buildMenu(ctx, state, input);
    input.gamepad.left = false;
    buildMenu(ctx, state, input);
    check(state.volume < beforePadVolume - 0.001f, "gamepad left moves slider");
    input.gamepad.down = true;
    buildMenu(ctx, state, input);
    input.gamepad.down = false;
    buildMenu(ctx, state, input);
    check(ctx.focusedId() == ui::hashId("menu.vsync"), "gamepad down focuses checkbox");
    const bool beforePadVsync = state.vsync;
    input.gamepad.confirm = true;
    buildMenu(ctx, state, input);
    input.gamepad.confirm = false;
    buildMenu(ctx, state, input);
    check(state.vsync != beforePadVsync, "gamepad confirm toggles checkbox");
    shot("ui_menu_audio.bmp");

    // Mouse: click Audio tab (position from its rect), then click Quit button.
    const ui::Rect *tabsRect = ctx.widgetRect(ui::hashId("menu.tabs"));
    check(tabsRect != nullptr, "tabs rect exists");
    if (tabsRect != nullptr) {
        // Click the first tab (Game).
        input = ui::Input{};
        input.mouse = apex::Vec2(tabsRect->x + 12.0f, tabsRect->y + tabsRect->h * 0.5f);
        input.mouseClick = input.mouse;
        input.mousePressed = true;
        input.mouseDown = true;
        buildMenu(ctx, state, input);
        input.mousePressed = false;
        input.mouseDown = false;
        buildMenu(ctx, state, input);
        check(state.tab == 0u, "mouse clicks a tab");
    }
    const ui::Rect *quitNow = ctx.widgetRect(ui::hashId("Quit"));
    check(quitNow != nullptr, "quit rect still exists");
    if (quitNow != nullptr) {
        input = ui::Input{};
        input.mouse = apex::Vec2(quitNow->x + quitNow->w * 0.5f,
                                 quitNow->y + quitNow->h * 0.5f);
        input.mouseClick = input.mouse;
        input.mousePressed = true;
        input.mouseDown = true;
        buildMenu(ctx, state, input);
        input.mousePressed = false;
        input.mouseDown = false;
        buildMenu(ctx, state, input);
        check(state.quitClicks == 1, "mouse clicks Quit");
    }

    // Text field: click the field on the Game tab, type a name, check filter.
    buildMenu(ctx, state, input);
    if (tabsRect != nullptr) {
        input = ui::Input{};
        input.mouse = apex::Vec2(tabsRect->x + 12.0f, tabsRect->y + tabsRect->h * 0.5f);
        input.mouseClick = input.mouse;
        input.mousePressed = true;
        input.mouseDown = true;
        buildMenu(ctx, state, input);
        input.mousePressed = false;
        input.mouseDown = false;
        buildMenu(ctx, state, input);
    }
    const ui::Rect *nameRect = ctx.widgetRect(ui::hashId("menu.name"));
    check(nameRect != nullptr, "text field rect exists");
    if (nameRect != nullptr) {
        input = ui::Input{};
        input.mouse = apex::Vec2(nameRect->x + 20.0f, nameRect->y + nameRect->h * 0.5f);
        input.mouseClick = input.mouse;
        input.mousePressed = true;
        input.mouseDown = true;
        buildMenu(ctx, state, input);
        input.mousePressed = false;
        input.mouseDown = false;
        buildMenu(ctx, state, input);
        check(ctx.focusedId() == ui::hashId("menu.name"), "mouse focuses text field");
        // Clear existing text with End, 6 backspaces, then type "Nova".
        chars.text = "";
        chars.at = 0;
        for (int i = 0; i < 6; ++i) {
            input = ui::Input{};
            input.nextChar = &popChar;
            input.charUser = &chars;
            input.keys[0x23] = true;
            buildMenu(ctx, state, input);
            input = ui::Input{};
            input.nextChar = &popChar;
            input.charUser = &chars;
            input.keys[0x08] = true;
            buildMenu(ctx, state, input);
        }
        check(state.name[0] == '\0', "End then Backspace clears name");
        chars.text = "Nova";
        chars.at = 0;
        input = ui::Input{};
        input.nextChar = &popChar;
        input.charUser = &chars;
        buildMenu(ctx, state, input);
        check(std::strcmp(state.name, "Nova") == 0, "text field receives typed characters");
        // Backspace removes the last character.
        input = ui::Input{};
        input.keys[0x08] = true;
        buildMenu(ctx, state, input);
        check(std::strcmp(state.name, "Nov") == 0, "Backspace edits text field");
        shot("ui_menu_text.bmp");
    }

    // List selection via mouse on the Game tab.
    const ui::Rect *listRect = ctx.widgetRect(ui::hashId("menu.maps"));
    check(listRect != nullptr, "list rect exists");
    if (listRect != nullptr) {
        input = ui::Input{};
        input.mouse = apex::Vec2(listRect->x + 20.0f, listRect->y + 4.0f + 24.0f * 2.0f + 10.0f);
        input.mouseClick = input.mouse;
        input.mousePressed = true;
        input.mouseDown = true;
        buildMenu(ctx, state, input);
        input.mousePressed = false;
        input.mouseDown = false;
        buildMenu(ctx, state, input);
        check(state.listSelected == 2, "mouse selects list row");
    }

    // Escape releases focus from the text field (Cancel path).
    input = ui::Input{};
    input.keys[0x1B] = true;
    buildMenu(ctx, state, input);
    input = ui::Input{};
    buildMenu(ctx, state, input);
    check(ctx.focusedId() == ui::kNoId, "Escape releases focus");

    // Gamepad-only focus: with no focus, D-pad down focuses the first widget.
    input = ui::Input{};
    input.gamepad.connected = true;
    input.gamepad.down = true;
    buildMenu(ctx, state, input);
    input.gamepad.down = false;
    buildMenu(ctx, state, input);
    check(ctx.focusedId() == ui::hashId("menu.tabs"), "gamepad focuses first widget");

    // Stable IDs: hash is deterministic and state survives a fresh context only
    // for the same IDs.
    check(ui::hashId("Apply") == ui::hashId("Apply"), "hashId deterministic");
    check(ui::hashId("Apply") != ui::hashId("Quit"), "hashId distinguishes labels");
    ctx.shutdown();
    check(!ctx.ready(), "shutdown clears ready");
    // Re-init and render once to prove state arrays are reusable after shutdown.
    check(ctx.init(), "re-init");
    buildMenu(ctx, state, input);
    buildMenu(ctx, state, input);
    check(gFailures == 0, "no failure before exit");

    if (gFailures != 0) {
        std::fprintf(stderr, "[ui check] %d failure(s)\n", gFailures);
        ctx.shutdown();
        return 1;
    }
    std::printf("[ui check] full menu, layout, SDF text, keyboard/mouse/gamepad focus: all rules ok\n");
    ctx.shutdown();
    return 0;
}
