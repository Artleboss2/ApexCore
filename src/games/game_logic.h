// Rules shared by the three games and by the headless check (ApexGameCheck):
// the jump aids of the platformer, the aim stats of the aim trainer and the lap
// counter of the driving game. The check runs exactly these structures, so a
// rule proved there is the rule the game uses.

#pragma once

#include "apex/Renderbud.h"

namespace gamelogic {

// A jump that forgives two mistakes: the press is kept for `bufferSeconds`, so
// it still counts just before landing, and the ground stays valid for
// `coyoteSeconds` after the edge, so leaving a platform late still jumps.
struct JumpAids {
    apex::f32 coyoteSeconds = 0.10f;
    apex::f32 bufferSeconds = 0.12f;
    apex::f32 coyoteTimer = 0.0f;
    apex::f32 bufferTimer = 0.0f;
    bool wasDown = false;

    void reset() noexcept;
    // True on the frame a jump must start.
    [[nodiscard]] bool update(bool spaceDown, bool onGround, apex::f32 dt) noexcept;
};

// First-person look: the mouse movement of a frame turns the view, and the
// pitch stops at `pitchLimit` so the aim never flips over the head. Moving the
// mouse to the right turns right: yaw decreases, matching the rotationY
// convention of the entities (the camera forward and the weapon use the same
// yaw).
struct Look {
    apex::f32 yaw = 0.0f;
    apex::f32 pitch = 0.0f;
    apex::f32 pitchLimit = 1.35f;

    void reset() noexcept;
    void move(apex::f32 deltaX, apex::f32 deltaY, apex::f32 sensitivity) noexcept;
};

// Camera axes built from a look. forward is where the view and the shot ray
// point, right is the screen-right axis: a yaw produced by moving the mouse
// right must give a positive forward.x, so the view, the weapon and the raycast
// all turn the same way.
struct ViewBasis {
    apex::Vec3 forward;
    apex::Vec3 right;
    apex::Vec3 up;
};

[[nodiscard]] ViewBasis viewBasis(apex::f32 yaw, apex::f32 pitch) noexcept;

// Aim trainer settings. Sensitivity and colours are pure data so ApexGameCheck
// tests the same clamping and mode table the game uses.
struct AimSettings {
    apex::f32 sensitivity = 0.0022f;
    apex::u32 performanceMode = 1; // 0 quality, 1 balanced, 2 performance, 3 turbo
    apex::u32 crosshairColor = 0;  // index into aimCrosshairColor
    apex::u32 targetColor = 0;     // index into aimTargetColor

    void reset() noexcept;
};

inline constexpr apex::u32 kAimPerfModeCount = 4;
inline constexpr apex::u32 kAimColorCount = 5;
inline constexpr apex::f32 kAimSensitivityMin = 0.0005f;
inline constexpr apex::f32 kAimSensitivityMax = 0.0060f;

[[nodiscard]] apex::f32 clampAimSensitivity(apex::f32 sensitivity) noexcept;
// Render profile of a performance mode. The target count never changes: every
// mode keeps the same six targets, and the mode sets the real render cost
// (shadow cascades and resolution, SSAO, bloom, FXAA and occlusion culling).
struct AimPerfProfile {
    apex::u32 shadowQuality = 2u; // 0 off, 1 low, 2 medium, 3 high
    apex::u32 shadowResolution = 512u;
    apex::u32 bloomQuality = 0u;
    apex::u32 ssaoQuality = 0u;
    bool fxaa = true;
    bool occlusion = true;
};
[[nodiscard]] AimPerfProfile aimPerfProfile(apex::u32 mode) noexcept;
[[nodiscard]] apex::Vec3 aimCrosshairColor(apex::u32 index) noexcept;
[[nodiscard]] apex::Vec3 aimTargetColor(apex::u32 index) noexcept;

// Time between a target appearing and the shot that hits it. The clock is
// monotonic per session, so a target seen for six seconds reports six seconds,
// not the time since the previous hit.
[[nodiscard]] apex::f32 reactionSeconds(apex::f32 now, apex::f32 appeared) noexcept;

// Streak and reaction reference of an aim session. The bests survive a reset:
// a new session starts with a clean streak but keeps the record.
struct AimStats {
    apex::u32 streak = 0;
    apex::u32 bestStreak = 0;
    apex::f32 lastReaction = 0.0f;
    apex::f32 bestReaction = 0.0f;

    void resetSession() noexcept;
    void registerHit(apex::f32 reaction) noexcept;
    void registerMiss() noexcept;
};

// Lap counter of the oval track. A lap starts when the car crosses the start
// line going up (z grows) near the start point, in the direction it took at the
// start, and only after `minLapDistance` metres, so the line never counts twice
// and a cut across the infield never counts.
struct LapTracker {
    apex::f32 startX = 0.0f;
    apex::f32 startZ = 0.0f;
    apex::f32 lineRadius = 3.0f;
    apex::f32 minLapDistance = 100.0f;
    apex::f32 lapTime = 0.0f;
    apex::f32 lastLap = 0.0f;
    apex::f32 bestLap = 0.0f;
    apex::f32 lapDistance = 0.0f;
    apex::f32 prevZ = 0.0f;
    apex::u32 lap = 0;

    LapTracker() noexcept = default;
    LapTracker(apex::f32 startXIn, apex::f32 startZIn, apex::f32 lineRadiusIn,
               apex::f32 minLapDistanceIn) noexcept;

    // Clears the lap in progress. The best lap is kept across a restart.
    void reset() noexcept;
    // True on the frame a lap is completed.
    [[nodiscard]] bool update(apex::f32 x, apex::f32 z, apex::f32 distance,
                              apex::f32 dt) noexcept;
};

// Crosshair geometry in pixels: four arms around a gap plus a centre dot.
struct PixelRect {
    apex::i32 x = 0;
    apex::i32 y = 0;
    apex::i32 w = 0;
    apex::i32 h = 0;
};

struct CrosshairLayout {
    PixelRect rects[5]{};
    apex::u32 count = 5;
};

// Builds the crosshair centred on a frame of the given size. The same layout
// draws the dark outline and the light fill, so the two always line up.
[[nodiscard]] CrosshairLayout crosshairFor(apex::i32 width, apex::i32 height) noexcept;
[[nodiscard]] bool pixelRectContains(const PixelRect &rect, apex::i32 x,
                                     apex::i32 y) noexcept;

// Ballistic metrics of a full jump (Space held): apex height, air time and
// flat range at `moveSpeed`.
struct JumpMetrics {
    apex::f32 apex = 0.0f;
    apex::f32 airTime = 0.0f;
    apex::f32 range = 0.0f;
};

[[nodiscard]] JumpMetrics jumpMetrics(apex::f32 jumpSpeed, apex::f32 gravity,
                                      apex::f32 moveSpeed) noexcept;
// True when a jump reaches a platform `rise` metres higher across a `gap`
// metres wide, keeping `margin` metres on both the height and the range.
[[nodiscard]] bool canReachPlatform(apex::f32 jumpSpeed, apex::f32 gravity,
                                    apex::f32 moveSpeed, apex::f32 rise, apex::f32 gap,
                                    apex::f32 margin = 0.25f) noexcept;

// Moves the oriented car box (1.8 x 1.0 x 4.0 m) against static bodies that
// match `layerMask`, one axis at a time so the car slides along a wall. On a
// hit the car keeps the free axis and loses speed; a full block stops it.
struct CarMoveResult {
    apex::f32 x = 0.0f;
    apex::f32 z = 0.0f;
    apex::f32 speed = 0.0f;
    bool collided = false;
};

[[nodiscard]] CarMoveResult moveCarWithCollisions(apex::physics::PhysicsWorld &world,
                                                  apex::f32 x, apex::f32 y, apex::f32 z,
                                                  apex::f32 heading, apex::f32 speed,
                                                  apex::f32 dt,
                                                  apex::u32 layerMask = 0x2u) noexcept;

} // namespace gamelogic
