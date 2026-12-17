// Headless runtime animation check:
// - bind pose without animation, looping clip, non-loop clamp, clip events
// - state-machine transitions and StateEnter/StateExit events
// - root motion moving the entity, root pose staying at bind
// - skinned bounds and culling, CPU raster pixels with the skinned command
// - deterministic poses/skinned vertices at 1 vs 4 worker threads
// - zero allocations per fixed/render frame, skinning and frame timings
// - cooked .apxb v2 skinning round-trip and the demo glTF character asset

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

#include "apex/Renderbud.h"
#include "animation/gltf_anim.h"
#include "animation/runtime_anim.h"
#include "assets/cooked.h"
#include "backend_cpu/cpu_raster.h"
#include "core/arena.h"
#include "core/world.h"
#include "renderer/mesh.h"
#include "renderer/renderer.h"

// Custom global new/delete pair malloc/free; GCC's inlined mismatch lint
// cannot see through the replacement allocator.
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"

static bool g_countAllocations = false;
static unsigned long long g_allocations = 0;

void *operator new(std::size_t size)
{
    if (g_countAllocations) {
        ++g_allocations;
    }
    void *p = std::malloc(size == 0 ? 1 : size);
    if (p == nullptr) {
        std::abort();
    }
    return p;
}

void *operator new[](std::size_t size)
{
    if (g_countAllocations) {
        ++g_allocations;
    }
    void *p = std::malloc(size == 0 ? 1 : size);
    if (p == nullptr) {
        std::abort();
    }
    return p;
}

void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }

namespace {

using apex::f32;
using apex::u32;
using apex::u64;
using apex::usize;

int failures = 0;

void check(bool condition, const char *label) noexcept
{
    if (!condition) {
        ++failures;
        std::printf("[runtime anim check] FAIL: %s\n", label);
    }
}

bool near(f32 a, f32 b, f32 eps = 1e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

bool nearVec3(const apex::Vec3 &a, const apex::Vec3 &b, f32 eps = 1e-4f) noexcept
{
    return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}

bool nearJointTransform(const apex::animation::JointTransform &a,
                        const apex::animation::JointTransform &b, f32 eps = 1e-4f) noexcept
{
    return nearVec3(a.translation, b.translation, eps) &&
           near(a.rotation.x, b.rotation.x, eps) && near(a.rotation.y, b.rotation.y, eps) &&
           near(a.rotation.z, b.rotation.z, eps) && near(a.rotation.w, b.rotation.w, eps) &&
           nearVec3(a.scale, b.scale, eps);
}

bool nearPose(const apex::animation::Pose &a, const apex::animation::Pose &b,
              f32 eps = 1e-4f) noexcept
{
    if (a.joints.size() != b.joints.size()) {
        return false;
    }
    for (usize i = 0; i < a.joints.size(); ++i) {
        if (!nearJointTransform(a.joints[i], b.joints[i], eps)) {
            return false;
        }
    }
    return true;
}

struct EventEntry {
    apex::animation::AnimationEvent::Type type = apex::animation::AnimationEvent::Type::Clip;
    char name[32]{};
    u32 state = 0;
    f32 time = 0.0f;
};

struct EventLog {
    u32 count = 0;
    u32 lastEntitySlot = 0;
    EventEntry entries[256]{};
};

void collectEvent(void *user, u32 entitySlot,
                  const apex::animation::AnimationEvent &event) noexcept
{
    EventLog *log = static_cast<EventLog *>(user);
    log->lastEntitySlot = entitySlot;
    if (log->count < 256u) {
        EventEntry &entry = log->entries[log->count];
        entry.type = event.type;
        std::memcpy(entry.name, event.name, sizeof(entry.name));
        entry.name[sizeof(entry.name) - 1u] = '\0';
        entry.state = event.state;
        entry.time = event.time;
    }
    ++log->count;
}

u32 countEvents(const EventLog &log, apex::animation::AnimationEvent::Type type,
                const char *name) noexcept
{
    u32 total = 0;
    const u32 limit = std::min(log.count, 256u);
    for (u32 i = 0; i < limit; ++i) {
        if (log.entries[i].type == type && std::strcmp(log.entries[i].name, name) == 0) {
            ++total;
        }
    }
    return total;
}

u32 countEventType(const EventLog &log, apex::animation::AnimationEvent::Type type) noexcept
{
    u32 total = 0;
    const u32 limit = std::min(log.count, 256u);
    for (u32 i = 0; i < limit; ++i) {
        if (log.entries[i].type == type) {
            ++total;
        }
    }
    return total;
}

struct Harness {
    apex::memory::ArenaAllocator arena;
    apex::renderer::Geometry geometry;
    apex::World world;
    apex::animation::RuntimeAnimator animator;

    explicit Harness(usize megabytes)
        : arena(megabytes * 1024u * 1024u)
    {
    }

    bool init(u32 threads) noexcept
    {
        if (!apex::renderer::buildGeometry(arena, geometry)) {
            return false;
        }
        if (!animator.init(geometry)) {
            return false;
        }
        animator.setThreadCount(threads);
        return world.init(arena, 64u);
    }
};

apex::Entity spawnBound(Harness &h, const apex::assets::ModelData &model,
                        apex::Vec3 position, apex::animation::RuntimeAnimHandle &handleOut)
{
    const apex::Entity entity = h.world.createEntity();
    if (!entity.valid()) {
        handleOut = apex::animation::RuntimeAnimHandle{};
        return entity;
    }
    h.world.setPosition(entity, position);
    h.world.updateTransforms();
    handleOut = h.animator.bind(entity.index, entity.generation, model);
    if (handleOut.valid()) {
        apex::scene::SkinnedAnimationComponent component;
        component.animatorToken = handleOut.token();
        component.loop = true;
        component.speed = 1.0f;
        component.applyRootMotion = true;
        h.world.setSkinnedAnimation(entity, component);
    }
    return entity;
}

apex::animation::Pose poseCopy(const apex::animation::RuntimeAnimator &animator,
                               apex::animation::RuntimeAnimHandle handle)
{
    apex::animation::Pose copy;
    const apex::animation::Pose *pose = animator.pose(handle);
    if (pose != nullptr) {
        copy = *pose;
    }
    return copy;
}

apex::Camera testCamera(apex::Vec3 eye, apex::Vec3 target, f32 aspect)
{
    apex::Camera cam;
    cam.setPerspective(55.0f);
    cam.setAspect(aspect);
    cam.setClipPlanes(0.1f, 100.0f);
    cam.lookFrom(eye, target);
    return cam;
}

void hashBytes(u64 &hash, const void *data, usize size) noexcept
{
    const auto *bytes = static_cast<const unsigned char *>(data);
    for (usize i = 0; i < size; ++i) {
        hash ^= static_cast<u64>(bytes[i]);
        hash *= 1099511628211ull;
    }
}

struct SimResult {
    u64 hash = 1469598103934665603ull;
    double avgSkinMs = 0.0;
    double avgLoopMs = 0.0;
    u32 frames = 0;
    u32 vertices = 0;
    u32 triangles = 0;
    bool ok = false;
};

SimResult runSimulation(const apex::assets::ModelData &model, u32 threads,
                        std::vector<f32> &snapshot)
{
    SimResult result;
    Harness h(32u);
    if (!h.init(threads)) {
        check(false, "determinism harness init");
        return result;
    }
    const u32 kCount = 8u;
    apex::animation::RuntimeAnimHandle handles[kCount]{};
    apex::Entity entities[kCount]{};
    for (u32 i = 0u; i < kCount; ++i) {
        const apex::Vec3 position((static_cast<f32>(i) - 3.5f) * 1.35f, 0.0f, 0.0f);
        entities[i] = spawnBound(h, model, position, handles[i]);
        check(handles[i].valid(), "determinism bind");
        if (i == 7u) {
            std::vector<apex::animation::StateDef> states(2);
            std::snprintf(states[0].name, sizeof(states[0].name), "idle");
            states[0].clip = 0u;
            states[0].loop = true;
            states[1].clip = 1u;
            states[1].loop = true;
            std::snprintf(states[1].name, sizeof(states[1].name), "walk");
            std::vector<apex::animation::TransitionDef> transitions(2);
            transitions[0].from = 0u;
            transitions[0].to = 1u;
            transitions[0].duration = 0.2f;
            std::snprintf(transitions[0].trigger, sizeof(transitions[0].trigger), "walk");
            transitions[1].from = 1u;
            transitions[1].to = 0u;
            transitions[1].duration = 0.2f;
            std::snprintf(transitions[1].trigger, sizeof(transitions[1].trigger), "stop");
            check(h.animator.configureStateMachine(handles[i], states, transitions, 0u),
                  "determinism state machine configure");
        } else if (i == 2u) {
            check(h.animator.configureClip(handles[i], 2u, false, 1.0f),
                  "determinism root motion clip configure");
            check(h.animator.setRootMotionEnabled(handles[i], true),
                  "determinism root motion enable");
        } else {
            check(h.animator.configureClip(handles[i], i % 2u, true,
                                           0.75f + 0.1f * static_cast<f32>(i)),
                  "determinism clip configure");
        }
    }
    const apex::Vec3 eye(0.0f, 1.5f, 10.0f);
    const apex::Camera cam = testCamera(eye, apex::Vec3(0.0f, 1.2f, 0.0f), 4.0f / 3.0f);
    const apex::Mat4 vp = cam.viewProjection();
    const f32 dt = 1.0f / 60.0f;
    const u32 kFrames = 120u;
    double skinSum = 0.0;
    double loopSum = 0.0;
    const auto loopStart = std::chrono::steady_clock::now();
    for (u32 frame = 0u; frame < kFrames; ++frame) {
        if (frame == 20u) {
            check(h.animator.setTrigger(handles[7], "walk"), "determinism state trigger");
        }
        if (frame == 70u) {
            check(h.animator.setTrigger(handles[7], "stop"), "determinism state stop trigger");
        }
        const auto frameStart = std::chrono::steady_clock::now();
        h.animator.fixedUpdate(dt, h.world);
        h.world.updateRenderTransforms(1.0f);
        h.animator.prepareRender(h.world, vp);
        const auto frameEnd = std::chrono::steady_clock::now();
        loopSum += std::chrono::duration<double, std::milli>(frameEnd - frameStart).count();
        skinSum += static_cast<double>(h.animator.stats().lastSkinMs);

        for (u32 i = 0u; i < kCount; ++i) {
            if (!handles[i].valid()) {
                continue;
            }
            const u32 partCount = h.animator.partCount(handles[i]);
            for (u32 p = 0u; p < partCount; ++p) {
                apex::animation::RuntimeAnimPartRange range;
                if (!h.animator.partRange(handles[i], p, range)) {
                    continue;
                }
                for (u32 v = 0u; v < range.vertexCount; ++v) {
                    const apex::renderer::Vertex &vertex =
                        h.geometry.vertices[range.firstVertex + v];
                    hashBytes(result.hash, &vertex.position, sizeof(vertex.position));
                    hashBytes(result.hash, &vertex.normal, sizeof(vertex.normal));
                }
            }
            const apex::animation::RuntimeAnimBounds bounds = h.animator.bounds(handles[i]);
            hashBytes(result.hash, &bounds.min, sizeof(bounds.min));
            hashBytes(result.hash, &bounds.max, sizeof(bounds.max));
            const unsigned char visible = h.animator.isVisible(handles[i]) ? 1u : 0u;
            hashBytes(result.hash, &visible, sizeof(visible));
        }
    }
    const auto loopEnd = std::chrono::steady_clock::now();
    result.frames = kFrames;
    result.avgSkinMs = skinSum / static_cast<double>(kFrames);
    result.avgLoopMs =
        std::chrono::duration<double, std::milli>(loopEnd - loopStart).count() /
        static_cast<double>(kFrames);
    result.vertices = h.animator.stats().skinnedEntities;
    result.triangles = h.animator.stats().skinnedTriangles;
    snapshot.clear();
    for (u32 i = 0u; i < kCount; ++i) {
        if (!handles[i].valid()) {
            continue;
        }
        const u32 partCount = h.animator.partCount(handles[i]);
        for (u32 p = 0u; p < partCount; ++p) {
            apex::animation::RuntimeAnimPartRange range;
            if (!h.animator.partRange(handles[i], p, range)) {
                continue;
            }
            for (u32 v = 0u; v < range.vertexCount; ++v) {
                const apex::renderer::Vertex &vertex =
                    h.geometry.vertices[range.firstVertex + v];
                snapshot.push_back(vertex.position.x);
                snapshot.push_back(vertex.position.y);
                snapshot.push_back(vertex.position.z);
                snapshot.push_back(vertex.normal.x);
                snapshot.push_back(vertex.normal.y);
                snapshot.push_back(vertex.normal.z);
            }
        }
        const apex::animation::RuntimeAnimBounds bounds = h.animator.bounds(handles[i]);
        snapshot.push_back(bounds.min.x);
        snapshot.push_back(bounds.min.y);
        snapshot.push_back(bounds.min.z);
        snapshot.push_back(bounds.max.x);
        snapshot.push_back(bounds.max.y);
        snapshot.push_back(bounds.max.z);
    }
    result.ok = true;
    (void)entities;
    return result;
}

} // namespace

int main()
{
    using namespace apex;
    using namespace apex::assets;
    using namespace apex::animation;

    // 1. Cooked glTF character (.apxb v2) and skinning data round-trip.
    const char *characterPath = "assets/runtime_character.apxb";
    AssetError assetError;
    ModelData character;
    check(loadCookedModel(characterPath, character, &assetError),
          "load cooked glTF character assets/runtime_character.apxb");
    check(character.skins.size() == 1u && character.skins[0].joints.size() == 7u &&
              character.skins[0].inverseBindMatrices.size() == 7u,
          "cooked character has 7-joint skin and inverse bind matrices");
    check(character.nodes.size() == 8u && character.nodes[7].mesh == 0 &&
              character.nodes[7].skin == 0,
          "cooked character mesh node references skin");
    check(character.animations.size() == 2u &&
              std::strcmp(character.animations[0].name, "Idle") == 0 &&
              std::strcmp(character.animations[1].name, "Walk") == 0,
          "cooked character has Idle and Walk animations");
    check(character.meshes.size() == 1u && character.meshes[0].primitives.size() == 10u &&
              character.meshes[0].primitives[0].vertices.size() == 24u,
          "cooked character has 10 skinned primitives");
    if (character.skins.empty() || character.animations.size() < 2u ||
        character.meshes.empty() || character.nodes.size() <= 7u) {
        std::printf("[runtime anim check] missing or invalid character asset\n");
        return 1;
    }
    const MeshVertex &firstVertex = character.meshes[0].primitives[0].vertices[0];
    check(firstVertex.weights[0] > 0.99f && firstVertex.joints[0] == 1u,
          "cooked character vertices carry joint/weight data");
    {
        const char *roundTripPath = "apex_runtime_anim_roundtrip.apxb";
        check(saveCookedModel(character, roundTripPath, &assetError),
              "save cooked model v2 with skin");
        ModelData roundTrip;
        check(loadCookedModel(roundTripPath, roundTrip, &assetError),
              "load cooked model v2 with skin");
        check(roundTrip.skins.size() == 1u && roundTrip.skins[0].joints.size() == 7u &&
                  roundTrip.skins[0].inverseBindMatrices.size() == 7u &&
                  roundTrip.nodes.size() == character.nodes.size() &&
                  roundTrip.nodes[7].skin == 0,
              "cooked v2 round-trip keeps skin and node skin index");
        const MeshVertex &rtVertex =
            roundTrip.meshes.empty() || roundTrip.meshes[0].primitives.empty() ||
                    roundTrip.meshes[0].primitives[0].vertices.empty()
                ? firstVertex
                : roundTrip.meshes[0].primitives[0].vertices[0];
        check(rtVertex.joints[0] == firstVertex.joints[0] &&
                  near(rtVertex.weights[0], firstVertex.weights[0]),
              "cooked v2 round-trip keeps joints and weights");
        std::remove(roundTripPath);
    }

    // Character copy with an added root-translation clip ("Move", clip index 2).
    ModelData animated = character;
    {
        Animation move;
        std::snprintf(move.name, sizeof(move.name), "Move");
        const u32 rootNode = animated.skins[0].joints[0];
        const scene::TransformComponent &rootLocal = animated.nodes[rootNode].local;
        AnimationChannel channel;
        channel.node = rootNode;
        channel.path = AnimationChannel::Path::Translation;
        channel.interpolation = AnimationChannel::Interpolation::Linear;
        channel.times = {0.0f, 1.0f};
        channel.values = {rootLocal.position.x, rootLocal.position.y, rootLocal.position.z,
                          rootLocal.position.x + 1.0f, rootLocal.position.y,
                          rootLocal.position.z};
        move.channels.push_back(channel);
        animated.animations.push_back(move);
    }
    ModelData poseOnly = character;
    poseOnly.animations.clear();

    // 2. Bind pose without animation and skinned bounds/culling.
    {
        Harness h(32u);
        check(h.init(1u), "bind pose harness init");
        RuntimeAnimHandle handle;
        const Entity entity = spawnBound(h, poseOnly, Vec3(0.0f, 0.0f, 0.0f), handle);
        check(entity.valid() && handle.valid(), "bind pose without animation");
        check(h.world.hasSkinnedAnimation(entity) &&
                  h.world.skinnedAnimationAt(entity) != nullptr &&
                  h.world.skinnedAnimationAt(entity)->animatorToken == handle.token(),
              "world stores skinned animation component token");
        h.animator.fixedUpdate(1.0f / 60.0f, h.world);
        h.animator.fixedUpdate(1.0f / 60.0f, h.world);
        h.world.updateRenderTransforms(1.0f);
        const Camera cam = testCamera(Vec3(0.0f, 1.2f, 4.5f), Vec3(0.0f, 1.2f, 0.0f),
                                      4.0f / 3.0f);
        h.animator.prepareRender(h.world, cam.viewProjection());
        check(h.animator.isVisible(handle), "bind pose character visible in frustum");
        const Pose *pose = h.animator.pose(handle);
        const Skeleton *skeleton = h.animator.skeleton(handle);
        check(pose != nullptr && skeleton != nullptr &&
                  pose->joints.size() == skeleton->joints.size() &&
                  pose->joints.size() == 7u,
              "bind pose has skeleton joints");
        if (pose != nullptr && skeleton != nullptr) {
            bool bindMatch = true;
            for (usize j = 0; j < pose->joints.size(); ++j) {
                if (!nearVec3(pose->joints[j].translation, skeleton->joints[j].bindTranslation) ||
                    !near(pose->joints[j].rotation.w, skeleton->joints[j].bindRotation.w)) {
                    bindMatch = false;
                }
            }
            check(bindMatch, "pose without animation keeps bind transforms");
        }
        const u32 partCount = h.animator.partCount(handle);
        check(partCount == character.meshes[0].primitives.size(),
              "runtime animator creates one part per primitive");
        bool verticesMatch = true;
        u32 totalVerts = 0u;
        for (u32 p = 0u; p < partCount; ++p) {
            RuntimeAnimPartRange range;
            check(h.animator.partRange(handle, p, range), "part range valid");
            const MeshPrimitive &primitive = character.meshes[0].primitives[p];
            if (range.vertexCount != primitive.vertices.size()) {
                verticesMatch = false;
                continue;
            }
            totalVerts += range.vertexCount;
            for (u32 v = 0u; v < range.vertexCount; ++v) {
                const renderer::Vertex &out = h.geometry.vertices[range.firstVertex + v];
                if (!nearVec3(out.position, primitive.vertices[v].position, 2e-3f)) {
                    verticesMatch = false;
                }
            }
        }
        check(totalVerts == 240u && verticesMatch,
              "bind pose skinning reproduces original vertex positions");
        const RuntimeAnimBounds bounds = h.animator.bounds(handle);
        check(near(bounds.min.y, 0.0f, 0.02f) && near(bounds.max.y, 2.25f, 0.02f) &&
                  near(bounds.min.x, -0.55f, 0.02f) && near(bounds.max.x, 0.55f, 0.02f),
              "bounds computed from skinned vertices");
        check(h.animator.stats().skinnedEntities == 1u &&
                  h.animator.stats().skinnedTriangles == 120u &&
                  h.animator.stats().culled == 0u,
              "stats count skinned entities and triangles");
        // Cull the same character with a camera looking away.
        const Camera away = testCamera(Vec3(0.0f, 1.2f, 4.5f), Vec3(0.0f, 1.2f, 20.0f),
                                       4.0f / 3.0f);
        h.animator.prepareRender(h.world, away.viewProjection());
        check(!h.animator.isVisible(handle) && h.animator.stats().culled == 1u &&
                  h.animator.stats().skinnedEntities == 0u,
              "bounds used for frustum culling");
    }

    // 3. Looping clip, clamping, events, state machine and root motion.
    {
        Harness h(32u);
        check(h.init(1u), "animation harness init");
        const Camera cam = testCamera(Vec3(0.0f, 1.2f, 4.5f), Vec3(0.0f, 1.2f, 0.0f),
                                      4.0f / 3.0f);
        const f32 dt = 1.0f / 60.0f;

        // Looping Walk clip with a clip event at t=0.5.
        EventLog loopLog;
        RuntimeAnimHandle loopHandle;
        const Entity loopEntity =
            spawnBound(h, animated, Vec3(0.0f, 0.0f, 0.0f), loopHandle);
        check(loopEntity.valid() && loopHandle.valid(), "bind looping clip entity");
        check(h.animator.addClipEvent(loopHandle, 1u, 0.5f, "foot"),
              "add clip event");
        check(h.animator.configureClip(loopHandle, 1u, true, 1.0f),
              "configure looping Walk clip");
        check(h.animator.setEventCallback(loopHandle, collectEvent, &loopLog),
              "set event callback");
        const std::vector<AnimationClip> *clips = h.animator.clips(loopHandle);
        check(clips != nullptr && clips->size() == 3u &&
                  std::strcmp((*clips)[0].name, "Idle") == 0 &&
                  std::strcmp((*clips)[1].name, "Walk") == 0 &&
                  std::strcmp((*clips)[2].name, "Move") == 0,
              "imported clips names");
        for (u32 i = 0u; i < 15u; ++i) {
            h.animator.fixedUpdate(dt, h.world);
        }
        const Pose quarterPose = poseCopy(h.animator, loopHandle);
        check(near(h.animator.currentTime(loopHandle), 0.25f, 1e-3f),
              "loop clip time at 0.25s");
        for (u32 i = 0u; i < 60u; ++i) {
            h.animator.fixedUpdate(dt, h.world);
        }
        check(near(h.animator.currentTime(loopHandle), 0.25f, 1e-3f),
              "loop clip wraps at duration");
        check(nearPose(quarterPose, *h.animator.pose(loopHandle), 2e-4f),
              "looping clip pose repeats after one period");
        check(countEvents(loopLog, AnimationEvent::Type::Clip, "foot") == 1u,
              "clip event fires once per loop crossing");
        bool loopEventFields = false;
        for (u32 i = 0u; i < std::min(loopLog.count, 256u); ++i) {
            if (loopLog.entries[i].type == AnimationEvent::Type::Clip &&
                std::strcmp(loopLog.entries[i].name, "foot") == 0) {
                loopEventFields = loopLog.entries[i].state == 1u &&
                                  near(loopLog.entries[i].time, 0.5f, 1e-4f) &&
                                  loopLog.lastEntitySlot == loopEntity.index;
            }
        }
        check(loopEventFields, "clip event state/time/entity slot fields");

        // Non-looping clip clamps at its duration.
        RuntimeAnimHandle noLoopHandle;
        const Entity noLoopEntity =
            spawnBound(h, animated, Vec3(2.0f, 0.0f, 0.0f), noLoopHandle);
        check(noLoopEntity.valid() && h.animator.configureClip(noLoopHandle, 1u, false, 1.0f),
              "configure non-loop Walk clip");
        for (u32 i = 0u; i < 90u; ++i) {
            h.animator.fixedUpdate(dt, h.world);
        }
        check(near(h.animator.currentTime(noLoopHandle), 1.0f, 1e-4f),
              "non-loop clip clamps at duration");
        for (u32 i = 0u; i < 10u; ++i) {
            h.animator.fixedUpdate(dt, h.world);
        }
        check(near(h.animator.currentTime(noLoopHandle), 1.0f, 1e-4f),
              "non-loop clip stays clamped");
        const Pose *endPose = h.animator.pose(noLoopHandle);
        check(endPose != nullptr && endPose->joints.size() > 1u &&
                  near(endPose->joints[5].rotation.x, 0.0f, 1e-3f) &&
                  near(endPose->joints[5].rotation.w, 1.0f, 1e-3f),
              "non-loop Walk clip ends at bind rotations");

        // Root motion moves the entity; pose root stays at bind.
        RuntimeAnimHandle moveHandle;
        const Entity moveEntity =
            spawnBound(h, animated, Vec3(0.0f, 0.0f, 0.0f), moveHandle);
        check(moveEntity.valid() && h.animator.configureClip(moveHandle, 2u, false, 1.0f),
              "configure root-motion Move clip");
        check(h.animator.setRootMotionEnabled(moveHandle, true), "enable root motion");
        for (u32 i = 0u; i < 60u; ++i) {
            h.animator.fixedUpdate(dt, h.world);
        }
        const Vec3 moved = h.world.localPosition(moveEntity);
        check(near(moved.x, 1.0f, 0.02f) && near(moved.y, 0.0f, 1e-3f) &&
                  near(moved.z, 0.0f, 1e-3f),
              "root motion translates the entity by clip delta");
        const Pose *movePose = h.animator.pose(moveHandle);
        check(movePose != nullptr && movePose->joints.size() == 7u &&
                  near(movePose->joints[0].translation.x, 0.0f, 1e-4f) &&
                  near(movePose->joints[0].translation.y, 1.0f, 1e-4f),
              "root motion keeps pose root at bind transform");
        h.world.updateRenderTransforms(1.0f);
        h.animator.prepareRender(h.world, cam.viewProjection());
        check(h.animator.isVisible(moveHandle), "root-motion character visible");
        {
            RuntimeAnimPartRange range;
            check(h.animator.partRange(moveHandle, 0u, range), "root part range");
            const MeshVertex &src = character.meshes[0].primitives[0].vertices[0];
            const renderer::Vertex &out = h.geometry.vertices[range.firstVertex];
            check(near(out.position.x, src.position.x + 1.0f, 0.02f) &&
                      near(out.position.y, src.position.y, 0.02f),
                  "skinned vertices follow root-motion entity position");
        }

        // Root motion disabled: entity stays, root pose keeps the clip translation.
        RuntimeAnimHandle fixedHandle;
        const Entity fixedEntity =
            spawnBound(h, animated, Vec3(0.0f, 0.0f, 0.0f), fixedHandle);
        check(fixedEntity.valid() && h.animator.configureClip(fixedHandle, 2u, false, 1.0f) &&
                  h.animator.setRootMotionEnabled(fixedHandle, false),
              "configure root motion disabled");
        for (u32 i = 0u; i < 60u; ++i) {
            h.animator.fixedUpdate(dt, h.world);
        }
        const Vec3 still = h.world.localPosition(fixedEntity);
        check(near(still.x, 0.0f, 1e-4f) && near(still.y, 0.0f, 1e-4f),
              "root motion disabled leaves entity still");
        const Pose *rawPose = h.animator.pose(fixedHandle);
        check(rawPose != nullptr && rawPose->joints.size() == 7u &&
                  near(rawPose->joints[0].translation.x, 1.0f, 0.02f),
              "root motion disabled keeps animated root in pose");

        // State machine idle -> walk -> idle with events.
        EventLog smLog;
        RuntimeAnimHandle smHandle;
        const Entity smEntity =
            spawnBound(h, animated, Vec3(-2.0f, 0.0f, 0.0f), smHandle);
        check(smEntity.valid(), "bind state machine entity");
        check(h.animator.setRootMotionEnabled(smHandle, false),
              "disable root motion for state machine");
        check(h.animator.addClipEvent(smHandle, 1u, 0.5f, "step"),
              "state machine walk clip event");
        check(h.animator.setEventCallback(smHandle, collectEvent, &smLog),
              "state machine callback");
        std::vector<StateDef> states(2);
        std::snprintf(states[0].name, sizeof(states[0].name), "idle");
        states[0].clip = 0u;
        states[0].loop = true;
        states[0].speed = 1.0f;
        std::snprintf(states[1].name, sizeof(states[1].name), "walk");
        states[1].clip = 1u;
        states[1].loop = true;
        states[1].speed = 1.0f;
        std::vector<TransitionDef> transitions(2);
        transitions[0].from = 0u;
        transitions[0].to = 1u;
        transitions[0].duration = 0.2f;
        std::snprintf(transitions[0].trigger, sizeof(transitions[0].trigger), "walk");
        transitions[1].from = 1u;
        transitions[1].to = 0u;
        transitions[1].duration = 0.2f;
        std::snprintf(transitions[1].trigger, sizeof(transitions[1].trigger), "stop");
        check(h.animator.configureStateMachine(smHandle, states, transitions, 0u),
              "configure state machine");
        check(h.animator.currentState(smHandle) == 0u && !h.animator.inTransition(smHandle),
              "state machine starts in idle");
        check(h.animator.setTrigger(smHandle, "walk"), "set walk trigger");
        h.animator.fixedUpdate(dt, h.world);
        check(h.animator.inTransition(smHandle) && h.animator.currentState(smHandle) == 0u &&
                  h.animator.targetState(smHandle) == 1u,
              "state machine enters transition to walk");
        check(countEvents(smLog, AnimationEvent::Type::StateExit, "idle") == 1u &&
                  countEvents(smLog, AnimationEvent::Type::StateEnter, "walk") == 1u,
              "state machine emits idle exit and walk enter");
        for (u32 i = 0u; i < 12u; ++i) {
            h.animator.fixedUpdate(dt, h.world);
        }
        check(!h.animator.inTransition(smHandle) && h.animator.currentState(smHandle) == 1u,
              "state machine finishes transition to walk");
        check(countEventType(smLog, AnimationEvent::Type::TransitionEnd) >= 1u,
              "state machine emits transition end");
        for (u32 i = 0u; i < 24u; ++i) {
            h.animator.fixedUpdate(dt, h.world);
        }
        check(countEvents(smLog, AnimationEvent::Type::Clip, "step") >= 1u,
              "state machine forwards walk clip event");
        const Pose *walkPose = h.animator.pose(smHandle);
        check(walkPose != nullptr && walkPose->joints.size() > 5u &&
                  std::fabs(walkPose->joints[5].rotation.x) > 0.02f,
              "state machine walk pose is animated");
        check(h.animator.setTrigger(smHandle, "stop"), "set stop trigger");
        h.animator.fixedUpdate(dt, h.world);
        check(h.animator.inTransition(smHandle) && h.animator.targetState(smHandle) == 0u,
              "state machine transitions back to idle");
        check(countEvents(smLog, AnimationEvent::Type::StateExit, "walk") == 1u &&
                  countEvents(smLog, AnimationEvent::Type::StateEnter, "idle") == 1u,
              "state machine emits walk exit and idle enter");
        for (u32 i = 0u; i < 15u; ++i) {
            h.animator.fixedUpdate(dt, h.world);
        }
        check(!h.animator.inTransition(smHandle) && h.animator.currentState(smHandle) == 0u,
              "state machine finishes transition back to idle");
    }

    // 4. Determinism at 1 vs 4 worker threads and skinning time.
    {
        std::vector<f32> snapshot1;
        std::vector<f32> snapshot4;
        const SimResult one = runSimulation(animated, 1u, snapshot1);
        const SimResult four = runSimulation(animated, 4u, snapshot4);
        check(one.ok && four.ok, "determinism simulations completed");
        check(one.hash == four.hash, "1-thread and 4-thread per-frame hash identical");
        check(snapshot1.size() == snapshot4.size() && !snapshot1.empty() &&
                  std::memcmp(snapshot1.data(), snapshot4.data(),
                              snapshot1.size() * sizeof(f32)) == 0,
              "1-thread and 4-thread skinned vertices/bounds bit-identical");
        check(one.frames == 120u && one.vertices == 8u, "determinism used 8 characters");
        const unsigned charCount = static_cast<unsigned>(
            snapshot1.empty() ? 0u : (snapshot1.size() / 8u - 6u) / 6u);
        std::printf("[runtime anim check] skinning 8 characters (%u verts/char, "
                    "%u tris/frame): 1 thread avg %.4f ms/frame (loop %.4f ms), "
                    "4 threads avg %.4f ms/frame (loop %.4f ms)\n",
                    charCount, static_cast<unsigned>(one.triangles),
                    one.avgSkinMs, one.avgLoopMs, four.avgSkinMs, four.avgLoopMs);
    }

    // 5. Zero allocations per frame (fixed step, skinning, command buffer, raster)
    //    and CPU raster pixel proof of the skinned character.
    {
        Harness h(32u);
        check(h.init(4u), "zero-allocation harness init with 4 threads");
        RuntimeAnimHandle handles[3]{};
        EventLog allocLog;
        for (u32 i = 0u; i < 3u; ++i) {
            const Entity e = spawnBound(h, animated, Vec3((static_cast<f32>(i) - 1.0f) * 1.5f,
                                                         0.0f, 0.0f),
                                        handles[i]);
            check(e.valid() && handles[i].valid(), "zero-alloc bind character");
            check(h.animator.setEventCallback(handles[i], collectEvent, &allocLog),
                  "zero-alloc event callback");
        }
        check(h.animator.configureClip(handles[0], 1u, true, 1.0f),
              "zero-alloc walk clip");
        check(h.animator.configureClip(handles[1], 0u, true, 1.0f),
              "zero-alloc idle clip");
        check(h.animator.addClipEvent(handles[1], 0u, 0.04f, "breath"),
              "zero-alloc clip event");
        check(h.animator.configureClip(handles[2], 2u, false, 1.0f),
              "zero-alloc root clip");
        check(h.animator.setRootMotionEnabled(handles[2], true),
              "zero-alloc root enabled");
        h.world.updateRenderTransforms(1.0f);
        const Camera cam = testCamera(Vec3(0.0f, 1.3f, 5.5f), Vec3(0.0f, 1.2f, 0.0f),
                                      4.0f / 3.0f);
        const Mat4 vp = cam.viewProjection();

        renderer::Renderer cmdRenderer;
        check(cmdRenderer.init(h.arena, 64u), "command renderer init");
        backend::CpuRaster raster;
        renderer::ShadowConfig shadowCfg;
        shadowCfg.quality = renderer::ShadowQuality::Off;
        check(raster.init(h.arena, 160u, 120u, backend::CpuRaster::AntiAliasing::Off,
                          shadowCfg),
              "cpu raster init");
        u32 target[160u * 120u]{};
        u32 background[160u * 120u]{};
        renderer::LinearAtlas *linearAtlas =
            renderer::buildLinearAtlas(h.arena, renderer::buildTextureAtlas(h.arena));
        check(linearAtlas != nullptr, "linear atlas");
        renderer::LightBuffer lights;
        lights.count = 1u;
        lights.lights[0].type = renderer::LightType::Directional;
        lights.lights[0].direction = normalize(Vec3(0.3f, -0.6f, -0.8f));
        lights.lights[0].color = Vec3(1.0f, 1.0f, 1.0f);
        lights.lights[0].intensity = 3.0f;
        const Vec3 clear(0.02f, 0.02f, 0.03f);

        const auto drawAll = [&]() {
            cmdRenderer.begin(clear);
            for (u32 i = 0u; i < 3u; ++i) {
                if (!h.animator.isVisible(handles[i])) {
                    continue;
                }
                const u32 partCount = h.animator.partCount(handles[i]);
                for (u32 p = 0u; p < partCount; ++p) {
                    RuntimeAnimPartRange range;
                    if (!h.animator.partRange(handles[i], p, range)) {
                        continue;
                    }
                    const MeshPrimitive &primitive = character.meshes[0].primitives[p];
                    const Material &srcMat =
                        character.materials[static_cast<usize>(primitive.material)];
                    const renderer::Material material{srcMat.roughness, srcMat.metallic,
                                                      srcMat.emissive};
                    cmdRenderer.drawImported(range.firstVertex, range.firstIndex,
                                             range.indexCount,
                                             static_cast<u32>(renderer::TextureId::White),
                                             packColor(srcMat.baseColor), Mat4::identity(),
                                             vp, material, srcMat.doubleSided);
                }
            }
            cmdRenderer.end();
        };
        cmdRenderer.begin(clear);
        cmdRenderer.end();
        raster.execute(cmdRenderer.commands(), cmdRenderer.commandCount(), background,
                       h.geometry, linearAtlas, lights, clear, cam.viewInfo(), nullptr);
        // Warm up raster tile bins and dynamic buffers.
        for (u32 warm = 0u; warm < 2u; ++warm) {
            h.animator.fixedUpdate(1.0f / 60.0f, h.world);
            h.world.updateRenderTransforms(1.0f);
            h.animator.prepareRender(h.world, vp);
            drawAll();
            raster.execute(cmdRenderer.commands(), cmdRenderer.commandCount(), target,
                           h.geometry, linearAtlas, lights, clear, cam.viewInfo(), nullptr);
        }
        g_allocations = 0;
        g_countAllocations = true;
        for (u32 frame = 0u; frame < 4u; ++frame) {
            h.animator.fixedUpdate(1.0f / 60.0f, h.world);
            h.world.updateRenderTransforms(1.0f);
            h.animator.prepareRender(h.world, vp);
            drawAll();
            raster.execute(cmdRenderer.commands(), cmdRenderer.commandCount(), target,
                           h.geometry, linearAtlas, lights, clear, cam.viewInfo(), nullptr);
        }
        g_countAllocations = false;
        check(g_allocations == 0u, "zero allocations per fixed/render/raster frame");
        u32 litPixels = 0u;
        for (u32 i = 0u; i < 160u * 120u; ++i) {
            if (target[i] != background[i]) {
                ++litPixels;
            }
        }
        check(litPixels > 1500u, "skinned character visibly rasterized on CPU");
        check(raster.frameStats().triangles >= 120u && cmdRenderer.commandCount() >= 33u,
              "skinned character triangles submitted to raster");
        check(allocLog.count > 0u, "events delivered during frame loop");
        std::printf("[runtime anim check] CPU draw: %u lit pixels, %llu triangles, "
                    "%llu shaded pixels (3 skinned characters, 48 ms simulated)\n",
                    static_cast<unsigned>(litPixels),
                    static_cast<unsigned long long>(raster.frameStats().triangles),
                    static_cast<unsigned long long>(raster.frameStats().pixels));
        raster.shutdown();
    }

    if (failures == 0) {
        std::printf("[runtime anim check] cooked character, bind pose, loop/clamp, events, "
                    "state machine, root motion, culling, determinism 1/4 threads, "
                    "zero-allocation frames: all rules ok\n");
        return 0;
    }
    std::printf("[runtime anim check] %d failure(s)\n", failures);
    return 1;
}
