#pragma once

// Runtime skeletal animation system.
//
// Each bound entity owns a skeleton, clips, a current pose and an optional
// state machine in a fixed registry slot. The fixed step advances playback and
// applies root motion to the entity; the render preparation skins every bound
// mesh with skinMeshCPU into preallocated outputs and rewrites its vertices in
// the shared skinned geometry region. Skinning can be split across persistent
// worker threads (1..4), with identical results for any thread count.

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "animation/animation.h"
#include "assets/model.h"
#include "core/math.h"
#include "core/types.h"
#include "renderer/mesh.h"

namespace apex {
class World;
}

namespace apex::animation {

struct RuntimeAnimHandle {
    static constexpr u32 kInvalid = 0xFFFFFFFFu;
    u32 index = kInvalid;
    u32 generation = 0;

    [[nodiscard]] constexpr bool valid() const noexcept
    {
        return index != kInvalid && generation != 0;
    }
    [[nodiscard]] constexpr u32 token() const noexcept
    {
        if (!valid()) {
            return 0u;
        }
        return ((generation & 0xFFFFu) << 16) | ((index + 1u) & 0xFFFFu);
    }
    [[nodiscard]] static constexpr RuntimeAnimHandle fromToken(u32 token) noexcept
    {
        if (token == 0u) {
            return RuntimeAnimHandle{};
        }
        RuntimeAnimHandle h;
        h.index = (token & 0xFFFFu) - 1u;
        h.generation = token >> 16;
        if (h.generation == 0u) {
            return RuntimeAnimHandle{};
        }
        return h;
    }
    constexpr bool operator==(RuntimeAnimHandle other) const noexcept
    {
        return index == other.index && generation == other.generation;
    }
    constexpr bool operator!=(RuntimeAnimHandle other) const noexcept { return !(*this == other); }
};

struct RuntimeAnimPartRange {
    u32 firstVertex = 0;
    u32 firstIndex = 0;
    u32 indexCount = 0;
    u32 vertexCount = 0;
};

struct RuntimeAnimBounds {
    Vec3 min{0.0f, 0.0f, 0.0f};
    Vec3 max{0.0f, 0.0f, 0.0f};
};

struct RuntimeAnimStats {
    u32 skinnedEntities = 0;
    u32 skinnedTriangles = 0;
    u32 culled = 0;
    u32 events = 0;
    f32 lastSkinMs = 0.0f;
};

using RuntimeAnimCallback = void (*)(void *user, u32 entitySlot,
                                     const AnimationEvent &event);

inline constexpr u32 kMaxRuntimeAnimators = 32u;

class RuntimeAnimator {
public:
    static constexpr u32 kMaxAnimators = kMaxRuntimeAnimators;
    static constexpr u32 kMaxWorkers = 4u;

    RuntimeAnimator() = default;
    ~RuntimeAnimator();
    RuntimeAnimator(const RuntimeAnimator &) = delete;
    RuntimeAnimator &operator=(const RuntimeAnimator &) = delete;

    [[nodiscard]] bool init(renderer::Geometry &geometry) noexcept;
    void shutdown() noexcept;

    // Persistent workers: 1 runs entirely on the main thread, 4 uses three
    // worker threads plus the main thread. Call outside the frame loop.
    void setThreadCount(u32 count) noexcept;
    [[nodiscard]] u32 threadCount() const noexcept { return threadCount_; }

    // Binds a cooked model with a skin and clips to an entity slot.
    [[nodiscard]] RuntimeAnimHandle bind(u32 entitySlot, u32 entityGeneration,
                                         const assets::ModelData &model) noexcept;
    void release(RuntimeAnimHandle handle) noexcept;
    [[nodiscard]] bool valid(RuntimeAnimHandle handle) const noexcept;

    [[nodiscard]] bool configureClip(RuntimeAnimHandle handle, u32 clip, bool loop = true,
                                     f32 speed = 1.0f) noexcept;
    [[nodiscard]] bool configureStateMachine(RuntimeAnimHandle handle,
                                             const std::vector<StateDef> &states,
                                             const std::vector<TransitionDef> &transitions,
                                             u32 initialState = 0u) noexcept;
    [[nodiscard]] bool setLoop(RuntimeAnimHandle handle, bool loop) noexcept;
    [[nodiscard]] bool setSpeed(RuntimeAnimHandle handle, f32 speed) noexcept;
    [[nodiscard]] bool setRootMotionEnabled(RuntimeAnimHandle handle, bool enabled) noexcept;
    [[nodiscard]] bool setTrigger(RuntimeAnimHandle handle, const char *name) noexcept;
    [[nodiscard]] bool setState(RuntimeAnimHandle handle, u32 state, f32 fade = 0.0f) noexcept;
    [[nodiscard]] bool setEventCallback(RuntimeAnimHandle handle, RuntimeAnimCallback callback,
                                        void *user) noexcept;
    [[nodiscard]] bool addClipEvent(RuntimeAnimHandle handle, u32 clip, f32 time,
                                    const char *name) noexcept;

    // Fixed step: advance the optional state machine or the plain clip, sample
    // the pose, fire clip/state events and move the entity for root motion.
    void fixedUpdate(f32 dt, ::apex::World &world) noexcept;

    // Render step: skin all bound characters into the preallocated outputs,
    // convert them to renderer vertices, update bounds and cull.
    void prepareRender(::apex::World &world, const Mat4 &viewProjection) noexcept;

    [[nodiscard]] bool isVisible(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] u32 partCount(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] bool partRange(RuntimeAnimHandle handle, u32 part,
                                 RuntimeAnimPartRange &out) const noexcept;
    [[nodiscard]] RuntimeAnimBounds bounds(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] u32 currentState(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] u32 targetState(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] bool inTransition(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] f32 currentTime(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] const Pose *pose(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] const Skeleton *skeleton(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] const std::vector<AnimationClip> *clips(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] u32 activeCount() const noexcept;
    [[nodiscard]] const RuntimeAnimStats &stats() const noexcept { return stats_; }

private:
    struct Part {
        u32 firstVertex = 0;
        u32 firstIndex = 0;
        u32 indexCount = 0;
        u32 vertexCount = 0;
        std::vector<Vec3> tangents;
        std::vector<f32> tangentSigns;
        SkinningOutput output;
    };

    struct Slot {
        bool alive = false;
        u32 generation = 0;
        u32 entitySlot = 0;
        u32 entityGeneration = 0;
        Skeleton skeleton;
        std::vector<AnimationClip> clips;
        std::vector<SkinnedMesh> meshes;
        std::vector<Part> parts;
        Pose pose;
        bool loop = true;
        f32 speed = 1.0f;
        bool rootMotionEnabled = true;
        u32 clipIndex = 0;
        f32 clipTime = 0.0f;
        bool hasMachine = false;
        StateMachine machine;
        bool hasPreviousRoot = false;
        Mat4 previousRootWorld = Mat4::identity();
        RuntimeAnimCallback callback = nullptr;
        void *callbackUser = nullptr;
        std::vector<Mat4> paletteScratch;
        std::vector<Mat4> worldScratch;
        std::vector<u8> readyScratch;
        RuntimeAnimBounds bounds;
        bool boundsValid = false;
        bool visible = false;
        u32 triangles = 0;
        Mat4 skinMatrix = Mat4::identity();
    };

    struct SkinJob {
        u32 slotIndex = 0;
        Mat4 model = Mat4::identity();
    };

    [[nodiscard]] bool validSlot(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] Slot *slotFor(RuntimeAnimHandle handle) noexcept;
    [[nodiscard]] const Slot *slotFor(RuntimeAnimHandle handle) const noexcept;
    [[nodiscard]] bool entityAlive(const Slot &slot, ::apex::World &world) const noexcept;
    void emitPlainClipEvents(Slot &slot, const AnimationClip &clip, f32 from, f32 to) noexcept;
    void applyRootMotion(Slot &slot, ::apex::World &world, const RootMotion &motion) noexcept;
    void updateSlotFixed(u32 slotIndex, f32 dt, ::apex::World &world) noexcept;
    void skinSlot(u32 slotIndex, const Mat4 &model) noexcept;
    void processJobs() noexcept;
    void startWorkers() noexcept;
    void stopWorkers() noexcept;
    void workerMain() noexcept;

    renderer::Geometry *geometry_ = nullptr;
    Slot slots_[kMaxAnimators]{};
    u32 vertexCursor_ = 0;
    u32 indexCursor_ = 0;
    u32 nextGeneration_ = 1u;
    u32 threadCount_ = 1u;
    u32 workerCount_ = 0u;
    std::thread workers_[kMaxWorkers - 1u];
    std::mutex mutex_;
    std::condition_variable cvStart_;
    std::condition_variable cvDone_;
    u32 generation_ = 0u;
    bool quit_ = false;
    u32 jobCount_ = 0u;
    u32 workersDone_ = 0u;
    SkinJob jobs_[kMaxAnimators]{};
    std::atomic<u32> nextJob_{0u};
    RuntimeAnimStats stats_{};
};

} // namespace apex::animation
