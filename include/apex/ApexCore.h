#pragma once

// ApexCore public API.
//
// Everything a game needs is in this header:
//   apex::Config  window size, title, entity capacity, arena size
//   apex::Game    the interface you implement (three callbacks)
//   apex::Engine  owner of the window, renderer, world and fixed-step loop
//   apex::World   the scene storage (structure of arrays)
//   apex::Camera  one camera, positioned once
//
// Rules for game code:
//   * onFixedUpdate receives a constant delta (1/60 s): the simulation is
//     deterministic and must not read the wall clock.
//   * no new / malloc / std::vector / std::string inside the callbacks. The
//     world capacity is fixed at start-up: spawn() fails when it is full.

#include "core/Types.h"
#include "core/World.h"
#include "math/Camera.h"

namespace apex {

// Short names for game code. The classes themselves live in their module
// namespace (core::World, math::Camera).
using World = core::World;
using Camera = math::Camera;

// Keys a game usually needs. The values are the GLFW key codes, so any other
// GLFW key can be passed as a plain integer.
enum class Key : int {
    Space = 32,
    A = 65,
    D = 68,
    R = 82,
    S = 83,
    W = 87,
    Left = 263,
    Right = 262,
    Up = 265,
    Down = 264,
    Escape = 256,
};

struct Config {
    const char *title = "ApexCore";
    u32 width = 1280;
    u32 height = 720;
    // Upper bound of the scene. Every array is allocated once, at this size.
    u32 entityCapacity = 1024;
    // Linear memory reserved for the whole engine lifetime.
    usize arenaBytes = 8u * 1024u * 1024u;
};

class Engine;

// Implement these three callbacks. Nothing else is needed to run a scene.
class Game {
public:
    virtual ~Game() = default;

    // Called once, after the window and the renderer are ready.
    virtual void onStart(Engine &) noexcept {}

    // Called 60 times per second with a constant delta, before the frame is
    // drawn. Write positions, rotations and scales here.
    virtual void onFixedUpdate(Engine &, f32) noexcept = 0;

    // Called once, just before the engine releases its resources.
    virtual void onShutdown(Engine &) noexcept {}
};

// Engine owner. One instance drives one window and one loop.
class Engine {
public:
    Engine() = default;
    ~Engine();

    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    // Creates the window, the OpenGL 4.5 core context and the arena, then
    // uploads the engine geometry. Returns false with a message on stderr.
    [[nodiscard]] bool init(const Config &config) noexcept;
    void shutdown() noexcept;

    // Calls onStart(), then loops (fixed 60 Hz simulation, uncapped rendering)
    // until the window closes or quit() is called, then calls onShutdown().
    // Returns false when the engine is not initialised.
    [[nodiscard]] bool run(Game &game) noexcept;

    void quit() noexcept;
    [[nodiscard]] bool isKeyDown(Key key) const noexcept;

    [[nodiscard]] World &world() noexcept;
    [[nodiscard]] Camera &camera() noexcept;

    // Live monitor, refreshed about five times per second in the title bar.
    [[nodiscard]] u32 fps() const noexcept;
    [[nodiscard]] f32 frameMs() const noexcept;
    [[nodiscard]] usize arenaUsedBytes() const noexcept;
    [[nodiscard]] const Config &config() const noexcept;

private:
    // The engine internals (window, renderer, world, timers) stay out of this
    // header: game code does not need the OpenGL headers, and the layout of the
    // renderer stays private.
    struct Impl;
    Impl *impl_ = nullptr;
};

} // namespace apex
