#pragma once

// Keyframe clips: translation, rotation and scale tracks with linear, step and
// cubic-spline interpolation, plus named events on the timeline.

#include <vector>

#include "animation/skeleton.h"

namespace apex::animation {

enum class TrackPath : u32 {
    Translation = 0,
    Rotation = 1,
    Scale = 2,
};

enum class Interpolation : u32 {
    Linear = 0,
    Step = 1,
    CubicSpline = 2,
};

struct ClipEvent {
    f32 time = 0.0f;
    char name[32]{};
};

struct Track {
    u32 joint = 0;
    TrackPath path = TrackPath::Translation;
    Interpolation interpolation = Interpolation::Linear;
    std::vector<f32> times;
    std::vector<f32> values; // components per key, 3x for cubic spline
};

struct AnimationClip {
    char name[64]{};
    f32 duration = 0.0f;
    bool loop = true;
    std::vector<Track> tracks;
    std::vector<ClipEvent> events;

    void addEvent(f32 time, const char *name) noexcept;
};

[[nodiscard]] Vec3 sampleVec3Track(const Track &track, f32 time, Vec3 fallback) noexcept;
[[nodiscard]] Quat sampleQuatTrack(const Track &track, f32 time, Quat fallback) noexcept;
void sampleClip(const AnimationClip &clip, const Skeleton &skeleton, f32 time,
                Pose &out) noexcept;
// Loop flag override for per-entity playback settings.
void sampleClip(const AnimationClip &clip, const Skeleton &skeleton, f32 time, bool loop,
                Pose &out) noexcept;
void collectClipEvents(const AnimationClip &clip, f32 prevTime, f32 newTime, bool loop,
                       std::vector<ClipEvent> &out) noexcept;

} // namespace apex::animation
