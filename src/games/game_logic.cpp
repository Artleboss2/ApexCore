#include "games/game_logic.h"

#include <cmath>

namespace gamelogic {

void JumpAids::reset() noexcept
{
    coyoteTimer = 0.0f;
    bufferTimer = 0.0f;
    wasDown = false;
}

bool JumpAids::update(bool spaceDown, bool onGround, apex::f32 dt) noexcept
{
    // Only a fresh press fills the buffer: holding Space does not jump again on
    // landing.
    if (spaceDown && !wasDown) {
        bufferTimer = bufferSeconds;
    } else if (bufferTimer > 0.0f) {
        bufferTimer = apex::clampf(bufferTimer - dt, 0.0f, bufferSeconds);
    }
    wasDown = spaceDown;

    coyoteTimer = onGround ? coyoteSeconds
                           : apex::clampf(coyoteTimer - dt, 0.0f, coyoteSeconds);

    if (bufferTimer > 0.0f && coyoteTimer > 0.0f) {
        bufferTimer = 0.0f;
        coyoteTimer = 0.0f;
        return true;
    }
    return false;
}

void Look::reset() noexcept
{
    yaw = 0.0f;
    pitch = 0.0f;
}

void Look::move(apex::f32 deltaX, apex::f32 deltaY, apex::f32 sensitivity) noexcept
{
    yaw += deltaX * sensitivity;
    pitch = apex::clampf(pitch - deltaY * sensitivity, -pitchLimit, pitchLimit);
}

apex::f32 reactionSeconds(apex::f32 now, apex::f32 appeared) noexcept
{
    const apex::f32 reaction = now - appeared;
    return reaction > 0.0f ? reaction : 0.0f;
}

void AimStats::resetSession() noexcept
{
    streak = 0;
    lastReaction = 0.0f;
}

void AimStats::registerHit(apex::f32 reaction) noexcept
{
    lastReaction = reaction > 0.0f ? reaction : 0.0f;
    if (bestReaction <= 0.0f || lastReaction < bestReaction) {
        bestReaction = lastReaction;
    }
    ++streak;
    if (streak > bestStreak) {
        bestStreak = streak;
    }
}

void AimStats::registerMiss() noexcept
{
    streak = 0;
    lastReaction = 0.0f;
}

LapTracker::LapTracker(apex::f32 startXIn, apex::f32 startZIn, apex::f32 lineRadiusIn,
                       apex::f32 minLapDistanceIn) noexcept
    : startX(startXIn), startZ(startZIn), lineRadius(lineRadiusIn),
      minLapDistance(minLapDistanceIn)
{
}

void LapTracker::reset() noexcept
{
    lap = 0;
    lapTime = 0.0f;
    lastLap = 0.0f;
    lapDistance = 0.0f;
    prevZ = startZ;
}

bool LapTracker::update(apex::f32 x, apex::f32 z, apex::f32 distance,
                        apex::f32 dt) noexcept
{
    lapTime += dt;

    const bool crossed = prevZ < startZ && z >= startZ &&
                         std::fabs(x - startX) < lineRadius;
    prevZ = z;

    if (!crossed || distance - lapDistance < minLapDistance) {
        return false;
    }

    ++lap;
    lastLap = lapTime;
    if (bestLap <= 0.0f || lastLap < bestLap) {
        bestLap = lastLap;
    }
    lapDistance = distance;
    lapTime = 0.0f;
    return true;
}

} // namespace gamelogic
