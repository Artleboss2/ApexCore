#pragma once

// ApexCore public API.
//
//   apex::Config  window size, internal render size, entity capacity, arena
//   apex::Game    the interface you implement (three callbacks)
//   apex::Engine  window, renderer, world and fixed-step loop owner
//   apex::World   scene storage (structure of arrays)
//   apex::Camera  one camera, perspective or orthographic
//
// Rules for game code:
//   * onFixedUpdate receives a constant delta (1/60 s): the simulation is
//     deterministic and must not read the wall clock.
//   * no new / malloc / std::vector / std::string inside the callbacks.
//   * entities are boxes, spheres, cylinders or quads. Scale them to build
//     platforms, targets, cars and props.

#include "core/camera.h"
#include "core/math.h"
#include "core/types.h"
#include "core/world.h"
#include "renderer/mesh.h"
#include "renderer/patch.h"

namespace apex {

// Short names for game code.
using Mesh = renderer::MeshId;
using Texture = renderer::TextureId;

// Virtual key codes, the same values the Win32 window reports.
enum class Key : int {
    Tab = 0x09,
    Enter = 0x0D,
    Shift = 0x10,
    Control = 0x11,
    Escape = 0x1B,
    Space = 0x20,
    PageUp = 0x21,
    PageDown = 0x22,
    End = 0x23,
    Home = 0x24,
    Left = 0x25,
    Up = 0x26,
    Right = 0x27,
    Down = 0x28,
    Delete = 0x2E,
    A = 0x41,
    B = 0x42,
    D = 0x44,
    O = 0x4F,
    P = 0x50,
    R = 0x52,
    S = 0x53,
    W = 0x57,
    Y = 0x59,
    Z = 0x5A,
    F4 = 0x73,
    F5 = 0x74,
    F6 = 0x75,
    F7 = 0x76,
};

enum class MouseButton : int {
    Left = 0,
    Right = 1,
    Middle = 2,
};

struct Config {
    const char *title = "ApexCore";
    u32 width = 960;
    u32 height = 540;
    // Internal resolution of the software rasterizer. The window blit scales
    // it to the real window, so a laptop can render at 480p and display 1080p.
    u32 renderWidth = 640;
    u32 renderHeight = 360;
    u32 entityCapacity = 1024;
    // The whole engine graph fits in a few megabytes: 4096 entities need
    // 256 KiB of scene state, geometry and atlas 640 KiB, depth 460 KiB at
    // 640x360. Asking for 4 MiB leaves room and keeps the process small.
    usize arenaBytes = 4u * 1024u * 1024u;
};

class Engine;

// Implement these three callbacks. Nothing else is needed to run a scene.
class Game {
public:
    virtual ~Game() = default;

    virtual void onStart(Engine &) noexcept {}
    virtual void onFixedUpdate(Engine &, f32) noexcept = 0;
    // Called after the 3D frame and before the window blit: draw the HUD here.
    virtual void onOverlay(Engine &) noexcept {}
    virtual void onShutdown(Engine &) noexcept {}
};

class Engine {
public:
    Engine() = default;
    ~Engine();

    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    [[nodiscard]] bool init(const Config &config) noexcept;
    void shutdown() noexcept;

    // Calls onStart(), loops until the window closes, then onShutdown().
    [[nodiscard]] bool run(Game &game) noexcept;

    void quit() noexcept;
    [[nodiscard]] bool isKeyDown(Key key) const noexcept;

    void setMouseCaptured(bool captured) noexcept;
    [[nodiscard]] Vec2 mouseDelta() const noexcept;
    // Cursor position in back-buffer pixels: compare it with the coordinates
    // given to fillRect and drawText (editor, clickable HUD).
    [[nodiscard]] Vec2 mousePosition() const noexcept;
    // Where the last press happened, in the same pixels. Use it with
    // mouseClicked(): the click keeps the coordinates it was born with.
    [[nodiscard]] Vec2 mouseClickPosition() const noexcept;
    [[nodiscard]] bool isMouseDown(MouseButton button) const noexcept;
    [[nodiscard]] bool mouseClicked(MouseButton button) const noexcept;

    [[nodiscard]] World &world() noexcept;
    [[nodiscard]] Camera &camera() noexcept;
    // Smooth surfaces: Bezier patches are tessellated once, cached, and drawn
    // with the same triangle path as the meshes. Add patches in onStart().
    [[nodiscard]] renderer::PatchScene &patches() noexcept;

    void setClearColor(Vec3 rgb) noexcept;
    void setStatus(const char *text) noexcept;

    // Restricts the 3D pass to one rectangle of the frame, in back-buffer
    // pixels. An editor draws its panels on top of a small viewport, so the
    // pixels behind the panels are not worth shading. Pass 0,0,0,0 for the
    // whole frame.
    void setViewport(i32 x, i32 y, i32 width, i32 height) noexcept;

    // 2D overlay in back-buffer pixels (same space as the rasterizer).
    void fillRect(i32 x, i32 y, i32 width, i32 height, Vec3 color) noexcept;
    void drawText(i32 x, i32 y, Vec3 color, const char *text, i32 pixelSize,
                  bool bold = false) noexcept;
    [[nodiscard]] i32 textWidth(const char *text, i32 pixelSize) const noexcept;
    // Next typed character, 0 when there is none (text fields, editors).
    [[nodiscard]] char nextChar() noexcept;

    [[nodiscard]] u32 fps() const noexcept;
    [[nodiscard]] f32 frameMs() const noexcept;
    [[nodiscard]] usize arenaUsedBytes() const noexcept;
    [[nodiscard]] const char *renderMode() const noexcept;
    [[nodiscard]] const Config &config() const noexcept;

private:
    struct Impl;
    Impl *impl_ = nullptr;
};

} // namespace apex
