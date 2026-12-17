#include "script/host.h"

namespace apex::script {

namespace {

f64 packEntity(Entity entity) noexcept
{
    return static_cast<f64>((static_cast<u64>(entity.generation) << 16u) |
                            static_cast<u64>(entity.index + 1u));
}

} // namespace

void ScriptHost::init(ScriptBindings *bindings, const ScriptLimits &limits) noexcept
{
    bindings_ = bindings;
    vm_.setBindings(bindings);
    vm_.setLimits(limits);
}

void ScriptHost::shutdown() noexcept
{
    loaded_ = false;
    hotReload_ = ScriptHotReload{};
    vm_ = VM{};
    if (bindings_ != nullptr) {
        vm_.setBindings(bindings_);
    }
    stats_ = ScriptHostStats{};
    lastError_ = ScriptError{};
}

bool ScriptHost::load(const char *path, ScriptError *error)
{
    ScriptError localError;
    loaded_ = false;
    hotReload_ = ScriptHotReload{};
    vm_.setBindings(bindings_);
    if (path == nullptr) {
        setError(localError, "", nullptr, 0, 0, "script host: null path");
        lastError_ = localError;
        ++stats_.errors;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    if (!hotReload_.init(vm_, path, &localError)) {
        lastError_ = localError;
        ++stats_.errors;
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    loaded_ = true;
    ++stats_.loads;
    lastError_ = ScriptError{};
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

void ScriptHost::fixedUpdate(f32 dt)
{
    if (!loaded_ || !vm_.isLoaded() || !vm_.hasFunction("on_update")) {
        return;
    }
    const Value args[1] = {Value::makeNumber(static_cast<f64>(dt))};
    Value result;
    ScriptError localError;
    if (!vm_.call("on_update", args, 1u, result, &localError)) {
        lastError_ = localError;
        ++stats_.errors;
        return;
    }
    ++stats_.updates;
}

void ScriptHost::dispatchTrigger(Entity trigger, Entity other, u32 type)
{
    if (!loaded_ || !vm_.isLoaded() || !vm_.hasFunction("on_trigger")) {
        return;
    }
    const Value args[3] = {Value::makeNumber(packEntity(trigger)),
                           Value::makeNumber(packEntity(other)),
                           Value::makeNumber(static_cast<f64>(type))};
    Value result;
    ScriptError localError;
    if (!vm_.call("on_trigger", args, 3u, result, &localError)) {
        lastError_ = localError;
        ++stats_.errors;
        return;
    }
    ++stats_.triggers;
}

ScriptHotReload::PollResult ScriptHost::pollHotReload(ScriptError *error)
{
    if (!loaded_ || !hotReload_.isWatching()) {
        if (error != nullptr) {
            error->clear();
        }
        return ScriptHotReload::PollResult::Unchanged;
    }
    ScriptError localError;
    const ScriptHotReload::PollResult result = hotReload_.poll(&localError);
    if (result == ScriptHotReload::PollResult::Reloaded) {
        ++stats_.reloads;
        lastError_ = ScriptError{};
    } else if (result == ScriptHotReload::PollResult::Failed) {
        lastError_ = localError;
        ++stats_.errors;
    }
    if (error != nullptr) {
        *error = localError;
    }
    return result;
}

} // namespace apex::script
