// Cocoa window, input and CAMetalLayer host.
//
// The window owns a heap back buffer like the offscreen module: the CPU
// rasterizer writes pixels into it, the Metal backend resolves its frame into
// it, and APEX_SHOT saves it. When Metal is active the view is backed by a
// CAMetalLayer and the backend renders straight into the drawable. When the
// CPU rasterizer runs (no Metal device or forced CPU), the same view switches to
// CoreGraphics drawing and blits the back buffer scaled to the client area.
//
// APEX_OFFSCREEN=1 skips NSApplication and the window entirely: benchmarks and
// captures run headless.

#include "platform/window.h"

#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <CoreGraphics/CoreGraphics.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using apex::f32;
using apex::i32;
using apex::u32;
using apex::u8;

namespace {

constexpr u32 kHeadlessFrames = 3;
constexpr u32 kHeadlessCaptureFrames = 4000;

// 6x10 monospace glyphs for ASCII 32..126, one byte per row, bit 5 is the
// leftmost column. Generated once so the overlay has a tiny built-in font
// without any third-party library.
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

} // namespace

@class ApexView;
@class ApexWindowDelegate;

// Single window per process: the engine owns one Window and the Metal backend
// asks this module for the active CAMetalLayer.
static NSWindow *g_window = nil;
static ApexView *g_view = nil;
static ApexWindowDelegate *g_delegate = nil;
static CAMetalLayer *g_metalLayer = nil;
static bool g_hasNativeWindow = false;

// Back buffer seen by the CPU presentation path (CoreGraphics drawing).
static u32 *g_cpuBits = nullptr;
static u32 g_cpuWidth = 0;
static u32 g_cpuHeight = 0;

static void updateDrawableSize() noexcept;

// macOS virtual key codes to the Win32 VK values used by apex::Key.
static int vkFromKeyCode(unsigned short keyCode) noexcept
{
    switch (keyCode) {
    case 0: return 'A';
    case 1: return 'S';
    case 2: return 'D';
    case 3: return 'F';
    case 4: return 'H';
    case 5: return 'G';
    case 6: return 'Z';
    case 7: return 'X';
    case 8: return 'C';
    case 9: return 'V';
    case 11: return 'B';
    case 12: return 'Q';
    case 13: return 'W';
    case 14: return 'E';
    case 15: return 'R';
    case 16: return 'Y';
    case 17: return 'T';
    case 18: return '1';
    case 19: return '2';
    case 20: return '3';
    case 21: return '4';
    case 22: return '6';
    case 23: return '5';
    case 24: return 0xBB; // =
    case 25: return '9';
    case 26: return '7';
    case 27: return 0xBD; // -
    case 28: return '8';
    case 29: return '0';
    case 30: return 0xDD; // ]
    case 31: return 'O';
    case 32: return 'U';
    case 33: return 0xDB; // [
    case 34: return 'I';
    case 35: return 'P';
    case 36: return 0x0D; // Return
    case 37: return 'L';
    case 38: return 'J';
    case 39: return 0xDE; // '
    case 40: return 'K';
    case 41: return 0xBA; // ;
    case 42: return 0xDC; // backslash
    case 43: return 0xBC; // ,
    case 44: return 0xBF; // /
    case 45: return 'N';
    case 46: return 'M';
    case 47: return 0xBE; // .
    case 48: return 0x09; // Tab
    case 49: return 0x20; // Space
    case 50: return 0xC0; // `
    case 51: return 0x08; // Backspace
    case 53: return 0x1B; // Escape
    case 54: return 0x5C; // Right Command
    case 55: return 0x5B; // Left Command
    case 56: return 0xA0; // Left Shift
    case 57: return 0x14; // Caps Lock
    case 58: return 0xA4; // Left Option
    case 59: return 0xA2; // Left Control
    case 60: return 0xA1; // Right Shift
    case 61: return 0xA5; // Right Option
    case 62: return 0xA3; // Right Control
    case 64: return 0x80; // F17
    case 65: return 0x6E; // keypad .
    case 67: return 0x6A; // keypad *
    case 69: return 0x6B; // keypad +
    case 71: return 0x0C; // Clear
    case 75: return 0x6F; // keypad /
    case 76: return 0x0D; // keypad Enter
    case 78: return 0x6D; // keypad -
    case 79: return 0x81; // F18
    case 80: return 0x82; // F19
    case 81: return 0x6C; // keypad =
    case 82: return 0x60; // keypad 0
    case 83: return 0x61;
    case 84: return 0x62;
    case 85: return 0x63;
    case 86: return 0x64;
    case 87: return 0x65;
    case 88: return 0x66;
    case 89: return 0x67;
    case 91: return 0x68;
    case 92: return 0x69;
    case 96: return 0x74; // F5
    case 97: return 0x75; // F6
    case 98: return 0x76; // F7
    case 99: return 0x72; // F3
    case 100: return 0x77; // F8
    case 101: return 0x78; // F9
    case 103: return 0x7A; // F11
    case 105: return 0x7C; // F13
    case 106: return 0x7F; // F16
    case 107: return 0x7D; // F14
    case 109: return 0x79; // F10
    case 111: return 0x7B; // F12
    case 113: return 0x7E; // F15
    case 114: return 0x2D; // Help / Insert
    case 115: return 0x24; // Home
    case 116: return 0x21; // Page Up
    case 117: return 0x2E; // Forward Delete
    case 118: return 0x73; // F4
    case 119: return 0x23; // End
    case 120: return 0x71; // F2
    case 121: return 0x22; // Page Down
    case 122: return 0x70; // F1
    case 123: return 0x25; // Left
    case 124: return 0x27; // Right
    case 125: return 0x28; // Down
    case 126: return 0x26; // Up
    default: return -1;
    }
}

@interface ApexView : NSView {
@public
    apex::platform::Window *owner_;
}
@end

@implementation ApexView

- (BOOL)isFlipped
{
    return YES;
}

- (BOOL)isOpaque
{
    return YES;
}

- (BOOL)acceptsFirstResponder
{
    return YES;
}

- (BOOL)acceptsFirstMouse:(NSEvent *)event
{
    (void)event;
    return YES;
}

- (void)updateMouse:(NSEvent *)event
{
    if (owner_ == nullptr) {
        return;
    }
    const NSPoint p = [self convertPoint:[event locationInWindow] fromView:nil];
    owner_->setMouseClientPosition(static_cast<i32>(p.x), static_cast<i32>(p.y));
    if ([event deltaX] != 0.0 || [event deltaY] != 0.0) {
        owner_->addMouseDelta(static_cast<f32>([event deltaX]),
                              static_cast<f32>([event deltaY]));
    }
}

- (void)mouseMoved:(NSEvent *)event
{
    [self updateMouse:event];
}

- (void)mouseDragged:(NSEvent *)event
{
    [self updateMouse:event];
}

- (void)rightMouseDragged:(NSEvent *)event
{
    [self updateMouse:event];
}

- (void)otherMouseDragged:(NSEvent *)event
{
    [self updateMouse:event];
}

- (void)handleButton:(NSEvent *)event down:(BOOL)down
{
    if (owner_ == nullptr) {
        return;
    }
    const NSPoint p = [self convertPoint:[event locationInWindow] fromView:nil];
    int button = 0;
    const NSInteger number = [event buttonNumber];
    if (number == 1) {
        button = 1;
    } else if (number >= 2) {
        button = 2;
    }
    owner_->setMouseClientPosition(static_cast<i32>(p.x), static_cast<i32>(p.y));
    owner_->onMouseButton(button, down == YES, static_cast<i32>(p.x), static_cast<i32>(p.y));
}

- (void)mouseDown:(NSEvent *)event
{
    [self.window makeFirstResponder:self];
    [self handleButton:event down:YES];
}

- (void)mouseUp:(NSEvent *)event
{
    [self handleButton:event down:NO];
}

- (void)rightMouseDown:(NSEvent *)event
{
    [self.window makeFirstResponder:self];
    [self handleButton:event down:YES];
}

- (void)rightMouseUp:(NSEvent *)event
{
    [self handleButton:event down:NO];
}

- (void)otherMouseDown:(NSEvent *)event
{
    [self.window makeFirstResponder:self];
    [self handleButton:event down:YES];
}

- (void)otherMouseUp:(NSEvent *)event
{
    [self handleButton:event down:NO];
}

- (void)scrollWheel:(NSEvent *)event
{
    (void)event;
}

- (void)keyDown:(NSEvent *)event
{
    if (owner_ == nullptr) {
        return;
    }
    const int vk = vkFromKeyCode([event keyCode]);
    if (vk >= 0) {
        owner_->onKey(vk, true);
    }
    if (([event modifierFlags] & NSEventModifierFlagCommand) == 0) {
        NSString *chars = [event characters];
        const NSUInteger length = [chars length];
        for (NSUInteger i = 0; i < length; ++i) {
            const unichar value = [chars characterAtIndex:i];
            if (value >= 32 && value <= 126) {
                owner_->onChar(static_cast<u32>(value));
            }
        }
    }
}

- (void)keyUp:(NSEvent *)event
{
    if (owner_ == nullptr) {
        return;
    }
    const int vk = vkFromKeyCode([event keyCode]);
    if (vk >= 0) {
        owner_->onKey(vk, false);
    }
}

- (void)flagsChanged:(NSEvent *)event
{
    if (owner_ == nullptr) {
        return;
    }
    const NSEventModifierFlags flags = [event modifierFlags];
    const unsigned short code = [event keyCode];
    switch (code) {
    case 56:
    case 60: {
        const bool down = (flags & NSEventModifierFlagShift) != 0;
        owner_->onKey(0x10, down);
        owner_->onKey(code == 56 ? 0xA0 : 0xA1, down);
        break;
    }
    case 59:
    case 62: {
        const bool down = (flags & NSEventModifierFlagControl) != 0;
        owner_->onKey(0x11, down);
        owner_->onKey(code == 59 ? 0xA2 : 0xA3, down);
        break;
    }
    case 58:
    case 61: {
        const bool down = (flags & NSEventModifierFlagOption) != 0;
        owner_->onKey(0x12, down);
        owner_->onKey(code == 58 ? 0xA4 : 0xA5, down);
        break;
    }
    case 55:
        owner_->onKey(0x5B, (flags & NSEventModifierFlagCommand) != 0);
        break;
    case 54:
        owner_->onKey(0x5C, (flags & NSEventModifierFlagCommand) != 0);
        break;
    case 57:
        owner_->onKey(0x14, (flags & NSEventModifierFlagCapsLock) != 0);
        break;
    default:
        break;
    }
}

- (void)viewDidChangeBackingProperties
{
    [super viewDidChangeBackingProperties];
    updateDrawableSize();
}

- (void)drawRect:(NSRect)dirtyRect
{
    (void)dirtyRect;
    if (g_cpuBits == nullptr || g_cpuWidth == 0 || g_cpuHeight == 0) {
        return;
    }
    CGColorSpaceRef colorSpace = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef provider = CGDataProviderCreateWithData(
        nullptr, g_cpuBits, static_cast<size_t>(g_cpuWidth) * g_cpuHeight * 4u, nullptr);
    if (colorSpace == nullptr || provider == nullptr) {
        if (provider != nullptr) {
            CGDataProviderRelease(provider);
        }
        if (colorSpace != nullptr) {
            CGColorSpaceRelease(colorSpace);
        }
        return;
    }
    const CGBitmapInfo bitmapInfo = static_cast<CGBitmapInfo>(
        static_cast<uint32_t>(kCGImageAlphaNoneSkipFirst) |
        static_cast<uint32_t>(kCGBitmapByteOrder32Little));
    CGImageRef imageRef = CGImageCreate(
        static_cast<size_t>(g_cpuWidth), static_cast<size_t>(g_cpuHeight), 8, 32,
        static_cast<size_t>(g_cpuWidth) * 4u, colorSpace, bitmapInfo, provider, nullptr,
        false, kCGRenderingIntentDefault);
    if (imageRef != nullptr) {
        NSImage *image = [[NSImage alloc] initWithCGImage:imageRef
                                                     size:NSMakeSize(g_cpuWidth, g_cpuHeight)];
        [image drawInRect:[self bounds]
                 fromRect:NSZeroRect
                operation:NSCompositingOperationCopy
                 fraction:1.0
           respectFlipped:YES
                    hints:nil];
        image = nil;
        CGImageRelease(imageRef);
    }
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(colorSpace);
}

@end

@interface ApexWindowDelegate : NSObject <NSWindowDelegate> {
@public
    apex::platform::Window *owner_;
}
@end

@implementation ApexWindowDelegate

- (BOOL)windowShouldClose:(NSWindow *)sender
{
    (void)sender;
    if (owner_ != nullptr) {
        owner_->requestClose();
    }
    return NO;
}

- (void)windowWillClose:(NSNotification *)notification
{
    (void)notification;
    if (owner_ != nullptr) {
        owner_->requestClose();
    }
}

- (void)windowDidBecomeKey:(NSNotification *)notification
{
    (void)notification;
    if (g_window != nil && g_view != nil) {
        [g_window makeFirstResponder:g_view];
    }
}

- (void)windowDidResignKey:(NSNotification *)notification
{
    (void)notification;
    if (owner_ == nullptr) {
        return;
    }
    for (int vk = 0; vk < 256; ++vk) {
        owner_->onKey(vk, false);
    }
    for (int button = 0; button < 3; ++button) {
        owner_->onMouseButton(button, false, 0, 0);
    }
}

- (void)windowDidResize:(NSNotification *)notification
{
    (void)notification;
    if (g_view != nil) {
        const NSRect bounds = [g_view bounds];
        const u32 w = bounds.size.width > 0.0 ? static_cast<u32>(bounds.size.width) : 1u;
        const u32 h = bounds.size.height > 0.0 ? static_cast<u32>(bounds.size.height) : 1u;
        if (owner_ != nullptr) {
            owner_->onResize(w, h);
        }
    }
    updateDrawableSize();
}

- (void)windowDidChangeBackingProperties:(NSNotification *)notification
{
    (void)notification;
    updateDrawableSize();
}

@end

static void updateDrawableSize() noexcept
{
    if (g_metalLayer == nil || g_view == nil) {
        return;
    }
    const NSRect bounds = [g_view bounds];
    CGFloat scale = 1.0;
    if (g_view.window != nil) {
        scale = g_view.window.backingScaleFactor;
    }
    if (scale <= 0.0) {
        scale = 1.0;
    }
    const CGFloat width = bounds.size.width > 0.0 ? bounds.size.width : 1.0;
    const CGFloat height = bounds.size.height > 0.0 ? bounds.size.height : 1.0;
    g_metalLayer.contentsScale = scale;
    g_metalLayer.drawableSize = CGSizeMake(width * scale, height * scale);
}

namespace apex::platform {

Window::~Window()
{
    destroy();
}

bool Window::create(const char *title, u32 width, u32 height) noexcept
{
    if (handle_ != nullptr || offscreen_) {
        return true;
    }

    // APEX_OFFSCREEN=1: no NSApplication, no window. The back buffer lives in
    // heap memory and captures write straight from it.
    if (std::getenv("APEX_OFFSCREEN") != nullptr) {
        offscreen_ = true;
        width_ = width > 0 ? width : 1;
        height_ = height > 0 ? height : 1;
        return true;
    }

    width_ = width > 0 ? width : 1;
    height_ = height > 0 ? height : 1;

    bool ok = false;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        if (app != nil) {
            [app setActivationPolicy:NSApplicationActivationPolicyRegular];
            [app finishLaunching];

            NSMenu *menubar = [[NSMenu alloc] init];
            NSMenuItem *appItem = [[NSMenuItem alloc] init];
            [menubar addItem:appItem];
            NSMenu *appMenu = [[NSMenu alloc] initWithTitle:@"Renderbud"];
            NSMenuItem *quitItem = [[NSMenuItem alloc] initWithTitle:@"Quit Renderbud"
                                                              action:@selector(terminate:)
                                                       keyEquivalent:@"q"];
            [appMenu addItem:quitItem];
            appItem.submenu = appMenu;
            app.mainMenu = menubar;

            const NSRect contentRect =
                NSMakeRect(0.0, 0.0, static_cast<CGFloat>(width_), static_cast<CGFloat>(height_));
            const NSWindowStyleMask style = static_cast<NSWindowStyleMask>(
                NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable);
            NSWindow *win = [[NSWindow alloc] initWithContentRect:contentRect
                                                        styleMask:style
                                                          backing:NSBackingStoreBuffered
                                                            defer:NO];
            if (win != nil) {
                NSString *windowTitle = title != nullptr ? [NSString stringWithUTF8String:title] : nil;
                win.title = windowTitle != nil ? windowTitle : @"Renderbud";
                win.releasedWhenClosed = NO;

                ApexWindowDelegate *delegate = [[ApexWindowDelegate alloc] init];
                delegate->owner_ = this;
                win.delegate = delegate;

                ApexView *view = [[ApexView alloc] initWithFrame:contentRect];
                view->owner_ = this;
                view.wantsLayer = YES;

                CAMetalLayer *layer = [CAMetalLayer layer];
                CGColorSpaceRef colorSpace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
                if (colorSpace != nullptr) {
                    layer.colorspace = colorSpace;
                    CGColorSpaceRelease(colorSpace);
                }
                layer.contentsScale = win.backingScaleFactor;
                layer.drawableSize = CGSizeMake(static_cast<CGFloat>(width_) * win.backingScaleFactor,
                                                static_cast<CGFloat>(height_) * win.backingScaleFactor);
                layer.autoResizeDrawable = YES;
                view.layer = layer;
                win.contentView = view;
                [win setAcceptsMouseMovedEvents:YES];
                [win makeFirstResponder:view];

                g_window = win;
                g_view = view;
                g_delegate = delegate;
                g_metalLayer = layer;
                g_hasNativeWindow = true;
                handle_ = (__bridge void *)win;

                [win center];
                [win makeKeyAndOrderFront:nil];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                [app activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop

                const NSRect bounds = [view bounds];
                if (bounds.size.width > 0.0) {
                    width_ = static_cast<u32>(bounds.size.width);
                }
                if (bounds.size.height > 0.0) {
                    height_ = static_cast<u32>(bounds.size.height);
                }
                ok = true;
            }
        }
    }

    if (!ok) {
        std::fprintf(stderr,
                     "[Renderbud] Cocoa window creation failed, running offscreen "
                     "(set APEX_SHOT to save a frame).\n");
        g_window = nil;
        g_view = nil;
        g_delegate = nil;
        g_metalLayer = nil;
        g_hasNativeWindow = false;
        handle_ = nullptr;
        offscreen_ = true;
        return true;
    }
    return true;
}

void Window::destroy() noexcept
{
    if (captured_ && handle_ != nullptr) {
        captureMouse(false);
    }
    if (g_hasNativeWindow) {
        @autoreleasepool {
            if (g_window != nil) {
                g_window.delegate = nil;
                [g_window orderOut:nil];
            }
            g_window = nil;
            g_view = nil;
            g_delegate = nil;
            g_metalLayer = nil;
        }
    }
    g_hasNativeWindow = false;
    g_cpuBits = nullptr;
    g_cpuWidth = 0;
    g_cpuHeight = 0;
    if (bits_ != nullptr) {
        std::free(bits_);
        bits_ = nullptr;
    }
    bufferWidth_ = 0;
    bufferHeight_ = 0;
    handle_ = nullptr;
    offscreen_ = false;
    closeRequested_ = false;
}

bool Window::pump() noexcept
{
    if (handle_ == nullptr) {
        if (!offscreen_ || closeRequested_ || bits_ == nullptr) {
            return false;
        }
        static u32 frames = 0;
        const bool capturing = std::getenv("APEX_SHOT") != nullptr;
        const u32 limit = capturing ? kHeadlessCaptureFrames : kHeadlessFrames;
        return ++frames <= limit;
    }

    @autoreleasepool {
        for (int i = 0; i < 3; ++i) {
            mousePressed_[i] = false;
        }
        NSEvent *event = nil;
        while ((event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                            untilDate:[NSDate distantPast]
                                               inMode:NSDefaultRunLoopMode
                                              dequeue:YES]) != nil) {
            [NSApp sendEvent:event];
        }
        if (!captured_) {
            mouseDeltaX_ = 0.0f;
            mouseDeltaY_ = 0.0f;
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
    if (g_window == nil || title == nullptr) {
        return;
    }
    @autoreleasepool {
        NSString *windowTitle = [NSString stringWithUTF8String:title];
        if (windowTitle != nil) {
            g_window.title = windowTitle;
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
    hasLastCursor_ = false;
    if (handle_ == nullptr || !changed) {
        return;
    }
    if (captured) {
        [NSCursor hide];
        CGAssociateMouseAndMouseCursorPosition(false);
    } else {
        [NSCursor unhide];
        CGAssociateMouseAndMouseCursorPosition(true);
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
        g_cpuBits = bits_;
        g_cpuWidth = width;
        g_cpuHeight = height;
        return bits_;
    }
    std::free(bits_);
    bits_ = static_cast<u32 *>(std::calloc(static_cast<size_t>(width) * height, sizeof(u32)));
    bufferWidth_ = width;
    bufferHeight_ = height;
    g_cpuBits = bits_;
    g_cpuWidth = width;
    g_cpuHeight = height;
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
    if (offscreen_ || handle_ == nullptr || bits_ == nullptr || g_view == nil) {
        return;
    }
    @autoreleasepool {
        if (g_metalLayer != nil) {
            // The CPU rasterizer owns the display: drop the Metal layer and let
            // drawRect blit the back buffer through CoreGraphics.
            g_view.wantsLayer = NO;
            g_view.layer = nil;
            g_metalLayer = nil;
        }
        [g_view setNeedsDisplay:YES];
        [g_view displayIfNeeded];
    }
}

// Metal backend hooks (called from gpu_backend.cpp on macOS).
void *cocoaActiveMetalLayer() noexcept
{
    return g_hasNativeWindow ? (__bridge void *)g_metalLayer : nullptr;
}

void cocoaSetMetalLayerSize(u32 width, u32 height) noexcept
{
    if (g_metalLayer == nil) {
        return;
    }
    CGFloat scale = 1.0;
    if (g_view != nil && g_view.window != nil) {
        scale = g_view.window.backingScaleFactor;
        g_metalLayer.contentsScale = scale;
    }
    if (scale <= 0.0) {
        scale = 1.0;
    }
    const CGFloat w = width > 0 ? static_cast<CGFloat>(width) : 1.0;
    const CGFloat h = height > 0 ? static_cast<CGFloat>(height) : 1.0;
    g_metalLayer.drawableSize = CGSizeMake(w * scale, h * scale);
}

} // namespace apex::platform
