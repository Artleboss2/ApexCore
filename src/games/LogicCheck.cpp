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
    expect(near(look.yaw, 0.22f), "look: 100 px to the right turns the view by 0.22 rad");

    look.move(0.0f, -100.0f, 0.0022f);
    expect(near(look.pitch, 0.22f), "look: moving the mouse up raises the pitch");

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

} // namespace

int main()
{
    checkJumpBuffer();
    checkCoyote();
    checkHeldSpace();
    checkLook();
    checkAim();
    checkLaps();

    if (failures == 0) {
        std::printf("ApexGameCheck: all rules ok\n");
        return 0;
    }
    std::printf("ApexGameCheck: %d rule(s) failed\n", failures);
    return 1;
}
