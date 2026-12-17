#include "net/snapshot.h"

#include "core/math.h"
#include <cmath>

namespace apex::net {

namespace {

bool finiteVec3(const Vec3 &v) noexcept
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

Vec3 lerpVec3(const Vec3 &a, const Vec3 &b, f32 t) noexcept
{
    return Vec3(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t);
}

// Euler angles: take the shortest arc so a yaw crossing +-pi turns the short
// way instead of spinning the whole model.
f32 lerpAngle(f32 a, f32 b, f32 t) noexcept
{
    f32 delta = std::fmod(b - a + kPi, 2.0f * kPi);
    if (delta < 0.0f) {
        delta += 2.0f * kPi;
    }
    delta -= kPi;
    return a + delta * t;
}

Vec3 lerpAngles(const Vec3 &a, const Vec3 &b, f32 t) noexcept
{
    return Vec3(lerpAngle(a.x, b.x, t), lerpAngle(a.y, b.y, t), lerpAngle(a.z, b.z, t));
}

} // namespace

void SnapshotInterpolator::reset() noexcept
{
    previous_ = Slot{};
    latest_ = Slot{};
    scratch_ = Slot{};
}

bool SnapshotInterpolator::ingest(const u8 *data, u32 size) noexcept
{
    scratch_ = Slot{};
    u32 tick = 0u;
    u32 count = 0u;
    if (!World::parseState(data, size, tick, scratch_.entities, kMaxSnapshotEntities, count)) {
        return false;
    }
    if (latest_.valid && tick <= latest_.tick) {
        return false;
    }
    scratch_.valid = true;
    scratch_.tick = tick;
    scratch_.count = count;
    if (latest_.valid) {
        previous_ = latest_;
    }
    latest_ = scratch_;
    return true;
}

bool SnapshotInterpolator::apply(f32 renderTick, World &out) const noexcept
{
    if (!latest_.valid || !std::isfinite(renderTick)) {
        return false;
    }
    f32 alpha = 1.0f;
    if (previous_.valid && latest_.tick > previous_.tick) {
        const f32 denominator = static_cast<f32>(latest_.tick - previous_.tick);
        alpha = (renderTick - static_cast<f32>(previous_.tick)) / denominator;
        if (!std::isfinite(alpha)) {
            alpha = 1.0f;
        }
        alpha = clampf(alpha, 0.0f, 1.0f);
    }
    WorldEntityState outStates[kMaxSnapshotEntities]{};
    for (u32 i = 0; i < latest_.count; ++i) {
        const WorldEntityState &current = latest_.entities[i];
        outStates[i] = current;
        if (!previous_.valid) {
            continue;
        }
        for (u32 j = 0; j < previous_.count; ++j) {
            const WorldEntityState &old = previous_.entities[j];
            if (old.slot != current.slot || old.generation != current.generation) {
                continue;
            }
            outStates[i].position = lerpVec3(old.position, current.position, alpha);
            outStates[i].rotation = lerpAngles(old.rotation, current.rotation, alpha);
            if (old.animationClip == current.animationClip) {
                outStates[i].animationTime =
                    old.animationTime + (current.animationTime - old.animationTime) * alpha;
            } else {
                outStates[i].animationTime = current.animationTime;
            }
            break;
        }
    }
    return out.applyState(outStates, latest_.count);
}

void ClientPrediction::reset() noexcept
{
    predicted_ = WorldEntityState{};
    pendingCount_ = 0u;
    nextTick_ = 1u;
    valid_ = false;
}

bool ClientPrediction::initialize(const WorldEntityState &state) noexcept
{
    if (state.generation == 0u || state.slot >= World::kMaxEntities ||
        !finiteVec3(state.position) || !finiteVec3(state.rotation) ||
        !std::isfinite(state.animationTime)) {
        return false;
    }
    predicted_ = state;
    predicted_.animationTime = (state.animationTime >= 0.0f) ? state.animationTime : 0.0f;
    pendingCount_ = 0u;
    nextTick_ = 1u;
    valid_ = true;
    return true;
}

bool ClientPrediction::pushInput(Vec3 input, f32 dt, f32 speed) noexcept
{
    if (!valid_ || !finiteVec3(input) || !std::isfinite(dt) || !std::isfinite(speed) ||
        dt <= 0.0f || speed < 0.0f) {
        return false;
    }
    const f32 clampedDt = dt > 0.25f ? 0.25f : dt;
    const f32 clampedSpeed = speed > 100.0f ? 100.0f : speed;
    const Vec3 clampedInput(clampf(input.x, -1.0f, 1.0f), clampf(input.y, -1.0f, 1.0f),
                            clampf(input.z, -1.0f, 1.0f));
    const Vec3 delta = clampedInput * (clampedSpeed * clampedDt);
    if (!finiteVec3(delta)) {
        return false;
    }
    if (pendingCount_ >= kMaxPendingInputs) {
        for (u32 i = 1u; i < pendingCount_; ++i) {
            pending_[i - 1u] = pending_[i];
        }
        --pendingCount_;
    }
    pending_[pendingCount_].tick = nextTick_;
    pending_[pendingCount_].delta = delta;
    ++pendingCount_;
    ++nextTick_;
    predicted_.position = predicted_.position + delta;
    if (!finiteVec3(predicted_.position)) {
        predicted_.position = Vec3(0.0f, 0.0f, 0.0f);
        return false;
    }
    return true;
}

bool ClientPrediction::reconcile(u32 authoritativeTick,
                                 const WorldEntityState &serverState) noexcept
{
    if (!valid_ || serverState.slot != predicted_.slot ||
        serverState.generation != predicted_.generation ||
        !finiteVec3(serverState.position) || !finiteVec3(serverState.rotation) ||
        !std::isfinite(serverState.animationTime)) {
        return false;
    }
    predicted_ = serverState;
    predicted_.animationTime = (serverState.animationTime >= 0.0f) ? serverState.animationTime : 0.0f;
    u32 kept = 0u;
    for (u32 i = 0; i < pendingCount_; ++i) {
        if (pending_[i].tick <= authoritativeTick) {
            continue;
        }
        pending_[kept++] = pending_[i];
    }
    pendingCount_ = kept;
    for (u32 i = 0; i < pendingCount_; ++i) {
        predicted_.position = predicted_.position + pending_[i].delta;
    }
    if (!finiteVec3(predicted_.position)) {
        predicted_.position = serverState.position;
        pendingCount_ = 0u;
        return false;
    }
    if (nextTick_ <= authoritativeTick) {
        nextTick_ = authoritativeTick + 1u;
    }
    return true;
}

bool ClientPrediction::applyTo(World &world) const noexcept
{
    if (!valid_ || !world.isAlive(predicted_.slot)) {
        return false;
    }
    const Entity entity = world.entityAt(predicted_.slot);
    if (!entity.valid() || entity.generation != predicted_.generation) {
        return false;
    }
    world.setLocalPosition(entity, predicted_.position);
    world.setLocalRotation(entity, quatFromEulerYXZ(predicted_.rotation));
    world.setSimpleAnimation(entity, predicted_.animationClip, predicted_.animationTime);
    return true;
}

} // namespace apex::net
