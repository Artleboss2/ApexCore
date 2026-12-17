#pragma once

#include "core/world.h"
#include "net/packet.h"

namespace apex::net {

// Bounded two-snapshot interpolation buffer. Snapshots are serialized world
// states (see World::serializeState). Out-of-order snapshots older than the
// latest tick are rejected, never applied backwards.
class SnapshotInterpolator {
public:
    void reset() noexcept;
    [[nodiscard]] bool ingest(const u8 *data, u32 size) noexcept;
    [[nodiscard]] bool hasSnapshot() const noexcept { return latest_.valid; }
    [[nodiscard]] bool hasPrevious() const noexcept { return previous_.valid; }
    [[nodiscard]] u32 latestTick() const noexcept { return latest_.tick; }
    [[nodiscard]] u32 previousTick() const noexcept { return previous_.tick; }
    [[nodiscard]] u32 entityCount() const noexcept { return latest_.count; }
    // Applies the state at renderTick, interpolating between previous and
    // latest. Positions, rotations and simple animation times are interpolated
    // for entities present in both snapshots with the same slot/generation.
    bool apply(f32 renderTick, World &out) const noexcept;

private:
    struct Slot {
        bool valid = false;
        u32 tick = 0u;
        u32 count = 0u;
        WorldEntityState entities[kMaxSnapshotEntities]{};
    };
    Slot previous_{};
    Slot latest_{};
    Slot scratch_{};
};

inline constexpr u32 kMaxPendingInputs = 64u;
inline constexpr f32 kPredictionSpeed = 4.0f;

// Minimal client-side prediction: applies local inputs immediately, keeps a
// bounded list of unacknowledged inputs and replays them on reconciliation.
class ClientPrediction {
public:
    void reset() noexcept;
    bool initialize(const WorldEntityState &state) noexcept;
    bool pushInput(Vec3 input, f32 dt, f32 speed = kPredictionSpeed) noexcept;
    bool reconcile(u32 authoritativeTick, const WorldEntityState &serverState) noexcept;
    bool applyTo(World &world) const noexcept;
    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] const WorldEntityState &state() const noexcept { return predicted_; }
    [[nodiscard]] u32 pendingCount() const noexcept { return pendingCount_; }
    [[nodiscard]] u32 nextInputTick() const noexcept { return nextTick_; }

private:
    struct PendingInput {
        u32 tick = 0u;
        Vec3 delta{0.0f, 0.0f, 0.0f};
    };
    WorldEntityState predicted_{};
    PendingInput pending_[kMaxPendingInputs]{};
    u32 pendingCount_ = 0u;
    u32 nextTick_ = 1u;
    bool valid_ = false;
};

} // namespace apex::net
