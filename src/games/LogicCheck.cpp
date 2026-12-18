// ApexGameCheck: runs the rules of the three games with scripted input, with no
// window and no graphics. It exits with 1 when a rule breaks, so it serves as a
// test of the jump aids, the aim stats and the lap counter.

#include <cmath>
#include <cstdio>

#include "games/game_logic.h"

namespace {

int failures = 0;

void expect(bool condition, const char *name)
{
    std::printf("%s  %s\n", condition ? "ok  " : "FAIL", name);
    if (!condition) {
        ++failures;
    }
}

constexpr apex::f32 kStep = 1.0f / 60.0f;

bool near(apex::f32 a, apex::f32 b)
{
    return std::fabs(a - b) < 1.0e-4f;
}

void checkJumpBuffer()
{
    // Space pressed and released in the air, the ground arrives three frames
    // later: 0.05 s, inside the 0.12 s buffer.
    gamelogic::JumpAids jump;
    bool jumped = false;
    for (int frame = 0; frame < 40 && !jumped; ++frame) {
        jumped = jump.update(frame == 18, frame >= 21, kStep);
    }
    expect(jumped, "jump buffer: a press 3 frames before landing still jumps");

    // Same press, landing 0.4 s later: the buffer has expired.
    gamelogic::JumpAids late;
    jumped = false;
    for (int frame = 0; frame < 60 && !jumped; ++frame) {
        jumped = late.update(frame == 6, frame >= 30, kStep);
    }
    expect(!jumped, "jump buffer: a press 0.4 s before landing is lost");
}

void checkCoyote()
{
    // On the ground for 10 frames, then in the air, press 4 frames after the
    // edge: 0.07 s, inside the 0.10 s coyote time.
    gamelogic::JumpAids jump;
    bool jumped = false;
    for (int frame = 0; frame < 40 && !jumped; ++frame) {
        jumped = jump.update(frame == 14, frame < 10, kStep);
    }
    expect(jumped, "coyote time: a press 4 frames after the edge still jumps");

    // Press 10 frames after the edge: 0.17 s, too late.
    gamelogic::JumpAids late;
    jumped = false;
    for (int frame = 0; frame < 60 && !jumped; ++frame) {
        jumped = late.update(frame == 20, frame < 10, kStep);
    }
    expect(!jumped, "coyote time: a press 0.17 s after the edge is lost");
}

void checkHeldSpace()
{
    // Space held for two seconds, with a landing in the middle: one jump only.
    gamelogic::JumpAids jump;
    apex::u32 jumps = 0;
    for (int frame = 0; frame < 120; ++frame) {
        const bool onGround = frame < 5 || frame > 40;
        if (jump.update(true, onGround, kStep)) {
            ++jumps;
        }
    }
    expect(jumps == 1u, "jump: holding Space jumps once, not again on landing");
}

void checkLook()
{
    gamelogic::Look look;
    look.move(100.0f, 0.0f, 0.0022f);
    expect(near(look.yaw, -0.22f), "look: 100 px to the right turns the view by 0.22 rad");
    const gamelogic::ViewBasis turnedRight = gamelogic::viewBasis(look.yaw, look.pitch);
    expect(turnedRight.forward.x > 0.0f && turnedRight.forward.z < 0.0f,
           "look: moving the mouse right turns the view right");
    expect(turnedRight.right.x > 0.0f, "look: the right axis stays on the right after a right turn");
    expect(near(apex::dot(turnedRight.right, turnedRight.forward), 0.0f),
           "look: the right and forward axes stay perpendicular");

    look.move(0.0f, -100.0f, 0.0022f);
    expect(near(look.pitch, 0.22f), "look: moving the mouse up raises the pitch");
    expect(gamelogic::viewBasis(look.yaw, look.pitch).forward.y > 0.0f,
           "look: moving the mouse up points the view and the weapon up");
    // Turning right and then left by the same amount puts the view back on -Z.
    look.move(-100.0f, 0.0f, 0.0022f);
    expect(near(look.yaw, 0.0f), "look: moving back left cancels the right turn");

    // A long flick up then down stops at the limits instead of flipping over.
    for (int i = 0; i < 100; ++i) {
        look.move(0.0f, -200.0f, 0.0022f);
    }
    expect(near(look.pitch, look.pitchLimit), "look: the pitch stops at the top limit");

    for (int i = 0; i < 100; ++i) {
        look.move(0.0f, 200.0f, 0.0022f);
    }
    expect(near(look.pitch, -look.pitchLimit), "look: the pitch stops at the bottom limit");

    look.reset();
    expect(near(look.yaw, 0.0f) && near(look.pitch, 0.0f), "look: a restart puts the view back");
}

void checkAim()
{
    gamelogic::AimStats stats;
    stats.registerHit(gamelogic::reactionSeconds(10.40f, 10.00f));
    stats.registerHit(gamelogic::reactionSeconds(20.25f, 20.00f));
    stats.registerHit(gamelogic::reactionSeconds(30.60f, 30.00f));

    expect(stats.streak == 3u && stats.bestStreak == 3u,
           "aim: three hits make a streak of three");
    expect(near(stats.bestReaction, 0.25f),
           "aim: the reference is the shortest reaction, 0.25 s");
    expect(near(stats.lastReaction, 0.60f), "aim: the last reaction is 0.60 s");

    // A target that appeared six seconds ago reports six seconds, whatever the
    // time since the previous hit.
    expect(near(gamelogic::reactionSeconds(18.0f, 12.0f), 6.0f),
           "aim: ref reads from the target, not from the last shot");
    expect(near(gamelogic::reactionSeconds(50.0f, 50.4f), 0.0f),
           "aim: a target placed after the clock reads 0 s, never negative");

    stats.registerMiss();
    expect(stats.streak == 0u, "aim: a miss clears the streak");
    expect(stats.bestStreak == 3u, "aim: the best streak survives a miss");

    stats.registerHit(gamelogic::reactionSeconds(40.30f, 40.00f));
    expect(near(stats.bestReaction, 0.25f),
           "aim: a slower hit does not replace the reference");
    expect(near(stats.lastReaction, 0.30f), "aim: the last reaction follows the hit");
}

void checkLaps()
{
    // Walk around the oval three times, one step at a time, with the distance
    // the car would have covered. 360 steps per turn.
    gamelogic::LapTracker laps(46.0f, 0.0f, 3.0f, 100.0f);
    laps.reset();

    apex::f32 x = 46.0f;
    apex::f32 z = 0.0f;
    apex::f32 distance = 0.0f;
    apex::u32 counted = 0;
    constexpr apex::u32 kSteps = 360u * 3u;
    for (apex::u32 i = 1; i <= kSteps; ++i) {
        const apex::f32 angle = (2.0f * apex::kPi * static_cast<apex::f32>(i)) / 360.0f;
        const apex::f32 nx = 46.0f * std::cos(angle);
        const apex::f32 nz = 31.0f * std::sin(angle);
        const apex::f32 dx = nx - x;
        const apex::f32 dz = nz - z;
        distance += std::sqrt(dx * dx + dz * dz);
        x = nx;
        z = nz;
        if (laps.update(x, z, distance, kStep)) {
            ++counted;
        }
    }
    expect(counted == 3u, "lap: three turns of the oval count three laps");
    expect(laps.lap == 3u, "lap: the counter shows three");
    expect(laps.lastLap > 0.0f, "lap: the last lap time is recorded");
    expect(laps.bestLap > 0.0f && laps.bestLap <= laps.lastLap,
           "lap: the best lap is recorded and never slower than the last");

    // A cut across the infield along z = 0 never crosses the line upwards.
    gamelogic::LapTracker cut(46.0f, 0.0f, 3.0f, 100.0f);
    cut.reset();
    apex::f32 cutDistance = 0.0f;
    apex::u32 wrong = 0;
    for (int i = 0; i < 200; ++i) {
        const apex::f32 px = 46.0f - static_cast<apex::f32>(i % 100) * 0.9f;
        cutDistance += 0.9f;
        if (cut.update(px, 0.0f, cutDistance, kStep)) {
            ++wrong;
        }
    }
    expect(wrong == 0u, "lap: a cut across the infield counts no lap");

    // Standing on the line, far enough from the start of the lap.
    for (int i = 0; i < 120; ++i) {
        if (cut.update(46.0f, 0.0f, cutDistance, kStep)) {
            ++wrong;
        }
    }
    expect(wrong == 0u, "lap: standing on the line counts no lap");

    // Crossing the line upwards after 10 m only: the distance guard refuses it.
    gamelogic::LapTracker early(46.0f, 0.0f, 3.0f, 100.0f);
    early.reset();
    bool countedEarly = early.update(46.0f, -1.0f, 5.0f, kStep);
    countedEarly = early.update(46.0f, 1.0f, 10.0f, kStep) || countedEarly;
    expect(!countedEarly, "lap: crossing the line after 10 m counts no lap");
}

void checkAimSettings()
{
    gamelogic::AimSettings settings;
    expect(near(settings.sensitivity, 0.0022f), "aim settings: default sensitivity");
    settings.sensitivity = 9.0f;
    settings.sensitivity = gamelogic::clampAimSensitivity(settings.sensitivity);
    expect(near(settings.sensitivity, gamelogic::kAimSensitivityMax),
           "aim settings: sensitivity is clamped at the top");
    settings.sensitivity = gamelogic::clampAimSensitivity(0.0f);
    expect(near(settings.sensitivity, gamelogic::kAimSensitivityMin),
           "aim settings: sensitivity is clamped at the bottom");
    expect(settings.performanceMode == 1u, "aim settings: default mode is balanced");
    const gamelogic::AimPerfProfile quality = gamelogic::aimPerfProfile(0u);
    const gamelogic::AimPerfProfile balanced = gamelogic::aimPerfProfile(1u);
    const gamelogic::AimPerfProfile performance = gamelogic::aimPerfProfile(2u);
    const gamelogic::AimPerfProfile turbo = gamelogic::aimPerfProfile(3u);
    expect(quality.shadowQuality > balanced.shadowQuality &&
               balanced.shadowQuality > performance.shadowQuality &&
               performance.shadowQuality > turbo.shadowQuality &&
               quality.shadowResolution > balanced.shadowResolution &&
               balanced.shadowResolution > performance.shadowResolution,
           "aim settings: performance modes lower shadows step by step");
    expect(quality.bloomQuality > 0u && quality.ssaoQuality > 0u &&
               balanced.bloomQuality == 0u && balanced.ssaoQuality == 0u &&
               quality.fxaa && balanced.fxaa && !performance.fxaa && !turbo.fxaa,
           "aim settings: quality adds SSAO/bloom, low modes cut FXAA");
    expect(quality.occlusion && balanced.occlusion && !performance.occlusion &&
               !turbo.occlusion,
           "aim settings: performance mode disables occlusion culling");
    bool colorsDiffer = true;
    for (apex::u32 i = 1u; i < gamelogic::kAimColorCount; ++i) {
        const apex::Vec3 a = gamelogic::aimCrosshairColor(i);
        const apex::Vec3 b = gamelogic::aimCrosshairColor(0u);
        colorsDiffer = colorsDiffer && (a.x != b.x || a.y != b.y || a.z != b.z);
        const apex::Vec3 c = gamelogic::aimTargetColor(i);
        const apex::Vec3 d = gamelogic::aimTargetColor(0u);
        colorsDiffer = colorsDiffer && (c.x != d.x || c.y != d.y || c.z != d.z);
    }
    expect(colorsDiffer, "aim settings: every crosshair and target colour is distinct");
    settings.sensitivity = 0.004f;
    settings.performanceMode = 3u;
    settings.crosshairColor = 3u;
    settings.targetColor = 4u;
    settings.reset();
    expect(near(settings.sensitivity, 0.0022f) && settings.performanceMode == 1u &&
               settings.crosshairColor == 0u && settings.targetColor == 0u,
           "aim settings: reset restores the defaults");
}

void checkCrosshair()
{
    const gamelogic::CrosshairLayout layout = gamelogic::crosshairFor(640, 360);
    expect(layout.count == 5u, "crosshair: four arms and a centre dot");
    bool center = false;
    bool arm = false;
    bool gap = false;
    for (apex::u32 i = 0; i < layout.count; ++i) {
        const gamelogic::PixelRect &rect = layout.rects[i];
        center = center || gamelogic::pixelRectContains(rect, 320, 180);
        arm = arm || gamelogic::pixelRectContains(rect, 308, 180);
        gap = gap || gamelogic::pixelRectContains(rect, 317, 180);
    }
    expect(center, "crosshair: centre dot covers the frame centre");
    expect(arm, "crosshair: left arm reaches 12 px left of centre");
    expect(!gap, "crosshair: gap stays clear between dot and arm");
}

struct PlatformSpan {
    apex::f32 top;
    apex::f32 left;
    apex::f32 right;
    bool reachable;
};

bool allPlatformsReachable(PlatformSpan *platforms, apex::u32 count, apex::f32 jumpSpeed,
                           apex::f32 gravity, apex::f32 moveSpeed)
{
    // Ground at y = 0 spans everything, so the first platform has no gap.
    const PlatformSpan ground{0.0f, -1000.0f, 1000.0f, true};
    for (apex::u32 i = 0; i < count; ++i) {
        platforms[i].reachable = false;
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (apex::u32 i = 0; i < count; ++i) {
            if (platforms[i].reachable) {
                continue;
            }
            PlatformSpan sources[16]{};
            apex::u32 sourceCount = 0;
            sources[sourceCount++] = ground;
            for (apex::u32 j = 0; j < count && sourceCount < 16u; ++j) {
                if (platforms[j].reachable) {
                    sources[sourceCount++] = platforms[j];
                }
            }
            for (apex::u32 s = 0; s < sourceCount; ++s) {
                const apex::f32 rise = platforms[i].top - sources[s].top;
                const apex::f32 gap = std::fmax(0.0f, std::fmax(platforms[i].left - sources[s].right,
                                                               sources[s].left - platforms[i].right));
                if (gamelogic::canReachPlatform(jumpSpeed, gravity, moveSpeed, rise, gap)) {
                    platforms[i].reachable = true;
                    changed = true;
                    break;
                }
            }
        }
    }
    for (apex::u32 i = 0; i < count; ++i) {
        if (!platforms[i].reachable) {
            return false;
        }
    }
    return true;
}

void checkJumpLayouts()
{
    // Platformer: jump 16.5, gravity 34, run 8.5.
    const gamelogic::JumpMetrics platformer = gamelogic::jumpMetrics(16.5f, 34.0f, 8.5f);
    expect(near(platformer.apex, 4.004f) || std::fabs(platformer.apex - 4.004f) < 0.01f,
           "jump: Platformer apex is about 4.0 m");
    expect(platformer.range > 8.0f, "jump: Platformer flat range is over 8 m");
    PlatformSpan platformerPlatforms[] = {
        {2.85f, 7.0f, 13.0f, false},  {4.35f, 15.5f, 20.5f, false},
        {2.35f, 25.0f, 29.0f, false}, {5.35f, 32.0f, 38.0f, false},
        {3.35f, 43.5f, 48.5f, false}, {5.85f, 54.0f, 60.0f, false},
        {2.85f, 65.5f, 70.5f, false}, {4.85f, 73.0f, 79.0f, false},
    };
    expect(allPlatformsReachable(platformerPlatforms, 8u, 16.5f, 34.0f, 8.5f),
           "jump: Platformer reaches all eight platforms with margin");
    expect(!gamelogic::canReachPlatform(12.5f, 34.0f, 8.5f, 2.85f, 0.0f),
           "jump: the old Platformer jump could not reach the first platform");

    // Template 2D: jump 17, gravity 30, run 7.5, four platforms.
    const gamelogic::JumpMetrics template2d = gamelogic::jumpMetrics(17.0f, 30.0f, 7.5f);
    expect(std::fabs(template2d.apex - 4.817f) < 0.01f,
           "jump: template 2D apex is about 4.8 m");
    PlatformSpan templatePlatforms[] = {
        {2.25f, -5.5f, -2.5f, false},
        {3.85f, 2.0f, 5.0f, false},
        {2.65f, 7.25f, 10.75f, false},
        {4.45f, -11.5f, -8.5f, false},
    };
    expect(allPlatformsReachable(templatePlatforms, 4u, 17.0f, 30.0f, 7.5f),
           "jump: template 2D reaches all four platforms with margin");
    expect(!gamelogic::canReachPlatform(11.0f, 28.0f, 7.5f, 2.25f, 0.0f),
           "jump: the old template jump could not reach the first platform");
}

void checkDriveCollisions()
{
    apex::physics::PhysicsWorld world;
    apex::physics::PhysicsConfig config;
    config.gravity = apex::Vec3(0.0f, 0.0f, 0.0f);
    expect(world.init(config), "car: physics world init");
    auto addBox = [&](apex::Vec3 half, apex::Vec3 position, apex::u32 layer) {
        apex::physics::BodyDesc desc;
        desc.type = apex::physics::BodyType::Static;
        desc.shape = apex::physics::Shape::box(half);
        desc.position = position;
        desc.layer = layer;
        (void)world.addBody(desc);
    };
    // Crate in front of the car (layer 2) and a wall on the right along Z.
    addBox(apex::Vec3(0.6f, 0.6f, 0.6f), apex::Vec3(0.0f, 0.6f, 4.0f), 2u);
    addBox(apex::Vec3(0.6f, 0.6f, 10.0f), apex::Vec3(2.0f, 0.6f, 0.0f), 2u);
    // A ground box on layer 1 must never block the car.
    addBox(apex::Vec3(200.0f, 0.5f, 200.0f), apex::Vec3(0.0f, -0.5f, 0.0f), 1u);

    // Head-on: the proposed step would cross the crate; the car stays before
    // it and stops.
    const gamelogic::CarMoveResult front =
        gamelogic::moveCarWithCollisions(world, 0.0f, 0.5f, 0.0f, 0.0f, 10.0f, 0.5f, 0x2u);
    expect(front.collided, "car: crate contact is reported");
    expect(near(front.z, 0.0f), "car: crate blocks the forward move, no traversal");
    expect(near(front.speed, 0.0f), "car: a full block stops the car");

    // Oblique hit on the wall: X is blocked, Z stays free (slide) and speed
    // drops to 45 %.
    const gamelogic::CarMoveResult slide = gamelogic::moveCarWithCollisions(
        world, -4.0f, 0.5f, 0.0f, apex::kPi * 0.25f, 10.0f, 0.5f, 0x2u);
    expect(slide.collided, "car: wall contact is reported");
    expect(near(slide.x, -4.0f), "car: wall blocks the lateral move");
    expect(slide.z > 3.0f, "car: the car slides along the wall on the free axis");
    expect(near(slide.speed, 4.5f), "car: contact cuts speed to 45 %");

    // Open ground: the car keeps its speed and moves the full step.
    const gamelogic::CarMoveResult freeMove =
        gamelogic::moveCarWithCollisions(world, 20.0f, 0.5f, -20.0f, 0.0f, 10.0f, 0.1f, 0x2u);
    expect(!freeMove.collided && near(freeMove.speed, 10.0f), "car: free move keeps speed");
    expect(near(freeMove.z, -19.0f), "car: free move covers speed * dt");

    // Layer filter: a box on layer 1 is not an obstacle.
    apex::physics::PhysicsWorld groundOnly;
    (void)groundOnly.init(config);
    {
        apex::physics::BodyDesc desc;
        desc.type = apex::physics::BodyType::Static;
        desc.shape = apex::physics::Shape::box(apex::Vec3(0.6f, 0.6f, 0.6f));
        desc.position = apex::Vec3(0.0f, 0.6f, 1.0f);
        desc.layer = 1u;
        (void)groundOnly.addBody(desc);
    }
    const gamelogic::CarMoveResult ignored = gamelogic::moveCarWithCollisions(
        groundOnly, 0.0f, 0.5f, 0.0f, 0.0f, 10.0f, 0.2f, 0x2u);
    expect(!ignored.collided && near(ignored.z, 2.0f),
           "car: layer 1 bodies do not block the car");
}

} // namespace

int main()
{
    checkJumpBuffer();
    checkCoyote();
    checkHeldSpace();
    checkLook();
    checkAim();
    checkAimSettings();
    checkLaps();
    checkCrosshair();
    checkJumpLayouts();
    checkDriveCollisions();

    if (failures == 0) {
        std::printf("ApexGameCheck: all rules ok\n");
        return 0;
    }
    std::printf("ApexGameCheck: %d rule(s) failed\n", failures);
    return 1;
}
