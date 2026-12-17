// Native Wayland window: xdg-shell, shared-memory buffers, frame callback and
// XKB keyboard input. libwayland-client, libxkbcommon and libwayland-cursor are
// loaded at run time with dlopen, so the build needs no Wayland headers or
// import libraries. The shared Window entry points in window_x11.cpp try this
// backend first when a Wayland session is detected, then fall back to X11 and
// finally to the portable offscreen buffer.

#include "platform/window.h"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace apex::platform {
namespace wayland_backend {

void destroy() noexcept;

namespace {

// ---------------------------------------------------------------------------
// Minimal Wayland protocol ABI, written without including wayland-client.h.
// ---------------------------------------------------------------------------

struct WlInterface;
struct WlMessage {
    const char *name;
    const char *signature;
    const WlInterface **types;
};
struct WlInterface {
    const char *name;
    int version;
    int method_count;
    const WlMessage *methods;
    int event_count;
    const WlMessage *events;
};

extern const WlInterface wl_callback_interface;
extern const WlInterface wl_registry_interface;
extern const WlInterface wl_compositor_interface;
extern const WlInterface wl_surface_interface;
extern const WlInterface wl_region_interface;
extern const WlInterface wl_shm_interface;
extern const WlInterface wl_shm_pool_interface;
extern const WlInterface wl_buffer_interface;
extern const WlInterface wl_seat_interface;
extern const WlInterface wl_pointer_interface;
extern const WlInterface wl_keyboard_interface;
extern const WlInterface wl_output_interface;
extern const WlInterface xdg_wm_base_interface;
extern const WlInterface xdg_surface_interface;
extern const WlInterface xdg_toplevel_interface;
extern const WlInterface wp_viewporter_interface;
extern const WlInterface wp_viewport_interface;
extern const WlInterface wp_fractional_scale_manager_v1_interface;
extern const WlInterface wp_fractional_scale_v1_interface;
extern const WlInterface zwp_pointer_constraints_v1_interface;
extern const WlInterface zwp_locked_pointer_v1_interface;
extern const WlInterface zwp_relative_pointer_manager_v1_interface;
extern const WlInterface zwp_relative_pointer_v1_interface;

// Entries for messages that have only primitive arguments (and for unused
// requests with object arguments). The dispatcher reads one slot per argument.
static const WlInterface *kNoTypes[12] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                          nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};

static const WlInterface *types_registry_bind[] = {nullptr, nullptr, nullptr, nullptr};
static const WlInterface *types_compositor_create_surface[] = {&wl_surface_interface};
static const WlInterface *types_compositor_create_region[] = {&wl_region_interface};
static const WlInterface *types_surface_attach[] = {&wl_buffer_interface, nullptr, nullptr};
static const WlInterface *types_surface_frame[] = {&wl_callback_interface};
static const WlInterface *types_surface_region[] = {&wl_region_interface};
static const WlInterface *types_surface_enter[] = {&wl_output_interface};
static const WlInterface *types_surface_leave[] = {&wl_output_interface};
static const WlInterface *types_shm_create_pool[] = {&wl_shm_pool_interface, nullptr, nullptr};
static const WlInterface *types_pool_create_buffer[] = {&wl_buffer_interface, nullptr, nullptr,
                                                        nullptr, nullptr, nullptr};
static const WlInterface *types_seat_get_pointer[] = {&wl_pointer_interface};
static const WlInterface *types_seat_get_keyboard[] = {&wl_keyboard_interface};
static const WlInterface *types_seat_get_touch[] = {nullptr};
static const WlInterface *types_pointer_set_cursor[] = {nullptr, &wl_surface_interface, nullptr,
                                                        nullptr};
static const WlInterface *types_pointer_enter[] = {nullptr, &wl_surface_interface, nullptr,
                                                   nullptr};
static const WlInterface *types_pointer_leave[] = {nullptr, &wl_surface_interface};
static const WlInterface *types_keyboard_enter[] = {nullptr, &wl_surface_interface, nullptr};
static const WlInterface *types_keyboard_leave[] = {nullptr, &wl_surface_interface};
static const WlInterface *types_wm_get_xdg_surface[] = {&xdg_surface_interface,
                                                        &wl_surface_interface};
static const WlInterface *types_xdg_get_toplevel[] = {&xdg_toplevel_interface};
static const WlInterface *types_toplevel_set_parent[] = {&xdg_toplevel_interface};
static const WlInterface *types_toplevel_show_menu[] = {&wl_seat_interface, nullptr, nullptr,
                                                        nullptr};
static const WlInterface *types_toplevel_move[] = {&wl_seat_interface, nullptr};
static const WlInterface *types_toplevel_resize[] = {&wl_seat_interface, nullptr, nullptr};
static const WlInterface *types_toplevel_set_fullscreen[] = {&wl_output_interface};
static const WlInterface *types_viewporter_get_viewport[] = {&wp_viewport_interface,
                                                             &wl_surface_interface};
static const WlInterface *types_fractional_get[] = {&wp_fractional_scale_v1_interface,
                                                    &wl_surface_interface};
static const WlInterface *types_lock_pointer[] = {&zwp_locked_pointer_v1_interface,
                                                  &wl_surface_interface, &wl_pointer_interface,
                                                  &wl_region_interface, nullptr};
static const WlInterface *types_locked_set_region[] = {&wl_region_interface};
static const WlInterface *types_relative_get[] = {&zwp_relative_pointer_v1_interface,
                                                  &wl_pointer_interface};

static const WlMessage wl_callback_events[] = {{"done", "u", kNoTypes}};
const WlInterface wl_callback_interface = {"wl_callback", 1, 0, nullptr, 1,
                                                  wl_callback_events};

static const WlMessage wl_registry_requests[] = {{"bind", "usun", types_registry_bind}};
static const WlMessage wl_registry_events[] = {{"global", "usu", kNoTypes},
                                               {"global_remove", "u", kNoTypes}};
const WlInterface wl_registry_interface = {"wl_registry", 1, 1, wl_registry_requests, 2,
                                                  wl_registry_events};

static const WlMessage wl_compositor_requests[] = {
    {"create_surface", "n", types_compositor_create_surface},
    {"create_region", "n", types_compositor_create_region}};
const WlInterface wl_compositor_interface = {"wl_compositor", 3, 2, wl_compositor_requests,
                                                    0, nullptr};

static const WlMessage wl_surface_requests[] = {
    {"destroy", "", kNoTypes},
    {"attach", "?oii", types_surface_attach},
    {"damage", "iiii", kNoTypes},
    {"frame", "n", types_surface_frame},
    {"set_opaque_region", "?o", types_surface_region},
    {"set_input_region", "?o", types_surface_region},
    {"commit", "", kNoTypes},
    {"set_buffer_transform", "2i", kNoTypes},
    {"set_buffer_scale", "3i", kNoTypes}};
static const WlMessage wl_surface_events[] = {{"enter", "o", types_surface_enter},
                                              {"leave", "o", types_surface_leave}};
const WlInterface wl_surface_interface = {"wl_surface", 3, 9, wl_surface_requests, 2,
                                                  wl_surface_events};

static const WlMessage wl_region_requests[] = {{"destroy", "", kNoTypes},
                                               {"add", "iiii", kNoTypes},
                                               {"subtract", "iiii", kNoTypes}};
const WlInterface wl_region_interface = {"wl_region", 1, 3, wl_region_requests, 0,
                                                nullptr};

static const WlMessage wl_shm_requests[] = {{"create_pool", "nhi", types_shm_create_pool}};
static const WlMessage wl_shm_events[] = {{"format", "u", kNoTypes}};
const WlInterface wl_shm_interface = {"wl_shm", 1, 1, wl_shm_requests, 1, wl_shm_events};

static const WlMessage wl_shm_pool_requests[] = {{"create_buffer", "niiiiu",
                                                  types_pool_create_buffer},
                                                 {"destroy", "", kNoTypes}};
const WlInterface wl_shm_pool_interface = {"wl_shm_pool", 1, 2, wl_shm_pool_requests, 0,
                                                  nullptr};

static const WlMessage wl_buffer_requests[] = {{"destroy", "", kNoTypes}};
static const WlMessage wl_buffer_events[] = {{"release", "", kNoTypes}};
const WlInterface wl_buffer_interface = {"wl_buffer", 1, 1, wl_buffer_requests, 1,
                                                wl_buffer_events};

static const WlMessage wl_seat_requests[] = {{"get_pointer", "n", types_seat_get_pointer},
                                             {"get_keyboard", "n", types_seat_get_keyboard},
                                             {"get_touch", "n", types_seat_get_touch}};
static const WlMessage wl_seat_events[] = {{"capabilities", "u", kNoTypes},
                                           {"name", "2s", kNoTypes}};
const WlInterface wl_seat_interface = {"wl_seat", 4, 3, wl_seat_requests, 2,
                                              wl_seat_events};

static const WlMessage wl_pointer_requests[] = {
    {"set_cursor", "u?oii", types_pointer_set_cursor},
    {"release", "3", kNoTypes}};
static const WlMessage wl_pointer_events[] = {
    {"enter", "uoff", types_pointer_enter}, {"leave", "uo", types_pointer_leave},
    {"motion", "uff", kNoTypes},            {"button", "uuuu", kNoTypes},
    {"axis", "uuf", kNoTypes}};
const WlInterface wl_pointer_interface = {"wl_pointer", 4, 2, wl_pointer_requests, 5,
                                                 wl_pointer_events};

static const WlMessage wl_keyboard_requests[] = {{"release", "3", kNoTypes}};
static const WlMessage wl_keyboard_events[] = {
    {"keymap", "uhu", kNoTypes},     {"enter", "uoa", types_keyboard_enter},
    {"leave", "uo", types_keyboard_leave}, {"key", "uuuu", kNoTypes},
    {"modifiers", "uuuuu", kNoTypes}, {"repeat_info", "4ii", kNoTypes}};
const WlInterface wl_keyboard_interface = {"wl_keyboard", 4, 1, wl_keyboard_requests, 6,
                                                  wl_keyboard_events};

static const WlMessage wl_output_events[] = {{"geometry", "iiiiissi", kNoTypes},
                                             {"mode", "uiii", kNoTypes},
                                             {"done", "2", kNoTypes},
                                             {"scale", "2i", kNoTypes}};
const WlInterface wl_output_interface = {"wl_output", 2, 0, nullptr, 4, wl_output_events};

static const WlMessage xdg_wm_base_requests[] = {
    {"destroy", "", kNoTypes},
    {"create_positioner", "n", kNoTypes},
    {"get_xdg_surface", "no", types_wm_get_xdg_surface},
    {"pong", "u", kNoTypes}};
static const WlMessage xdg_wm_base_events[] = {{"ping", "u", kNoTypes}};
const WlInterface xdg_wm_base_interface = {"xdg_wm_base", 1, 4, xdg_wm_base_requests, 1,
                                                  xdg_wm_base_events};

static const WlMessage xdg_surface_requests[] = {
    {"destroy", "", kNoTypes},
    {"get_toplevel", "n", types_xdg_get_toplevel},
    {"get_popup", "n?oo", kNoTypes},
    {"set_window_geometry", "iiii", kNoTypes},
    {"ack_configure", "u", kNoTypes}};
static const WlMessage xdg_surface_events[] = {{"configure", "u", kNoTypes}};
const WlInterface xdg_surface_interface = {"xdg_surface", 1, 5, xdg_surface_requests, 1,
                                                  xdg_surface_events};

static const WlMessage xdg_toplevel_requests[] = {
    {"destroy", "", kNoTypes},
    {"set_parent", "?o", types_toplevel_set_parent},
    {"set_title", "s", kNoTypes},
    {"set_app_id", "s", kNoTypes},
    {"show_window_menu", "ouii", types_toplevel_show_menu},
    {"move", "ou", types_toplevel_move},
    {"resize", "ouu", types_toplevel_resize},
    {"set_max_size", "ii", kNoTypes},
    {"set_min_size", "ii", kNoTypes},
    {"set_maximized", "", kNoTypes},
    {"unset_maximized", "", kNoTypes},
    {"set_fullscreen", "?o", types_toplevel_set_fullscreen},
    {"unset_fullscreen", "", kNoTypes},
    {"set_minimized", "", kNoTypes}};
static const WlMessage xdg_toplevel_events[] = {{"configure", "iia", kNoTypes},
                                                {"close", "", kNoTypes}};
const WlInterface xdg_toplevel_interface = {"xdg_toplevel", 1, 14, xdg_toplevel_requests,
                                                   2, xdg_toplevel_events};

static const WlMessage wp_viewporter_requests[] = {
    {"destroy", "", kNoTypes},
    {"get_viewport", "no", types_viewporter_get_viewport}};
const WlInterface wp_viewporter_interface = {"wp_viewporter", 1, 2,
                                                    wp_viewporter_requests, 0, nullptr};
static const WlMessage wp_viewport_requests[] = {{"destroy", "", kNoTypes},
                                                 {"set_source", "ffff", kNoTypes},
                                                 {"set_destination", "ii", kNoTypes}};
const WlInterface wp_viewport_interface = {"wp_viewport", 1, 3, wp_viewport_requests, 0,
                                                  nullptr};

static const WlMessage wp_fractional_scale_manager_v1_requests[] = {
    {"destroy", "", kNoTypes},
    {"get_fractional_scale", "no", types_fractional_get}};
const WlInterface wp_fractional_scale_manager_v1_interface = {
    "wp_fractional_scale_manager_v1", 1, 2, wp_fractional_scale_manager_v1_requests, 0, nullptr};
static const WlMessage wp_fractional_scale_v1_requests[] = {{"destroy", "", kNoTypes}};
static const WlMessage wp_fractional_scale_v1_events[] = {{"preferred_scale", "u", kNoTypes}};
const WlInterface wp_fractional_scale_v1_interface = {"wp_fractional_scale_v1", 1, 1,
                                                             wp_fractional_scale_v1_requests, 1,
                                                             wp_fractional_scale_v1_events};

static const WlMessage zwp_pointer_constraints_v1_requests[] = {
    {"destroy", "", kNoTypes}, {"lock_pointer", "noo?ou", types_lock_pointer},
    {"confine_pointer", "noo?ou", kNoTypes}};
const WlInterface zwp_pointer_constraints_v1_interface = {
    "zwp_pointer_constraints_v1", 1, 3, zwp_pointer_constraints_v1_requests, 0, nullptr};
static const WlMessage zwp_locked_pointer_v1_requests[] = {
    {"destroy", "", kNoTypes},
    {"set_cursor_position_hint", "ff", kNoTypes},
    {"set_region", "?o", types_locked_set_region}};
static const WlMessage zwp_locked_pointer_v1_events[] = {{"locked", "", kNoTypes},
                                                         {"unlocked", "", kNoTypes}};
const WlInterface zwp_locked_pointer_v1_interface = {
    "zwp_locked_pointer_v1", 1, 3, zwp_locked_pointer_v1_requests, 2,
    zwp_locked_pointer_v1_events};

static const WlMessage zwp_relative_pointer_manager_v1_requests[] = {
    {"destroy", "", kNoTypes}, {"get_relative_pointer", "no", types_relative_get}};
const WlInterface zwp_relative_pointer_manager_v1_interface = {
    "zwp_relative_pointer_manager_v1", 1, 2, zwp_relative_pointer_manager_v1_requests, 0,
    nullptr};
static const WlMessage zwp_relative_pointer_v1_requests[] = {{"destroy", "", kNoTypes}};
static const WlMessage zwp_relative_pointer_v1_events[] = {
    {"relative_motion", "uuffff", kNoTypes}};
const WlInterface zwp_relative_pointer_v1_interface = {
    "zwp_relative_pointer_v1", 1, 1, zwp_relative_pointer_v1_requests, 1,
    zwp_relative_pointer_v1_events};

// ---------------------------------------------------------------------------
// Run-time library entry points.
// ---------------------------------------------------------------------------

template <typename Fn> bool loadSymbol(void *lib, const char *name, Fn &out) noexcept
{
    void *symbol = dlsym(lib, name);
    if (symbol == nullptr) {
        return false;
    }
    std::memcpy(&out, &symbol, sizeof(out));
    return true;
}

struct WaylandApi {
    void *lib = nullptr;
    void *(*displayConnect)(const char *) = nullptr;
    void (*displayDisconnect)(void *) = nullptr;
    int (*displayDispatchPending)(void *) = nullptr;
    int (*displayRoundtrip)(void *) = nullptr;
    int (*displayFlush)(void *) = nullptr;
    int (*displayPrepareRead)(void *) = nullptr;
    int (*displayReadEvents)(void *) = nullptr;
    void (*displayCancelRead)(void *) = nullptr;
    int (*displayGetFd)(void *) = nullptr;
    void *(*proxyMarshalFlags)(void *, std::uint32_t, const WlInterface *, std::uint32_t,
                               std::uint32_t, ...) = nullptr;
    int (*proxyAddListener)(void *, void (**)(void), void *) = nullptr;
    void (*proxyDestroy)(void *) = nullptr;
    std::uint32_t (*proxyGetVersion)(void *) = nullptr;
};

struct XkbApi {
    void *lib = nullptr;
    void *(*contextNew)(std::uint32_t) = nullptr;
    void (*contextUnref)(void *) = nullptr;
    void *(*keymapNewFromString)(void *, const char *, std::int32_t, std::uint32_t) = nullptr;
    void (*keymapUnref)(void *) = nullptr;
    void *(*stateNew)(void *) = nullptr;
    void (*stateUnref)(void *) = nullptr;
    std::int32_t (*stateUpdateMask)(void *, std::uint32_t, std::uint32_t, std::uint32_t,
                                    std::uint32_t, std::uint32_t, std::uint32_t) = nullptr;
    std::uint32_t (*stateKeyGetOneSym)(void *, std::uint32_t) = nullptr;
    std::int32_t (*stateKeyGetUtf8)(void *, std::uint32_t, char *, std::size_t) = nullptr;
};

struct WlCursorImage {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t hotspotX;
    std::uint32_t hotspotY;
    std::uint32_t delay;
};
struct WlCursor {
    unsigned int imageCount;
    WlCursorImage **images;
    char *name;
};

struct CursorApi {
    void *lib = nullptr;
    void *(*themeLoad)(const char *, int, void *) = nullptr;
    void (*themeDestroy)(void *) = nullptr;
    WlCursor *(*themeGetCursor)(void *, const char *) = nullptr;
    void *(*imageGetBuffer)(WlCursorImage *) = nullptr;
};

// ---------------------------------------------------------------------------
// Shared state and event handlers.
// ---------------------------------------------------------------------------

constexpr int kMaxBuffers = 8;
constexpr u32 kInvalidU32 = 0xFFFFFFFFu;

struct BufferSlot {
    void *buffer = nullptr;
    u32 *pixels = nullptr;
    std::size_t mapSize = 0;
    u32 width = 0;
    u32 height = 0;
    bool busy = false;
};

struct State {
    WaylandApi api;
    XkbApi xkb;
    CursorApi cursorApi;

    void *display = nullptr;
    void *registry = nullptr;
    void *compositor = nullptr;
    void *shm = nullptr;
    void *wmBase = nullptr;
    void *seat = nullptr;
    void *output = nullptr;
    void *viewporter = nullptr;
    void *fractionalManager = nullptr;
    void *pointerConstraints = nullptr;
    void *relativeManager = nullptr;
    void *surface = nullptr;
    void *xdgSurface = nullptr;
    void *toplevel = nullptr;
    void *viewport = nullptr;
    void *fractional = nullptr;
    void *pointer = nullptr;
    void *keyboard = nullptr;
    void *frameCallback = nullptr;
    void *relativePointer = nullptr;
    void *lockedPointer = nullptr;
    void *cursorSurface = nullptr;
    void *cursorTheme = nullptr;
    bool cursorReady = false;

    void *xkbContext = nullptr;
    void *xkbKeymap = nullptr;
    void *xkbState = nullptr;

    Window *owner = nullptr;
    BufferSlot slots[kMaxBuffers];

    u32 width = 0;
    u32 height = 0;
    u32 logicalW = 0;
    u32 logicalH = 0;
    u32 desiredLogicalW = 0;
    u32 desiredLogicalH = 0;
    u32 pendingW = 0;
    u32 pendingH = 0;

    f32 outputScale = 1.0f;
    f32 fractionalScale = 0.0f;
    f32 userScale = 0.0f;
    f32 effectiveScale = 1.0f;
    bool useViewport = false;
    bool fractionalMode = false;

    bool active = false;
    bool configured = false;
    bool closeRequested = false;
    bool framePending = false;
    bool fullscreen = false;
    bool captured = false;
    bool pointerInside = false;
    bool hasLastPointer = false;
    f32 lastPointerX = 0.0f;
    f32 lastPointerY = 0.0f;
    f32 pointerX = 0.0f;
    f32 pointerY = 0.0f;
    u32 pointerEnterSerial = 0;
    bool pointerButtons[3]{};
    bool vkDown[256]{};

    bool repeatActive = false;
    u32 repeatEvdev = 0;
    i32 repeatRate = 25;
    i32 repeatDelay = 400;
    std::chrono::steady_clock::time_point nextRepeat{};
};

State g;

void wlFlush() noexcept
{
    if (g.display != nullptr && g.api.displayFlush != nullptr) {
        g.api.displayFlush(g.display);
    }
}

void wlRoundtrip() noexcept
{
    if (g.display != nullptr && g.api.displayRoundtrip != nullptr) {
        g.api.displayRoundtrip(g.display);
    }
}

template <typename Listener>
int addListener(void *proxy, const Listener *listener, void *data = nullptr) noexcept
{
    if (proxy == nullptr || g.api.proxyAddListener == nullptr) {
        return -1;
    }
    return g.api.proxyAddListener(proxy, reinterpret_cast<void (**)(void)>(const_cast<Listener *>(listener)),
                                  data);
}

void releasePointerButtons() noexcept
{
    for (int i = 0; i < 3; ++i) {
        if (g.pointerButtons[i]) {
            g.pointerButtons[i] = false;
            if (g.owner != nullptr) {
                g.owner->onMouseButton(i, false, 0, 0);
            }
        }
    }
}

void clearHeldInput() noexcept
{
    for (int vk = 0; vk < 256; ++vk) {
        if (g.vkDown[vk]) {
            g.vkDown[vk] = false;
            if (g.owner != nullptr) {
                g.owner->onKey(vk, false);
            }
        }
    }
    releasePointerButtons();
    g.repeatActive = false;
}

void applyMetrics() noexcept
{
    if (g.logicalW == 0 || g.logicalH == 0) {
        return;
    }
    f32 scale = 1.0f;
    bool viewportMode = false;
    if (g.userScale > 0.0f) {
        scale = g.userScale;
        viewportMode = g.viewport != nullptr;
    } else if (g.fractionalMode && g.fractionalScale > 0.0f) {
        scale = g.fractionalScale;
        viewportMode = g.viewport != nullptr;
    } else {
        scale = g.outputScale > 0.0f ? g.outputScale : 1.0f;
    }
    if (viewportMode && g.viewport == nullptr) {
        viewportMode = false;
    }
    if (!viewportMode && g.userScale > 0.0f && g.viewport == nullptr) {
        const long rounded = std::lround(scale);
        scale = rounded < 1 ? 1.0f : static_cast<f32>(rounded);
    }
    if (scale < 0.25f) {
        scale = 1.0f;
    }
    const u32 newW = static_cast<u32>(std::fmax(1.0, std::lround(g.logicalW * scale)));
    const u32 newH = static_cast<u32>(std::fmax(1.0, std::lround(g.logicalH * scale)));
    g.effectiveScale = scale;
    g.useViewport = viewportMode;
    if (newW != g.width || newH != g.height) {
        g.width = newW;
        g.height = newH;
        if (g.owner != nullptr) {
            g.owner->onResize(g.width, g.height);
        }
    }
}

f32 fixedToFloat(i32 value) noexcept
{
    return static_cast<f32>(value) / 256.0f;
}

f32 pointerScaleX() noexcept
{
    return g.logicalW > 0 ? static_cast<f32>(g.width) / static_cast<f32>(g.logicalW) : 1.0f;
}

f32 pointerScaleY() noexcept
{
    return g.logicalH > 0 ? static_cast<f32>(g.height) / static_cast<f32>(g.logicalH) : 1.0f;
}

void updatePointerPosition(f32 localX, f32 localY) noexcept
{
    g.pointerX = localX;
    g.pointerY = localY;
    if (g.owner != nullptr) {
        g.owner->setMouseClientPosition(static_cast<i32>(std::lround(localX * pointerScaleX())),
                                        static_cast<i32>(std::lround(localY * pointerScaleY())));
    }
}

// Forward declarations of callbacks used by the listener tables below.
void registryGlobal(void *, void *, u32, const char *, u32);
void registryRemove(void *, void *, u32);
void shmFormat(void *, void *, u32);
void bufferRelease(void *, void *);
void seatCapabilities(void *, void *, u32);
void seatName(void *, void *, const char *);
void pointerEnter(void *, void *, u32, void *, i32, i32);
void pointerLeave(void *, void *, u32, void *);
void pointerMotion(void *, void *, u32, i32, i32);
void pointerButton(void *, void *, u32, u32, u32, u32);
void pointerAxis(void *, void *, u32, u32, i32);
void keyboardKeymap(void *, void *, u32, i32, u32);
void keyboardEnter(void *, void *, u32, void *, void *);
void keyboardLeave(void *, void *, u32, void *);
void keyboardKey(void *, void *, u32, u32, u32, u32);
void keyboardModifiers(void *, void *, u32, u32, u32, u32, u32);
void keyboardRepeatInfo(void *, void *, i32, i32);
void outputGeometry(void *, void *, i32, i32, i32, i32, i32, const char *, const char *, i32);
void outputMode(void *, void *, u32, i32, i32, i32);
void outputDone(void *, void *);
void outputScale(void *, void *, i32);
void wmBasePing(void *, void *, u32);
void xdgSurfaceConfigure(void *, void *, u32);
void xdgToplevelConfigure(void *, void *, i32, i32, void *);
void xdgToplevelClose(void *, void *);
void frameDone(void *, void *, u32);
void fractionalPreferredScale(void *, void *, u32);
void relativeMotion(void *, void *, u32, u32, i32, i32, i32, i32);
void lockedPointerLocked(void *, void *);
void lockedPointerUnlocked(void *, void *);
void surfaceEnter(void *, void *, void *);
void surfaceLeave(void *, void *, void *);

struct RegistryListener {
    void (*global)(void *, void *, u32, const char *, u32);
    void (*globalRemove)(void *, void *, u32);
};
struct ShmListener {
    void (*format)(void *, void *, u32);
};
struct BufferListener {
    void (*release)(void *, void *);
};
struct SeatListener {
    void (*capabilities)(void *, void *, u32);
    void (*name)(void *, void *, const char *);
};
struct PointerListener {
    void (*enter)(void *, void *, u32, void *, i32, i32);
    void (*leave)(void *, void *, u32, void *);
    void (*motion)(void *, void *, u32, i32, i32);
    void (*button)(void *, void *, u32, u32, u32, u32);
    void (*axis)(void *, void *, u32, u32, i32);
};
struct KeyboardListener {
    void (*keymap)(void *, void *, u32, i32, u32);
    void (*enter)(void *, void *, u32, void *, void *);
    void (*leave)(void *, void *, u32, void *);
    void (*key)(void *, void *, u32, u32, u32, u32);
    void (*modifiers)(void *, void *, u32, u32, u32, u32, u32);
    void (*repeatInfo)(void *, void *, i32, i32);
};
struct OutputListener {
    void (*geometry)(void *, void *, i32, i32, i32, i32, i32, const char *, const char *, i32);
    void (*mode)(void *, void *, u32, i32, i32, i32);
    void (*done)(void *, void *);
    void (*scale)(void *, void *, i32);
};
struct WmBaseListener {
    void (*ping)(void *, void *, u32);
};
struct XdgSurfaceListener {
    void (*configure)(void *, void *, u32);
};
struct XdgToplevelListener {
    void (*configure)(void *, void *, i32, i32, void *);
    void (*close)(void *, void *);
};
struct CallbackListener {
    void (*done)(void *, void *, u32);
};
struct FractionalListener {
    void (*preferredScale)(void *, void *, u32);
};
struct RelativeListener {
    void (*relativeMotion)(void *, void *, u32, u32, i32, i32, i32, i32);
};
struct LockedListener {
    void (*locked)(void *, void *);
    void (*unlocked)(void *, void *);
};
struct SurfaceListener {
    void (*enter)(void *, void *, void *);
    void (*leave)(void *, void *, void *);
};

const RegistryListener kRegistryListener{registryGlobal, registryRemove};
const ShmListener kShmListener{shmFormat};
const BufferListener kBufferListener{bufferRelease};
const SeatListener kSeatListener{seatCapabilities, seatName};
const PointerListener kPointerListener{pointerEnter, pointerLeave, pointerMotion, pointerButton,
                                      pointerAxis};
const KeyboardListener kKeyboardListener{keyboardKeymap, keyboardEnter, keyboardLeave, keyboardKey,
                                         keyboardModifiers, keyboardRepeatInfo};
const OutputListener kOutputListener{outputGeometry, outputMode, outputDone, outputScale};
const WmBaseListener kWmBaseListener{wmBasePing};
const XdgSurfaceListener kXdgSurfaceListener{xdgSurfaceConfigure};
const XdgToplevelListener kXdgToplevelListener{xdgToplevelConfigure, xdgToplevelClose};
const CallbackListener kCallbackListener{frameDone};
const FractionalListener kFractionalListener{fractionalPreferredScale};
const RelativeListener kRelativeListener{relativeMotion};
const LockedListener kLockedListener{lockedPointerLocked, lockedPointerUnlocked};
const SurfaceListener kSurfaceListener{surfaceEnter, surfaceLeave};

// ---------------------------------------------------------------------------
// Protocol request helpers.
// ---------------------------------------------------------------------------

void *createRegistry() noexcept
{
    return g.api.proxyMarshalFlags(g.display, 1, &wl_registry_interface,
                                   g.api.proxyGetVersion(g.display), 0, nullptr);
}

void *bindGlobal(void *registry, u32 name, const WlInterface *interface, u32 version) noexcept
{
    return g.api.proxyMarshalFlags(registry, 0, interface, version, 0, name, interface->name,
                                   version, nullptr);
}

void *createSurface() noexcept
{
    return g.api.proxyMarshalFlags(g.compositor, 0, &wl_surface_interface,
                                   g.api.proxyGetVersion(g.compositor), 0, nullptr);
}

void destroySurface(void *surface) noexcept
{
    if (surface != nullptr) {
        g.api.proxyMarshalFlags(surface, 0, nullptr, g.api.proxyGetVersion(surface), 1);
    }
}

void destroyBuffer(void *buffer) noexcept
{
    if (buffer != nullptr) {
        g.api.proxyMarshalFlags(buffer, 0, nullptr, g.api.proxyGetVersion(buffer), 1);
    }
}

void *createShmPool(int fd, i32 size) noexcept
{
    return g.api.proxyMarshalFlags(g.shm, 0, &wl_shm_pool_interface,
                                   g.api.proxyGetVersion(g.shm), 0, nullptr, fd, size);
}

void *createShmBuffer(void *pool, i32 width, i32 height, i32 stride, u32 format) noexcept
{
    return g.api.proxyMarshalFlags(pool, 0, &wl_buffer_interface, g.api.proxyGetVersion(pool), 0,
                                   nullptr, 0, width, height, stride, format);
}

void destroyShmPool(void *pool) noexcept
{
    if (pool != nullptr) {
        g.api.proxyMarshalFlags(pool, 1, nullptr, g.api.proxyGetVersion(pool), 1);
    }
}

void *getPointer() noexcept
{
    return g.api.proxyMarshalFlags(g.seat, 0, &wl_pointer_interface,
                                   g.api.proxyGetVersion(g.seat), 0, nullptr);
}

void *getKeyboard() noexcept
{
    return g.api.proxyMarshalFlags(g.seat, 1, &wl_keyboard_interface,
                                   g.api.proxyGetVersion(g.seat), 0, nullptr);
}

void releasePointerProxy() noexcept
{
    if (g.pointer != nullptr) {
        if (g.api.proxyGetVersion(g.pointer) >= 3) {
            g.api.proxyMarshalFlags(g.pointer, 1, nullptr, g.api.proxyGetVersion(g.pointer), 1);
        } else {
            g.api.proxyDestroy(g.pointer);
        }
        g.pointer = nullptr;
    }
}

void releaseKeyboardProxy() noexcept
{
    if (g.keyboard != nullptr) {
        if (g.api.proxyGetVersion(g.keyboard) >= 3) {
            g.api.proxyMarshalFlags(g.keyboard, 0, nullptr, g.api.proxyGetVersion(g.keyboard), 1);
        } else {
            g.api.proxyDestroy(g.keyboard);
        }
        g.keyboard = nullptr;
    }
}

void *createXdgSurface(void *surface) noexcept
{
    return g.api.proxyMarshalFlags(g.wmBase, 2, &xdg_surface_interface,
                                   g.api.proxyGetVersion(g.wmBase), 0, nullptr, surface);
}

void *createXdgToplevel(void *xdgSurface) noexcept
{
    return g.api.proxyMarshalFlags(xdgSurface, 1, &xdg_toplevel_interface,
                                   g.api.proxyGetVersion(xdgSurface), 0, nullptr);
}

void ackConfigure(void *xdgSurface, u32 serial) noexcept
{
    g.api.proxyMarshalFlags(xdgSurface, 4, nullptr, g.api.proxyGetVersion(xdgSurface), 0, serial);
}

void toplevelSetTitle(void *toplevel, const char *title) noexcept
{
    if (toplevel != nullptr && title != nullptr) {
        g.api.proxyMarshalFlags(toplevel, 2, nullptr, g.api.proxyGetVersion(toplevel), 0, title);
    }
}

void toplevelSetAppId(void *toplevel, const char *appId) noexcept
{
    if (toplevel != nullptr && appId != nullptr) {
        g.api.proxyMarshalFlags(toplevel, 3, nullptr, g.api.proxyGetVersion(toplevel), 0, appId);
    }
}

void toplevelSetFullscreen(void *toplevel, bool enable) noexcept
{
    if (toplevel == nullptr) {
        return;
    }
    if (enable) {
        g.api.proxyMarshalFlags(toplevel, 11, nullptr, g.api.proxyGetVersion(toplevel), 0,
                                nullptr);
    } else {
        g.api.proxyMarshalFlags(toplevel, 12, nullptr, g.api.proxyGetVersion(toplevel), 0);
    }
}

void surfaceAttach(void *surface, void *buffer, i32 x, i32 y) noexcept
{
    g.api.proxyMarshalFlags(surface, 1, nullptr, g.api.proxyGetVersion(surface), 0, buffer, x, y);
}

void surfaceDamage(void *surface, i32 x, i32 y, i32 width, i32 height) noexcept
{
    g.api.proxyMarshalFlags(surface, 2, nullptr, g.api.proxyGetVersion(surface), 0, x, y, width,
                            height);
}

void *surfaceFrame(void *surface) noexcept
{
    return g.api.proxyMarshalFlags(surface, 3, &wl_callback_interface,
                                   g.api.proxyGetVersion(surface), 0, nullptr);
}

void surfaceCommit(void *surface) noexcept
{
    g.api.proxyMarshalFlags(surface, 6, nullptr, g.api.proxyGetVersion(surface), 0);
}

void surfaceSetBufferScale(void *surface, i32 scale) noexcept
{
    g.api.proxyMarshalFlags(surface, 8, nullptr, g.api.proxyGetVersion(surface), 0, scale);
}

void pointerSetCursor(void *pointer, u32 serial, void *surface, i32 hotspotX, i32 hotspotY) noexcept
{
    g.api.proxyMarshalFlags(pointer, 0, nullptr, g.api.proxyGetVersion(pointer), 0, serial, surface,
                            hotspotX, hotspotY);
}

void *getViewport(void *surface) noexcept
{
    return g.api.proxyMarshalFlags(g.viewporter, 1, &wp_viewport_interface,
                                   g.api.proxyGetVersion(g.viewporter), 0, nullptr, surface);
}

void viewportSetDestination(void *viewport, i32 width, i32 height) noexcept
{
    g.api.proxyMarshalFlags(viewport, 2, nullptr, g.api.proxyGetVersion(viewport), 0, width,
                            height);
}

void *getFractionalScale(void *surface) noexcept
{
    return g.api.proxyMarshalFlags(g.fractionalManager, 1, &wp_fractional_scale_v1_interface,
                                   g.api.proxyGetVersion(g.fractionalManager), 0, nullptr, surface);
}

void lockPointer() noexcept
{
    if (g.pointerConstraints == nullptr || g.surface == nullptr || g.pointer == nullptr ||
        g.lockedPointer != nullptr) {
        return;
    }
    g.lockedPointer = g.api.proxyMarshalFlags(
        g.pointerConstraints, 1, &zwp_locked_pointer_v1_interface,
        g.api.proxyGetVersion(g.pointerConstraints), 0, nullptr, g.surface, g.pointer, nullptr,
        1u /* persistent */);
    if (g.lockedPointer != nullptr) {
        addListener(g.lockedPointer, &kLockedListener);
    }
}

void unlockPointer() noexcept
{
    if (g.lockedPointer != nullptr) {
        g.api.proxyMarshalFlags(g.lockedPointer, 0, nullptr,
                                g.api.proxyGetVersion(g.lockedPointer), 1);
        g.lockedPointer = nullptr;
    }
}

void createRelativePointer() noexcept
{
    if (g.relativeManager == nullptr || g.pointer == nullptr || g.relativePointer != nullptr) {
        return;
    }
    g.relativePointer = g.api.proxyMarshalFlags(
        g.relativeManager, 1, &zwp_relative_pointer_v1_interface,
        g.api.proxyGetVersion(g.relativeManager), 0, nullptr, g.pointer);
    if (g.relativePointer != nullptr) {
        addListener(g.relativePointer, &kRelativeListener);
    }
}

void destroyRelativePointer() noexcept
{
    if (g.relativePointer != nullptr) {
        g.api.proxyMarshalFlags(g.relativePointer, 0, nullptr,
                                g.api.proxyGetVersion(g.relativePointer), 1);
        g.relativePointer = nullptr;
    }
}

// ---------------------------------------------------------------------------
// Cursor helpers (proper cursor restore after mouse capture).
// ---------------------------------------------------------------------------

void ensureCursorSurface() noexcept
{
    if (g.cursorSurface == nullptr && g.compositor != nullptr) {
        g.cursorSurface = createSurface();
    }
}

void loadCursorTheme() noexcept
{
    if (g.cursorReady || g.cursorApi.lib == nullptr || g.shm == nullptr) {
        return;
    }
    g.cursorTheme = g.cursorApi.themeLoad(nullptr, 24, g.shm);
    if (g.cursorTheme != nullptr) {
        g.cursorReady = true;
        ensureCursorSurface();
    }
}

void showCursor() noexcept
{
    loadCursorTheme();
    if (!g.cursorReady || g.pointer == nullptr || g.cursorSurface == nullptr ||
        g.pointerEnterSerial == 0) {
        return;
    }
    WlCursor *cursor = g.cursorApi.themeGetCursor(g.cursorTheme, "left_ptr");
    if (cursor == nullptr) {
        cursor = g.cursorApi.themeGetCursor(g.cursorTheme, "default");
    }
    if (cursor == nullptr || cursor->imageCount == 0 || cursor->images == nullptr ||
        cursor->images[0] == nullptr) {
        return;
    }
    WlCursorImage *image = cursor->images[0];
    void *imageBuffer = g.cursorApi.imageGetBuffer(image);
    if (imageBuffer == nullptr) {
        return;
    }
    surfaceAttach(g.cursorSurface, imageBuffer, 0, 0);
    surfaceDamage(g.cursorSurface, 0, 0, static_cast<i32>(image->width),
                  static_cast<i32>(image->height));
    surfaceCommit(g.cursorSurface);
    pointerSetCursor(g.pointer, g.pointerEnterSerial, g.cursorSurface,
                     static_cast<i32>(image->hotspotX), static_cast<i32>(image->hotspotY));
}

void hideCursor() noexcept
{
    if (g.cursorReady && g.pointer != nullptr && g.pointerEnterSerial != 0) {
        pointerSetCursor(g.pointer, g.pointerEnterSerial, nullptr, 0, 0);
    }
}

// ---------------------------------------------------------------------------
// Buffers.
// ---------------------------------------------------------------------------

void destroySlot(BufferSlot &slot) noexcept
{
    if (slot.buffer != nullptr) {
        destroyBuffer(slot.buffer);
        slot.buffer = nullptr;
    }
    if (slot.pixels != nullptr && slot.mapSize > 0) {
        munmap(slot.pixels, slot.mapSize);
    }
    slot.pixels = nullptr;
    slot.mapSize = 0;
    slot.width = 0;
    slot.height = 0;
    slot.busy = false;
}

void reapSlots() noexcept
{
    for (int i = 0; i < kMaxBuffers; ++i) {
        BufferSlot &slot = g.slots[i];
        if (slot.buffer != nullptr && !slot.busy &&
            (slot.width != g.width || slot.height != g.height)) {
            destroySlot(slot);
        }
    }
}

BufferSlot *createSlot(u32 width, u32 height) noexcept
{
    int index = -1;
    for (int i = 0; i < kMaxBuffers; ++i) {
        if (g.slots[i].buffer == nullptr) {
            index = i;
            break;
        }
    }
    if (index < 0) {
        return nullptr;
    }
    const u32 stride = width * 4u;
    const std::size_t size = static_cast<std::size_t>(stride) * static_cast<std::size_t>(height);
    if (size == 0 || size > 0x7FFFFFFFu) {
        return nullptr;
    }
    const int fd = static_cast<int>(syscall(SYS_memfd_create, "renderbud-wl", 1u /* CLOEXEC */));
    if (fd < 0) {
        return nullptr;
    }
    if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
        close(fd);
        return nullptr;
    }
    void *map = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        return nullptr;
    }
    void *pool = createShmPool(fd, static_cast<i32>(size));
    wlFlush();
    close(fd);
    if (pool == nullptr) {
        munmap(map, size);
        return nullptr;
    }
    void *buffer = createShmBuffer(pool, static_cast<i32>(width), static_cast<i32>(height),
                                   static_cast<i32>(stride), 1u /* XRGB8888 */);
    destroyShmPool(pool);
    if (buffer == nullptr) {
        munmap(map, size);
        return nullptr;
    }
    BufferSlot &slot = g.slots[index];
    slot.buffer = buffer;
    slot.pixels = static_cast<u32 *>(map);
    slot.mapSize = size;
    slot.width = width;
    slot.height = height;
    slot.busy = false;
    if (addListener(buffer, &kBufferListener, &slot) < 0) {
        destroySlot(slot);
        return nullptr;
    }
    return &slot;
}

BufferSlot *acquireSlot(u32 width, u32 height) noexcept
{
    reapSlots();
    for (int i = 0; i < kMaxBuffers; ++i) {
        BufferSlot &slot = g.slots[i];
        if (slot.buffer != nullptr && !slot.busy && slot.width == width && slot.height == height) {
            return &slot;
        }
    }
    return createSlot(width, height);
}

// ---------------------------------------------------------------------------
// Keyboard helpers.
// ---------------------------------------------------------------------------

int vkFromKeysym(u32 ks) noexcept
{
    if (ks >= 'a' && ks <= 'z') {
        return static_cast<int>(ks - 32u);
    }
    if ((ks >= 'A' && ks <= 'Z') || (ks >= '0' && ks <= '9')) {
        return static_cast<int>(ks);
    }
    switch (ks) {
    case 0xFF08: return 0x08;
    case 0xFF09: return 0x09;
    case 0xFF0D: return 0x0D;
    case 0xFF1B: return 0x1B;
    case 0x20: return 0x20;
    case 0xFF55: return 0x21;
    case 0xFF56: return 0x22;
    case 0xFF57: return 0x23;
    case 0xFF50: return 0x24;
    case 0xFF51: return 0x25;
    case 0xFF52: return 0x26;
    case 0xFF53: return 0x27;
    case 0xFF54: return 0x28;
    case 0xFF63: return 0x2D;
    case 0xFFFF: return 0x2E;
    case 0xFFE1:
    case 0xFFE2: return 0x10;
    case 0xFFE3:
    case 0xFFE4: return 0x11;
    case 0xFFE7:
    case 0xFFE8:
    case 0xFFE9:
    case 0xFFEA: return 0x12;
    case 0xFFBE: return 0x70;
    case 0xFFBF: return 0x71;
    case 0xFFC0: return 0x72;
    case 0xFFC1: return 0x73;
    case 0xFFC2: return 0x74;
    case 0xFFC3: return 0x75;
    case 0xFFC4: return 0x76;
    case 0xFFC5: return 0x77;
    case 0xFFC6: return 0x78;
    case 0xFFC7: return 0x79;
    case 0xFFC8: return 0x7A;
    case 0xFFC9: return 0x7B;
    case 0x2D: return 0xBD;
    case 0x3D: return 0xBB;
    case 0x5B: return 0xDB;
    case 0x5D: return 0xDD;
    case 0x5C: return 0xDC;
    case 0x3B: return 0xBA;
    case 0x27: return 0xDE;
    case 0x60: return 0xC0;
    case 0x2C: return 0xBC;
    case 0x2E: return 0xBE;
    case 0x2F: return 0xBF;
    default: return -1;
    }
}

int vkFromEvdev(u32 code) noexcept
{
    switch (code) {
    case 1: return 0x1B;
    case 2: return '1';
    case 3: return '2';
    case 4: return '3';
    case 5: return '4';
    case 6: return '5';
    case 7: return '6';
    case 8: return '7';
    case 9: return '8';
    case 10: return '9';
    case 11: return '0';
    case 12: return 0xBD;
    case 13: return 0xBB;
    case 14: return 0x08;
    case 15: return 0x09;
    case 16: return 'Q';
    case 17: return 'W';
    case 18: return 'E';
    case 19: return 'R';
    case 20: return 'T';
    case 21: return 'Y';
    case 22: return 'U';
    case 23: return 'I';
    case 24: return 'O';
    case 25: return 'P';
    case 26: return 0xDB;
    case 27: return 0xDD;
    case 28: return 0x0D;
    case 29: return 0x11;
    case 30: return 'A';
    case 31: return 'S';
    case 32: return 'D';
    case 33: return 'F';
    case 34: return 'G';
    case 35: return 'H';
    case 36: return 'J';
    case 37: return 'K';
    case 38: return 'L';
    case 39: return 0xBA;
    case 40: return 0xDE;
    case 41: return 0xC0;
    case 42:
    case 54: return 0x10;
    case 43: return 0xDC;
    case 44: return 'Z';
    case 45: return 'X';
    case 46: return 'C';
    case 47: return 'V';
    case 48: return 'B';
    case 49: return 'N';
    case 50: return 'M';
    case 51: return 0xBC;
    case 52: return 0xBE;
    case 53: return 0xBF;
    case 56:
    case 100: return 0x12;
    case 57: return 0x20;
    case 58: return 0x14;
    case 59: return 0x70;
    case 60: return 0x71;
    case 61: return 0x72;
    case 62: return 0x73;
    case 63: return 0x74;
    case 64: return 0x75;
    case 65: return 0x76;
    case 66: return 0x77;
    case 67: return 0x78;
    case 68: return 0x79;
    case 87: return 0x7A;
    case 88: return 0x7B;
    case 96: return 0x0D;
    case 97: return 0x11;
    case 102: return 0x24;
    case 103: return 0x26;
    case 104: return 0x21;
    case 105: return 0x25;
    case 106: return 0x27;
    case 107: return 0x23;
    case 108: return 0x28;
    case 109: return 0x22;
    case 110: return 0x2D;
    case 111: return 0x2E;
    default: return -1;
    }
}

i32 keycodeFromEvdev(u32 evdev) noexcept
{
    return static_cast<i32>(evdev) + 8;
}

bool textModifiersDown() noexcept
{
    return g.owner != nullptr && (g.owner->keyDown(0x11) || g.owner->keyDown(0x12));
}

void emitTextFor(u32 evdev, u32 sym) noexcept
{
    if (g.owner == nullptr || textModifiersDown()) {
        return;
    }
    char utf8[8]{};
    i32 count = 0;
    if (g.xkbState != nullptr && g.xkb.stateKeyGetUtf8 != nullptr) {
        count = g.xkb.stateKeyGetUtf8(g.xkbState, static_cast<u32>(keycodeFromEvdev(evdev)), utf8,
                                      7);
    }
    if (count > 0) {
        for (i32 i = 0; i < count; ++i) {
            const unsigned char c = static_cast<unsigned char>(utf8[i]);
            if (c >= 32 && c <= 126) {
                g.owner->onChar(c);
            } else if (c == '\r' || c == '\n') {
                g.owner->onChar('\r');
            } else if (c == 8 || c == 127) {
                g.owner->onChar('\b');
            }
        }
        return;
    }
    if (sym == 0xFF0D) {
        g.owner->onChar('\r');
    } else if (sym == 0xFF08) {
        g.owner->onChar('\b');
    } else if (g.xkbState == nullptr && g.owner != nullptr) {
        // Minimal US fallback when libxkbcommon is not installed.
        u32 plain = 0;
        const int vk = vkFromEvdev(evdev);
        if (vk >= 'A' && vk <= 'Z') {
            const bool shift = g.owner->keyDown(0x10);
            plain = static_cast<u32>(shift ? vk : (vk + 32));
        } else if (vk >= '0' && vk <= '9') {
            static const char shiftedDigits[] = ")!@#$%^&*(";
            plain = static_cast<u32>(g.owner->keyDown(0x10) ? shiftedDigits[vk - '0'] : vk);
        } else if (vk == 0x20) {
            plain = ' ';
        }
        if (plain >= 32 && plain <= 126) {
            g.owner->onChar(plain);
        }
    }
}

void setFullscreen(bool enable) noexcept
{
    if (g.toplevel == nullptr || enable == g.fullscreen) {
        return;
    }
    g.fullscreen = enable;
    toplevelSetFullscreen(g.toplevel, enable);
    wlFlush();
}

// ---------------------------------------------------------------------------
// Event callbacks.
// ---------------------------------------------------------------------------

void registryGlobal(void *, void *, u32 name, const char *interface, u32 version)
{
    if (interface == nullptr) {
        return;
    }
    if (std::strcmp(interface, "wl_compositor") == 0 && g.compositor == nullptr) {
        const u32 v = version < 3u ? version : 3u;
        g.compositor = bindGlobal(g.registry, name, &wl_compositor_interface, v);
    } else if (std::strcmp(interface, "wl_shm") == 0 && g.shm == nullptr) {
        g.shm = bindGlobal(g.registry, name, &wl_shm_interface, 1u);
        if (g.shm != nullptr) {
            addListener(g.shm, &kShmListener);
        }
    } else if (std::strcmp(interface, "xdg_wm_base") == 0 && g.wmBase == nullptr) {
        g.wmBase = bindGlobal(g.registry, name, &xdg_wm_base_interface, 1u);
        if (g.wmBase != nullptr) {
            addListener(g.wmBase, &kWmBaseListener);
        }
    } else if (std::strcmp(interface, "wl_seat") == 0 && g.seat == nullptr) {
        const u32 v = version < 4u ? version : 4u;
        g.seat = bindGlobal(g.registry, name, &wl_seat_interface, v);
        if (g.seat != nullptr) {
            addListener(g.seat, &kSeatListener);
        }
    } else if (std::strcmp(interface, "wl_output") == 0 && g.output == nullptr) {
        const u32 v = version < 2u ? version : 2u;
        g.output = bindGlobal(g.registry, name, &wl_output_interface, v);
        if (g.output != nullptr) {
            addListener(g.output, &kOutputListener);
        }
    } else if (std::strcmp(interface, "wp_viewporter") == 0 && g.viewporter == nullptr) {
        g.viewporter = bindGlobal(g.registry, name, &wp_viewporter_interface, 1u);
    } else if (std::strcmp(interface, "wp_fractional_scale_manager_v1") == 0 &&
               g.fractionalManager == nullptr) {
        g.fractionalManager =
            bindGlobal(g.registry, name, &wp_fractional_scale_manager_v1_interface, 1u);
    } else if (std::strcmp(interface, "zwp_pointer_constraints_v1") == 0 &&
               g.pointerConstraints == nullptr) {
        g.pointerConstraints =
            bindGlobal(g.registry, name, &zwp_pointer_constraints_v1_interface, 1u);
    } else if (std::strcmp(interface, "zwp_relative_pointer_manager_v1") == 0 &&
               g.relativeManager == nullptr) {
        g.relativeManager =
            bindGlobal(g.registry, name, &zwp_relative_pointer_manager_v1_interface, 1u);
    }
}

void registryRemove(void *, void *, u32) {}

void shmFormat(void *, void *, u32) {}

void bufferRelease(void *data, void *)
{
    auto *slot = static_cast<BufferSlot *>(data);
    if (slot != nullptr) {
        slot->busy = false;
    }
}

void seatCapabilities(void *, void *, u32 capabilities)
{
    const bool hasPointer = (capabilities & 1u) != 0;
    const bool hasKeyboard = (capabilities & 2u) != 0;
    if (hasPointer && g.pointer == nullptr) {
        g.pointer = getPointer();
        if (g.pointer != nullptr) {
            addListener(g.pointer, &kPointerListener);
            if (g.captured) {
                createRelativePointer();
                lockPointer();
            }
        }
    } else if (!hasPointer && g.pointer != nullptr) {
        g.hasLastPointer = false;
        g.pointerInside = false;
        releasePointerButtons();
        destroyRelativePointer();
        unlockPointer();
        g.pointerEnterSerial = 0;
        if (g.api.proxyGetVersion(g.pointer) >= 3) {
            g.api.proxyMarshalFlags(g.pointer, 1, nullptr, g.api.proxyGetVersion(g.pointer), 1);
        } else {
            g.api.proxyDestroy(g.pointer);
        }
        g.pointer = nullptr;
    }
    if (hasKeyboard && g.keyboard == nullptr) {
        g.keyboard = getKeyboard();
        if (g.keyboard != nullptr) {
            addListener(g.keyboard, &kKeyboardListener);
        }
    } else if (!hasKeyboard && g.keyboard != nullptr) {
        releaseKeyboardProxy();
        clearHeldInput();
    }
}

void seatName(void *, void *, const char *) {}

void pointerEnter(void *, void *pointer, u32 serial, void *surface, i32 sx, i32 sy)
{
    (void)surface;
    g.pointerInside = true;
    g.pointerEnterSerial = serial;
    g.hasLastPointer = false;
    updatePointerPosition(fixedToFloat(sx), fixedToFloat(sy));
    g.lastPointerX = g.pointerX;
    g.lastPointerY = g.pointerY;
    g.hasLastPointer = true;
    if (g.captured) {
        hideCursor();
        if (g.relativePointer == nullptr) {
            createRelativePointer();
        }
    } else if (g.pointer != nullptr) {
        showCursor();
    }
    (void)pointer;
}

void pointerLeave(void *, void *pointer, u32 serial, void *surface)
{
    (void)pointer;
    (void)serial;
    (void)surface;
    g.pointerInside = false;
    g.pointerEnterSerial = 0;
    g.hasLastPointer = false;
    releasePointerButtons();
    if (g.captured) {
        createRelativePointer();
    }
}

void pointerMotion(void *, void *pointer, u32 time, i32 sx, i32 sy)
{
    (void)pointer;
    (void)time;
    const f32 newX = fixedToFloat(sx);
    const f32 newY = fixedToFloat(sy);
    if (g.captured && g.relativePointer == nullptr && g.pointerInside && g.hasLastPointer &&
        g.owner != nullptr) {
        const f32 dx = (newX - g.lastPointerX) * pointerScaleX();
        const f32 dy = (newY - g.lastPointerY) * pointerScaleY();
        if (dx != 0.0f || dy != 0.0f) {
            g.owner->addMouseDelta(dx, dy);
        }
    }
    g.lastPointerX = newX;
    g.lastPointerY = newY;
    g.hasLastPointer = true;
    updatePointerPosition(newX, newY);
}

void pointerButton(void *, void *pointer, u32 serial, u32 time, u32 button, u32 state)
{
    (void)pointer;
    (void)serial;
    (void)time;
    int mapped = -1;
    if (button == 0x110u) {
        mapped = 0;
    } else if (button == 0x111u) {
        mapped = 1;
    } else if (button == 0x112u) {
        mapped = 2;
    }
    if (mapped < 0) {
        return;
    }
    const bool down = state == 1u;
    if (down == g.pointerButtons[mapped]) {
        return;
    }
    g.pointerButtons[mapped] = down;
    if (g.owner != nullptr) {
        const i32 px = static_cast<i32>(std::lround(g.pointerX * pointerScaleX()));
        const i32 py = static_cast<i32>(std::lround(g.pointerY * pointerScaleY()));
        g.owner->onMouseButton(mapped, down, px, py);
    }
}

void pointerAxis(void *, void *, u32, u32, i32) {}

void keyboardKeymap(void *, void *, u32 format, i32 fd, u32 size)
{
    if (format != 1u || fd < 0 || size == 0) {
        if (fd >= 0) {
            close(fd);
        }
        return;
    }
    void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        return;
    }
    if (g.xkbContext != nullptr && g.xkb.keymapNewFromString != nullptr) {
        void *keymap = g.xkb.keymapNewFromString(g.xkbContext, static_cast<const char *>(map), 1,
                                                 0u);
        if (keymap != nullptr) {
            if (g.xkbState != nullptr && g.xkb.stateUnref != nullptr) {
                g.xkb.stateUnref(g.xkbState);
                g.xkbState = nullptr;
            }
            if (g.xkbKeymap != nullptr && g.xkb.keymapUnref != nullptr) {
                g.xkb.keymapUnref(g.xkbKeymap);
            }
            g.xkbKeymap = keymap;
            if (g.xkb.stateNew != nullptr) {
                g.xkbState = g.xkb.stateNew(keymap);
            }
        }
    }
    munmap(map, size);
    g.repeatActive = false;
}

void keyboardEnter(void *, void *, u32, void *, void *) {}

void keyboardLeave(void *, void *, u32, void *)
{
    clearHeldInput();
}

void keyboardKey(void *, void *, u32, u32, u32 key, u32 state)
{
    const bool down = state == 1u;
    const u32 xkbKey = static_cast<u32>(keycodeFromEvdev(key));
    const u32 sym = (g.xkbState != nullptr && g.xkb.stateKeyGetOneSym != nullptr)
                        ? g.xkb.stateKeyGetOneSym(g.xkbState, xkbKey)
                        : 0u;
    int vk = sym != 0 ? vkFromKeysym(sym) : -1;
    if (vk < 0) {
        vk = vkFromEvdev(key);
    }
    bool wasDown = false;
    if (vk >= 0 && vk < 256) {
        wasDown = g.vkDown[vk];
        g.vkDown[vk] = down;
        if (g.owner != nullptr) {
            g.owner->onKey(vk, down);
        }
    }
    if (!down) {
        if (g.repeatActive && g.repeatEvdev == key) {
            g.repeatActive = false;
        }
        return;
    }
    if (!wasDown) {
        if (vk == 0x7A) {
            setFullscreen(!g.fullscreen);
        } else if (vk == 0x0D && g.owner != nullptr && g.owner->keyDown(0x12)) {
            setFullscreen(!g.fullscreen);
        }
    }
    emitTextFor(key, sym);
    if (vk != 0x10 && vk != 0x11 && vk != 0x12) {
        g.repeatActive = true;
        g.repeatEvdev = key;
        const i32 rate = g.repeatRate > 0 ? g.repeatRate : 25;
        const i32 delay = g.repeatDelay > 0 ? g.repeatDelay : 400;
        g.nextRepeat = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay);
        (void)rate;
    }
}

void keyboardModifiers(void *, void *, u32, u32 depressed, u32 latched, u32 locked, u32 group)
{
    if (g.xkbState != nullptr && g.xkb.stateUpdateMask != nullptr) {
        g.xkb.stateUpdateMask(g.xkbState, depressed, latched, locked, 0u, 0u, group);
    }
}

void keyboardRepeatInfo(void *, void *, i32 rate, i32 delay)
{
    g.repeatRate = rate;
    g.repeatDelay = delay;
}

void outputGeometry(void *, void *, i32, i32, i32, i32, i32, const char *, const char *, i32) {}

void outputMode(void *, void *, u32, i32, i32, i32) {}

void outputDone(void *, void *) {}

void outputScale(void *, void *, i32 factor)
{
    if (factor <= 0) {
        return;
    }
    const f32 newScale = static_cast<f32>(factor);
    if (newScale != g.outputScale) {
        g.outputScale = newScale;
        applyMetrics();
    }
}

void wmBasePing(void *, void *base, u32 serial)
{
    if (base != nullptr && g.wmBase != nullptr) {
        g.api.proxyMarshalFlags(base, 3, nullptr, g.api.proxyGetVersion(base), 0, serial);
    }
}

void xdgSurfaceConfigure(void *, void *xdgSurface, u32 serial)
{
    if (xdgSurface != nullptr) {
        ackConfigure(xdgSurface, serial);
    }
    if (g.pendingW > 0 && g.pendingH > 0) {
        g.logicalW = g.pendingW;
        g.logicalH = g.pendingH;
    } else if (g.logicalW == 0 || g.logicalH == 0) {
        g.logicalW = g.desiredLogicalW > 0 ? g.desiredLogicalW : 1;
        g.logicalH = g.desiredLogicalH > 0 ? g.desiredLogicalH : 1;
    }
    g.pendingW = 0;
    g.pendingH = 0;
    g.configured = true;
    applyMetrics();
}

void xdgToplevelConfigure(void *, void *, i32 width, i32 height, void *)
{
    g.pendingW = width > 0 ? static_cast<u32>(width) : 0;
    g.pendingH = height > 0 ? static_cast<u32>(height) : 0;
}

void xdgToplevelClose(void *, void *)
{
    g.closeRequested = true;
    if (g.owner != nullptr) {
        g.owner->requestClose();
    }
}

void frameDone(void *, void *, u32)
{
    g.framePending = false;
    if (g.frameCallback != nullptr) {
        g.api.proxyDestroy(g.frameCallback);
        g.frameCallback = nullptr;
    }
}

void fractionalPreferredScale(void *, void *, u32 scale)
{
    if (scale == 0u) {
        return;
    }
    g.fractionalMode = true;
    g.fractionalScale = static_cast<f32>(scale) / 120.0f;
    applyMetrics();
}

void relativeMotion(void *, void *, u32, u32, i32 dx, i32 dy, i32, i32)
{
    if (!g.captured || g.owner == nullptr) {
        return;
    }
    const f32 mx = fixedToFloat(dx) * pointerScaleX();
    const f32 my = fixedToFloat(dy) * pointerScaleY();
    if (mx != 0.0f || my != 0.0f) {
        g.owner->addMouseDelta(mx, my);
    }
}

void lockedPointerLocked(void *, void *) {}

void lockedPointerUnlocked(void *, void *) {}

void surfaceEnter(void *, void *, void *) {}

void surfaceLeave(void *, void *, void *) {}

// ---------------------------------------------------------------------------
// Library loading and cleanup.
// ---------------------------------------------------------------------------

bool loadWaylandApi() noexcept
{
    g.api.lib = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_LOCAL);
    if (g.api.lib == nullptr) {
        g.api.lib = dlopen("libwayland-client.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (g.api.lib == nullptr) {
        return false;
    }
    void *lib = g.api.lib;
    const bool ok =
        loadSymbol(lib, "wl_display_connect", g.api.displayConnect) &&
        loadSymbol(lib, "wl_display_disconnect", g.api.displayDisconnect) &&
        loadSymbol(lib, "wl_display_dispatch_pending", g.api.displayDispatchPending) &&
        loadSymbol(lib, "wl_display_roundtrip", g.api.displayRoundtrip) &&
        loadSymbol(lib, "wl_display_flush", g.api.displayFlush) &&
        loadSymbol(lib, "wl_display_prepare_read", g.api.displayPrepareRead) &&
        loadSymbol(lib, "wl_display_read_events", g.api.displayReadEvents) &&
        loadSymbol(lib, "wl_display_cancel_read", g.api.displayCancelRead) &&
        loadSymbol(lib, "wl_display_get_fd", g.api.displayGetFd) &&
        loadSymbol(lib, "wl_proxy_marshal_flags", g.api.proxyMarshalFlags) &&
        loadSymbol(lib, "wl_proxy_add_listener", g.api.proxyAddListener) &&
        loadSymbol(lib, "wl_proxy_destroy", g.api.proxyDestroy) &&
        loadSymbol(lib, "wl_proxy_get_version", g.api.proxyGetVersion);
    if (!ok) {
        dlclose(lib);
        g.api = WaylandApi{};
        return false;
    }
    return true;
}

void loadXkbApi() noexcept
{
    g.xkb.lib = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
    if (g.xkb.lib == nullptr) {
        g.xkb.lib = dlopen("libxkbcommon.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (g.xkb.lib == nullptr) {
        return;
    }
    void *lib = g.xkb.lib;
    const bool ok =
        loadSymbol(lib, "xkb_context_new", g.xkb.contextNew) &&
        loadSymbol(lib, "xkb_context_unref", g.xkb.contextUnref) &&
        loadSymbol(lib, "xkb_keymap_new_from_string", g.xkb.keymapNewFromString) &&
        loadSymbol(lib, "xkb_keymap_unref", g.xkb.keymapUnref) &&
        loadSymbol(lib, "xkb_state_new", g.xkb.stateNew) &&
        loadSymbol(lib, "xkb_state_unref", g.xkb.stateUnref) &&
        loadSymbol(lib, "xkb_state_update_mask", g.xkb.stateUpdateMask) &&
        loadSymbol(lib, "xkb_state_key_get_one_sym", g.xkb.stateKeyGetOneSym) &&
        loadSymbol(lib, "xkb_state_key_get_utf8", g.xkb.stateKeyGetUtf8);
    if (!ok) {
        dlclose(lib);
        g.xkb = XkbApi{};
        return;
    }
    if (g.xkb.contextNew != nullptr) {
        g.xkbContext = g.xkb.contextNew(0u);
    }
}

void loadCursorApi() noexcept
{
    g.cursorApi.lib = dlopen("libwayland-cursor.so.0", RTLD_NOW | RTLD_LOCAL);
    if (g.cursorApi.lib == nullptr) {
        g.cursorApi.lib = dlopen("libwayland-cursor.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (g.cursorApi.lib == nullptr) {
        return;
    }
    void *lib = g.cursorApi.lib;
    const bool ok =
        loadSymbol(lib, "wl_cursor_theme_load", g.cursorApi.themeLoad) &&
        loadSymbol(lib, "wl_cursor_theme_destroy", g.cursorApi.themeDestroy) &&
        loadSymbol(lib, "wl_cursor_theme_get_cursor", g.cursorApi.themeGetCursor) &&
        loadSymbol(lib, "wl_cursor_image_get_buffer", g.cursorApi.imageGetBuffer);
    if (!ok) {
        dlclose(lib);
        g.cursorApi = CursorApi{};
    }
}

void resetState() noexcept
{
    g = State{};
}

} // namespace

// ---------------------------------------------------------------------------
// Backend entry points called by the shared Window layer.
// ---------------------------------------------------------------------------

bool isActive() noexcept
{
    return g.active;
}

u32 width() noexcept
{
    return g.width;
}

u32 height() noexcept
{
    return g.height;
}

void *handle() noexcept
{
    return g.active ? g.surface : nullptr;
}

bool create(Window *owner, const char *title, u32 requestedW, u32 requestedH) noexcept
{
    if (g.active) {
        return true;
    }
    resetState();
    g.owner = owner;
    g.desiredLogicalW = requestedW > 0 ? requestedW : 1;
    g.desiredLogicalH = requestedH > 0 ? requestedH : 1;
    g.logicalW = g.desiredLogicalW;
    g.logicalH = g.desiredLogicalH;
    if (const char *uiScale = std::getenv("APEX_UI_SCALE")) {
        const double parsed = std::atof(uiScale);
        if (parsed > 0.0) {
            g.userScale = static_cast<f32>(parsed);
        }
    }
    if (!loadWaylandApi()) {
        resetState();
        return false;
    }
    loadXkbApi();
    loadCursorApi();
    g.display = g.api.displayConnect(nullptr);
    if (g.display == nullptr) {
        destroy();
        return false;
    }
    g.registry = createRegistry();
    if (g.registry == nullptr || addListener(g.registry, &kRegistryListener) < 0) {
        destroy();
        return false;
    }
    wlRoundtrip();
    if (g.compositor == nullptr || g.shm == nullptr || g.wmBase == nullptr) {
        destroy();
        return false;
    }
    g.surface = createSurface();
    if (g.surface == nullptr) {
        destroy();
        return false;
    }
    addListener(g.surface, &kSurfaceListener);
    if (g.viewporter != nullptr) {
        g.viewport = getViewport(g.surface);
    }
    if (g.fractionalManager != nullptr) {
        g.fractional = getFractionalScale(g.surface);
        if (g.fractional != nullptr) {
            addListener(g.fractional, &kFractionalListener);
        }
    }
    g.xdgSurface = createXdgSurface(g.surface);
    if (g.xdgSurface == nullptr || addListener(g.xdgSurface, &kXdgSurfaceListener) < 0) {
        destroy();
        return false;
    }
    g.toplevel = createXdgToplevel(g.xdgSurface);
    if (g.toplevel == nullptr || addListener(g.toplevel, &kXdgToplevelListener) < 0) {
        destroy();
        return false;
    }
    toplevelSetTitle(g.toplevel, title != nullptr ? title : "Renderbud");
    toplevelSetAppId(g.toplevel, "renderbud");
    surfaceCommit(g.surface);
    wlFlush();
    wlRoundtrip();
    if (!g.configured) {
        wlRoundtrip();
    }
    if (!g.configured) {
        destroy();
        return false;
    }
    wlRoundtrip();
    g.active = true;
    if (g.width == 0 || g.height == 0) {
        applyMetrics();
    }
    if (g.width == 0 || g.height == 0) {
        g.width = g.desiredLogicalW;
        g.height = g.desiredLogicalH;
    }
    if (owner != nullptr) {
        owner->onResize(g.width, g.height);
    }
    if (const char *full = std::getenv("APEX_FULLSCREEN")) {
        if (std::atoi(full) != 0) {
            setFullscreen(true);
        }
    }
    return true;
}

void destroy() noexcept
{
    clearHeldInput();
    if (g.display != nullptr) {
        unlockPointer();
        destroyRelativePointer();
        if (g.frameCallback != nullptr) {
            g.api.proxyDestroy(g.frameCallback);
            g.frameCallback = nullptr;
        }
        for (int i = 0; i < kMaxBuffers; ++i) {
            destroySlot(g.slots[i]);
        }
        if (g.cursorSurface != nullptr) {
            destroySurface(g.cursorSurface);
            g.cursorSurface = nullptr;
        }
        if (g.cursorTheme != nullptr && g.cursorApi.themeDestroy != nullptr) {
            g.cursorApi.themeDestroy(g.cursorTheme);
            g.cursorTheme = nullptr;
        }
        releasePointerProxy();
        releaseKeyboardProxy();
        if (g.fractional != nullptr) {
            g.api.proxyMarshalFlags(g.fractional, 0, nullptr,
                                    g.api.proxyGetVersion(g.fractional), 1);
            g.fractional = nullptr;
        }
        if (g.viewport != nullptr) {
            g.api.proxyMarshalFlags(g.viewport, 0, nullptr,
                                    g.api.proxyGetVersion(g.viewport), 1);
            g.viewport = nullptr;
        }
        if (g.toplevel != nullptr) {
            g.api.proxyMarshalFlags(g.toplevel, 0, nullptr,
                                    g.api.proxyGetVersion(g.toplevel), 1);
            g.toplevel = nullptr;
        }
        if (g.xdgSurface != nullptr) {
            g.api.proxyMarshalFlags(g.xdgSurface, 0, nullptr,
                                    g.api.proxyGetVersion(g.xdgSurface), 1);
            g.xdgSurface = nullptr;
        }
        if (g.surface != nullptr) {
            destroySurface(g.surface);
            g.surface = nullptr;
        }
        if (g.fractionalManager != nullptr) {
            g.api.proxyMarshalFlags(g.fractionalManager, 0, nullptr,
                                    g.api.proxyGetVersion(g.fractionalManager), 1);
            g.fractionalManager = nullptr;
        }
        if (g.viewporter != nullptr) {
            g.api.proxyMarshalFlags(g.viewporter, 0, nullptr,
                                    g.api.proxyGetVersion(g.viewporter), 1);
            g.viewporter = nullptr;
        }
        if (g.pointerConstraints != nullptr) {
            g.api.proxyMarshalFlags(g.pointerConstraints, 0, nullptr,
                                    g.api.proxyGetVersion(g.pointerConstraints), 1);
            g.pointerConstraints = nullptr;
        }
        if (g.relativeManager != nullptr) {
            g.api.proxyMarshalFlags(g.relativeManager, 0, nullptr,
                                    g.api.proxyGetVersion(g.relativeManager), 1);
            g.relativeManager = nullptr;
        }
        if (g.wmBase != nullptr) {
            g.api.proxyMarshalFlags(g.wmBase, 0, nullptr, g.api.proxyGetVersion(g.wmBase), 1);
            g.wmBase = nullptr;
        }
        if (g.output != nullptr) {
            g.api.proxyDestroy(g.output);
            g.output = nullptr;
        }
        if (g.seat != nullptr) {
            g.api.proxyDestroy(g.seat);
            g.seat = nullptr;
        }
        if (g.shm != nullptr) {
            g.api.proxyDestroy(g.shm);
            g.shm = nullptr;
        }
        if (g.compositor != nullptr) {
            g.api.proxyDestroy(g.compositor);
            g.compositor = nullptr;
        }
        if (g.registry != nullptr) {
            g.api.proxyDestroy(g.registry);
            g.registry = nullptr;
        }
        if (g.api.displayDisconnect != nullptr) {
            g.api.displayDisconnect(g.display);
        }
        g.display = nullptr;
    }
    if (g.xkbState != nullptr && g.xkb.stateUnref != nullptr) {
        g.xkb.stateUnref(g.xkbState);
    }
    if (g.xkbKeymap != nullptr && g.xkb.keymapUnref != nullptr) {
        g.xkb.keymapUnref(g.xkbKeymap);
    }
    if (g.xkbContext != nullptr && g.xkb.contextUnref != nullptr) {
        g.xkb.contextUnref(g.xkbContext);
    }
    if (g.cursorApi.lib != nullptr) {
        dlclose(g.cursorApi.lib);
    }
    if (g.xkb.lib != nullptr) {
        dlclose(g.xkb.lib);
    }
    if (g.api.lib != nullptr) {
        dlclose(g.api.lib);
    }
    resetState();
}

void requestClose() noexcept
{
    g.closeRequested = true;
}

bool pump() noexcept
{
    if (!g.active || g.display == nullptr) {
        return !g.closeRequested;
    }
    if (g.api.displayDispatchPending(g.display) < 0) {
        g.closeRequested = true;
        return false;
    }
    if (!g.framePending) {
        // Read input events that are already waiting without blocking.
        if (g.api.displayPrepareRead(g.display) == 0) {
            pollfd pfd{};
            pfd.fd = g.api.displayGetFd(g.display);
            pfd.events = POLLIN;
            if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN) != 0) {
                if (g.api.displayReadEvents(g.display) < 0) {
                    g.closeRequested = true;
                    return false;
                }
            } else {
                g.api.displayCancelRead(g.display);
            }
        }
        if (g.api.displayDispatchPending(g.display) < 0) {
            g.closeRequested = true;
            return false;
        }
    }
    const auto waitStart = std::chrono::steady_clock::now();
    while (g.framePending) {
        if (g.api.displayDispatchPending(g.display) < 0) {
            g.closeRequested = true;
            return false;
        }
        if (!g.framePending) {
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - waitStart > std::chrono::milliseconds(500)) {
            break;
        }
        if (g.api.displayPrepareRead(g.display) == 0) {
            pollfd pfd{};
            pfd.fd = g.api.displayGetFd(g.display);
            pfd.events = POLLIN;
            const auto remaining = std::chrono::milliseconds(500) -
                                   std::chrono::duration_cast<std::chrono::milliseconds>(now -
                                                                                         waitStart);
            const int timeout = remaining.count() > 0 ? static_cast<int>(remaining.count()) : 1;
            const int ready = poll(&pfd, 1, timeout);
            if (ready > 0 && (pfd.revents & POLLIN) != 0) {
                if (g.api.displayReadEvents(g.display) < 0) {
                    g.closeRequested = true;
                    return false;
                }
            } else {
                g.api.displayCancelRead(g.display);
            }
        }
        if (g.api.displayDispatchPending(g.display) < 0) {
            g.closeRequested = true;
            return false;
        }
    }
    if (g.repeatActive && g.owner != nullptr && g.keyboard != nullptr) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= g.nextRepeat) {
            const u32 sym = (g.xkbState != nullptr && g.xkb.stateKeyGetOneSym != nullptr)
                                ? g.xkb.stateKeyGetOneSym(
                                      g.xkbState,
                                      static_cast<u32>(keycodeFromEvdev(g.repeatEvdev)))
                                : 0u;
            int vk = sym != 0 ? vkFromKeysym(sym) : -1;
            if (vk < 0) {
                vk = vkFromEvdev(g.repeatEvdev);
            }
            if (vk >= 0 && vk < 256 && g.vkDown[vk]) {
                emitTextFor(g.repeatEvdev, sym);
                const i32 rate = g.repeatRate > 0 ? g.repeatRate : 25;
                g.nextRepeat = now + std::chrono::milliseconds(1000 / rate);
            } else {
                g.repeatActive = false;
            }
        }
    }
    reapSlots();
    return !g.closeRequested;
}

void setTitle(const char *title) noexcept
{
    if (title == nullptr) {
        return;
    }
    toplevelSetTitle(g.toplevel, title);
    wlFlush();
}

void captureMouse(bool captured) noexcept
{
    if (g.captured == captured) {
        return;
    }
    g.captured = captured;
    g.hasLastPointer = false;
    if (captured) {
        createRelativePointer();
        lockPointer();
        if (g.pointerInside) {
            hideCursor();
        }
    } else {
        unlockPointer();
        destroyRelativePointer();
        if (g.pointerInside) {
            showCursor();
        }
    }
    wlFlush();
}

void present(const u32 *pixels, u32 bufferWidth, u32 bufferHeight) noexcept
{
    if (!g.active || !g.configured || g.surface == nullptr || pixels == nullptr ||
        bufferWidth == 0 || bufferHeight == 0 || g.width == 0 || g.height == 0) {
        return;
    }
    if (g.useViewport && g.viewport != nullptr) {
        surfaceSetBufferScale(g.surface, 1);
        viewportSetDestination(g.viewport, static_cast<i32>(g.logicalW),
                               static_cast<i32>(g.logicalH));
    } else {
        const long integerScale = std::lround(g.effectiveScale);
        surfaceSetBufferScale(g.surface, integerScale > 0 ? static_cast<i32>(integerScale) : 1);
    }
    BufferSlot *slot = acquireSlot(g.width, g.height);
    if (slot == nullptr) {
        return;
    }
    const u32 dstW = g.width;
    const u32 dstH = g.height;
    u32 *dst = slot->pixels;
    u32 srcY = 0;
    u32 yAcc = 0;
    for (u32 y = 0; y < dstH; ++y) {
        if (srcY >= bufferHeight) {
            srcY = bufferHeight - 1;
        }
        const u32 *srcRow = pixels + static_cast<size_t>(srcY) * bufferWidth;
        u32 *dstRow = dst + static_cast<size_t>(y) * dstW;
        u32 srcX = 0;
        u32 xAcc = 0;
        for (u32 x = 0; x < dstW; ++x) {
            if (srcX >= bufferWidth) {
                srcX = bufferWidth - 1;
            }
            dstRow[x] = 0xFF000000u | (srcRow[srcX] & 0x00FFFFFFu);
            xAcc += bufferWidth;
            while (xAcc >= dstW) {
                xAcc -= dstW;
                ++srcX;
            }
        }
        yAcc += bufferHeight;
        while (yAcc >= dstH) {
            yAcc -= dstH;
            ++srcY;
        }
    }
    if (g.frameCallback == nullptr) {
        g.frameCallback = surfaceFrame(g.surface);
        if (g.frameCallback != nullptr) {
            addListener(g.frameCallback, &kCallbackListener);
            g.framePending = true;
        }
    }
    surfaceAttach(g.surface, slot->buffer, 0, 0);
    surfaceDamage(g.surface, 0, 0, static_cast<i32>(g.logicalW), static_cast<i32>(g.logicalH));
    slot->busy = true;
    surfaceCommit(g.surface);
    wlFlush();
}

} // namespace wayland_backend
} // namespace apex::platform
