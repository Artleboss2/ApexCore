#include "animation/runtime_anim.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "animation/gltf_anim.h"
#include "core/world.h"
#include "renderer/patch.h"

namespace apex::animation {

namespace {

Vec3 rotateByQuat(Quat q, Vec3 v) noexcept
{
    const Quat p(v.x, v.y, v.z, 0.0f);
    const Quat qc(-q.x, -q.y, -q.z, q.w);
    const Quat r = quatMultiply(quatMultiply(q, p), qc);
    return Vec3(r.x, r.y, r.z);
}

bool rotationIsIdentity(Quat q) noexcept
{
    return std::fabs(q.x) + std::fabs(q.y) + std::fabs(q.z) < 1e-7f &&
           std::fabs(std::fabs(q.w) - 1.0f) < 1e-7f;
}

} // namespace

RuntimeAnimator::~RuntimeAnimator()
{
    shutdown();
}

bool RuntimeAnimator::init(renderer::Geometry &geometry) noexcept
{
    if (geometry.vertices == nullptr || geometry.indices == nullptr ||
        geometry.skinnedVertexCapacity == 0u || geometry.skinnedIndexCapacity == 0u) {
        return false;
    }
    stopWorkers();
    geometry_ = &geometry;
    vertexCursor_ = 0u;
    indexCursor_ = 0u;
    nextGeneration_ = 1u;
    for (Slot &slot : slots_) {
        slot = Slot{};
    }
    stats_ = RuntimeAnimStats{};
    return true;
}

void RuntimeAnimator::shutdown() noexcept
{
    stopWorkers();
    for (Slot &slot : slots_) {
        slot = Slot{};
    }
    geometry_ = nullptr;
    vertexCursor_ = 0u;
    indexCursor_ = 0u;
    stats_ = RuntimeAnimStats{};
}

void RuntimeAnimator::startWorkers() noexcept
{
    const u32 wanted = threadCount_ > 1u ? threadCount_ - 1u : 0u;
    if (wanted == 0u || wanted > kMaxWorkers - 1u) {
        workerCount_ = 0u;
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_ = false;
        generation_ = 0u;
        workersDone_ = 0u;
        workerCount_ = wanted;
    }
    for (u32 i = 0u; i < wanted; ++i) {
        workers_[i] = std::thread(&RuntimeAnimator::workerMain, this);
    }
}

void RuntimeAnimator::stopWorkers() noexcept
{
    if (workerCount_ == 0u) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_ = true;
        ++generation_;
    }
    cvStart_.notify_all();
    for (u32 i = 0u; i < workerCount_; ++i) {
        if (workers_[i].joinable()) {
            workers_[i].join();
        }
        workers_[i] = std::thread();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        quit_ = false;
        workerCount_ = 0u;
        workersDone_ = 0u;
        generation_ = 0u;
    }
}

void RuntimeAnimator::setThreadCount(u32 count) noexcept
{
    if (count < 1u) {
        count = 1u;
    }
    if (count > kMaxWorkers) {
        count = kMaxWorkers;
    }
    if (count == threadCount_) {
        return;
    }
    stopWorkers();
    threadCount_ = count;
    startWorkers();
}

void RuntimeAnimator::workerMain() noexcept
{
    u32 seen = 0u;
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cvStart_.wait(lock, [this, seen] { return quit_ || generation_ != seen; });
            if (quit_) {
                return;
            }
            seen = generation_;
        }
        processJobs();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++workersDone_;
            if (workersDone_ >= workerCount_) {
                cvDone_.notify_one();
            }
        }
    }
}

void RuntimeAnimator::processJobs() noexcept
{
    const u32 count = jobCount_;
    for (;;) {
        const u32 job = nextJob_.fetch_add(1u, std::memory_order_relaxed);
        if (job >= count) {
            break;
        }
        skinSlot(jobs_[job].slotIndex, jobs_[job].model);
    }
}

bool RuntimeAnimator::validSlot(RuntimeAnimHandle handle) const noexcept
{
    if (!handle.valid() || handle.index >= kMaxAnimators) {
        return false;
    }
    const Slot &slot = slots_[handle.index];
    return slot.alive && slot.generation == (handle.generation & 0xFFFFu);
}

RuntimeAnimator::Slot *RuntimeAnimator::slotFor(RuntimeAnimHandle handle) noexcept
{
    return validSlot(handle) ? &slots_[handle.index] : nullptr;
}

const RuntimeAnimator::Slot *RuntimeAnimator::slotFor(RuntimeAnimHandle handle) const noexcept
{
    return validSlot(handle) ? &slots_[handle.index] : nullptr;
}

bool RuntimeAnimator::valid(RuntimeAnimHandle handle) const noexcept
{
    return validSlot(handle);
}

RuntimeAnimHandle RuntimeAnimator::bind(u32 entitySlot, u32 entityGeneration,
                                        const assets::ModelData &model) noexcept
{
    if (geometry_ == nullptr || geometry_->vertices == nullptr || geometry_->indices == nullptr ||
        geometry_->skinnedVertexCapacity == 0u || geometry_->skinnedIndexCapacity == 0u) {
        return RuntimeAnimHandle{};
    }
    ImportedAnimation imported;
    if (!importGltfAnimation(model, imported)) {
        return RuntimeAnimHandle{};
    }
    if (imported.skeleton.joints.empty() || imported.meshes.empty()) {
        return RuntimeAnimHandle{};
    }

    u32 index = kMaxAnimators;
    for (u32 i = 0u; i < kMaxAnimators; ++i) {
        if (!slots_[i].alive) {
            index = i;
            break;
        }
    }
    if (index >= kMaxAnimators) {
        return RuntimeAnimHandle{};
    }

    u64 totalVerts = 0u;
    u64 totalIndices = 0u;
    for (const SkinnedMesh &mesh : imported.meshes) {
        totalVerts += mesh.vertices.size();
        totalIndices += mesh.indices.size();
    }
    if (totalVerts > geometry_->skinnedVertexCapacity - vertexCursor_ ||
        totalIndices > geometry_->skinnedIndexCapacity - indexCursor_) {
        return RuntimeAnimHandle{};
    }

    Slot &slot = slots_[index];
    slot = Slot{};
    slot.alive = true;
    slot.generation = nextGeneration_++;
    if (nextGeneration_ == 0u || nextGeneration_ > 0xFFFFu) {
        nextGeneration_ = 1u;
    }
    slot.entitySlot = entitySlot;
    slot.entityGeneration = entityGeneration;
    slot.skeleton = std::move(imported.skeleton);
    slot.clips = std::move(imported.clips);
    slot.meshes = std::move(imported.meshes);
    slot.parts.resize(slot.meshes.size());

    for (u32 p = 0u; p < slot.meshes.size(); ++p) {
        const SkinnedMesh &mesh = slot.meshes[p];
        Part &part = slot.parts[p];
        part.vertexCount = static_cast<u32>(mesh.vertices.size());
        part.indexCount = static_cast<u32>(mesh.indices.size());
        part.firstVertex = geometry_->skinnedVertexBase + vertexCursor_;
        part.firstIndex = geometry_->skinnedIndexBase + indexCursor_;
        vertexCursor_ += part.vertexCount;
        indexCursor_ += part.indexCount;
        for (u32 i = 0u; i < part.indexCount; ++i) {
            geometry_->indices[part.firstIndex + i] = mesh.indices[i];
        }
        part.tangents.assign(part.vertexCount, Vec3(1.0f, 0.0f, 0.0f));
        part.tangentSigns.assign(part.vertexCount, 1.0f);
        part.output.positions.resize(part.vertexCount);
        part.output.normals.resize(part.vertexCount);
    }

    const usize jointCount = slot.skeleton.joints.size();
    slot.pose.joints.resize(jointCount);
    for (usize j = 0u; j < jointCount; ++j) {
        const Joint &joint = slot.skeleton.joints[j];
        slot.pose.joints[j].translation = joint.bindTranslation;
        slot.pose.joints[j].rotation = joint.bindRotation;
        slot.pose.joints[j].scale = joint.bindScale;
    }
    slot.paletteScratch.resize(jointCount);
    slot.worldScratch.resize(jointCount);
    slot.readyScratch.resize(jointCount);
    if (jointCount > 0u) {
        slot.skeleton.computeWorld(slot.pose, slot.worldScratch, slot.readyScratch);
        slot.previousRootWorld = slot.worldScratch[0];
        slot.hasPreviousRoot = true;
    }
    slot.loop = slot.clips.empty() ? true : slot.clips[0].loop;
    slot.speed = 1.0f;
    slot.rootMotionEnabled = true;
    slot.clipIndex = 0u;
    slot.clipTime = 0.0f;
    slot.visible = false;
    slot.boundsValid = false;

    RuntimeAnimHandle handle;
    handle.index = index;
    handle.generation = slot.generation;
    return handle;
}

void RuntimeAnimator::release(RuntimeAnimHandle handle) noexcept
{
    if (validSlot(handle)) {
        slots_[handle.index] = Slot{};
    }
}

bool RuntimeAnimator::configureClip(RuntimeAnimHandle handle, u32 clip, bool loop,
                                    f32 speed) noexcept
{
    Slot *slot = slotFor(handle);
    if (slot == nullptr || clip >= slot->clips.size()) {
        return false;
    }
    slot->clipIndex = clip;
    slot->loop = loop;
    slot->speed = speed > 0.0f ? speed : 0.0f;
    slot->clipTime = 0.0f;
    slot->hasMachine = false;
    if (!slot->skeleton.joints.empty()) {
        const Joint &root = slot->skeleton.joints[0];
        slot->previousRootWorld =
            mat4FromTRS(root.bindTranslation, root.bindRotation, root.bindScale);
        slot->hasPreviousRoot = true;
    } else {
        slot->hasPreviousRoot = false;
    }
    return true;
}

bool RuntimeAnimator::configureStateMachine(RuntimeAnimHandle handle,
                                            const std::vector<StateDef> &states,
                                            const std::vector<TransitionDef> &transitions,
                                            u32 initialState) noexcept
{
    Slot *slot = slotFor(handle);
    if (slot == nullptr) {
        return false;
    }
    if (!slot->machine.init(&slot->skeleton, &slot->clips, states, transitions, initialState)) {
        return false;
    }
    slot->machine.setRootMotionEnabled(slot->rootMotionEnabled);
    slot->hasMachine = true;
    slot->hasPreviousRoot = false;
    return true;
}

bool RuntimeAnimator::setLoop(RuntimeAnimHandle handle, bool loop) noexcept
{
    Slot *slot = slotFor(handle);
    if (slot == nullptr) {
        return false;
    }
    slot->loop = loop;
    return true;
}

bool RuntimeAnimator::setSpeed(RuntimeAnimHandle handle, f32 speed) noexcept
{
    Slot *slot = slotFor(handle);
    if (slot == nullptr) {
        return false;
    }
    slot->speed = speed > 0.0f ? speed : 0.0f;
    return true;
}

bool RuntimeAnimator::setRootMotionEnabled(RuntimeAnimHandle handle, bool enabled) noexcept
{
    Slot *slot = slotFor(handle);
    if (slot == nullptr) {
        return false;
    }
    slot->rootMotionEnabled = enabled;
    if (slot->hasMachine) {
        slot->machine.setRootMotionEnabled(enabled);
    }
    return true;
}

bool RuntimeAnimator::setTrigger(RuntimeAnimHandle handle, const char *name) noexcept
{
    Slot *slot = slotFor(handle);
    if (slot == nullptr || !slot->hasMachine) {
        return false;
    }
    slot->machine.setTrigger(name);
    return true;
}

bool RuntimeAnimator::setState(RuntimeAnimHandle handle, u32 state, f32 fade) noexcept
{
    Slot *slot = slotFor(handle);
    if (slot == nullptr || !slot->hasMachine) {
        return false;
    }
    slot->machine.setState(state, fade);
    return true;
}

bool RuntimeAnimator::setEventCallback(RuntimeAnimHandle handle, RuntimeAnimCallback callback,
                                       void *user) noexcept
{
    Slot *slot = slotFor(handle);
    if (slot == nullptr) {
        return false;
    }
    slot->callback = callback;
    slot->callbackUser = user;
    return true;
}

bool RuntimeAnimator::addClipEvent(RuntimeAnimHandle handle, u32 clip, f32 time,
                                   const char *name) noexcept
{
    Slot *slot = slotFor(handle);
    if (slot == nullptr || clip >= slot->clips.size() || name == nullptr) {
        return false;
    }
    slot->clips[clip].addEvent(time, name);
    return true;
}

bool RuntimeAnimator::entityAlive(const Slot &slot, ::apex::World &world) const noexcept
{
    return world.isAlive(slot.entitySlot) &&
           world.entityAt(slot.entitySlot).generation == slot.entityGeneration;
}

void RuntimeAnimator::emitPlainClipEvents(Slot &slot, const AnimationClip &clip, f32 from,
                                         f32 to) noexcept
{
    if (clip.events.empty()) {
        return;
    }
    const auto emitRange = [&](f32 rangeFrom, f32 rangeTo) {
        for (const ClipEvent &clipEvent : clip.events) {
            if (clipEvent.time <= rangeFrom || clipEvent.time > rangeTo) {
                continue;
            }
            AnimationEvent event;
            event.type = AnimationEvent::Type::Clip;
            std::memcpy(event.name, clipEvent.name, sizeof(event.name));
            event.name[sizeof(event.name) - 1u] = '\0';
            event.state = slot.clipIndex;
            event.time = clipEvent.time;
            ++stats_.events;
            if (slot.callback != nullptr) {
                slot.callback(slot.callbackUser, slot.entitySlot, event);
            }
        }
    };
    if (slot.loop && clip.duration > 0.0f && to < from) {
        emitRange(from, clip.duration);
        emitRange(-1.0f, to);
    } else {
        emitRange(from, to);
    }
}

void RuntimeAnimator::applyRootMotion(Slot &slot, ::apex::World &world,
                                      const RootMotion &motion) noexcept
{
    const Entity entity = world.entityAt(slot.entitySlot);
    if (!entity.valid() || entity.generation != slot.entityGeneration) {
        return;
    }
    const Vec3 delta = motion.deltaTranslation;
    if (delta.x != 0.0f || delta.y != 0.0f || delta.z != 0.0f) {
        const Quat facing = world.localRotationQuat(entity);
        Vec3 moved = rotateByQuat(facing, delta);
        const Vec3 scale = world.localScale(entity);
        moved = Vec3(moved.x * scale.x, moved.y * scale.y, moved.z * scale.z);
        world.setPosition(entity, world.localPosition(entity) + moved);
    }
    if (!rotationIsIdentity(motion.deltaRotation)) {
        const Quat facing = world.localRotationQuat(entity);
        world.setLocalRotation(entity,
                               quatNormalize(quatMultiply(facing, motion.deltaRotation)));
    }
}

void RuntimeAnimator::updateSlotFixed(u32 slotIndex, f32 dt, ::apex::World &world) noexcept
{
    Slot &slot = slots_[slotIndex];
    if (!slot.alive) {
        return;
    }
    if (!entityAlive(slot, world)) {
        slot.visible = false;
        return;
    }
    if (slot.clips.empty()) {
        return;
    }

    RootMotion rootMotion;
    if (slot.hasMachine) {
        const f32 step = dt * slot.speed;
        slot.machine.update(step, slot.pose, rootMotion);
        for (const AnimationEvent &event : slot.machine.events()) {
            ++stats_.events;
            if (slot.callback != nullptr) {
                slot.callback(slot.callbackUser, slot.entitySlot, event);
            }
        }
        if (!slot.rootMotionEnabled) {
            rootMotion = RootMotion{};
        }
    } else {
        if (slot.clipIndex >= slot.clips.size()) {
            slot.clipIndex = 0u;
        }
        const AnimationClip &clip = slot.clips[slot.clipIndex];
        const f32 previous = slot.clipTime;
        f32 next = previous + dt * slot.speed;
        bool wrapped = false;
        if (clip.duration <= 0.0f) {
            next = 0.0f;
        } else if (slot.loop) {
            next = std::fmod(next, clip.duration);
            if (next < 0.0f) {
                next += clip.duration;
            }
            wrapped = next < previous;
        } else {
            next = clampf(next, 0.0f, clip.duration);
        }
        slot.clipTime = next;
        emitPlainClipEvents(slot, clip, previous, next);
        sampleClip(clip, slot.skeleton, next, slot.loop, slot.pose);

        if (slot.rootMotionEnabled && slot.skeleton.jointCount() > 0u) {
            slot.skeleton.computeWorld(slot.pose, slot.worldScratch, slot.readyScratch);
            const Mat4 rootWorld = slot.worldScratch[0];
            if (slot.hasPreviousRoot && !wrapped) {
                const Mat4 delta = mat4Inverse(slot.previousRootWorld) * rootWorld;
                rootMotion.deltaTranslation = Vec3(delta.m[12], delta.m[13], delta.m[14]);
                rootMotion.deltaRotation = quatFromMat4(delta);
            }
            slot.previousRootWorld = rootWorld;
            slot.hasPreviousRoot = true;
            const Joint &root = slot.skeleton.joints[0];
            slot.pose.joints[0].translation = root.bindTranslation;
            slot.pose.joints[0].rotation = root.bindRotation;
            slot.pose.joints[0].scale = root.bindScale;
        }
    }
    if (slot.rootMotionEnabled) {
        applyRootMotion(slot, world, rootMotion);
    }
}

void RuntimeAnimator::fixedUpdate(f32 dt, ::apex::World &world) noexcept
{
    if (dt < 0.0f) {
        dt = 0.0f;
    }
    stats_.events = 0u;
    for (u32 i = 0u; i < kMaxAnimators; ++i) {
        if (slots_[i].alive) {
            updateSlotFixed(i, dt, world);
        }
    }
}

void RuntimeAnimator::skinSlot(u32 slotIndex, const Mat4 &model) noexcept
{
    if (geometry_ == nullptr || slotIndex >= kMaxAnimators) {
        return;
    }
    Slot &slot = slots_[slotIndex];
    if (!slot.alive) {
        return;
    }
    slot.skinMatrix = model;
    slot.skeleton.computeSkinPalette(slot.pose, model, slot.paletteScratch, slot.worldScratch,
                                     slot.readyScratch);
    const f32 big = 1e30f;
    Vec3 boundsMin(big, big, big);
    Vec3 boundsMax(-big, -big, -big);
    bool any = false;
    u32 triangles = 0u;
    for (u32 p = 0u; p < slot.meshes.size(); ++p) {
        const SkinnedMesh &mesh = slot.meshes[p];
        Part &part = slot.parts[p];
        if (part.vertexCount == 0u || part.indexCount == 0u) {
            continue;
        }
        skinMeshCPU(mesh, slot.paletteScratch, part.output);
        for (u32 i = 0u; i < part.vertexCount; ++i) {
            const Vec3 pos = part.output.positions[i];
            const Vec3 nor = part.output.normals[i];
            renderer::Vertex &dst = geometry_->vertices[part.firstVertex + i];
            dst.position = pos;
            dst.normal = nor;
            dst.uv = mesh.vertices[i].uv;
            dst.tangent = part.tangents[i];
            dst.tangentSign = part.tangentSigns[i];
            if (pos.x < boundsMin.x) boundsMin.x = pos.x;
            if (pos.y < boundsMin.y) boundsMin.y = pos.y;
            if (pos.z < boundsMin.z) boundsMin.z = pos.z;
            if (pos.x > boundsMax.x) boundsMax.x = pos.x;
            if (pos.y > boundsMax.y) boundsMax.y = pos.y;
            if (pos.z > boundsMax.z) boundsMax.z = pos.z;
            any = true;
        }
        triangles += part.indexCount / 3u;
    }
    if (any) {
        slot.bounds.min = boundsMin;
        slot.bounds.max = boundsMax;
        slot.boundsValid = true;
    } else {
        slot.bounds = RuntimeAnimBounds{};
        slot.boundsValid = false;
    }
    slot.triangles = triangles;
}

void RuntimeAnimator::prepareRender(::apex::World &world, const Mat4 &viewProjection) noexcept
{
    const auto start = std::chrono::steady_clock::now();
    u32 jobCount = 0u;
    for (u32 i = 0u; i < kMaxAnimators; ++i) {
        Slot &slot = slots_[i];
        if (!slot.alive) {
            continue;
        }
        if (!entityAlive(slot, world)) {
            slot.visible = false;
            continue;
        }
        jobs_[jobCount].slotIndex = i;
        jobs_[jobCount].model = world.renderMatrixAt(slot.entitySlot);
        ++jobCount;
    }
    jobCount_ = jobCount;
    nextJob_.store(0u, std::memory_order_relaxed);
    if (jobCount > 0u) {
        if (workerCount_ > 0u) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                workersDone_ = 0u;
                ++generation_;
            }
            cvStart_.notify_all();
            processJobs();
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cvDone_.wait(lock, [this] { return workersDone_ >= workerCount_; });
            }
        } else {
            processJobs();
        }
    }
    const auto end = std::chrono::steady_clock::now();
    stats_.lastSkinMs =
        static_cast<f32>(std::chrono::duration<double, std::milli>(end - start).count());

    Vec4 planes[6];
    renderer::frustumPlanes(viewProjection, planes);
    stats_.skinnedEntities = 0u;
    stats_.skinnedTriangles = 0u;
    stats_.culled = 0u;
    for (u32 i = 0u; i < kMaxAnimators; ++i) {
        Slot &slot = slots_[i];
        if (!slot.alive) {
            continue;
        }
        if (!entityAlive(slot, world)) {
            slot.visible = false;
            continue;
        }
        renderer::Bounds3 bounds;
        bounds.min = slot.bounds.min;
        bounds.max = slot.bounds.max;
        slot.visible = slot.boundsValid && renderer::boundsInFrustum(planes, bounds);
        if (slot.visible) {
            ++stats_.skinnedEntities;
            stats_.skinnedTriangles += slot.triangles;
        } else {
            ++stats_.culled;
        }
    }
}

bool RuntimeAnimator::isVisible(RuntimeAnimHandle handle) const noexcept
{
    const Slot *slot = slotFor(handle);
    return slot != nullptr && slot->visible;
}

u32 RuntimeAnimator::partCount(RuntimeAnimHandle handle) const noexcept
{
    const Slot *slot = slotFor(handle);
    return slot != nullptr ? static_cast<u32>(slot->parts.size()) : 0u;
}

bool RuntimeAnimator::partRange(RuntimeAnimHandle handle, u32 part,
                                RuntimeAnimPartRange &out) const noexcept
{
    const Slot *slot = slotFor(handle);
    if (slot == nullptr || part >= slot->parts.size()) {
        return false;
    }
    const Part &p = slot->parts[part];
    out.firstVertex = p.firstVertex;
    out.firstIndex = p.firstIndex;
    out.indexCount = p.indexCount;
    out.vertexCount = p.vertexCount;
    return true;
}

RuntimeAnimBounds RuntimeAnimator::bounds(RuntimeAnimHandle handle) const noexcept
{
    const Slot *slot = slotFor(handle);
    return slot != nullptr ? slot->bounds : RuntimeAnimBounds{};
}

u32 RuntimeAnimator::currentState(RuntimeAnimHandle handle) const noexcept
{
    const Slot *slot = slotFor(handle);
    if (slot == nullptr) {
        return 0u;
    }
    return slot->hasMachine ? slot->machine.currentState() : 0u;
}

u32 RuntimeAnimator::targetState(RuntimeAnimHandle handle) const noexcept
{
    const Slot *slot = slotFor(handle);
    if (slot == nullptr) {
        return 0u;
    }
    return slot->hasMachine ? slot->machine.targetState() : 0u;
}

bool RuntimeAnimator::inTransition(RuntimeAnimHandle handle) const noexcept
{
    const Slot *slot = slotFor(handle);
    return slot != nullptr && slot->hasMachine && slot->machine.inTransition();
}

f32 RuntimeAnimator::currentTime(RuntimeAnimHandle handle) const noexcept
{
    const Slot *slot = slotFor(handle);
    if (slot == nullptr) {
        return 0.0f;
    }
    return slot->hasMachine ? slot->machine.currentTime() : slot->clipTime;
}

const Pose *RuntimeAnimator::pose(RuntimeAnimHandle handle) const noexcept
{
    const Slot *slot = slotFor(handle);
    return slot != nullptr ? &slot->pose : nullptr;
}

const Skeleton *RuntimeAnimator::skeleton(RuntimeAnimHandle handle) const noexcept
{
    const Slot *slot = slotFor(handle);
    return slot != nullptr ? &slot->skeleton : nullptr;
}

const std::vector<AnimationClip> *RuntimeAnimator::clips(RuntimeAnimHandle handle) const noexcept
{
    const Slot *slot = slotFor(handle);
    return slot != nullptr ? &slot->clips : nullptr;
}

u32 RuntimeAnimator::activeCount() const noexcept
{
    u32 count = 0u;
    for (const Slot &slot : slots_) {
        if (slot.alive) {
            ++count;
        }
    }
    return count;
}

} // namespace apex::animation
