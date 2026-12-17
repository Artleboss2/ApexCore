// Headless animation check: keyframe sampling, skeleton and CPU SIMD skinning,
// blending/layers/masks, state machine transitions/events/root motion, glTF
// import, an animated character capture and a 50-character frame-time measure.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

#include "animation/animation.h"
#include "assets/gltf.h"
#include "assets/io.h"

namespace {

using namespace apex;
using namespace apex::animation;

u32 gFailures = 0;
u32 gChecks = 0;

void check(bool condition, const char *name) noexcept
{
    ++gChecks;
    if (!condition) {
        ++gFailures;
        std::printf("FAIL: %s\n", name);
    }
}

bool near(f32 a, f32 b, f32 epsilon = 1e-4f) noexcept
{
    return std::fabs(a - b) <= epsilon;
}

bool nearVec(Vec3 a, Vec3 b, f32 epsilon = 1e-4f) noexcept
{
    return near(a.x, b.x, epsilon) && near(a.y, b.y, epsilon) && near(a.z, b.z, epsilon);
}

template <usize N>
void copyName(char (&dst)[N], const char *src) noexcept
{
    std::snprintf(dst, sizeof(dst), "%s", src != nullptr ? src : "");
}

Skeleton makeTestSkeleton() noexcept
{
    Skeleton skeleton;
    Joint root;
    copyName(root.name, "root");
    root.parent = -1;
    root.bindTranslation = Vec3(0.0f, 0.0f, 0.0f);
    root.inverseBind = Mat4::identity();
    skeleton.joints.push_back(root);

    Joint child;
    copyName(child.name, "child");
    child.parent = 0;
    child.bindTranslation = Vec3(0.0f, 1.0f, 0.0f);
    child.inverseBind = Mat4::translation(Vec3(0.0f, -1.0f, 0.0f));
    skeleton.joints.push_back(child);

    Joint tip;
    copyName(tip.name, "tip");
    tip.parent = 1;
    tip.bindTranslation = Vec3(0.0f, 0.5f, 0.0f);
    tip.inverseBind = Mat4::translation(Vec3(0.0f, -1.5f, 0.0f));
    skeleton.joints.push_back(tip);
    return skeleton;
}

Track makeRotationTrack(u32 joint, const std::vector<f32> &times,
                        const std::vector<Quat> &rotations) noexcept
{
    Track track;
    track.joint = joint;
    track.path = TrackPath::Rotation;
    track.interpolation = Interpolation::Linear;
    track.times = times;
    for (const Quat &q : rotations) {
        track.values.push_back(q.x);
        track.values.push_back(q.y);
        track.values.push_back(q.z);
        track.values.push_back(q.w);
    }
    return track;
}

Track makeTranslationTrack(u32 joint, const std::vector<f32> &times,
                           const std::vector<Vec3> &positions) noexcept
{
    Track track;
    track.joint = joint;
    track.path = TrackPath::Translation;
    track.interpolation = Interpolation::Linear;
    track.times = times;
    for (const Vec3 &p : positions) {
        track.values.push_back(p.x);
        track.values.push_back(p.y);
        track.values.push_back(p.z);
    }
    return track;
}

AnimationClip makeIdleClip() noexcept
{
    AnimationClip clip;
    copyName(clip.name, "idle");
    clip.duration = 1.0f;
    clip.loop = true;
    clip.tracks.push_back(makeRotationTrack(
        1, {0.0f, 0.5f, 1.0f},
        {Quat(0.0f, 0.0f, 0.0f, 1.0f), quatFromAxisAngle(Vec3(0.0f, 0.0f, 1.0f), 0.2f),
         Quat(0.0f, 0.0f, 0.0f, 1.0f)}));
    clip.addEvent(0.5f, "step");
    return clip;
}

AnimationClip makeWalkClip() noexcept
{
    AnimationClip clip;
    copyName(clip.name, "walk");
    clip.duration = 1.0f;
    clip.loop = true;
    clip.tracks.push_back(makeTranslationTrack(0, {0.0f, 1.0f},
                                               {Vec3(0.0f, 0.0f, 0.0f), Vec3(2.0f, 0.0f, 0.0f)}));
    clip.tracks.push_back(makeRotationTrack(
        1, {0.0f, 0.5f, 1.0f},
        {Quat(0.0f, 0.0f, 0.0f, 1.0f), quatFromAxisAngle(Vec3(0.0f, 0.0f, 1.0f), 0.4f),
         Quat(0.0f, 0.0f, 0.0f, 1.0f)}));
    clip.addEvent(0.25f, "foot");
    return clip;
}

AnimationClip makeRunClip() noexcept
{
    AnimationClip clip;
    copyName(clip.name, "run");
    clip.duration = 1.0f;
    clip.loop = true;
    clip.tracks.push_back(makeTranslationTrack(0, {0.0f, 1.0f},
                                               {Vec3(0.0f, 0.0f, 0.0f), Vec3(4.0f, 0.0f, 0.0f)}));
    clip.tracks.push_back(makeRotationTrack(
        1, {0.0f, 0.5f, 1.0f},
        {Quat(0.0f, 0.0f, 0.0f, 1.0f), quatFromAxisAngle(Vec3(0.0f, 0.0f, 1.0f), 0.8f),
         Quat(0.0f, 0.0f, 0.0f, 1.0f)}));
    clip.addEvent(0.25f, "foot");
    return clip;
}

void testClipSampling() noexcept
{
    Track linear = makeTranslationTrack(0, {0.0f, 1.0f},
                                        {Vec3(0.0f, 0.0f, 0.0f), Vec3(2.0f, 0.0f, 0.0f)});
    check(nearVec(sampleVec3Track(linear, 0.5f, Vec3(0.0f)), Vec3(1.0f, 0.0f, 0.0f)),
          "clip: linear translation interpolation");
    check(nearVec(sampleVec3Track(linear, -1.0f, Vec3(0.0f)), Vec3(0.0f, 0.0f, 0.0f)),
          "clip: before first key clamps");
    check(nearVec(sampleVec3Track(linear, 2.0f, Vec3(0.0f)), Vec3(2.0f, 0.0f, 0.0f)),
          "clip: after last key clamps");

    Track step = linear;
    step.interpolation = Interpolation::Step;
    check(nearVec(sampleVec3Track(step, 0.5f, Vec3(0.0f)), Vec3(0.0f, 0.0f, 0.0f)),
          "clip: step interpolation holds previous key");

    Track cubic;
    cubic.joint = 0;
    cubic.path = TrackPath::Translation;
    cubic.interpolation = Interpolation::CubicSpline;
    cubic.times = {0.0f, 1.0f};
    cubic.values = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                    1.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    check(nearVec(sampleVec3Track(cubic, 0.5f, Vec3(0.0f)), Vec3(1.0f, 0.0f, 0.0f), 1e-3f),
          "clip: cubic spline interpolation");

    Track rotation = makeRotationTrack(
        1, {0.0f, 1.0f},
        {Quat(0.0f, 0.0f, 0.0f, 1.0f), quatFromAxisAngle(Vec3(0.0f, 1.0f, 0.0f), kPi * 0.5f)});
    const Quat mid = sampleQuatTrack(rotation, 0.5f, Quat(0.0f, 0.0f, 0.0f, 1.0f));
    const Quat expected = quatFromAxisAngle(Vec3(0.0f, 1.0f, 0.0f), kPi * 0.25f);
    const f32 dotValue = std::fabs(mid.x * expected.x + mid.y * expected.y + mid.z * expected.z +
                                   mid.w * expected.w);
    check(dotValue > 0.9999f, "clip: quaternion slerp shortest path");

    Skeleton skeleton = makeTestSkeleton();
    AnimationClip clip = makeWalkClip();
    Pose a;
    Pose b;
    sampleClip(clip, skeleton, 0.25f, a);
    sampleClip(clip, skeleton, 1.25f, b);
    check(nearVec(a.joints[0].translation, b.joints[0].translation, 1e-4f),
          "clip: loop wraps time");
    clip.loop = false;
    sampleClip(clip, skeleton, 2.0f, a);
    sampleClip(clip, skeleton, 1.0f, b);
    check(nearVec(a.joints[0].translation, b.joints[0].translation, 1e-4f),
          "clip: non-loop clamps at duration");

    std::vector<ClipEvent> events;
    collectClipEvents(clip, 0.2f, 0.3f, false, events);
    check(events.size() == 1u && std::strcmp(events[0].name, "foot") == 0,
          "clip: event emitted when crossed");
    events.clear();
    collectClipEvents(clip, 0.3f, 0.4f, false, events);
    check(events.empty(), "clip: event not repeated");
    AnimationClip loopClip = makeWalkClip();
    loopClip.addEvent(0.05f, "wrap");
    events.clear();
    collectClipEvents(loopClip, 0.9f, 0.1f, true, events);
    check(events.size() == 1u && std::strcmp(events[0].name, "wrap") == 0,
          "clip: event emitted across loop wrap");
}

void testSkeletonAndSkinning() noexcept
{
    Skeleton skeleton;
    Joint root;
    copyName(root.name, "root");
    root.parent = -1;
    root.inverseBind = Mat4::identity();
    skeleton.joints.push_back(root);
    Joint child;
    copyName(child.name, "child");
    child.parent = 0;
    child.bindTranslation = Vec3(0.0f, 1.0f, 0.0f);
    child.inverseBind = Mat4::translation(Vec3(0.0f, -1.0f, 0.0f));
    skeleton.joints.push_back(child);
    check(skeleton.findJoint("child") == 1, "skeleton: find joint by name");

    Pose pose = skeleton.bindPose();
    pose.joints[1].translation = Vec3(0.0f, 2.0f, 0.0f);
    std::vector<Mat4> world;
    skeleton.computeWorld(pose, world);
    check(nearVec(transformPoint(world[1], Vec3(0.0f, 0.0f, 0.0f)), Vec3(0.0f, 2.0f, 0.0f)),
          "skeleton: world transform follows hierarchy");

    SkinnedMesh mesh;
    const Vec3 positions[4] = {Vec3(0.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f),
                               Vec3(0.0f, 1.0f, 0.0f), Vec3(1.0f, 1.0f, 0.0f)};
    const u32 joints[4][4] = {{0u, 1u, 0u, 0u}, {1u, 0u, 0u, 0u}, {0u, 0u, 0u, 0u},
                              {0u, 1u, 0u, 0u}};
    const f32 weights[4][4] = {{0.5f, 0.5f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f},
                               {1.0f, 0.0f, 0.0f, 0.0f}, {0.25f, 0.75f, 0.0f, 0.0f}};
    for (u32 i = 0; i < 4u; ++i) {
        SkinVertex vertex;
        vertex.position = positions[i];
        vertex.normal = Vec3(0.0f, 0.0f, 1.0f);
        for (u32 k = 0; k < 4u; ++k) {
            vertex.joints[k] = joints[i][k];
            vertex.weights[k] = weights[i][k];
        }
        mesh.vertices.push_back(vertex);
    }
    mesh.indices = {0u, 1u, 2u, 1u, 3u, 2u};

    SkinningOutput simd;
    SkinningOutput scalar;
    skinMeshCPU(skeleton, pose, mesh, Mat4::identity(), simd);
    skinMeshScalar(skeleton, pose, mesh, Mat4::identity(), scalar);
    check(simd.positions.size() == 4u && scalar.positions.size() == 4u, "skin: output size");
    check(nearVec(simd.positions[0], Vec3(0.0f, 0.5f, 0.0f)), "skin: blended vertex");
    check(nearVec(simd.positions[1], Vec3(1.0f, 1.0f, 0.0f)), "skin: single joint vertex");
    check(nearVec(simd.positions[2], Vec3(0.0f, 1.0f, 0.0f)), "skin: root vertex");
    check(nearVec(simd.positions[3], Vec3(1.0f, 1.75f, 0.0f)), "skin: weighted vertex");
    bool same = true;
    for (usize i = 0; i < simd.positions.size(); ++i) {
        same = same && nearVec(simd.positions[i], scalar.positions[i], 1e-5f) &&
               nearVec(simd.normals[i], scalar.normals[i], 1e-5f);
    }
    check(same, "skin: SIMD path matches scalar reference");
    check(near(length(simd.normals[0]), 1.0f, 1e-4f), "skin: normals normalized");

    SkinningOutput moved;
    skinMeshCPU(skeleton, pose, mesh, Mat4::translation(Vec3(10.0f, 0.0f, 0.0f)), moved);
    check(nearVec(moved.positions[0], Vec3(10.0f, 0.5f, 0.0f)), "skin: model matrix applied");
    std::printf("[anim] skinning SIMD: %s\n", skinningSimdEnabled() ? "SSE2" : "scalar");
}

void testBlendingAndLayers() noexcept
{
    Skeleton skeleton = makeTestSkeleton();
    Pose a = skeleton.bindPose();
    Pose b = skeleton.bindPose();
    for (JointTransform &joint : b.joints) {
        joint.translation = joint.translation + Vec3(1.0f, 0.0f, 0.0f);
        joint.rotation = quatFromAxisAngle(Vec3(0.0f, 0.0f, 1.0f), kPi * 0.5f);
    }
    Pose blended;
    blendPose(a, b, 0.5f, blended);
    check(nearVec(blended.joints[1].translation, Vec3(0.5f, 1.0f, 0.0f)),
          "blend: translation midpoint");
    const Quat expected = quatFromAxisAngle(Vec3(0.0f, 0.0f, 1.0f), kPi * 0.25f);
    const f32 dotValue = std::fabs(blended.joints[1].rotation.x * expected.x +
                                   blended.joints[1].rotation.y * expected.y +
                                   blended.joints[1].rotation.z * expected.z +
                                   blended.joints[1].rotation.w * expected.w);
    check(dotValue > 0.9999f, "blend: rotation midpoint");

    PoseMask mask = makeMask(3u, 0.0f);
    setMaskJoint(mask, 0u, 1.0f);
    setMaskJoint(mask, 2u, 0.5f);
    Pose masked;
    blendPoseMasked(a, b, mask, 1.0f, masked);
    check(nearVec(masked.joints[0].translation, Vec3(1.0f, 0.0f, 0.0f)),
          "blend: mask keeps enabled joint");
    check(nearVec(masked.joints[1].translation, Vec3(0.0f, 1.0f, 0.0f)),
          "blend: mask excludes disabled joint");
    check(nearVec(masked.joints[2].translation, Vec3(0.5f, 0.5f, 0.0f)),
          "blend: mask partial weight");

    std::vector<AnimationClip> clips;
    clips.push_back(makeIdleClip());
    clips.push_back(makeWalkClip());
    AnimationMixer mixer;
    mixer.init(&skeleton, &clips);
    PoseMask upper = makeMask(3u, 0.0f);
    setMaskJoint(upper, 1u, 1.0f);
    (void)mixer.addLayer(1u, 1.0f, PoseMask{}, true, 1.0f);
    (void)mixer.addLayer(0u, 0.5f, upper, true, 1.0f);
    Pose pose;
    mixer.update(0.25f, pose);
    check(nearVec(pose.joints[0].translation, Vec3(0.5f, 0.0f, 0.0f)),
          "layers: base layer drives root");
    check(mixer.layerCount() == 2u, "layers: count");
    check(mixer.layer(1u) != nullptr && near(mixer.layer(1u)->time, 0.25f),
          "layers: time advances");
}

void testStateMachine() noexcept
{
    Skeleton skeleton = makeTestSkeleton();
    std::vector<AnimationClip> clips;
    clips.push_back(makeIdleClip());
    clips.push_back(makeWalkClip());
    clips.push_back(makeRunClip());

    std::vector<StateDef> states(3);
    copyName(states[0].name, "idle");
    states[0].clip = 0u;
    states[0].loop = true;
    copyName(states[1].name, "walk");
    states[1].clip = 1u;
    states[1].loop = true;
    copyName(states[2].name, "run");
    states[2].clip = 2u;
    states[2].loop = true;

    std::vector<TransitionDef> transitions;
    {
        TransitionDef t;
        t.from = 0u;
        t.to = 1u;
        t.duration = 0.2f;
        copyName(t.trigger, "walk");
        transitions.push_back(t);
    }
    {
        TransitionDef t;
        t.from = 1u;
        t.to = 2u;
        t.duration = 0.15f;
        copyName(t.trigger, "run");
        transitions.push_back(t);
    }
    {
        TransitionDef t;
        t.from = 2u;
        t.to = 0u;
        t.duration = 0.2f;
        copyName(t.trigger, "stop");
        transitions.push_back(t);
    }
    {
        TransitionDef t;
        t.from = 1u;
        t.to = 0u;
        t.duration = 0.2f;
        copyName(t.trigger, "stop");
        transitions.push_back(t);
    }

    StateMachine machine;
    check(machine.init(&skeleton, &clips, states, transitions, 0u), "state: init");
    Pose pose;
    RootMotion rootMotion;
    const f32 dt = 1.0f / 60.0f;

    bool sawStep = false;
    for (int i = 0; i < 40; ++i) {
        machine.update(dt, pose, rootMotion);
        for (const AnimationEvent &event : machine.events()) {
            if (event.type == AnimationEvent::Type::Clip &&
                std::strcmp(event.name, "step") == 0) {
                sawStep = true;
            }
        }
    }
    check(sawStep, "state: clip event emitted");
    check(machine.currentState() == 0u && !machine.inTransition(), "state: starts idle");

    machine.setTrigger("walk");
    machine.update(dt, pose, rootMotion);
    check(machine.inTransition() && machine.targetState() == 1u, "state: trigger starts transition");
    bool exitIdle = false;
    bool enterWalk = false;
    bool transitionStart = false;
    for (const AnimationEvent &event : machine.events()) {
        if (event.type == AnimationEvent::Type::StateExit && event.state == 0u) exitIdle = true;
        if (event.type == AnimationEvent::Type::StateEnter && event.state == 1u) enterWalk = true;
        if (event.type == AnimationEvent::Type::TransitionStart) transitionStart = true;
    }
    check(exitIdle && enterWalk && transitionStart, "state: transition events");

    // No popping: the first frame of a crossfade must stay close to the
    // previous pose, and every frame delta must stay bounded.
    std::vector<Mat4> world;
    skeleton.computeWorld(pose, world);
    std::vector<Vec3> previous;
    for (const Mat4 &m : world) {
        previous.push_back(Vec3(m.m[12], m.m[13], m.m[14]));
    }
    f32 maxDelta = 0.0f;
    bool transitionEnd = false;
    for (int i = 0; i < 30; ++i) {
        machine.update(dt, pose, rootMotion);
        skeleton.computeWorld(pose, world);
        for (usize j = 0; j < world.size(); ++j) {
            const Vec3 current(world[j].m[12], world[j].m[13], world[j].m[14]);
            maxDelta = std::fmax(maxDelta, length(current - previous[j]));
            previous[j] = current;
        }
        for (const AnimationEvent &event : machine.events()) {
            if (event.type == AnimationEvent::Type::TransitionEnd && event.state == 1u) {
                transitionEnd = true;
            }
        }
    }
    check(maxDelta < 0.15f, "state: crossfade has no popping");
    std::printf("[anim] max joint delta during transition: %.4f m/frame\n",
                static_cast<double>(maxDelta));
    check(machine.currentState() == 1u && !machine.inTransition(), "state: transition completes");
    check(transitionEnd, "state: transition end event");

    // Root motion: walk moves the root 2 m over one second. The pose root stays
    // at the bind position while the delta is returned separately.
    machine.setState(1u, 0.0f);
    machine.clearRootMotion();
    Pose rootPose;
    RootMotion motion;
    for (int i = 0; i < 60; ++i) {
        machine.update(dt, rootPose, motion);
    }
    check(nearVec(rootPose.joints[0].translation, Vec3(0.0f, 0.0f, 0.0f), 1e-4f),
          "root motion: pose root stays at bind");
    check(near(machine.rootMotionAccumulated().x, 1.9667f, 0.08f),
          "root motion: accumulated translation");
    check(motion.deltaTranslation.x > 0.0f, "root motion: per-frame delta");

    machine.setTrigger("run");
    machine.update(dt, rootPose, motion);
    check(machine.inTransition() && machine.targetState() == 2u, "state: run transition");
    for (int i = 0; i < 20; ++i) {
        machine.update(dt, rootPose, motion);
    }
    check(machine.currentState() == 2u && !machine.inTransition(), "state: run state reached");
}

void appendF32LE(std::vector<u8> &out, f32 value) noexcept
{
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    out.push_back(static_cast<u8>(bits & 0xFFu));
    out.push_back(static_cast<u8>((bits >> 8) & 0xFFu));
    out.push_back(static_cast<u8>((bits >> 16) & 0xFFu));
    out.push_back(static_cast<u8>((bits >> 24) & 0xFFu));
}

void appendU8(std::vector<u8> &out, u8 value) noexcept
{
    out.push_back(value);
}

void testGltfImport() noexcept
{
    const char *dir = "apex_anim_check";
    (void)assets::makeDirectories(dir);
    std::vector<u8> buffer;
    const f32 positions[9] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    for (f32 value : positions) appendF32LE(buffer, value);
    const u8 joints[12] = {0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    for (u8 value : joints) appendU8(buffer, value);
    const f32 weights[12] = {0.5f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,
                             1.0f, 0.0f, 0.0f, 0.0f};
    for (f32 value : weights) appendF32LE(buffer, value);
    const f32 identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (f32 value : identity) appendF32LE(buffer, value);
    const f32 childBind[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1};
    for (f32 value : childBind) appendF32LE(buffer, value);
    const f32 times[2] = {0.0f, 1.0f};
    for (f32 value : times) appendF32LE(buffer, value);
    const f32 rotations[8] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.70710678f, 0.0f, 0.70710678f};
    for (f32 value : rotations) appendF32LE(buffer, value);

    const std::string binPath = std::string(dir) + "/model.bin";
    const std::string gltfPath = std::string(dir) + "/model.gltf";
    assets::AssetError error;
    check(assets::writeFile(binPath.c_str(), buffer.data(), buffer.size(), &error),
          "gltf: write test buffer");
    const char *json = R"JSON({
  "asset": {"version": "2.0"},
  "buffers": [{"uri": "model.bin", "byteLength": 264}],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0, "byteLength": 36},
    {"buffer": 0, "byteOffset": 36, "byteLength": 12},
    {"buffer": 0, "byteOffset": 48, "byteLength": 48},
    {"buffer": 0, "byteOffset": 96, "byteLength": 128},
    {"buffer": 0, "byteOffset": 224, "byteLength": 8},
    {"buffer": 0, "byteOffset": 232, "byteLength": 32}
  ],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"},
    {"bufferView": 1, "componentType": 5121, "count": 3, "type": "VEC4"},
    {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC4"},
    {"bufferView": 3, "componentType": 5126, "count": 2, "type": "MAT4"},
    {"bufferView": 4, "componentType": 5126, "count": 2, "type": "SCALAR"},
    {"bufferView": 5, "componentType": 5126, "count": 2, "type": "VEC4"}
  ],
  "meshes": [{
    "name": "Tri",
    "primitives": [{
      "attributes": {"POSITION": 0, "JOINTS_0": 1, "WEIGHTS_0": 2}
    }]
  }],
  "nodes": [
    {"name": "Root", "children": [1]},
    {"name": "Arm", "mesh": 0, "skin": 0, "translation": [0.0, 1.0, 0.0]}
  ],
  "skins": [{
    "name": "Rig",
    "joints": [0, 1],
    "inverseBindMatrices": 3
  }],
  "scenes": [{"nodes": [0]}],
  "animations": [{
    "name": "Wave",
    "channels": [{"sampler": 0, "target": {"node": 1, "path": "rotation"}}],
    "samplers": [{"input": 4, "output": 5, "interpolation": "LINEAR"}]
  }]
})JSON";
    check(assets::writeFile(gltfPath.c_str(), reinterpret_cast<const u8 *>(json),
                            std::strlen(json), &error),
          "gltf: write test json");

    assets::ModelData model;
    check(assets::loadGltfFile(gltfPath.c_str(), model, &error), "gltf: skin file parses");
    check(model.skins.size() == 1u && model.skins[0].joints.size() == 2u &&
              model.skins[0].inverseBindMatrices.size() == 2u,
          "gltf: skin and inverse bind matrices imported");
    check(model.nodes.size() == 2u && model.nodes[1].skin == 0, "gltf: node skin index");
    check(model.meshes.size() == 1u && model.meshes[0].primitives[0].vertices.size() == 3u &&
              model.meshes[0].primitives[0].vertices[0].joints[1] == 1u &&
              near(model.meshes[0].primitives[0].vertices[0].weights[0], 0.5f),
          "gltf: JOINTS_0 and WEIGHTS_0 imported");

    ImportedAnimation imported;
    check(importGltfAnimation(model, imported), "gltf: runtime import");
    check(imported.skeleton.jointCount() == 2u && imported.skeleton.joints[1].parent == 0 &&
              near(imported.skeleton.joints[1].bindTranslation.y, 1.0f) &&
              near(imported.skeleton.joints[1].inverseBind.m[13], -1.0f),
          "gltf: skeleton hierarchy and bind pose");
    check(imported.clips.size() == 1u && imported.clips[0].tracks.size() == 1u &&
              imported.clips[0].tracks[0].joint == 1u &&
              imported.clips[0].tracks[0].path == TrackPath::Rotation,
          "gltf: animation clip imported");
    check(imported.meshes.size() == 1u && imported.meshes[0].vertices.size() == 3u &&
              imported.meshes[0].indices.size() == 3u,
          "gltf: skinned mesh imported");

    Pose pose = imported.skeleton.bindPose();
    pose.joints[1].translation = Vec3(0.0f, 2.0f, 0.0f);
    SkinningOutput output;
    skinMeshCPU(imported.skeleton, pose, imported.meshes[0], Mat4::identity(), output);
    check(nearVec(output.positions[0], Vec3(0.0f, 0.5f, 0.0f), 1e-4f),
          "gltf: imported skinning moves blended vertex");

    std::remove(binPath.c_str());
    std::remove(gltfPath.c_str());
}

void addBox(SkinnedMesh &mesh, Vec3 center, Vec3 half, u32 jointA, u32 jointB, f32 weightB,
            Vec3 color) noexcept
{
    const Vec3 corners[8] = {
        Vec3(center.x - half.x, center.y - half.y, center.z - half.z),
        Vec3(center.x + half.x, center.y - half.y, center.z - half.z),
        Vec3(center.x + half.x, center.y + half.y, center.z - half.z),
        Vec3(center.x - half.x, center.y + half.y, center.z - half.z),
        Vec3(center.x - half.x, center.y - half.y, center.z + half.z),
        Vec3(center.x + half.x, center.y - half.y, center.z + half.z),
        Vec3(center.x + half.x, center.y + half.y, center.z + half.z),
        Vec3(center.x - half.x, center.y + half.y, center.z + half.z),
    };
    const int faces[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4},
                             {2, 3, 7, 6}, {0, 4, 7, 3}, {1, 2, 6, 5}};
    const Vec3 normals[6] = {Vec3(0, 0, -1), Vec3(0, 0, 1), Vec3(0, -1, 0),
                             Vec3(0, 1, 0), Vec3(-1, 0, 0), Vec3(1, 0, 0)};
    for (int face = 0; face < 6; ++face) {
        const u32 base = static_cast<u32>(mesh.vertices.size());
        for (int k = 0; k < 4; ++k) {
            SkinVertex vertex;
            vertex.position = corners[faces[face][k]];
            vertex.normal = normals[face];
            vertex.color = color;
            vertex.joints[0] = jointA;
            vertex.joints[1] = jointB;
            vertex.weights[0] = 1.0f - weightB;
            vertex.weights[1] = weightB;
            mesh.vertices.push_back(vertex);
        }
        mesh.indices.push_back(base + 0u);
        mesh.indices.push_back(base + 1u);
        mesh.indices.push_back(base + 2u);
        mesh.indices.push_back(base + 0u);
        mesh.indices.push_back(base + 2u);
        mesh.indices.push_back(base + 3u);
    }
}

void buildHumanoid(Skeleton &skeleton, SkinnedMesh &mesh) noexcept
{
    skeleton = Skeleton{};
    mesh = SkinnedMesh{};
    auto addJoint = [&](const char *name, i32 parent, Vec3 bind, Vec3 worldBind) {
        Joint joint;
        copyName(joint.name, name);
        joint.parent = parent;
        joint.bindTranslation = bind;
        joint.inverseBind = Mat4::translation(-worldBind);
        skeleton.joints.push_back(joint);
    };
    addJoint("root", -1, Vec3(0.0f, 0.0f, 0.0f), Vec3(0.0f, 0.0f, 0.0f));
    addJoint("hips", 0, Vec3(0.0f, 0.95f, 0.0f), Vec3(0.0f, 0.95f, 0.0f));
    addJoint("spine", 1, Vec3(0.0f, 0.45f, 0.0f), Vec3(0.0f, 1.40f, 0.0f));
    addJoint("head", 2, Vec3(0.0f, 0.35f, 0.0f), Vec3(0.0f, 1.75f, 0.0f));
    addJoint("armL", 2, Vec3(-0.28f, 0.22f, 0.0f), Vec3(-0.28f, 1.62f, 0.0f));
    addJoint("armR", 2, Vec3(0.28f, 0.22f, 0.0f), Vec3(0.28f, 1.62f, 0.0f));
    addJoint("legL", 1, Vec3(-0.14f, -0.05f, 0.0f), Vec3(-0.14f, 0.90f, 0.0f));
    addJoint("legR", 1, Vec3(0.14f, -0.05f, 0.0f), Vec3(0.14f, 0.90f, 0.0f));

    const Vec3 blue(0.22f, 0.42f, 0.78f);
    const Vec3 darkBlue(0.14f, 0.24f, 0.48f);
    const Vec3 skin(0.92f, 0.72f, 0.56f);
    const Vec3 red(0.78f, 0.22f, 0.18f);
    addBox(mesh, Vec3(0.0f, 1.25f, 0.0f), Vec3(0.22f, 0.35f, 0.14f), 2u, 1u, 0.3f, blue);
    addBox(mesh, Vec3(0.0f, 0.95f, 0.0f), Vec3(0.20f, 0.14f, 0.13f), 1u, 1u, 0.0f, darkBlue);
    addBox(mesh, Vec3(0.0f, 1.63f, 0.0f), Vec3(0.07f, 0.07f, 0.07f), 2u, 3u, 0.5f, skin);
    addBox(mesh, Vec3(0.0f, 1.82f, 0.0f), Vec3(0.14f, 0.15f, 0.14f), 3u, 3u, 0.0f, skin);
    addBox(mesh, Vec3(0.0f, 1.98f, 0.0f), Vec3(0.15f, 0.05f, 0.15f), 3u, 3u, 0.0f, red);
    addBox(mesh, Vec3(-0.28f, 1.34f, 0.0f), Vec3(0.07f, 0.28f, 0.07f), 4u, 4u, 0.0f, skin);
    addBox(mesh, Vec3(0.28f, 1.34f, 0.0f), Vec3(0.07f, 0.28f, 0.07f), 5u, 5u, 0.0f, skin);
    addBox(mesh, Vec3(-0.14f, 0.45f, 0.0f), Vec3(0.09f, 0.45f, 0.09f), 6u, 6u, 0.0f, darkBlue);
    addBox(mesh, Vec3(0.14f, 0.45f, 0.0f), Vec3(0.09f, 0.45f, 0.09f), 7u, 7u, 0.0f, darkBlue);
}

AnimationClip makeHumanClip(const char *name, f32 duration, f32 legSwing, f32 armSwing,
                            f32 spineSway) noexcept
{
    AnimationClip clip;
    copyName(clip.name, name);
    clip.duration = duration;
    clip.loop = true;
    const f32 half = duration * 0.5f;
    const Quat rest(0.0f, 0.0f, 0.0f, 1.0f);
    clip.tracks.push_back(makeRotationTrack(
        6u, {0.0f, half, duration},
        {quatFromAxisAngle(Vec3(1.0f, 0.0f, 0.0f), legSwing), rest,
         quatFromAxisAngle(Vec3(1.0f, 0.0f, 0.0f), legSwing)}));
    clip.tracks.push_back(makeRotationTrack(
        7u, {0.0f, half, duration},
        {quatFromAxisAngle(Vec3(1.0f, 0.0f, 0.0f), -legSwing), rest,
         quatFromAxisAngle(Vec3(1.0f, 0.0f, 0.0f), -legSwing)}));
    clip.tracks.push_back(makeRotationTrack(
        4u, {0.0f, half, duration},
        {quatFromAxisAngle(Vec3(1.0f, 0.0f, 0.0f), -armSwing), rest,
         quatFromAxisAngle(Vec3(1.0f, 0.0f, 0.0f), -armSwing)}));
    clip.tracks.push_back(makeRotationTrack(
        5u, {0.0f, half, duration},
        {quatFromAxisAngle(Vec3(1.0f, 0.0f, 0.0f), armSwing), rest,
         quatFromAxisAngle(Vec3(1.0f, 0.0f, 0.0f), armSwing)}));
    clip.tracks.push_back(makeRotationTrack(
        2u, {0.0f, half, duration},
        {quatFromAxisAngle(Vec3(0.0f, 0.0f, 1.0f), spineSway), rest,
         quatFromAxisAngle(Vec3(0.0f, 0.0f, 1.0f), -spineSway)}));
    return clip;
}

bool saveBmp(const char *path, const std::vector<u32> &pixels, u32 width, u32 height) noexcept
{
    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        return false;
    }
    const u32 rowBytes = width * 3u;
    const u32 padding = (4u - (rowBytes % 4u)) % 4u;
    const u32 imageBytes = (rowBytes + padding) * height;
    const u32 fileBytes = 54u + imageBytes;
    u8 header[54]{};
    header[0] = 'B';
    header[1] = 'M';
    header[2] = static_cast<u8>(fileBytes);
    header[3] = static_cast<u8>(fileBytes >> 8);
    header[4] = static_cast<u8>(fileBytes >> 16);
    header[5] = static_cast<u8>(fileBytes >> 24);
    header[10] = 54u;
    header[14] = 40u;
    header[18] = static_cast<u8>(width);
    header[19] = static_cast<u8>(width >> 8);
    header[20] = static_cast<u8>(width >> 16);
    header[21] = static_cast<u8>(width >> 24);
    header[22] = static_cast<u8>(height);
    header[23] = static_cast<u8>(height >> 8);
    header[24] = static_cast<u8>(height >> 16);
    header[25] = static_cast<u8>(height >> 24);
    header[26] = 1u;
    header[28] = 24u;
    header[34] = static_cast<u8>(imageBytes);
    header[35] = static_cast<u8>(imageBytes >> 8);
    header[36] = static_cast<u8>(imageBytes >> 16);
    header[37] = static_cast<u8>(imageBytes >> 24);
    bool ok = std::fwrite(header, 1, sizeof(header), file) == sizeof(header);
    const u8 pad[3] = {0, 0, 0};
    for (u32 y = height; ok && y > 0; --y) {
        const u32 *row = pixels.data() + static_cast<usize>(y - 1u) * width;
        for (u32 x = 0; ok && x < width; ++x) {
            const u32 texel = row[x];
            const u8 bgr[3] = {static_cast<u8>(texel), static_cast<u8>(texel >> 8),
                               static_cast<u8>(texel >> 16)};
            ok = std::fwrite(bgr, 1, 3, file) == 3;
        }
        if (ok && padding > 0) {
            ok = std::fwrite(pad, 1, padding, file) == padding;
        }
    }
    std::fclose(file);
    return ok;
}

f32 edgeFunction(f32 ax, f32 ay, f32 bx, f32 by, f32 px, f32 py) noexcept
{
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

void renderCapture(const char *path, const Skeleton &skeleton, const SkinnedMesh &mesh,
                   const std::vector<Pose> &poses, const std::vector<Vec3> &offsets,
                   u32 width, u32 height) noexcept
{
    std::vector<u32> pixels(static_cast<usize>(width) * height, 0u);
    for (u32 y = 0; y < height; ++y) {
        const f32 t = static_cast<f32>(y) / static_cast<f32>(height - 1u);
        const u32 r = static_cast<u32>(lerp(32.0f, 12.0f, t));
        const u32 g = static_cast<u32>(lerp(44.0f, 18.0f, t));
        const u32 b = static_cast<u32>(lerp(64.0f, 28.0f, t));
        for (u32 x = 0; x < width; ++x) {
            pixels[static_cast<usize>(y) * width + x] = (r << 16) | (g << 8) | b;
        }
    }
    std::vector<f32> depth(static_cast<usize>(width) * height, 1.0e30f);
    const Vec3 eye(1.8f, 1.35f, 4.8f);
    const Vec3 target(0.0f, 1.0f, 0.0f);
    const Mat4 view = lookAt(eye, target, Vec3(0.0f, 1.0f, 0.0f));
    const Mat4 projection =
        perspective(42.0f * kPi / 180.0f, static_cast<f32>(width) / static_cast<f32>(height),
                    0.1f, 100.0f);
    const Mat4 viewProjection = projection * view;
    const Vec3 light = normalize(Vec3(0.45f, 0.85f, 0.55f));

    for (usize character = 0; character < poses.size(); ++character) {
        SkinningOutput skinned;
        skinMeshCPU(skeleton, poses[character], mesh, Mat4::translation(offsets[character]),
                    skinned);
        for (usize tri = 0; tri + 2u < mesh.indices.size(); tri += 3u) {
            const u32 i0 = mesh.indices[tri];
            const u32 i1 = mesh.indices[tri + 1u];
            const u32 i2 = mesh.indices[tri + 2u];
            if (i0 >= skinned.positions.size() || i1 >= skinned.positions.size() ||
                i2 >= skinned.positions.size()) {
                continue;
            }
            const Vec3 p0 = skinned.positions[i0];
            const Vec3 p1 = skinned.positions[i1];
            const Vec3 p2 = skinned.positions[i2];
            const Vec3 faceNormal = normalize(cross(p1 - p0, p2 - p0));
            if (length(faceNormal) < 0.5f) {
                continue;
            }
            const Vec3 viewDir = normalize(eye - p0);
            if (dot(faceNormal, viewDir) < 0.0f) {
                continue;
            }
            const Vec4 c0 = transform(viewProjection, Vec4(p0.x, p0.y, p0.z, 1.0f));
            const Vec4 c1 = transform(viewProjection, Vec4(p1.x, p1.y, p1.z, 1.0f));
            const Vec4 c2 = transform(viewProjection, Vec4(p2.x, p2.y, p2.z, 1.0f));
            if (c0.w <= 0.001f || c1.w <= 0.001f || c2.w <= 0.001f) {
                continue;
            }
            const f32 x0 = (c0.x / c0.w * 0.5f + 0.5f) * static_cast<f32>(width);
            const f32 y0 = (1.0f - (c0.y / c0.w * 0.5f + 0.5f)) * static_cast<f32>(height);
            const f32 x1 = (c1.x / c1.w * 0.5f + 0.5f) * static_cast<f32>(width);
            const f32 y1 = (1.0f - (c1.y / c1.w * 0.5f + 0.5f)) * static_cast<f32>(height);
            const f32 x2 = (c2.x / c2.w * 0.5f + 0.5f) * static_cast<f32>(width);
            const f32 y2 = (1.0f - (c2.y / c2.w * 0.5f + 0.5f)) * static_cast<f32>(height);
            const f32 z0 = c0.z / c0.w;
            const f32 z1 = c1.z / c1.w;
            const f32 z2 = c2.z / c2.w;
            const f32 area = edgeFunction(x0, y0, x1, y1, x2, y2);
            if (std::fabs(area) < 1e-6f) {
                continue;
            }
            const i32 minX = std::max(0, static_cast<i32>(std::floor(std::fmin(x0, std::fmin(x1, x2)))));
            const i32 maxX = std::min(static_cast<i32>(width) - 1,
                                      static_cast<i32>(std::ceil(std::fmax(x0, std::fmax(x1, x2)))));
            const i32 minY = std::max(0, static_cast<i32>(std::floor(std::fmin(y0, std::fmin(y1, y2)))));
            const i32 maxY = std::min(static_cast<i32>(height) - 1,
                                      static_cast<i32>(std::ceil(std::fmax(y0, std::fmax(y1, y2)))));
            const Vec3 baseColor = (mesh.vertices[i0].color + mesh.vertices[i1].color +
                                    mesh.vertices[i2].color) / 3.0f;
            const f32 shade = 0.25f + 0.75f * std::fmax(0.0f, dot(faceNormal, light));
            const Vec3 lit = baseColor * shade;
            const u32 color = (static_cast<u32>(clampf(lit.x, 0.0f, 1.0f) * 255.0f) << 16) |
                              (static_cast<u32>(clampf(lit.y, 0.0f, 1.0f) * 255.0f) << 8) |
                              static_cast<u32>(clampf(lit.z, 0.0f, 1.0f) * 255.0f);
            for (i32 y = minY; y <= maxY; ++y) {
                for (i32 x = minX; x <= maxX; ++x) {
                    const f32 px = static_cast<f32>(x) + 0.5f;
                    const f32 py = static_cast<f32>(y) + 0.5f;
                    const f32 w0 = edgeFunction(x1, y1, x2, y2, px, py) / area;
                    const f32 w1 = edgeFunction(x2, y2, x0, y0, px, py) / area;
                    const f32 w2 = 1.0f - w0 - w1;
                    if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) {
                        continue;
                    }
                    const f32 z = w0 * z0 + w1 * z1 + w2 * z2;
                    const usize index = static_cast<usize>(y) * width + static_cast<usize>(x);
                    if (z < depth[index]) {
                        depth[index] = z;
                        pixels[index] = color;
                    }
                }
            }
        }
    }
    (void)saveBmp(path, pixels, width, height);
}

void testCaptureAndPerformance() noexcept
{
    Skeleton skeleton;
    SkinnedMesh mesh;
    buildHumanoid(skeleton, mesh);
    std::vector<AnimationClip> clips;
    clips.push_back(makeHumanClip("idle", 2.0f, 0.05f, 0.05f, 0.04f));
    clips.push_back(makeHumanClip("walk", 1.0f, 0.55f, 0.45f, 0.08f));
    clips.push_back(makeHumanClip("run", 0.6f, 0.95f, 0.85f, 0.12f));
    std::vector<StateDef> states(3);
    copyName(states[0].name, "idle");
    states[0].clip = 0u;
    copyName(states[1].name, "walk");
    states[1].clip = 1u;
    copyName(states[2].name, "run");
    states[2].clip = 2u;
    std::vector<TransitionDef> transitions;
    auto addTransition = [&](u32 from, u32 to, const char *trigger, f32 duration) {
        TransitionDef transition;
        transition.from = from;
        transition.to = to;
        transition.duration = duration;
        copyName(transition.trigger, trigger);
        transitions.push_back(transition);
    };
    addTransition(0u, 1u, "walk", 0.2f);
    addTransition(1u, 2u, "run", 0.15f);
    addTransition(2u, 1u, "walk", 0.15f);
    addTransition(1u, 0u, "stop", 0.2f);
    addTransition(2u, 0u, "stop", 0.2f);

    std::vector<Pose> poses;
    std::vector<Vec3> offsets;
    // Four characters: idle, walk, run and a walk-to-run crossfade.
    for (u32 i = 0; i < 4u; ++i) {
        StateMachine machine;
        (void)machine.init(&skeleton, &clips, states, transitions, 0u);
        Pose pose;
        RootMotion motion;
        const u32 initial = i == 0u ? 0u : (i == 1u || i == 3u ? 1u : 2u);
        machine.setState(initial, 0.0f);
        int frames = 12;
        if (i == 1u) frames = 9;
        if (i == 2u) frames = 7;
        if (i == 3u) {
            frames = 12;
            machine.setTrigger("run");
        }
        for (int frame = 0; frame < frames; ++frame) {
            machine.update(1.0f / 60.0f, pose, motion);
        }
        if (i == 3u) {
            for (int frame = 0; frame < 5; ++frame) {
                machine.update(1.0f / 60.0f, pose, motion);
            }
        }
        poses.push_back(pose);
        offsets.push_back(Vec3(static_cast<f32>(i) * 0.95f - 1.425f, 0.0f, 0.0f));
    }
    const char *dir = "apex_anim_check";
    (void)assets::makeDirectories(dir);
    const std::string capturePath = std::string(dir) + "/capture.bmp";
    renderCapture(capturePath.c_str(), skeleton, mesh, poses, offsets, 640u, 360u);
    const u64 captureSize = assets::hashFile(capturePath.c_str());
    check(assets::fileExists(capturePath.c_str()) && captureSize != 0u,
          "capture: animated character BMP written");
    if (const char *shot = std::getenv("APEX_ANIM_SHOT")) {
        renderCapture(shot, skeleton, mesh, poses, offsets, 640u, 360u);
    }

    // 50 characters: state machine update + CPU SIMD skinning per frame.
    const u32 characterCount = 50u;
    std::vector<StateMachine> machines(characterCount);
    std::vector<Pose> benchPoses(characterCount);
    std::vector<SkinningOutput> outputs(characterCount);
    for (u32 i = 0; i < characterCount; ++i) {
        (void)machines[i].init(&skeleton, &clips, states, transitions, 0u);
        if (i % 3u == 1u) machines[i].setTrigger("walk");
        if (i % 3u == 2u) machines[i].setTrigger("run");
    }
    const int frames = 300;
    const f32 dt = 1.0f / 60.0f;
    f32 checksum = 0.0f;
    const auto start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < frames; ++frame) {
        for (u32 i = 0; i < characterCount; ++i) {
            RootMotion motion;
            machines[i].update(dt, benchPoses[i], motion);
            skinMeshCPU(skeleton, benchPoses[i], mesh,
                        Mat4::translation(Vec3(static_cast<f32>(i) * 1.2f, 0.0f, 0.0f)),
                        outputs[i]);
            checksum += outputs[i].positions[0].x;
        }
    }
    const auto end = std::chrono::steady_clock::now();
    const double totalMs = std::chrono::duration<double, std::milli>(end - start).count();
    const double msPerFrame = totalMs / static_cast<double>(frames);
    std::printf("[anim] 50 characters: %.3f ms/frame (%.0f fps), checksum %.2f\n",
                msPerFrame, msPerFrame > 0.0 ? 1000.0 / msPerFrame : 0.0,
                static_cast<double>(checksum));
    check(msPerFrame < 16.67, "performance: 50 characters fit in 60 fps frame");
    check(checksum > 0.0f, "performance: skinning output used");

    std::remove(capturePath.c_str());
    std::remove((std::string(dir) + "/model.bin").c_str());
    std::remove((std::string(dir) + "/model.gltf").c_str());
#ifdef _WIN32
    (void)_rmdir(dir);
#else
    (void)rmdir(dir);
#endif
}

} // namespace

int main()
{
    testClipSampling();
    testSkeletonAndSkinning();
    testBlendingAndLayers();
    testStateMachine();
    testGltfImport();
    testCaptureAndPerformance();
    if (gFailures == 0) {
        std::printf("animation check ok (%u checks)\n", static_cast<unsigned>(gChecks));
        return 0;
    }
    std::printf("animation check failed: %u/%u\n", static_cast<unsigned>(gFailures),
                static_cast<unsigned>(gChecks));
    return 1;
}
