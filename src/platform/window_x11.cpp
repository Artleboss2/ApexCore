// Minimal X11 window helper for the Vulkan backend.
//
// Linux still runs offscreen by default: the engine window layer is the
// portable offscreen buffer until the native X11 window lands. When
// APEX_X11_WINDOW=1 is set, the Vulkan backend opens a real X11 window through
// this module so its swap chain can present to it. libX11 is loaded at run
// time, so the build needs no X11 headers and no import library.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>

#include "core/types.h"

namespace apex::platform {

namespace {

using XOpenDisplayFn = void *(*)(const char *);
using XCloseDisplayFn = int (*)(void *);
using XDefaultScreenFn = int (*)(void *);
using XRootWindowFn = unsigned long (*)(void *, int);
using XCreateSimpleWindowFn = unsigned long (*)(void *, unsigned long, int, int, unsigned int,
                                                unsigned int, unsigned int, unsigned long,
                                                unsigned long);
using XMapWindowFn = int (*)(void *, unsigned long);
using XDestroyWindowFn = int (*)(void *, unsigned long);
using XStoreNameFn = int (*)(void *, unsigned long, const char *);
using XSelectInputFn = int (*)(void *, unsigned long, long);
using XNextEventFn = int (*)(void *, void *);
using XPendingFn = int (*)(void *);
using XFlushFn = int (*)(void *);
using XInternAtomFn = unsigned long (*)(void *, const char *, int);
using XSetWMProtocolsFn = int (*)(void *, unsigned long, unsigned long *, int);
using XBlackPixelFn = unsigned long (*)(void *, int);

struct X11State {
    void *lib = nullptr;
    void *display = nullptr;
    unsigned long window = 0;
    unsigned long wmDelete = 0;
    bool created = false;
    bool closeRequested = false;
    u32 width = 0;
    u32 height = 0;
    XOpenDisplayFn openDisplay = nullptr;
    XCloseDisplayFn closeDisplay = nullptr;
    XDefaultScreenFn defaultScreen = nullptr;
    XRootWindowFn rootWindow = nullptr;
    XCreateSimpleWindowFn createSimpleWindow = nullptr;
    XMapWindowFn mapWindow = nullptr;
    XDestroyWindowFn destroyWindow = nullptr;
    XStoreNameFn storeName = nullptr;
    XSelectInputFn selectInput = nullptr;
    XNextEventFn nextEvent = nullptr;
    XPendingFn pending = nullptr;
    XFlushFn flush = nullptr;
    XInternAtomFn internAtom = nullptr;
    XSetWMProtocolsFn setWMProtocols = nullptr;
    XBlackPixelFn blackPixel = nullptr;
};

X11State g_x11;

// XEvent is a union of 24 longs on every Xlib ABI.
struct XAnyEventLayout {
    int type;
    int pad0;
    unsigned long serial;
    int send_event;
    int pad1;
    void *display;
    unsigned long window;
};

struct XClientMessageLayout {
    int type;
    int pad0;
    unsigned long serial;
    int send_event;
    int pad1;
    void *display;
    unsigned long window;
    unsigned long message_type;
    int format;
    int pad2;
    long data[5];
};

struct XConfigureLayout {
    int type;
    int pad0;
    unsigned long serial;
    int send_event;
    int pad1;
    void *display;
    unsigned long event;
    unsigned long window;
    int x;
    int y;
    int width;
    int height;
    int border_width;
    int pad2;
    unsigned long above;
    int override_redirect;
    int pad3;
};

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
    g_x11.lib = lib;
    const bool ok =
        loadSymbol(lib, "XOpenDisplay", g_x11.openDisplay) &&
        loadSymbol(lib, "XCloseDisplay", g_x11.closeDisplay) &&
        loadSymbol(lib, "XDefaultScreen", g_x11.defaultScreen) &&
        loadSymbol(lib, "XRootWindow", g_x11.rootWindow) &&
        loadSymbol(lib, "XCreateSimpleWindow", g_x11.createSimpleWindow) &&
        loadSymbol(lib, "XMapWindow", g_x11.mapWindow) &&
        loadSymbol(lib, "XDestroyWindow", g_x11.destroyWindow) &&
        loadSymbol(lib, "XStoreName", g_x11.storeName) &&
        loadSymbol(lib, "XSelectInput", g_x11.selectInput) &&
        loadSymbol(lib, "XNextEvent", g_x11.nextEvent) &&
        loadSymbol(lib, "XPending", g_x11.pending) &&
        loadSymbol(lib, "XFlush", g_x11.flush) &&
        loadSymbol(lib, "XInternAtom", g_x11.internAtom) &&
        loadSymbol(lib, "XSetWMProtocols", g_x11.setWMProtocols) &&
        loadSymbol(lib, "XBlackPixel", g_x11.blackPixel);
    if (!ok) {
        dlclose(lib);
        g_x11.lib = nullptr;
        return false;
    }
    return true;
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
    const int screen = g_x11.defaultScreen(g_x11.display);
    const unsigned long root = g_x11.rootWindow(g_x11.display, screen);
    const unsigned long black = g_x11.blackPixel(g_x11.display, screen);
    const u32 w = width > 0 ? width : 1;
    const u32 h = height > 0 ? height : 1;
    g_x11.window = g_x11.createSimpleWindow(g_x11.display, root, 0, 0, w, h, 0, black, black);
    if (g_x11.window == 0) {
        g_x11.closeDisplay(g_x11.display);
        g_x11.display = nullptr;
        return false;
    }
    g_x11.storeName(g_x11.display, g_x11.window, title != nullptr ? title : "Renderbud");
    const long mask = (1L << 0) | (1L << 1) | (1L << 2) | (1L << 3) | (1L << 6) | (1L << 15) |
                      (1L << 17);
    g_x11.selectInput(g_x11.display, g_x11.window, mask);
    g_x11.wmDelete = g_x11.internAtom(g_x11.display, "WM_DELETE_WINDOW", 0);
    if (g_x11.wmDelete != 0) {
        g_x11.setWMProtocols(g_x11.display, g_x11.window, &g_x11.wmDelete, 1);
    }
    g_x11.mapWindow(g_x11.display, g_x11.window);
    g_x11.flush(g_x11.display);
    g_x11.width = w;
    g_x11.height = h;
    g_x11.closeRequested = false;
    g_x11.created = true;
    return true;
}

void x11DestroyWindow() noexcept
{
    if (!g_x11.created) {
        return;
    }
    if (g_x11.display != nullptr) {
        if (g_x11.window != 0) {
            g_x11.destroyWindow(g_x11.display, g_x11.window);
        }
        g_x11.closeDisplay(g_x11.display);
    }
    g_x11.display = nullptr;
    g_x11.window = 0;
    g_x11.wmDelete = 0;
    g_x11.created = false;
    g_x11.closeRequested = false;
}

void *x11ActiveWindowHandle() noexcept
{
    return g_x11.created ? reinterpret_cast<void *>(g_x11.window) : nullptr;
}

void *x11ActiveDisplay() noexcept
{
    return g_x11.created ? g_x11.display : nullptr;
}

bool x11Pump() noexcept
{
    if (!g_x11.created || g_x11.display == nullptr) {
        return true;
    }
    long eventBuffer[24]{};
    while (g_x11.pending(g_x11.display) > 0) {
        g_x11.nextEvent(g_x11.display, eventBuffer);
        int type = 0;
        std::memcpy(&type, eventBuffer, sizeof(type));
        if (type == 33) { // ClientMessage
            XClientMessageLayout ev{};
            std::memcpy(&ev, eventBuffer, sizeof(ev));
            if (g_x11.wmDelete != 0 && ev.message_type == g_x11.wmDelete &&
                ev.data[0] == static_cast<long>(g_x11.wmDelete)) {
                g_x11.closeRequested = true;
            }
        } else if (type == 22) { // ConfigureNotify
            XConfigureLayout ev{};
            std::memcpy(&ev, eventBuffer, sizeof(ev));
            if (ev.width > 0 && ev.height > 0) {
                g_x11.width = static_cast<u32>(ev.width);
                g_x11.height = static_cast<u32>(ev.height);
            }
        } else if (type == 17) { // DestroyNotify
            g_x11.closeRequested = true;
        }
    }
    return !g_x11.closeRequested;
}

} // namespace apex::platform
