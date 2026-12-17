#pragma once

// Animation state machine: states, trigger/exit-time transitions with smooth
// crossfades, clip and state events, and root motion extraction.

#include <vector>

#include "animation/blend.h"

namespace apex::animation {

inline constexpr u32 kAnyState = 0xFFFFFFFFu;

struct StateDef {
    char name[32]{};
    u32 clip = 0;
    bool loop = true;
    f32 speed = 1.0f;
};

struct TransitionDef {
    u32 from = 0;
    u32 to = 0;
    f32 duration = 0.2f;
    bool hasExitTime = false;
    f32 exitTime = 0.0f;
    char trigger[32]{};
};

struct AnimationEvent {
    enum class Type : u32 {
        Clip = 0,
        StateEnter = 1,
        StateExit = 2,
        TransitionStart = 3,
        TransitionEnd = 4,
    };
    Type type = Type::Clip;
    char name[32]{};
    u32 state = 0;
    f32 time = 0.0f;
};

struct RootMotion {
    Vec3 deltaTranslation{0.0f, 0.0f, 0.0f};
    Quat deltaRotation{0.0f, 0.0f, 0.0f, 1.0f};
};

class StateMachine {
public:
    bool init(const Skeleton *skeleton, const std::vector<AnimationClip> *clips,
              const std::vector<StateDef> &states, const std::vector<TransitionDef> &transitions,
              u32 initialState = 0) noexcept;
    void reset() noexcept;
    void setTrigger(const char *name) noexcept;
    void setState(u32 state, f32 fade = 0.0f) noexcept;
    void update(f32 dt, Pose &outPose, RootMotion &outRootMotion) noexcept;

    [[nodiscard]] u32 currentState() const noexcept { return currentState_; }
    [[nodiscard]] u32 targetState() const noexcept { return targetState_; }
    [[nodiscard]] bool inTransition() const noexcept { return transitioning_; }
    [[nodiscard]] f32 transitionProgress() const noexcept;
    [[nodiscard]] f32 currentTime() const noexcept { return currentTime_; }
    [[nodiscard]] const std::vector<AnimationEvent> &events() const noexcept { return events_; }
    [[nodiscard]] u32 stateIndex(const char *name) const noexcept;
    void setRootMotionEnabled(bool enabled) noexcept { rootMotionEnabled_ = enabled; }
    [[nodiscard]] bool rootMotionEnabled() const noexcept { return rootMotionEnabled_; }
    [[nodiscard]] Vec3 rootMotionAccumulated() const noexcept { return rootMotionAccumulated_; }
    void clearRootMotion() noexcept { rootMotionAccumulated_ = Vec3(0.0f, 0.0f, 0.0f); }

private:
    void emit(AnimationEvent::Type type, const char *name, u32 state, f32 time) noexcept;
    void startTransition(u32 to, f32 duration) noexcept;
    void advanceTime(f32 &time, f32 dt, f32 speed, bool loop, f32 duration,
                     f32 &previous) noexcept;

    const Skeleton *skeleton_ = nullptr;
    const std::vector<AnimationClip> *clips_ = nullptr;
    std::vector<StateDef> states_;
    std::vector<TransitionDef> transitions_;
    u32 initialState_ = 0;
    u32 currentState_ = 0;
    u32 targetState_ = 0;
    f32 currentTime_ = 0.0f;
    f32 targetTime_ = 0.0f;
    bool transitioning_ = false;
    f32 transitionTime_ = 0.0f;
    f32 transitionDuration_ = 0.0f;
    char pendingTrigger_[32]{};
    bool rootMotionEnabled_ = true;
    bool hasPreviousRoot_ = false;
    Mat4 previousRootWorld_ = Mat4::identity();
    Vec3 rootMotionAccumulated_{0.0f, 0.0f, 0.0f};
    std::vector<AnimationEvent> events_;
    Pose currentPose_;
    Pose targetPose_;
    std::vector<Mat4> worldScratch_;
    std::vector<u8> readyScratch_;
};

} // namespace apex::animation
