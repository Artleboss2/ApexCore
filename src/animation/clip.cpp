#include "animation/clip.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace apex::animation {

namespace {

u32 trackComponents(const Track &track) noexcept
{
    return track.path == TrackPath::Rotation ? 4u : 3u;
}

bool findInterval(const Track &track, f32 time, usize &key, f32 &t) noexcept
{
    const usize count = track.times.size();
    if (count == 0) {
        return false;
    }
    if (count == 1 || time <= track.times[0]) {
        key = 0;
        t = 0.0f;
        return true;
    }
    if (time >= track.times[count - 1u]) {
        key = count - 1u;
        t = 0.0f;
        return true;
    }
    usize low = 0;
    usize high = count - 1u;
    while (low + 1u < high) {
        const usize mid = (low + high) / 2u;
        if (track.times[mid] <= time) {
            low = mid;
        } else {
            high = mid;
        }
    }
    key = low;
    const f32 span = track.times[low + 1u] - track.times[low];
    t = span > 1e-8f ? (time - track.times[low]) / span : 0.0f;
    return true;
}

f32 cubicValue(const Track &track, usize key, f32 t, u32 component) noexcept
{
    const u32 comps = trackComponents(track);
    const usize base = key * 3u * comps;
    const usize next = (key + 1u) * 3u * comps;
    const f32 v0 = track.values[base + comps + component];
    const f32 b0 = track.values[base + 2u * comps + component];
    const f32 v1 = track.values[next + comps + component];
    const f32 a1 = track.values[next + component];
    const f32 dt = track.times[key + 1u] - track.times[key];
    const f32 t2 = t * t;
    const f32 t3 = t2 * t;
    const f32 h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
    const f32 h10 = t3 - 2.0f * t2 + t;
    const f32 h01 = -2.0f * t3 + 3.0f * t2;
    const f32 h11 = t3 - t2;
    return h00 * v0 + h10 * dt * b0 + h01 * v1 + h11 * dt * a1;
}

} // namespace

void AnimationClip::addEvent(f32 time, const char *name) noexcept
{
    ClipEvent event;
    event.time = time;
    std::snprintf(event.name, sizeof(event.name), "%s", name != nullptr ? name : "");
    events.push_back(event);
}

Vec3 sampleVec3Track(const Track &track, f32 time, Vec3 fallback) noexcept
{
    if (track.times.empty() || track.values.size() < track.times.size() * 3u ||
        (track.interpolation == Interpolation::CubicSpline &&
         track.values.size() < track.times.size() * 9u)) {
        return fallback;
    }
    const usize count = track.times.size();
    const usize key = [&]() noexcept {
        usize k = 0;
        f32 t = 0.0f;
        (void)findInterval(track, time, k, t);
        return k;
    }();
    if (count == 1) {
        return Vec3(track.values[0], track.values[1], track.values[2]);
    }
    if (time <= track.times[0]) {
        const usize base = track.interpolation == Interpolation::CubicSpline ? 3u : 0u;
        return Vec3(track.values[base], track.values[base + 1u], track.values[base + 2u]);
    }
    if (time >= track.times[count - 1u]) {
        const usize last = count - 1u;
        const usize base = last * (track.interpolation == Interpolation::CubicSpline ? 9u : 3u) +
                           (track.interpolation == Interpolation::CubicSpline ? 3u : 0u);
        return Vec3(track.values[base], track.values[base + 1u], track.values[base + 2u]);
    }
    usize k = key;
    f32 t = 0.0f;
    (void)findInterval(track, time, k, t);
    const usize base = k * 3u;
    const usize next = (k + 1u) * 3u;
    if (track.interpolation == Interpolation::Step) {
        return Vec3(track.values[base], track.values[base + 1u], track.values[base + 2u]);
    }
    if (track.interpolation == Interpolation::CubicSpline) {
        return Vec3(cubicValue(track, k, t, 0u), cubicValue(track, k, t, 1u),
                    cubicValue(track, k, t, 2u));
    }
    const Vec3 v0(track.values[base], track.values[base + 1u], track.values[base + 2u]);
    const Vec3 v1(track.values[next], track.values[next + 1u], track.values[next + 2u]);
    return lerp(v0, v1, t);
}

Quat sampleQuatTrack(const Track &track, f32 time, Quat fallback) noexcept
{
    if (track.times.empty() || track.values.size() < track.times.size() * 4u ||
        (track.interpolation == Interpolation::CubicSpline &&
         track.values.size() < track.times.size() * 12u)) {
        return fallback;
    }
    const usize count = track.times.size();
    if (count == 1) {
        return quatNormalize(Quat(track.values[0], track.values[1], track.values[2],
                                  track.values[3]));
    }
    if (time <= track.times[0]) {
        const usize base = track.interpolation == Interpolation::CubicSpline ? 4u : 0u;
        return quatNormalize(Quat(track.values[base], track.values[base + 1u],
                                  track.values[base + 2u], track.values[base + 3u]));
    }
    if (time >= track.times[count - 1u]) {
        const usize last = count - 1u;
        const usize base = last * (track.interpolation == Interpolation::CubicSpline ? 12u : 4u) +
                           (track.interpolation == Interpolation::CubicSpline ? 4u : 0u);
        return quatNormalize(Quat(track.values[base], track.values[base + 1u],
                                  track.values[base + 2u], track.values[base + 3u]));
    }
    usize k = 0;
    f32 t = 0.0f;
    (void)findInterval(track, time, k, t);
    const usize base = k * 4u;
    const usize next = (k + 1u) * 4u;
    if (track.interpolation == Interpolation::Step) {
        return quatNormalize(Quat(track.values[base], track.values[base + 1u],
                                  track.values[base + 2u], track.values[base + 3u]));
    }
    if (track.interpolation == Interpolation::CubicSpline) {
        return quatNormalize(Quat(cubicValue(track, k, t, 0u), cubicValue(track, k, t, 1u),
                                  cubicValue(track, k, t, 2u), cubicValue(track, k, t, 3u)));
    }
    const Quat q0(track.values[base], track.values[base + 1u], track.values[base + 2u],
                  track.values[base + 3u]);
    const Quat q1(track.values[next], track.values[next + 1u], track.values[next + 2u],
                  track.values[next + 3u]);
    return slerpQuat(q0, q1, t);
}

void sampleClip(const AnimationClip &clip, const Skeleton &skeleton, f32 time, bool loop,
                Pose &out) noexcept
{
    // Fill the caller's pose in place: once the runtime reserved jointCount
    // entries, sampling never allocates.
    out.joints.resize(skeleton.joints.size());
    for (usize i = 0; i < skeleton.joints.size(); ++i) {
        const Joint &joint = skeleton.joints[i];
        JointTransform &dst = out.joints[i];
        dst.translation = joint.bindTranslation;
        dst.rotation = joint.bindRotation;
        dst.scale = joint.bindScale;
    }
    if (clip.duration <= 0.0f) {
        return;
    }
    f32 sampleTime = time;
    if (loop) {
        sampleTime = std::fmod(sampleTime, clip.duration);
        if (sampleTime < 0.0f) {
            sampleTime += clip.duration;
        }
    } else {
        sampleTime = clampf(sampleTime, 0.0f, clip.duration);
    }
    for (const Track &track : clip.tracks) {
        if (track.joint >= out.joints.size()) {
            continue;
        }
        JointTransform &joint = out.joints[track.joint];
        if (track.path == TrackPath::Translation) {
            joint.translation = sampleVec3Track(track, sampleTime, joint.translation);
        } else if (track.path == TrackPath::Rotation) {
            joint.rotation = sampleQuatTrack(track, sampleTime, joint.rotation);
        } else {
            joint.scale = sampleVec3Track(track, sampleTime, joint.scale);
        }
    }
}

void sampleClip(const AnimationClip &clip, const Skeleton &skeleton, f32 time,
                Pose &out) noexcept
{
    sampleClip(clip, skeleton, time, clip.loop, out);
}

void collectClipEvents(const AnimationClip &clip, f32 prevTime, f32 newTime, bool loop,
                       std::vector<ClipEvent> &out) noexcept
{
    if (clip.events.empty()) {
        return;
    }
    const auto emitRange = [&](f32 from, f32 to) {
        for (const ClipEvent &event : clip.events) {
            if (event.time > from && event.time <= to) {
                out.push_back(event);
            }
        }
    };
    if (loop && clip.duration > 0.0f && newTime < prevTime) {
        emitRange(prevTime, clip.duration);
        emitRange(-1.0f, newTime);
    } else {
        emitRange(prevTime, newTime);
    }
}

} // namespace apex::animation
