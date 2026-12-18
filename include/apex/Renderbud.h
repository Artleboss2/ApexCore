#pragma once

// Renderbud public API.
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
//
// Fixed step order (one reproducible slice of 1/60 s, in this exact order):
//   1. Inputs   : platform input is pumped, Game::onFixedUpdate consumes it
//                 and applies gameplay forces/impulses.
//   2. Physics  : when physics is enabled, Collider entities are synced to
//                 PhysicsWorld bodies (create/update/remove), then the world
//                 steps once with the fixed delta.
//   3. Scene    : dynamic body poses are copied back to their entity local
//                 transforms; World transforms are refreshed.
//   4. Scripts  : trigger events are mapped to entities and dispatched to the
//                 script host (on_trigger), then on_update(dt) runs.
//   5. Animation: RuntimeAnimator advances every bound skeleton by dt.
//   6. Audio    : the Audio listener is set from the camera view.
// Every phase visits entities, bodies and scripts in slot/id order. The full
// step allocates nothing once services are enabled and capacities are reserved;
// script and asset hot-reload polling happen per rendered frame, never in the
// fixed step.

#include "assets/asset_error.h"
#include "assets/cooked.h"
#include "assets/cooker.h"
#include "assets/gltf.h"
#include "assets/hot_reload.h"
#include "assets/image.h"
#include "assets/runtime.h"
#include "assets/wav.h"
#include "animation/animation.h"
#include "animation/runtime_anim.h"
#include "audio/audio.h"
#include "core/camera.h"
#include "core/math.h"
#include "core/types.h"
#include "core/world.h"
#include "physics/character.h"
#include "physics/deformation.h"
#include "physics/physics_world.h"
#include "physics/scene_bridge.h"
#include "renderer/mesh.h"
#include "renderer/patch.h"
#include "scene/command_buffer.h"
#include "scene/components.h"
#include "scene/prefab.h"
#include "scene/scene_format.h"
#include "script/host.h"
#include "script/script.h"
#include "ui/ui.h"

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
    F1 = 0x70,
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
    const char *title = "Renderbud";
    u32 width = 960;
    u32 height = 540;
    // Internal resolution of the software rasterizer. The window blit scales
    // it to the real window, so a laptop can render at 480p and display 1080p.
    u32 renderWidth = 640;
    u32 renderHeight = 360;
    u32 entityCapacity = 1024;
    // Anti-aliasing mode: 0 off, 1 FXAA, 2 MSAA 2x, 3 MSAA 4x. 0xFFFFFFFF
    // keeps the default FXAA (APEX_AA still overrides the environment).
    u32 antiAliasing = 0xFFFFFFFFu;
    // Cascaded shadow maps for the strongest directional light.
    // shadowQuality: 0 off, 1 low (2 cascades, PCF 3x3), 2 medium (3 cascades,
    // PCF 3x3), 3 high (4 cascades, PCF 5x5).
    // shadowResolution is the side of one cascade in texels (256..2048).
    // shadowStaticBake caches the depth pass for a scene that does not move;
    // it is refreshed automatically when the camera, light or scene changes.
    u32 shadowResolution = 1024;
    u32 shadowQuality = 2;
    bool shadowStaticBake = false;
    // Post-process, disabled by default so existing scenes keep their look.
    // bloomQuality/ssaoQuality: 0 off, 1 low, 2 medium, 3 high. SSAO and bloom
    // run only in the non-MSAA path. Debug views bypass both effects.
    u32 bloomQuality = 0;
    u32 ssaoQuality = 0;
    f32 bloomThreshold = 0.5f;
    f32 bloomIntensity = 0.75f;
    f32 ssaoRadius = 0.6f;
    f32 ssaoStrength = 0.7f;
    // Fixed data is about 8 MiB: geometry, colour and tangent-space normal
    // atlases with their mip chains, command buffer and world arrays. On top
    // come the frame buffers: at 640x360, linear HDR colour 2.7 MiB, f32 depth
    // 0.9 MiB and a few tens of KiB of FXAA row scratch (FXAA works in place,
    // no source frame); MSAA 4x needs 4 colour samples (3.7 MiB) and 4 depth
    // samples (3.7 MiB) instead. Shadow maps add up to 4 f32 depth planes of
    // resolution^2: 16 MiB at the default 1024, nothing when shadowQuality is 0.
    // Post-process buffers (half-res SSAO, quarter/eighth bloom, u16 overdraw)
    // add about 6 B/px, budgeted as 8 B/px (about 7.4 MiB at 1280x720).
    // The engine raises the arena automatically when the resolution, AA mode,
    // shadow maps or post buffers need more (about 31 MiB at 640x360, 46 MiB at
    // 1280x720 with FXAA, shadows and post, 52 MiB with MSAA 4x).
    usize arenaBytes = 12u * 1024u * 1024u;
};

class Engine;

// Implement these three callbacks. Nothing else is needed to run a scene.
class Game {
public:
    virtual ~Game() = default;

    virtual void onStart(Engine &) noexcept {}
    virtual void onFixedUpdate(Engine &, f32) noexcept = 0;
    // Called once per drawn frame after the fixed steps and before the 3D
    // build: move camera, look and weapon smoothing here so they run at the
    // render rate. alpha is the interpolation factor between the last two
    // fixed steps, frameSeconds is the wall-clock time of this frame.
    virtual void onFrame(Engine &, f32 frameSeconds, f32 alpha) noexcept
    {
        (void)frameSeconds;
        (void)alpha;
    }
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
    // Native audio mixer and device backend (null backend when no device).
    [[nodiscard]] ::apex::audio::Audio &audio() noexcept;
    // Immediate UI context. The engine opens and closes the frame around
    // onOverlay() with the current back buffer and input state; call its
    // widgets inside onOverlay().
    [[nodiscard]] ::apex::ui::Context &ui() noexcept;
    // Smooth surfaces: Bezier patches are tessellated once, cached, and drawn
    // with the same triangle path as the meshes. Add patches in onStart().
    [[nodiscard]] renderer::PatchScene &patches() noexcept;
    // Runtime registry of cooked models (.apxb) and textures (.apxt).
    [[nodiscard]] assets::RuntimeAssets &assets() noexcept;
    // Runtime skeletal animator: fixed step after onFixedUpdate, skinning and
    // bounds update at render before the entity draw loop.
    [[nodiscard]] animation::RuntimeAnimator &animations() noexcept;
    // Optional physics service. enablePhysics() initialises a deterministic
    // PhysicsWorld and reserves it for the entity capacity; physics() returns
    // null until then. Collider components own bodies through the scene bridge.
    [[nodiscard]] bool enablePhysics(const physics::PhysicsConfig &config =
                                         physics::PhysicsConfig{}) noexcept;
    [[nodiscard]] physics::PhysicsWorld *physics() noexcept;
    [[nodiscard]] const physics::PhysicsWorld *physics() const noexcept;
    // Physics body of the terrain collider, kInvalidBody when there is no
    // terrain or physics is disabled.
    [[nodiscard]] physics::BodyId terrainPhysicsBody() const noexcept;
    // Optional script host. loadScript() loads a script file, binds the shared
    // world/audio/UI/input bindings and starts hot-reload polling. scripts()
    // returns null until a script is loaded.
    [[nodiscard]] bool loadScript(const char *path,
                                  script::ScriptError *error = nullptr) noexcept;
    [[nodiscard]] script::ScriptHost *scripts() noexcept;
    [[nodiscard]] const script::ScriptHost *scripts() const noexcept;
    // Opt-in cooked asset hot reload: polls sourceDir at the HotReloader
    // interval, recooks changed files and reloads matching runtime assets.
    [[nodiscard]] bool enableAssetHotReload(
        const char *sourceDir,
        const assets::CookOptions &options = assets::CookOptions{}) noexcept;
    // Loads a cooked model and spawns it at position with scale. Returns an
    // invalid entity and fills error on failure; the handle stays alive as long
    // as the entity reference exists.
    [[nodiscard]] Entity spawnModel(const char *path, Vec3 position,
                                    Vec3 scale = Vec3(1.0f),
                                    assets::AssetError *error = nullptr) noexcept;
    [[nodiscard]] Entity spawnModel(assets::RuntimeModelHandle handle, Vec3 position,
                                    Vec3 scale = Vec3(1.0f)) noexcept;
    // Loads a cooked skinned model, spawns it and binds an animator slot.
    // Returns an invalid entity and fills error when the model has no skin.
    [[nodiscard]] Entity spawnAnimatedModel(const char *path, Vec3 position,
                                            Vec3 scale = Vec3(1.0f),
                                            assets::AssetError *error = nullptr) noexcept;

    void setClearColor(Vec3 rgb) noexcept;
    // Exposure of the linear HDR pipeline, applied before ACES tone mapping.
    // 1.0 is the neutral value. APEX_EXPOSURE sets the starting value.
    void setExposure(f32 exposure) noexcept;
    // Runtime render quality controls. Buffers are allocated for the Config
    // values at init, so a game can start at the highest quality and lower
    // these settings without reallocating. Shadow quality: 0 off, 1 low, 2
    // medium, 3 high. Resolution is clamped to the allocated capacity. Bloom
    // and SSAO quality: 0 off..3 high. FXAA can be toggled when the engine was
    // initialised without MSAA. Occlusion culling is on by default.
    void setShadowQuality(u32 quality) noexcept;
    void setShadowResolution(u32 resolution) noexcept;
    void setBloomQuality(u32 quality) noexcept;
    void setSsaoQuality(u32 quality) noexcept;
    void setFxaaEnabled(bool enabled) noexcept;
    void setOcclusionEnabled(bool enabled) noexcept;
    void setStatus(const char *text) noexcept;

    // Restricts the 3D pass to one rectangle of the frame, in back-buffer
    // pixels. An editor draws its panels on top of a small viewport, so the
    // pixels behind the panels are not worth shading. Pass 0,0,0,0 for the
    // whole frame.
    void setViewport(i32 x, i32 y, i32 width, i32 height) noexcept;

    // 2D overlay in back-buffer pixels (same space as the rasterizer). Drawn
    // in software through the portable CPU overlay and the SDF font: no GDI.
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
    // Counters of the last rendered frame: draws, batching, box culling, LOD.
    [[nodiscard]] renderer::RenderStats renderStats() const noexcept;

private:
    struct Impl;
    Impl *impl_ = nullptr;
};

} // namespace apex
