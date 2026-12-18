#include "games/game_logic.h"

#include <cmath>
#include <vector>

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
    yaw -= deltaX * sensitivity;
    pitch = apex::clampf(pitch - deltaY * sensitivity, -pitchLimit, pitchLimit);
}

ViewBasis viewBasis(apex::f32 yaw, apex::f32 pitch) noexcept
{
    const apex::f32 cp = std::cos(pitch);
    const apex::f32 sp = std::sin(pitch);
    const apex::f32 cy = std::cos(yaw);
    const apex::f32 sy = std::sin(yaw);

    ViewBasis basis;
    basis.forward = apex::Vec3(-sy * cp, sp, -cy * cp);
    basis.right = apex::Vec3(cy, 0.0f, -sy);
    basis.up = apex::normalize(apex::cross(basis.right, basis.forward));
    return basis;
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

CrosshairLayout crosshairFor(apex::i32 width, apex::i32 height) noexcept
{
    constexpr apex::i32 kArm = 8;
    constexpr apex::i32 kGap = 4;
    constexpr apex::i32 kThickness = 2;
    const apex::i32 cx = width / 2;
    const apex::i32 cy = height / 2;
    CrosshairLayout layout;
    layout.count = 5u;
    layout.rects[0] = PixelRect{cx - kGap - kArm, cy - kThickness / 2, kArm, kThickness};
    layout.rects[1] = PixelRect{cx + kGap, cy - kThickness / 2, kArm, kThickness};
    layout.rects[2] = PixelRect{cx - kThickness / 2, cy - kGap - kArm, kThickness, kArm};
    layout.rects[3] = PixelRect{cx - kThickness / 2, cy + kGap, kThickness, kArm};
    layout.rects[4] = PixelRect{cx - kThickness / 2, cy - kThickness / 2, kThickness,
                                kThickness};
    return layout;
}

bool pixelRectContains(const PixelRect &rect, apex::i32 x, apex::i32 y) noexcept
{
    return x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h;
}

JumpMetrics jumpMetrics(apex::f32 jumpSpeed, apex::f32 gravity,
                        apex::f32 moveSpeed) noexcept
{
    JumpMetrics metrics;
    if (gravity <= 0.0f || jumpSpeed <= 0.0f) {
        return metrics;
    }
    metrics.apex = jumpSpeed * jumpSpeed / (2.0f * gravity);
    metrics.airTime = 2.0f * jumpSpeed / gravity;
    metrics.range = moveSpeed * metrics.airTime;
    return metrics;
}

bool canReachPlatform(apex::f32 jumpSpeed, apex::f32 gravity, apex::f32 moveSpeed,
                      apex::f32 rise, apex::f32 gap, apex::f32 margin) noexcept
{
    const JumpMetrics metrics = jumpMetrics(jumpSpeed, gravity, moveSpeed);
    const apex::f32 neededRise = rise > 0.0f ? rise : 0.0f;
    const apex::f32 neededGap = gap > 0.0f ? gap : 0.0f;
    return metrics.apex >= neededRise + margin && metrics.range >= neededGap + margin;
}

CarMoveResult moveCarWithCollisions(apex::physics::PhysicsWorld &world, apex::f32 x,
                                    apex::f32 y, apex::f32 z, apex::f32 heading,
                                    apex::f32 speed, apex::f32 dt,
                                    apex::u32 layerMask) noexcept
{
    CarMoveResult result;
    result.x = x;
    result.z = z;
    result.speed = speed;
    result.collided = false;
    const apex::Vec3 half(0.9f, 0.5f, 2.0f);
    const apex::Quat rotation = apex::quatFromAxisAngle(apex::Vec3(0.0f, 1.0f, 0.0f), heading);
    std::vector<apex::physics::BodyId> hits;
    auto blocked = [&](apex::f32 px, apex::f32 pz) {
        hits.clear();
        (void)world.overlapBox(apex::Vec3(px, y, pz), half, rotation, hits, layerMask, false);
        return !hits.empty();
    };
    const apex::f32 stepX = std::sin(heading) * speed * dt;
    const apex::f32 stepZ = std::cos(heading) * speed * dt;
    apex::f32 nextX = x;
    apex::f32 nextZ = z;
    if (stepX != 0.0f) {
        if (!blocked(nextX + stepX, nextZ)) {
            nextX += stepX;
        } else {
            result.collided = true;
        }
    }
    if (stepZ != 0.0f) {
        if (!blocked(nextX, nextZ + stepZ)) {
            nextZ += stepZ;
        } else {
            result.collided = true;
        }
    }
    if (result.collided) {
        if (nextX == x && nextZ == z) {
            result.speed = 0.0f;
        } else {
            result.speed = speed * 0.45f;
        }
    }
    result.x = nextX;
    result.z = nextZ;
    return result;
}

void AimSettings::reset() noexcept
{
    *this = AimSettings{};
}

 apex::f32 clampAimSensitivity(apex::f32 sensitivity) noexcept
{
    return apex::clampf(sensitivity, kAimSensitivityMin, kAimSensitivityMax);
}

  AimPerfProfile aimPerfProfile(apex::u32 mode) noexcept
{
    // Quality, Equilibre, Performance, Turbo: same six targets, less render work
    // each step down.
    static constexpr AimPerfProfile kProfiles[kAimPerfModeCount] = {
        {3u, 1024u, 2u, 2u, true, true},
        {2u, 512u, 0u, 0u, true, true},
        {1u, 256u, 0u, 0u, false, false},
        {0u, 256u, 0u, 0u, false, false},
    };
    return kProfiles[mode % kAimPerfModeCount];
}

 apex::Vec3 aimCrosshairColor(apex::u32 index) noexcept
{
    switch (index % kAimColorCount) {
    case 1u:
        return apex::Vec3(0.30f, 0.96f, 0.36f); // vert
    case 2u:
        return apex::Vec3(0.26f, 0.86f, 1.00f); // cyan
    case 3u:
        return apex::Vec3(1.00f, 0.86f, 0.22f); // jaune
    case 4u:
        return apex::Vec3(1.00f, 0.38f, 0.78f); // rose
    default:
        return apex::Vec3(0.96f, 0.98f, 1.00f); // blanc
    }
}

 apex::Vec3 aimTargetColor(apex::u32 index) noexcept
{
    switch (index % kAimColorCount) {
    case 1u:
        return apex::Vec3(1.00f, 0.56f, 0.14f); // orange
    case 2u:
        return apex::Vec3(0.22f, 0.54f, 1.00f); // bleu
    case 3u:
        return apex::Vec3(0.28f, 0.82f, 0.36f); // vert
    case 4u:
        return apex::Vec3(0.68f, 0.36f, 0.96f); // violet
    default:
        return apex::Vec3(0.88f, 0.16f, 0.13f); // rouge
    }
}

} // namespace gamelogic
