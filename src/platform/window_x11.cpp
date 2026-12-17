// Native X11 window, input and 32-bit XImage blit.
//
// libX11 is loaded at run time with dlopen, so the build needs no X11 headers
// and no import library. The window picks a 32-bit TrueColor visual, scales the
// engine back buffer into a reusable 32-bit XImage and sends it with XPutImage.
// The Vulkan backend reads the active display and window through the same
// state, so it can present straight into this window. When no display is
// available (or APEX_OFFSCREEN is set) the window falls back to the portable
// offscreen buffer, which APEX_SHOT can still capture.

#include "platform/window.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>

namespace apex::platform {

namespace wayland_backend {
bool create(Window *owner, const char *title, u32 width, u32 height) noexcept;
void destroy() noexcept;
bool isActive() noexcept;
void *handle() noexcept;
u32 width() noexcept;
u32 height() noexcept;
bool pump() noexcept;
void setTitle(const char *title) noexcept;
void captureMouse(bool captured) noexcept;
void present(const u32 *pixels, u32 bufferWidth, u32 bufferHeight) noexcept;
} // namespace wayland_backend

namespace {

// 6x10 monospace glyphs for ASCII 32..126, one byte per row, bit 5 is the
// leftmost column. The overlay uses the same tiny built-in font on every
// platform, so the editor panels and the HUD need no font library.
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

using XOpenDisplayFn = void *(*)(const char *);
using XCloseDisplayFn = int (*)(void *);
using XDefaultScreenFn = int (*)(void *);
using XDefaultDepthFn = int (*)(void *, int);
using XRootWindowFn = unsigned long (*)(void *, int);
using XDisplayWidthFn = int (*)(void *, int);
using XDisplayHeightFn = int (*)(void *, int);
using XDisplayWidthMMFn = int (*)(void *, int);
using XDisplayHeightMMFn = int (*)(void *, int);
using XBlackPixelFn = unsigned long (*)(void *, int);
using XCreateWindowFn = unsigned long (*)(void *, unsigned long, int, int, unsigned int,
                                          unsigned int, unsigned int, int, unsigned int, void *,
                                          unsigned long, void *);
using XDestroyWindowFn = int (*)(void *, unsigned long);
using XMapWindowFn = int (*)(void *, unsigned long);
using XStoreNameFn = int (*)(void *, unsigned long, const char *);
using XSelectInputFn = int (*)(void *, unsigned long, long);
using XNextEventFn = int (*)(void *, void *);
using XPendingFn = int (*)(void *);
using XFlushFn = int (*)(void *);
using XSyncFn = int (*)(void *, int);
using XInternAtomFn = unsigned long (*)(void *, const char *, int);
using XGetSelectionOwnerFn = unsigned long (*)(void *, unsigned long);
using XSetWMProtocolsFn = int (*)(void *, unsigned long, unsigned long *, int);
using XMatchVisualInfoFn = int (*)(void *, int, int, int, void *);
using XCreateColormapFn = unsigned long (*)(void *, unsigned long, void *, int);
using XFreeColormapFn = int (*)(void *, unsigned long);
using XCreateGCFn = void *(*)(void *, unsigned long, unsigned long, void *);
using XFreeGCFn = int (*)(void *, void *);
using XCreateImageFn = void *(*)(void *, void *, unsigned int, int, int, char *, unsigned int,
                                 unsigned int, int, int);
using XDestroyImageFn = int (*)(void *);
using XPutImageFn = int (*)(void *, unsigned long, void *, void *, int, int, int, int,
                            unsigned int, unsigned int);
using XResourceManagerStringFn = char *(*)(void *);
using XLookupKeysymFn = unsigned long (*)(void *, int);
using XQueryPointerFn = int (*)(void *, unsigned long, unsigned long *, unsigned long *, int *,
                                int *, int *, int *, unsigned int *);
using XWarpPointerFn = int (*)(void *, unsigned long, unsigned long, int, int, unsigned int,
                               unsigned int, int, int);
using XGrabPointerFn = int (*)(void *, unsigned long, int, unsigned int, int, int,
                               unsigned long, unsigned long, unsigned long);
using XUngrabPointerFn = int (*)(void *, unsigned long);
using XCreateBitmapFromDataFn = unsigned long (*)(void *, unsigned long, const char *,
                                                  unsigned int, unsigned int);
using XCreatePixmapCursorFn = unsigned long (*)(void *, unsigned long, unsigned long, void *,
                                                void *, unsigned int, unsigned int);
using XFreePixmapFn = int (*)(void *, unsigned long);
using XFreeCursorFn = int (*)(void *, unsigned long);
using XDefineCursorFn = int (*)(void *, unsigned long, unsigned long);
using XUndefineCursorFn = int (*)(void *, unsigned long);
using XSendEventFn = int (*)(void *, unsigned long, int, long, void *);
using XMoveResizeWindowFn = int (*)(void *, unsigned long, int, int, unsigned int,
                                    unsigned int);

// Xlib ABI layouts, written without including X11 headers. The C++ compiler
// applies the same alignment and padding as Xlib.h on LP64 and ILP32.
struct XSetWindowAttributesLayout {
    unsigned long background_pixmap;
    unsigned long background_pixel;
    unsigned long border_pixmap;
    unsigned long border_pixel;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    int save_under;
    long event_mask;
    long do_not_propagate_mask;
    int override_redirect;
    unsigned long colormap;
    unsigned long cursor;
};

struct XVisualInfoLayout {
    void *visual;
    unsigned long visualid;
    int screen;
    int depth;
    int visual_class;
    unsigned long red_mask;
    unsigned long green_mask;
    unsigned long blue_mask;
    int colormap_size;
    int bits_per_rgb;
};

struct XColorLayout {
    unsigned long pixel;
    unsigned short red;
    unsigned short green;
    unsigned short blue;
    char flags;
    char pad;
};

struct XKeyEventLayout {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    unsigned long window;
    unsigned long root;
    unsigned long subwindow;
    unsigned long time;
    int x;
    int y;
    int x_root;
    int y_root;
    unsigned int state;
    unsigned int keycode;
    int same_screen;
};

struct XButtonEventLayout {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    unsigned long window;
    unsigned long root;
    unsigned long subwindow;
    unsigned long time;
    int x;
    int y;
    int x_root;
    int y_root;
    unsigned int state;
    unsigned int button;
    int same_screen;
};

struct XMotionEventLayout {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    unsigned long window;
    unsigned long root;
    unsigned long subwindow;
    unsigned long time;
    int x;
    int y;
    int x_root;
    int y_root;
    unsigned int state;
    char is_hint;
    int same_screen;
};

struct XConfigureEventLayout {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    unsigned long event;
    unsigned long window;
    int x;
    int y;
    int width;
    int height;
    int border_width;
    unsigned long above;
    int override_redirect;
};

struct XClientMessageEventLayout {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    unsigned long window;
    unsigned long message_type;
    int format;
    union {
        char b[20];
        short s[10];
        long l[5];
    } data;
};

struct X11State {
    void *lib = nullptr;
    void *display = nullptr;
    unsigned long window = 0;
    unsigned long root = 0;
    int screen = 0;
    unsigned long wmDelete = 0;
    unsigned long wmProtocols = 0;
    unsigned long colormap = 0;
    bool created = false;
    bool closeRequested = false;
    u32 width = 0;
    u32 height = 0;
    f32 dpiScale = 1.0f;

    // Visual and pixel conversion. The standard depth-24 TrueColor visual has
    // 32-bit pixels (BGRX in little endian), which is the fast path.
    void *visual = nullptr;
    int depth = 0;
    bool directPixel = false;
    u32 directAlpha = 0;
    unsigned long redMask = 0;
    unsigned long greenMask = 0;
    unsigned long blueMask = 0;
    unsigned long alphaMask = 0;
    u32 redShift = 0;
    u32 greenShift = 0;
    u32 blueShift = 0;
    u32 alphaShift = 0;
    u32 redMax = 0;
    u32 greenMax = 0;
    u32 blueMax = 0;
    u32 alphaMax = 0;

    // Reusable window-sized XImage and its GC.
    void *gc = nullptr;
    void *image = nullptr;
    u32 *imagePixels = nullptr;
    u32 imageWidth = 0;
    u32 imageHeight = 0;

    // Windowed geometry saved while fullscreen is active.
    bool fullscreen = false;
    int windowedX = 0;
    int windowedY = 0;
    unsigned int windowedW = 0;
    unsigned int windowedH = 0;
    unsigned long atomState = 0;
    unsigned long atomFullscreen = 0;

    // Mouse capture and cursor tracking.
    unsigned long blankCursor = 0;
    bool pointerGrabbed = false;
    bool hasLastRoot = false;
    int lastRootX = 0;
    int lastRootY = 0;

    // Focus / key state for edge-triggered shortcuts.
    bool vkDown[256] = {};
    Window *owner = nullptr;

    XOpenDisplayFn openDisplay = nullptr;
    XCloseDisplayFn closeDisplay = nullptr;
    XDefaultScreenFn defaultScreen = nullptr;
    XDefaultDepthFn defaultDepth = nullptr;
    XRootWindowFn rootWindow = nullptr;
    XDisplayWidthFn displayWidth = nullptr;
    XDisplayHeightFn displayHeight = nullptr;
    XDisplayWidthMMFn displayWidthMM = nullptr;
    XDisplayHeightMMFn displayHeightMM = nullptr;
    XBlackPixelFn blackPixel = nullptr;
    XCreateWindowFn createWindow = nullptr;
    XDestroyWindowFn destroyWindow = nullptr;
    XMapWindowFn mapWindow = nullptr;
    XStoreNameFn storeName = nullptr;
    XSelectInputFn selectInput = nullptr;
    XNextEventFn nextEvent = nullptr;
    XPendingFn pending = nullptr;
    XFlushFn flush = nullptr;
    XSyncFn sync = nullptr;
    XInternAtomFn internAtom = nullptr;
    XGetSelectionOwnerFn getSelectionOwner = nullptr;
    XSetWMProtocolsFn setWMProtocols = nullptr;
    XMatchVisualInfoFn matchVisualInfo = nullptr;
    XCreateColormapFn createColormap = nullptr;
    XFreeColormapFn freeColormap = nullptr;
    XCreateGCFn createGC = nullptr;
    XFreeGCFn freeGC = nullptr;
    XCreateImageFn createImage = nullptr;
    XDestroyImageFn destroyImage = nullptr;
    XPutImageFn putImage = nullptr;
    XResourceManagerStringFn resourceManagerString = nullptr;
    XLookupKeysymFn lookupKeysym = nullptr;
    XQueryPointerFn queryPointer = nullptr;
    XWarpPointerFn warpPointer = nullptr;
    XGrabPointerFn grabPointer = nullptr;
    XUngrabPointerFn ungrabPointer = nullptr;
    XCreateBitmapFromDataFn createBitmapFromData = nullptr;
    XCreatePixmapCursorFn createPixmapCursor = nullptr;
    XFreePixmapFn freePixmap = nullptr;
    XFreeCursorFn freeCursor = nullptr;
    XDefineCursorFn defineCursor = nullptr;
    XUndefineCursorFn undefineCursor = nullptr;
    XSendEventFn sendEvent = nullptr;
    XMoveResizeWindowFn moveResizeWindow = nullptr;
};

X11State g_x11;

template <typename T> bool loadSymbol(void *lib, const char *name, T &out) noexcept
{
    void *sym = dlsym(lib, name);
    if (sym == nullptr) {
        return false;
    }
    out = reinterpret_cast<T>(sym);
    return true;
}

bool loadX11() noexcept
{
    if (g_x11.lib != nullptr) {
        return true;
    }
    void *lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr) {
        lib = dlopen("libX11.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (lib == nullptr) {
        return false;
    }
    const bool ok =
        loadSymbol(lib, "XOpenDisplay", g_x11.openDisplay) &&
        loadSymbol(lib, "XCloseDisplay", g_x11.closeDisplay) &&
        loadSymbol(lib, "XDefaultScreen", g_x11.defaultScreen) &&
        loadSymbol(lib, "XDefaultDepth", g_x11.defaultDepth) &&
        loadSymbol(lib, "XRootWindow", g_x11.rootWindow) &&
        loadSymbol(lib, "XDisplayWidth", g_x11.displayWidth) &&
        loadSymbol(lib, "XDisplayHeight", g_x11.displayHeight) &&
        loadSymbol(lib, "XDisplayWidthMM", g_x11.displayWidthMM) &&
        loadSymbol(lib, "XDisplayHeightMM", g_x11.displayHeightMM) &&
        loadSymbol(lib, "XBlackPixel", g_x11.blackPixel) &&
        loadSymbol(lib, "XCreateWindow", g_x11.createWindow) &&
        loadSymbol(lib, "XDestroyWindow", g_x11.destroyWindow) &&
        loadSymbol(lib, "XMapWindow", g_x11.mapWindow) &&
        loadSymbol(lib, "XStoreName", g_x11.storeName) &&
        loadSymbol(lib, "XSelectInput", g_x11.selectInput) &&
        loadSymbol(lib, "XNextEvent", g_x11.nextEvent) &&
        loadSymbol(lib, "XPending", g_x11.pending) &&
        loadSymbol(lib, "XFlush", g_x11.flush) &&
        loadSymbol(lib, "XSync", g_x11.sync) &&
        loadSymbol(lib, "XInternAtom", g_x11.internAtom) &&
        loadSymbol(lib, "XGetSelectionOwner", g_x11.getSelectionOwner) &&
        loadSymbol(lib, "XSetWMProtocols", g_x11.setWMProtocols) &&
        loadSymbol(lib, "XMatchVisualInfo", g_x11.matchVisualInfo) &&
        loadSymbol(lib, "XCreateColormap", g_x11.createColormap) &&
        loadSymbol(lib, "XFreeColormap", g_x11.freeColormap) &&
        loadSymbol(lib, "XCreateGC", g_x11.createGC) &&
        loadSymbol(lib, "XFreeGC", g_x11.freeGC) &&
        loadSymbol(lib, "XCreateImage", g_x11.createImage) &&
        loadSymbol(lib, "XDestroyImage", g_x11.destroyImage) &&
        loadSymbol(lib, "XPutImage", g_x11.putImage) &&
        loadSymbol(lib, "XResourceManagerString", g_x11.resourceManagerString) &&
        loadSymbol(lib, "XLookupKeysym", g_x11.lookupKeysym) &&
        loadSymbol(lib, "XQueryPointer", g_x11.queryPointer) &&
        loadSymbol(lib, "XWarpPointer", g_x11.warpPointer) &&
        loadSymbol(lib, "XGrabPointer", g_x11.grabPointer) &&
        loadSymbol(lib, "XUngrabPointer", g_x11.ungrabPointer) &&
        loadSymbol(lib, "XCreateBitmapFromData", g_x11.createBitmapFromData) &&
        loadSymbol(lib, "XCreatePixmapCursor", g_x11.createPixmapCursor) &&
        loadSymbol(lib, "XFreePixmap", g_x11.freePixmap) &&
        loadSymbol(lib, "XFreeCursor", g_x11.freeCursor) &&
        loadSymbol(lib, "XDefineCursor", g_x11.defineCursor) &&
        loadSymbol(lib, "XUndefineCursor", g_x11.undefineCursor) &&
        loadSymbol(lib, "XSendEvent", g_x11.sendEvent) &&
        loadSymbol(lib, "XMoveResizeWindow", g_x11.moveResizeWindow);
    if (!ok) {
        dlclose(lib);
        return false;
    }
    g_x11.lib = lib;
    return true;
}

void decodeMask(unsigned long mask, u32 &shift, u32 &maxValue) noexcept
{
    shift = 0;
    while (mask != 0 && (mask & 1ul) == 0) {
        mask >>= 1;
        ++shift;
    }
    maxValue = static_cast<u32>(mask);
}

f32 detectDpiScale(void *display, int screen) noexcept
{
    if (const char *overrideScale = std::getenv("APEX_UI_SCALE")) {
        const f32 parsed = static_cast<f32>(std::atof(overrideScale));
        if (parsed >= 1.0f && parsed <= 4.0f) {
            return parsed;
        }
    }
    f32 dpi = 0.0f;
    if (display != nullptr && g_x11.resourceManagerString != nullptr) {
        const char *resources = g_x11.resourceManagerString(display);
        if (resources != nullptr) {
            const char *xft = std::strstr(resources, "Xft.dpi:");
            if (xft != nullptr) {
                dpi = static_cast<f32>(std::atof(xft + 8));
            }
        }
    }
    if (dpi <= 0.0f && display != nullptr && g_x11.displayWidth != nullptr &&
        g_x11.displayHeight != nullptr && g_x11.displayWidthMM != nullptr &&
        g_x11.displayHeightMM != nullptr) {
        const int pxW = g_x11.displayWidth(display, screen);
        const int pxH = g_x11.displayHeight(display, screen);
        const int mmW = g_x11.displayWidthMM(display, screen);
        const int mmH = g_x11.displayHeightMM(display, screen);
        if (pxW > 0 && mmW > 0) {
            dpi = static_cast<f32>(pxW) / (static_cast<f32>(mmW) / 25.4f);
        } else if (pxH > 0 && mmH > 0) {
            dpi = static_cast<f32>(pxH) / (static_cast<f32>(mmH) / 25.4f);
        }
    }
    if (dpi <= 0.0f) {
        return 1.0f;
    }
    // 96 dpi is the 1x reference. Quantise to quarter steps, ignore small
    // rounding noise (for example the 100 dpi default of a virtual display).
    f32 scale = dpi / 96.0f;
    if (scale < 1.125f) {
        return 1.0f;
    }
    const int quarters = static_cast<int>(scale * 4.0f + 0.5f);
    if (quarters <= 4) {
        return 1.0f;
    }
    if (quarters >= 16) {
        return 4.0f;
    }
    return static_cast<f32>(quarters) * 0.25f;
}

u32 convertPixel(u32 rgb) noexcept
{
    if (g_x11.directPixel) {
        return (rgb & 0x00FFFFFFu) | g_x11.directAlpha;
    }
    const u32 r = (rgb >> 16) & 0xFFu;
    const u32 g = (rgb >> 8) & 0xFFu;
    const u32 b = rgb & 0xFFu;
    u32 out = 0;
    if (g_x11.redMask != 0) {
        out |= ((r * g_x11.redMax + 127u) / 255u << g_x11.redShift) &
               static_cast<u32>(g_x11.redMask);
    }
    if (g_x11.greenMask != 0) {
        out |= ((g * g_x11.greenMax + 127u) / 255u << g_x11.greenShift) &
               static_cast<u32>(g_x11.greenMask);
    }
    if (g_x11.blueMask != 0) {
        out |= ((b * g_x11.blueMax + 127u) / 255u << g_x11.blueShift) &
               static_cast<u32>(g_x11.blueMask);
    }
    if (g_x11.alphaMask != 0) {
        out |= (g_x11.alphaMax << g_x11.alphaShift) & static_cast<u32>(g_x11.alphaMask);
    }
    return out;
}

void freeImage() noexcept
{
    if (g_x11.image != nullptr && g_x11.destroyImage != nullptr) {
        g_x11.destroyImage(g_x11.image);
    }
    g_x11.image = nullptr;
    g_x11.imagePixels = nullptr;
    g_x11.imageWidth = 0;
    g_x11.imageHeight = 0;
}

bool ensureImage(u32 width, u32 height) noexcept
{
    if (width == 0 || height == 0) {
        return false;
    }
    if (g_x11.image != nullptr && g_x11.imageWidth == width && g_x11.imageHeight == height) {
        return true;
    }
    freeImage();
    if (g_x11.createImage == nullptr || g_x11.display == nullptr || g_x11.visual == nullptr) {
        return false;
    }
    const usize stride = static_cast<usize>(width) * 4u;
    const usize bytes = stride * static_cast<usize>(height);
    auto *data = static_cast<char *>(std::malloc(bytes));
    if (data == nullptr) {
        return false;
    }
    void *image = g_x11.createImage(g_x11.display, g_x11.visual,
                                    static_cast<unsigned int>(g_x11.depth), 2 /* ZPixmap */, 0,
                                    data, width, height, 32, static_cast<int>(stride));
    if (image == nullptr) {
        std::free(data);
        return false;
    }
    g_x11.image = image;
    g_x11.imagePixels = reinterpret_cast<u32 *>(data);
    g_x11.imageWidth = width;
    g_x11.imageHeight = height;
    return true;
}

void ensureBlankCursor() noexcept
{
    if (g_x11.blankCursor != 0 || !g_x11.created || g_x11.display == nullptr ||
        g_x11.window == 0) {
        return;
    }
    static const char empty[] = {0};
    const unsigned long pixmap = g_x11.createBitmapFromData(g_x11.display, g_x11.window, empty, 1, 1);
    if (pixmap == 0) {
        return;
    }
    XColorLayout black{};
    g_x11.blankCursor =
        g_x11.createPixmapCursor(g_x11.display, pixmap, pixmap, &black, &black, 0, 0);
    g_x11.freePixmap(g_x11.display, pixmap);
}

int vkFromKeysym(unsigned long ks) noexcept
{
    if (ks >= 'a' && ks <= 'z') {
        return static_cast<int>(ks - 32u);
    }
    if ((ks >= 'A' && ks <= 'Z') || (ks >= '0' && ks <= '9')) {
        return static_cast<int>(ks);
    }
    switch (ks) {
    case 0xFF08: return 0x08; // BackSpace
    case 0xFF09: return 0x09; // Tab
    case 0xFF0D: return 0x0D; // Return
    case 0xFF1B: return 0x1B; // Escape
    case 0x20: return 0x20;   // Space
    case 0xFF55: return 0x21; // Page_Up
    case 0xFF56: return 0x22; // Page_Down
    case 0xFF57: return 0x23; // End
    case 0xFF50: return 0x24; // Home
    case 0xFF51: return 0x25; // Left
    case 0xFF52: return 0x26; // Up
    case 0xFF53: return 0x27; // Right
    case 0xFF54: return 0x28; // Down
    case 0xFF63: return 0x2D; // Insert
    case 0xFFFF: return 0x2E; // Delete
    case 0xFFE1:
    case 0xFFE2: return 0x10; // Shift
    case 0xFFE3:
    case 0xFFE4: return 0x11; // Control
    case 0xFFE7:
    case 0xFFE8:
    case 0xFFE9:
    case 0xFFEA: return 0x12; // Alt / Meta
    case 0xFFBE: return 0x70; // F1
    case 0xFFBF: return 0x71; // F2
    case 0xFFC0: return 0x72; // F3
    case 0xFFC1: return 0x73; // F4
    case 0xFFC2: return 0x74; // F5
    case 0xFFC3: return 0x75; // F6
    case 0xFFC4: return 0x76; // F7
    case 0xFFC5: return 0x77; // F8
    case 0xFFC6: return 0x78; // F9
    case 0xFFC7: return 0x79; // F10
    case 0xFFC8: return 0x7A; // F11
    case 0xFFC9: return 0x7B; // F12
    case 0x2D: return 0xBD;   // minus
    case 0x3D: return 0xBB;   // equal
    case 0x5B: return 0xDB;   // bracketleft
    case 0x5D: return 0xDD;   // bracketright
    case 0x5C: return 0xDC;   // backslash
    case 0x3B: return 0xBA;   // semicolon
    case 0x27: return 0xDE;   // apostrophe
    case 0x60: return 0xC0;   // grave
    case 0x2C: return 0xBC;   // comma
    case 0x2E: return 0xBE;   // period
    case 0x2F: return 0xBF;   // slash
    default: return -1;
    }
}

void setFullscreen(bool enable) noexcept
{
    if (!g_x11.created || g_x11.display == nullptr || g_x11.window == 0) {
        return;
    }
    if (enable == g_x11.fullscreen) {
        return;
    }
    if (g_x11.atomState == 0) {
        g_x11.atomState = g_x11.internAtom(g_x11.display, "_NET_WM_STATE", 0);
    }
    if (g_x11.atomFullscreen == 0) {
        g_x11.atomFullscreen = g_x11.internAtom(g_x11.display, "_NET_WM_STATE_FULLSCREEN", 0);
    }
    if (g_x11.atomState != 0 && g_x11.atomFullscreen != 0 && g_x11.sendEvent != nullptr &&
        g_x11.root != 0) {
        XClientMessageEventLayout ev{};
        ev.type = 33; // ClientMessage
        ev.display = g_x11.display;
        ev.window = g_x11.window;
        ev.message_type = g_x11.atomState;
        ev.format = 32;
        ev.data.l[0] = enable ? 1 : 0; // _NET_WM_STATE_ADD / _NET_WM_STATE_REMOVE
        ev.data.l[1] = static_cast<long>(g_x11.atomFullscreen);
        ev.data.l[2] = 0;
        ev.data.l[3] = 1; // normal application source
        g_x11.sendEvent(g_x11.display, g_x11.root, 0,
                        (1L << 20) | (1L << 19), // SubstructureRedirect | Notify
                        &ev);
    }
    const int screenW = g_x11.displayWidth != nullptr ? g_x11.displayWidth(g_x11.display, g_x11.screen) : 0;
    const int screenH = g_x11.displayHeight != nullptr ? g_x11.displayHeight(g_x11.display, g_x11.screen) : 0;
    g_x11.fullscreen = enable;
    if (enable) {
        const unsigned int w = screenW > 0 ? static_cast<unsigned int>(screenW)
                                            : (g_x11.windowedW > 0 ? g_x11.windowedW : g_x11.width);
        const unsigned int h = screenH > 0 ? static_cast<unsigned int>(screenH)
                                            : (g_x11.windowedH > 0 ? g_x11.windowedH : g_x11.height);
        g_x11.moveResizeWindow(g_x11.display, g_x11.window, 0, 0, w, h);
    } else {
        const unsigned int w = g_x11.windowedW > 0 ? g_x11.windowedW : g_x11.width;
        const unsigned int h = g_x11.windowedH > 0 ? g_x11.windowedH : g_x11.height;
        g_x11.moveResizeWindow(g_x11.display, g_x11.window, g_x11.windowedX, g_x11.windowedY, w,
                               h);
    }
    if (g_x11.flush != nullptr) {
        g_x11.flush(g_x11.display);
    }
}

void clearHeldInput(Window *owner) noexcept
{
    for (int vk = 0; vk < 256; ++vk) {
        if (g_x11.vkDown[vk]) {
            g_x11.vkDown[vk] = false;
            if (owner != nullptr) {
                owner->onKey(vk, false);
            }
        }
    }
    if (owner != nullptr) {
        for (int button = 0; button < 3; ++button) {
            owner->onMouseButton(button, false, 0, 0);
        }
    }
}

void handleKeyEvent(Window *owner, void *eventBuffer, bool down) noexcept
{
    auto *ev = static_cast<XKeyEventLayout *>(eventBuffer);
    const unsigned long baseKs =
        g_x11.lookupKeysym != nullptr ? g_x11.lookupKeysym(eventBuffer, 0) : 0ul;
    unsigned long ks = baseKs;
    int vk = vkFromKeysym(ks);
    if (vk < 0 && g_x11.lookupKeysym != nullptr) {
        ks = g_x11.lookupKeysym(eventBuffer, 1);
        vk = vkFromKeysym(ks);
    }
    bool wasDown = false;
    if (vk >= 0 && vk < 256) {
        wasDown = g_x11.vkDown[vk];
        g_x11.vkDown[vk] = down;
        if (owner != nullptr) {
            owner->onKey(vk, down);
        }
    }
    if (!down || owner == nullptr) {
        return;
    }
    const unsigned int modifiers = ev->state;
    const bool textModifier = (modifiers & ((1u << 2) | (1u << 3))) != 0; // Ctrl or Alt
    if (!textModifier) {
        // ASCII text from the keysym pair, so typing works without loading a
        // compose/locale table per key press.
        const unsigned long shiftedKs =
            g_x11.lookupKeysym != nullptr ? g_x11.lookupKeysym(eventBuffer, 1) : baseKs;
        unsigned long textKs = (modifiers & (1u << 0)) != 0 ? shiftedKs : baseKs; // Shift
        if ((modifiers & (1u << 1)) != 0 && textKs >= 'a' && textKs <= 'z') { // Caps Lock
            textKs -= 32ul;
        }
        if (textKs >= 0x20ul && textKs <= 0x7Eul) {
            owner->onChar(static_cast<u32>(textKs));
        } else if (baseKs == 0xFF0D) {
            owner->onChar('\r');
        } else if (baseKs == 0xFF08) {
            owner->onChar('\b');
        }
    }
    if (!wasDown) {
        if (vk == 0x7A) { // F11
            setFullscreen(!g_x11.fullscreen);
        } else if (vk == 0x0D && (modifiers & (1u << 3)) != 0) { // Alt+Enter
            setFullscreen(!g_x11.fullscreen);
        }
    }
}

void handleEvent(Window *owner, void *eventBuffer) noexcept
{
    int type = 0;
    std::memcpy(&type, eventBuffer, sizeof(type));
    switch (type) {
    case 2: // KeyPress
        handleKeyEvent(owner, eventBuffer, true);
        break;
    case 3: // KeyRelease
        handleKeyEvent(owner, eventBuffer, false);
        break;
    case 4:
    case 5: { // ButtonPress / ButtonRelease
        auto *ev = static_cast<XButtonEventLayout *>(eventBuffer);
        int button = -1;
        if (ev->button == 1) {
            button = 0; // left
        } else if (ev->button == 3) {
            button = 1; // right
        } else if (ev->button == 2) {
            button = 2; // middle
        }
        if (button >= 0 && owner != nullptr) {
            const bool down = type == 4;
            if (down) {
                owner->setMouseClientPosition(ev->x, ev->y);
            }
            owner->onMouseButton(button, down, ev->x, ev->y);
        }
        break;
    }
    case 6: { // MotionNotify
        auto *ev = static_cast<XMotionEventLayout *>(eventBuffer);
        if (owner != nullptr) {
            owner->setMouseClientPosition(ev->x, ev->y);
        }
        break;
    }
    case 9: // FocusIn
        break;
    case 10: // FocusOut
        clearHeldInput(owner);
        break;
    case 17: // DestroyNotify
        g_x11.closeRequested = true;
        if (owner != nullptr) {
            owner->requestClose();
        }
        break;
    case 22: { // ConfigureNotify
        auto *ev = static_cast<XConfigureEventLayout *>(eventBuffer);
        if (ev->window == g_x11.window && ev->width > 0 && ev->height > 0) {
            g_x11.width = static_cast<u32>(ev->width);
            g_x11.height = static_cast<u32>(ev->height);
            if (!g_x11.fullscreen) {
                g_x11.windowedX = ev->x;
                g_x11.windowedY = ev->y;
                g_x11.windowedW = static_cast<unsigned int>(ev->width);
                g_x11.windowedH = static_cast<unsigned int>(ev->height);
            }
            if (owner != nullptr) {
                owner->onResize(g_x11.width, g_x11.height);
            }
        }
        break;
    }
    case 33: { // ClientMessage
        auto *ev = static_cast<XClientMessageEventLayout *>(eventBuffer);
        if (ev->window == g_x11.window && g_x11.wmDelete != 0 &&
            ev->message_type == g_x11.wmProtocols &&
            ev->data.l[0] == static_cast<long>(g_x11.wmDelete)) {
            g_x11.closeRequested = true;
            if (owner != nullptr) {
                owner->requestClose();
            }
        }
        break;
    }
    default:
        break;
    }
}

bool wantsWayland() noexcept
{
    if (const char *backend = std::getenv("APEX_WINDOW_BACKEND")) {
        if (std::strcmp(backend, "wayland") == 0) {
            return true;
        }
        if (std::strcmp(backend, "x11") == 0) {
            return false;
        }
    }
    if (const char *wayland = std::getenv("APEX_WAYLAND")) {
        return std::atoi(wayland) != 0;
    }
    const char *display = std::getenv("WAYLAND_DISPLAY");
    if (display != nullptr && display[0] != '\0') {
        return true;
    }
    const char *socket = std::getenv("WAYLAND_SOCKET");
    if (socket != nullptr && socket[0] != '\0') {
        return true;
    }
    const char *session = std::getenv("XDG_SESSION_TYPE");
    return session != nullptr && std::strcmp(session, "wayland") == 0;
}

bool drainX11Events(Window *owner) noexcept
{
    if (!g_x11.created || g_x11.display == nullptr) {
        return true;
    }
    long eventBuffer[24]{};
    while (g_x11.pending(g_x11.display) > 0) {
        g_x11.nextEvent(g_x11.display, eventBuffer);
        handleEvent(owner, eventBuffer);
    }
    return !g_x11.closeRequested;
}

} // namespace

bool x11CreateWindow(const char *title, u32 width, u32 height) noexcept
{
    if (g_x11.created) {
        return true;
    }
    if (!loadX11()) {
        return false;
    }
    g_x11.display = g_x11.openDisplay(nullptr);
    if (g_x11.display == nullptr) {
        return false;
    }
    g_x11.screen = g_x11.defaultScreen(g_x11.display);
    g_x11.root = g_x11.rootWindow(g_x11.display, g_x11.screen);
    const unsigned long black = g_x11.blackPixel(g_x11.display, g_x11.screen);

    // Pick a 32-bit TrueColor visual. With a compositing manager (or when
    // APEX_X11_ARGB=1 is set), use the depth-32 ARGB visual; without one, use
    // the standard depth-24 TrueColor visual whose pixels are still 32 bits
    // (BGRX), which every X server can display. Fall back to the screen default
    // depth if the requested visual is missing.
    bool wantDepth32 = false;
    if (const char *argb = std::getenv("APEX_X11_ARGB")) {
        wantDepth32 = std::atoi(argb) != 0;
    }
    if (!wantDepth32 && g_x11.getSelectionOwner != nullptr) {
        char cmName[32]{};
        std::snprintf(cmName, sizeof(cmName), "_NET_WM_CM_S%d", g_x11.screen);
        const unsigned long cmAtom = g_x11.internAtom(g_x11.display, cmName, 1);
        wantDepth32 = cmAtom != 0 && g_x11.getSelectionOwner(g_x11.display, cmAtom) != 0;
    }
    XVisualInfoLayout vi{};
    bool haveVisual = false;
    if (wantDepth32 &&
        g_x11.matchVisualInfo(g_x11.display, g_x11.screen, 32, 4 /* TrueColor */, &vi) != 0) {
        haveVisual = true;
    }
    if (!haveVisual &&
        g_x11.matchVisualInfo(g_x11.display, g_x11.screen, 24, 4 /* TrueColor */, &vi) != 0) {
        haveVisual = true;
    }
    if (!haveVisual) {
        const int defaultD = g_x11.defaultDepth != nullptr
                                 ? g_x11.defaultDepth(g_x11.display, g_x11.screen)
                                 : 24;
        if (defaultD != 24 &&
            g_x11.matchVisualInfo(g_x11.display, g_x11.screen, defaultD, 4, &vi) != 0) {
            haveVisual = true;
        } else if (g_x11.matchVisualInfo(g_x11.display, g_x11.screen, 32, 4, &vi) != 0) {
            haveVisual = true;
        }
    }
    if (!haveVisual || vi.visual == nullptr) {
        g_x11.closeDisplay(g_x11.display);
        g_x11.display = nullptr;
        return false;
    }

    const f32 scale = detectDpiScale(g_x11.display, g_x11.screen);
    const u32 physicalW = static_cast<u32>(std::lround(static_cast<f32>(width > 0 ? width : 1) * scale));
    const u32 physicalH = static_cast<u32>(std::lround(static_cast<f32>(height > 0 ? height : 1) * scale));
    const u32 w = physicalW > 0 ? physicalW : 1;
    const u32 h = physicalH > 0 ? physicalH : 1;
    const int screenW = g_x11.displayWidth(g_x11.display, g_x11.screen);
    const int screenH = g_x11.displayHeight(g_x11.display, g_x11.screen);
    int posX = (screenW - static_cast<int>(w)) / 2;
    int posY = (screenH - static_cast<int>(h)) / 2;
    if (posX < 0) {
        posX = 0;
    }
    if (posY < 0) {
        posY = 0;
    }

    const unsigned long colormap =
        g_x11.createColormap(g_x11.display, g_x11.root, vi.visual, 0 /* AllocNone */);
    XSetWindowAttributesLayout attrs{};
    attrs.background_pixel = black;
    attrs.border_pixel = black;
    attrs.event_mask = (1L << 0) | (1L << 1) | (1L << 2) | (1L << 3) | (1L << 6) | (1L << 15) |
                       (1L << 17) | (1L << 21);
    attrs.colormap = colormap;
    const unsigned long mask = (1ul << 1) | (1ul << 3) | (1ul << 11) | (1ul << 13);
    const unsigned long win = g_x11.createWindow(
        g_x11.display, g_x11.root, posX, posY, w, h, 0, vi.depth, 1 /* InputOutput */,
        vi.visual, mask, &attrs);
    if (win == 0) {
        if (colormap != 0) {
            g_x11.freeColormap(g_x11.display, colormap);
        }
        g_x11.closeDisplay(g_x11.display);
        g_x11.display = nullptr;
        return false;
    }

    g_x11.window = win;
    g_x11.colormap = colormap;
    g_x11.width = w;
    g_x11.height = h;
    g_x11.dpiScale = scale;
    g_x11.visual = vi.visual;
    g_x11.depth = vi.depth;
    g_x11.redMask = vi.red_mask;
    g_x11.greenMask = vi.green_mask;
    g_x11.blueMask = vi.blue_mask;
    g_x11.alphaMask = vi.depth == 32 ? 0xFF000000ul : 0ul;
    decodeMask(g_x11.redMask, g_x11.redShift, g_x11.redMax);
    decodeMask(g_x11.greenMask, g_x11.greenShift, g_x11.greenMax);
    decodeMask(g_x11.blueMask, g_x11.blueShift, g_x11.blueMax);
    decodeMask(g_x11.alphaMask, g_x11.alphaShift, g_x11.alphaMax);
    g_x11.directPixel = g_x11.redMask == 0xFF0000ul && g_x11.greenMask == 0x00FF00ul &&
                        g_x11.blueMask == 0x0000FFul;
    g_x11.directAlpha = vi.depth == 32 ? 0xFF000000u : 0u;
    g_x11.windowedX = posX;
    g_x11.windowedY = posY;
    g_x11.windowedW = w;
    g_x11.windowedH = h;
    g_x11.fullscreen = false;
    g_x11.closeRequested = false;

    g_x11.storeName(g_x11.display, g_x11.window,
                    title != nullptr ? title : "Renderbud");
    g_x11.selectInput(g_x11.display, g_x11.window, attrs.event_mask);
    g_x11.wmProtocols = g_x11.internAtom(g_x11.display, "WM_PROTOCOLS", 0);
    g_x11.wmDelete = g_x11.internAtom(g_x11.display, "WM_DELETE_WINDOW", 0);
    if (g_x11.wmDelete != 0) {
        g_x11.setWMProtocols(g_x11.display, g_x11.window, &g_x11.wmDelete, 1);
    }
    g_x11.gc = g_x11.createGC(g_x11.display, g_x11.window, 0, nullptr);
    if (g_x11.gc == nullptr) {
        g_x11.destroyWindow(g_x11.display, g_x11.window);
        g_x11.window = 0;
        if (colormap != 0) {
            g_x11.freeColormap(g_x11.display, colormap);
        }
        g_x11.closeDisplay(g_x11.display);
        g_x11.display = nullptr;
        return false;
    }
    g_x11.mapWindow(g_x11.display, g_x11.window);
    g_x11.flush(g_x11.display);
    g_x11.created = true;
    if (const char *full = std::getenv("APEX_FULLSCREEN")) {
        if (std::atoi(full) != 0) {
            setFullscreen(true);
        }
    }
    return true;
}

void x11DestroyWindow() noexcept
{
    if (!g_x11.created && g_x11.lib == nullptr) {
        return;
    }
    if (g_x11.display != nullptr) {
        if (g_x11.pointerGrabbed && g_x11.ungrabPointer != nullptr) {
            g_x11.ungrabPointer(g_x11.display, 0);
            g_x11.pointerGrabbed = false;
        }
        if (g_x11.blankCursor != 0 && g_x11.freeCursor != nullptr) {
            g_x11.freeCursor(g_x11.display, g_x11.blankCursor);
            g_x11.blankCursor = 0;
        }
        freeImage();
        if (g_x11.gc != nullptr && g_x11.freeGC != nullptr) {
            g_x11.freeGC(g_x11.display, g_x11.gc);
            g_x11.gc = nullptr;
        }
        if (g_x11.window != 0 && g_x11.destroyWindow != nullptr) {
            g_x11.destroyWindow(g_x11.display, g_x11.window);
        }
        if (g_x11.colormap != 0 && g_x11.freeColormap != nullptr) {
            g_x11.freeColormap(g_x11.display, g_x11.colormap);
        }
        if (g_x11.closeDisplay != nullptr) {
            g_x11.closeDisplay(g_x11.display);
        }
    }
    g_x11.display = nullptr;
    g_x11.window = 0;
    g_x11.root = 0;
    g_x11.wmDelete = 0;
    g_x11.wmProtocols = 0;
    g_x11.colormap = 0;
    g_x11.created = false;
    g_x11.closeRequested = false;
    g_x11.owner = nullptr;
    g_x11.visual = nullptr;
    g_x11.gc = nullptr;
    g_x11.image = nullptr;
    g_x11.imagePixels = nullptr;
    g_x11.imageWidth = 0;
    g_x11.imageHeight = 0;
    g_x11.blankCursor = 0;
    g_x11.pointerGrabbed = false;
    g_x11.hasLastRoot = false;
    g_x11.fullscreen = false;
    g_x11.atomState = 0;
    g_x11.atomFullscreen = 0;
    std::memset(g_x11.vkDown, 0, sizeof(g_x11.vkDown));
    if (g_x11.lib != nullptr) {
        dlclose(g_x11.lib);
        g_x11.lib = nullptr;
    }
}

void *x11ActiveWindowHandle() noexcept
{
    return g_x11.created ? reinterpret_cast<void *>(g_x11.window) : nullptr;
}

void *x11ActiveDisplay() noexcept
{
    return g_x11.created ? g_x11.display : nullptr;
}

bool waylandActive() noexcept
{
    return wayland_backend::isActive();
}

void presentNativeWindow(void *window) noexcept
{
    if (window != nullptr) {
        static_cast<Window *>(window)->present();
    }
}

bool x11Pump() noexcept
{
    if (!g_x11.created || g_x11.display == nullptr) {
        return true;
    }
    return drainX11Events(g_x11.owner);
}

Window::~Window()
{
    destroy();
}

bool Window::create(const char *title, u32 width, u32 height) noexcept
{
    if (handle_ != nullptr || offscreen_) {
        return true;
    }
    const char *off = std::getenv("APEX_OFFSCREEN");
    if (off != nullptr && std::atoi(off) != 0) {
        offscreen_ = true;
        width_ = width > 0 ? width : 1;
        height_ = height > 0 ? height : 1;
        return true;
    }
    if (wantsWayland()) {
        if (wayland_backend::create(this, title, width, height)) {
            handle_ = wayland_backend::handle();
            width_ = wayland_backend::width();
            height_ = wayland_backend::height();
            return true;
        }
        std::fprintf(stderr, "[Renderbud] Wayland window unavailable, trying X11.\n");
    }
    if (x11CreateWindow(title, width, height)) {
        g_x11.owner = this;
        handle_ = reinterpret_cast<void *>(g_x11.window);
        width_ = g_x11.width;
        height_ = g_x11.height;
        return true;
    }
    std::fprintf(stderr,
                 "[Renderbud] X11 window unavailable, running offscreen "
                 "(set APEX_SHOT to save a frame).\n");
    offscreen_ = true;
    width_ = width > 0 ? width : 1;
    height_ = height > 0 ? height : 1;
    return true;
}

void Window::destroy() noexcept
{
    if (captured_) {
        captureMouse(false);
    }
    if (g_x11.owner == this) {
        g_x11.owner = nullptr;
    }
    if (wayland_backend::isActive()) {
        wayland_backend::destroy();
    } else {
        x11DestroyWindow();
    }
    if (bits_ != nullptr) {
        std::free(bits_);
        bits_ = nullptr;
    }
    bufferWidth_ = 0;
    bufferHeight_ = 0;
    handle_ = nullptr;
    offscreen_ = false;
    closeRequested_ = false;
    captured_ = false;
    mouseDeltaX_ = 0.0f;
    mouseDeltaY_ = 0.0f;
    std::memset(keys_, 0, sizeof(keys_));
    std::memset(mouseDown_, 0, sizeof(mouseDown_));
    std::memset(mousePressed_, 0, sizeof(mousePressed_));
}

bool Window::pump() noexcept
{
    if (handle_ == nullptr) {
        if (!offscreen_ || closeRequested_ || bits_ == nullptr) {
            return false;
        }
        static u32 frames = 0;
        const bool capturing = std::getenv("APEX_SHOT") != nullptr;
        const u32 limit = capturing ? 4000u : 3u;
        return ++frames <= limit;
    }
    for (int i = 0; i < 3; ++i) {
        mousePressed_[i] = false;
    }
    mouseDeltaX_ = 0.0f;
    mouseDeltaY_ = 0.0f;
    if (wayland_backend::isActive()) {
        if (!wayland_backend::pump()) {
            closeRequested_ = true;
            return false;
        }
        return !closeRequested_;
    }
    if (!drainX11Events(this)) {
        closeRequested_ = true;
        return false;
    }
    if (!g_x11.created || g_x11.display == nullptr || g_x11.window == 0) {
        return !closeRequested_;
    }
    if (g_x11.queryPointer != nullptr) {
        unsigned long rootReturn = 0;
        unsigned long childReturn = 0;
        int rootX = 0;
        int rootY = 0;
        int winX = 0;
        int winY = 0;
        unsigned int maskReturn = 0;
        if (g_x11.queryPointer(g_x11.display, g_x11.window, &rootReturn, &childReturn, &rootX,
                               &rootY, &winX, &winY, &maskReturn) != 0) {
            setMouseClientPosition(winX, winY);
            if (captured_ && g_x11.pointerGrabbed) {
                if (!g_x11.hasLastRoot) {
                    g_x11.lastRootX = rootX;
                    g_x11.lastRootY = rootY;
                    g_x11.hasLastRoot = true;
                } else {
                    const f32 dx = static_cast<f32>(rootX - g_x11.lastRootX);
                    const f32 dy = static_cast<f32>(rootY - g_x11.lastRootY);
                    if (dx != 0.0f || dy != 0.0f) {
                        addMouseDelta(dx, dy);
                    }
                }
                const int centerX = width_ > 0 ? static_cast<int>(width_ / 2u) : 1;
                const int centerY = height_ > 0 ? static_cast<int>(height_ / 2u) : 1;
                if (g_x11.warpPointer != nullptr) {
                    g_x11.warpPointer(g_x11.display, 0, g_x11.window, 0, 0, 0, 0, centerX,
                                      centerY);
                }
                if (g_x11.queryPointer(g_x11.display, g_x11.window, &rootReturn, &childReturn,
                                       &rootX, &rootY, &winX, &winY, &maskReturn) != 0) {
                    g_x11.lastRootX = rootX;
                    g_x11.lastRootY = rootY;
                    g_x11.hasLastRoot = true;
                } else {
                    g_x11.hasLastRoot = false;
                }
            } else {
                mouseDeltaX_ = 0.0f;
                mouseDeltaY_ = 0.0f;
                g_x11.hasLastRoot = false;
            }
        } else if (!captured_) {
            mouseDeltaX_ = 0.0f;
            mouseDeltaY_ = 0.0f;
            g_x11.hasLastRoot = false;
        }
    }
    return !closeRequested_;
}

void Window::requestClose() noexcept
{
    closeRequested_ = true;
}

void Window::setTitle(const char *title) noexcept
{
    if (title == nullptr) {
        return;
    }
    if (wayland_backend::isActive()) {
        wayland_backend::setTitle(title);
        return;
    }
    if (g_x11.created && g_x11.window != 0 && g_x11.storeName != nullptr) {
        g_x11.storeName(g_x11.display, g_x11.window, title);
        if (g_x11.flush != nullptr) {
            g_x11.flush(g_x11.display);
        }
    }
}

bool Window::keyDown(int virtualKey) const noexcept
{
    return virtualKey >= 0 && virtualKey < 256 && keys_[virtualKey];
}

void Window::captureMouse(bool captured) noexcept
{
    const bool changed = captured != captured_;
    captured_ = captured;
    mouseDeltaX_ = 0.0f;
    mouseDeltaY_ = 0.0f;
    g_x11.hasLastRoot = false;
    if (handle_ == nullptr || !changed) {
        return;
    }
    if (wayland_backend::isActive()) {
        wayland_backend::captureMouse(captured);
        return;
    }
    if (!g_x11.created || g_x11.display == nullptr || g_x11.window == 0) {
        return;
    }
    if (captured) {
        ensureBlankCursor();
        if (g_x11.grabPointer != nullptr) {
            const unsigned int eventMask = (1u << 2) | (1u << 3) | (1u << 6);
            const int grab = g_x11.grabPointer(g_x11.display, g_x11.window, 1, eventMask, 1, 1,
                                               g_x11.window, g_x11.blankCursor, 0);
            g_x11.pointerGrabbed = grab == 0; // GrabSuccess
        }
        if (g_x11.blankCursor != 0 && g_x11.defineCursor != nullptr) {
            g_x11.defineCursor(g_x11.display, g_x11.window, g_x11.blankCursor);
        }
        if (g_x11.warpPointer != nullptr) {
            const int centerX = width_ > 0 ? static_cast<int>(width_ / 2u) : 1;
            const int centerY = height_ > 0 ? static_cast<int>(height_ / 2u) : 1;
            g_x11.warpPointer(g_x11.display, 0, g_x11.window, 0, 0, 0, 0, centerX, centerY);
        }
    } else {
        if (g_x11.pointerGrabbed && g_x11.ungrabPointer != nullptr) {
            g_x11.ungrabPointer(g_x11.display, 0);
            g_x11.pointerGrabbed = false;
        }
        if (g_x11.undefineCursor != nullptr) {
            g_x11.undefineCursor(g_x11.display, g_x11.window);
        }
    }
    if (g_x11.flush != nullptr) {
        g_x11.flush(g_x11.display);
    }
}

void Window::onResize(u32 width, u32 height) noexcept
{
    width_ = width > 0 ? width : 1;
    height_ = height > 0 ? height : 1;
}

void Window::onKey(int virtualKey, bool down) noexcept
{
    if (virtualKey >= 0 && virtualKey < 256) {
        keys_[virtualKey] = down;
    }
}

void Window::onMouseButton(int button, bool down, i32 clientX, i32 clientY) noexcept
{
    if (button < 0 || button >= 3) {
        return;
    }
    if (down && !mouseDown_[button]) {
        mousePressed_[button] = true;
        if (bufferWidth_ > 0 && bufferHeight_ > 0 && width_ > 0 && height_ > 0) {
            clickX_ = static_cast<i32>((static_cast<i64>(clientX) * bufferWidth_) /
                                       static_cast<i64>(width_));
            clickY_ = static_cast<i32>((static_cast<i64>(clientY) * bufferHeight_) /
                                       static_cast<i64>(height_));
        }
    }
    mouseDown_[button] = down;
}

bool Window::mouseDown(int button) const noexcept
{
    return button >= 0 && button < 3 && mouseDown_[button];
}

bool Window::mouseClicked(int button) const noexcept
{
    return button >= 0 && button < 3 && mousePressed_[button];
}

u32 *Window::backBuffer(u32 width, u32 height) noexcept
{
    if ((handle_ == nullptr && !offscreen_) || width == 0 || height == 0) {
        return nullptr;
    }
    if (bits_ != nullptr && width == bufferWidth_ && height == bufferHeight_) {
        return bits_;
    }
    std::free(bits_);
    bits_ = static_cast<u32 *>(std::calloc(static_cast<size_t>(width) * height, sizeof(u32)));
    bufferWidth_ = width;
    bufferHeight_ = height;
    return bits_;
}

void Window::fillRect(i32 x, i32 y, i32 width, i32 height, u32 rgb) noexcept
{
    if (bits_ == nullptr || width <= 0 || height <= 0) {
        return;
    }
    const i32 x0 = x < 0 ? 0 : x;
    const i32 y0 = y < 0 ? 0 : y;
    const i32 x1 = x + width > static_cast<i32>(bufferWidth_) ? static_cast<i32>(bufferWidth_)
                                                             : x + width;
    const i32 y1 = y + height > static_cast<i32>(bufferHeight_)
                       ? static_cast<i32>(bufferHeight_)
                       : y + height;
    for (i32 row = y0; row < y1; ++row) {
        u32 *line = bits_ + static_cast<size_t>(row) * bufferWidth_;
        for (i32 col = x0; col < x1; ++col) {
            line[col] = rgb;
        }
    }
}

void Window::drawText(i32 x, i32 y, u32 rgb, const char *text, i32 pixelSize, bool bold) noexcept
{
    (void)bold;
    if (bits_ == nullptr || text == nullptr || pixelSize <= 0) {
        return;
    }
    const i32 scale = pixelSize >= 20 ? 2 : 1;
    const i32 advance = 6 * scale;
    i32 cursorX = x;
    for (const char *p = text; *p != '\0'; ++p) {
        const unsigned char ch = static_cast<unsigned char>(*p);
        if (ch < 32u || ch > 126u) {
            cursorX += advance;
            continue;
        }
        const u8 *glyph = kFont[ch - 32u];
        for (i32 row = 0; row < 10; ++row) {
            const u8 bits = glyph[row];
            if (bits == 0) {
                continue;
            }
            for (i32 col = 0; col < 6; ++col) {
                if ((bits & (1u << (5 - col))) == 0) {
                    continue;
                }
                for (i32 sy = 0; sy < scale; ++sy) {
                    const i32 py = y + row * scale + sy;
                    if (py < 0 || py >= static_cast<i32>(bufferHeight_)) {
                        continue;
                    }
                    u32 *line = bits_ + static_cast<size_t>(py) * bufferWidth_;
                    for (i32 sx = 0; sx < scale; ++sx) {
                        const i32 px = cursorX + col * scale + sx;
                        if (px >= 0 && px < static_cast<i32>(bufferWidth_)) {
                            line[px] = rgb;
                        }
                    }
                }
            }
        }
        cursorX += advance;
    }
}

i32 Window::textWidth(const char *text, i32 pixelSize) const noexcept
{
    if (text == nullptr) {
        return 0;
    }
    const i32 scale = pixelSize >= 20 ? 2 : 1;
    return static_cast<i32>(std::strlen(text)) * 6 * scale;
}

void Window::onChar(u32 codepoint) noexcept
{
    if (codepoint == 0 || codepoint > 126) {
        return;
    }
    const u32 next = (charHead_ + 1u) % 256u;
    if (next == charTail_) {
        return;
    }
    charQueue_[charHead_] = static_cast<char>(codepoint);
    charHead_ = next;
}

char Window::nextChar() noexcept
{
    if (charTail_ == charHead_) {
        return 0;
    }
    const char value = charQueue_[charTail_];
    charTail_ = (charTail_ + 1u) % 256u;
    return value;
}

void Window::present() noexcept
{
    if (offscreen_ || handle_ == nullptr || bits_ == nullptr || bufferWidth_ == 0 ||
        bufferHeight_ == 0) {
        return;
    }
    if (wayland_backend::isActive()) {
        wayland_backend::present(bits_, bufferWidth_, bufferHeight_);
        return;
    }
    if (!g_x11.created) {
        return;
    }
    const u32 dstW = width_ > 0 ? width_ : 1;
    const u32 dstH = height_ > 0 ? height_ : 1;
    if (!ensureImage(dstW, dstH) || g_x11.imagePixels == nullptr) {
        return;
    }
    // Scale nearest-neighbour from the render back buffer to the window client
    // area, converting 0x00RRGGBB to the visual pixel layout. The XImage owns
    // this buffer, so there is no allocation per frame.
    u32 *dst = g_x11.imagePixels;
    u32 srcY = 0;
    u32 yAcc = 0;
    for (u32 y = 0; y < dstH; ++y) {
        const u32 *srcRow = bits_ + static_cast<size_t>(srcY) * bufferWidth_;
        u32 *dstRow = dst + static_cast<size_t>(y) * dstW;
        u32 srcX = 0;
        u32 xAcc = 0;
        for (u32 x = 0; x < dstW; ++x) {
            dstRow[x] = convertPixel(srcRow[srcX]);
            xAcc += bufferWidth_;
            while (xAcc >= dstW) {
                xAcc -= dstW;
                ++srcX;
            }
        }
        yAcc += bufferHeight_;
        while (yAcc >= dstH) {
            yAcc -= dstH;
            ++srcY;
        }
    }
    if (g_x11.putImage != nullptr) {
        g_x11.putImage(g_x11.display, g_x11.window, g_x11.gc, g_x11.image, 0, 0, 0, 0, dstW,
                       dstH);
    }
    if (g_x11.flush != nullptr) {
        g_x11.flush(g_x11.display);
    }
}

} // namespace apex::platform
