#include "animation/state_machine.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace apex::animation {

bool StateMachine::init(const Skeleton *skeleton, const std::vector<AnimationClip> *clips,
                        const std::vector<StateDef> &states,
                        const std::vector<TransitionDef> &transitions,
                        u32 initialState) noexcept
{
    if (skeleton == nullptr || clips == nullptr || states.empty() ||
        initialState >= states.size()) {
        return false;
    }
    skeleton_ = skeleton;
    clips_ = clips;
    states_ = states;
    transitions_ = transitions;
    initialState_ = initialState;
    const usize jointCount = skeleton->joints.size();
    currentPose_.joints.reserve(jointCount);
    targetPose_.joints.reserve(jointCount);
    worldScratch_.reserve(jointCount);
    readyScratch_.reserve(jointCount);
    usize eventReserve = 16u + transitions.size() * 4u;
    for (const AnimationClip &clip : *clips) {
        eventReserve += clip.events.size() * 2u;
    }
    events_.reserve(eventReserve);
    reset();
    return true;
}

void StateMachine::reset() noexcept
{
    currentState_ = initialState_;
    targetState_ = initialState_;
    currentTime_ = 0.0f;
    targetTime_ = 0.0f;
    transitioning_ = false;
    transitionTime_ = 0.0f;
    transitionDuration_ = 0.0f;
    pendingTrigger_[0] = '\0';
    hasPreviousRoot_ = false;
    previousRootWorld_ = Mat4::identity();
    rootMotionAccumulated_ = Vec3(0.0f, 0.0f, 0.0f);
    events_.clear();
    currentPose_.joints.clear();
    targetPose_.joints.clear();
}

void StateMachine::setTrigger(const char *name) noexcept
{
    std::snprintf(pendingTrigger_, sizeof(pendingTrigger_), "%s", name != nullptr ? name : "");
}

void StateMachine::setState(u32 state, f32 fade) noexcept
{
    if (state >= states_.size()) {
        return;
    }
    if (fade <= 0.0f) {
        currentState_ = state;
        targetState_ = state;
        currentTime_ = 0.0f;
        targetTime_ = 0.0f;
        transitioning_ = false;
        transitionTime_ = 0.0f;
        transitionDuration_ = 0.0f;
        pendingTrigger_[0] = '\0';
        hasPreviousRoot_ = false;
        events_.clear();
        emit(AnimationEvent::Type::StateEnter, states_[state].name, state, 0.0f);
        return;
    }
    startTransition(state, fade);
}

u32 StateMachine::stateIndex(const char *name) const noexcept
{
    if (name == nullptr) {
        return kAnyState;
    }
    for (u32 i = 0; i < states_.size(); ++i) {
        if (std::strcmp(states_[i].name, name) == 0) {
            return i;
        }
    }
    return kAnyState;
}

f32 StateMachine::transitionProgress() const noexcept
{
    if (!transitioning_) {
        return 1.0f;
    }
    if (transitionDuration_ <= 0.0f) {
        return 1.0f;
    }
    return clampf(transitionTime_ / transitionDuration_, 0.0f, 1.0f);
}

void StateMachine::emit(AnimationEvent::Type type, const char *name, u32 state,
                        f32 time) noexcept
{
    AnimationEvent event;
    event.type = type;
    std::snprintf(event.name, sizeof(event.name), "%s", name != nullptr ? name : "");
    event.state = state;
    event.time = time;
    events_.push_back(event);
}

void StateMachine::startTransition(u32 to, f32 duration) noexcept
{
    if (to >= states_.size()) {
        return;
    }
    targetState_ = to;
    targetTime_ = 0.0f;
    transitionTime_ = 0.0f;
    transitionDuration_ = duration > 0.0f ? duration : 0.0f;
    transitioning_ = true;
    emit(AnimationEvent::Type::StateExit, states_[currentState_].name, currentState_,
         currentTime_);
    emit(AnimationEvent::Type::TransitionStart, states_[to].name, to, 0.0f);
    emit(AnimationEvent::Type::StateEnter, states_[to].name, to, 0.0f);
}

void StateMachine::advanceTime(f32 &time, f32 dt, f32 speed, bool loop, f32 duration,
                               f32 &previous) noexcept
{
    previous = time;
    time += dt * speed;
    if (duration <= 0.0f) {
        time = 0.0f;
        return;
    }
    if (loop) {
        time = std::fmod(time, duration);
        if (time < 0.0f) {
            time += duration;
        }
    } else {
        time = clampf(time, 0.0f, duration);
    }
}

void StateMachine::update(f32 dt, Pose &outPose, RootMotion &outRootMotion) noexcept
{
    outRootMotion = RootMotion{};
    events_.clear();
    if (skeleton_ == nullptr || clips_ == nullptr || states_.empty() || dt < 0.0f) {
        return;
    }
    if (currentState_ >= states_.size()) {
        currentState_ = 0;
    }
    if (targetState_ >= states_.size()) {
        targetState_ = currentState_;
    }

    // Trigger and exit-time transitions start before sampling, so the first
    // frame of a crossfade is still exactly the current pose.
    if (!transitioning_) {
        for (const TransitionDef &transition : transitions_) {
            if (transition.to >= states_.size()) {
                continue;
            }
            if (transition.from != kAnyState && transition.from != currentState_) {
                continue;
            }
            bool fire = false;
            if (transition.trigger[0] != '\0') {
                fire = std::strcmp(pendingTrigger_, transition.trigger) == 0;
            } else if (transition.hasExitTime) {
                fire = currentTime_ >= transition.exitTime;
            }
            if (fire) {
                pendingTrigger_[0] = '\0';
                startTransition(transition.to, transition.duration);
                break;
            }
        }
    }

    const StateDef &currentState = states_[currentState_];
    const u32 currentClipIndex = currentState.clip < clips_->size() ? currentState.clip : 0u;
    const AnimationClip &currentClip = (*clips_)[currentClipIndex];
    f32 previousTime = 0.0f;
    advanceTime(currentTime_, dt, currentState.speed, currentState.loop, currentClip.duration,
                previousTime);
    const auto emitClipEvents = [&](const AnimationClip &clip, f32 from, f32 to, bool loop,
                                    u32 state) {
        if (clip.events.empty()) {
            return;
        }
        const auto emitRange = [&](f32 rangeFrom, f32 rangeTo) {
            for (const ClipEvent &clipEvent : clip.events) {
                if (clipEvent.time > rangeFrom && clipEvent.time <= rangeTo) {
                    emit(AnimationEvent::Type::Clip, clipEvent.name, state, clipEvent.time);
                }
            }
        };
        if (loop && clip.duration > 0.0f && to < from) {
            emitRange(from, clip.duration);
            emitRange(-1.0f, to);
        } else {
            emitRange(from, to);
        }
    };
    emitClipEvents(currentClip, previousTime, currentTime_, currentState.loop, currentState_);
    sampleClip(currentClip, *skeleton_, currentTime_, currentPose_);

    if (transitioning_) {
        const StateDef &targetState = states_[targetState_];
        const u32 targetClipIndex = targetState.clip < clips_->size() ? targetState.clip : 0u;
        const AnimationClip &targetClip = (*clips_)[targetClipIndex];
        f32 previousTarget = 0.0f;
        advanceTime(targetTime_, dt, targetState.speed, targetState.loop, targetClip.duration,
                    previousTarget);
        emitClipEvents(targetClip, previousTarget, targetTime_, targetState.loop, targetState_);
        sampleClip(targetClip, *skeleton_, targetTime_, targetPose_);
        const f32 raw = transitionDuration_ > 0.0f
                            ? clampf(transitionTime_ / transitionDuration_, 0.0f, 1.0f)
                            : 1.0f;
        blendPose(currentPose_, targetPose_, smoothstep(raw), outPose);
    } else {
        copyPose(currentPose_, outPose);
    }

    // Root motion: extract the root joint delta from the blended pose, then
    // keep the character in place by restoring the root bind transform.
    if (rootMotionEnabled_ && !skeleton_->joints.empty()) {
        const u32 root = 0u;
        skeleton_->computeWorld(outPose, worldScratch_, readyScratch_);
        const Mat4 rootWorld =
            root < worldScratch_.size() ? worldScratch_[root] : Mat4::identity();
        if (hasPreviousRoot_) {
            const Mat4 delta = mat4Inverse(previousRootWorld_) * rootWorld;
            outRootMotion.deltaTranslation = Vec3(delta.m[12], delta.m[13], delta.m[14]);
            outRootMotion.deltaRotation = quatFromMat4(delta);
            rootMotionAccumulated_ += outRootMotion.deltaTranslation;
        }
        previousRootWorld_ = rootWorld;
        hasPreviousRoot_ = true;
        if (root < outPose.joints.size()) {
            outPose.joints[root].translation = skeleton_->joints[root].bindTranslation;
            outPose.joints[root].rotation = skeleton_->joints[root].bindRotation;
            outPose.joints[root].scale = skeleton_->joints[root].bindScale;
        }
    }

    if (transitioning_) {
        transitionTime_ += dt;
        if (transitionTime_ >= transitionDuration_) {
            currentState_ = targetState_;
            currentTime_ = targetTime_;
            transitioning_ = false;
            transitionTime_ = 0.0f;
            transitionDuration_ = 0.0f;
            emit(AnimationEvent::Type::TransitionEnd, states_[currentState_].name,
                 currentState_, currentTime_);
        }
    }
}

} // namespace apex::animation
