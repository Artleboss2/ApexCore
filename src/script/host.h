#pragma once

// Optional script host owned by Engine: loads one script file, binds the shared
// ScriptBindings, drives on_update(dt) and on_trigger(trigger, other, type) on
// the fixed step, and polls the source file for hot reload. Calls reuse the VM
// stack/frame scratch so a steady fixed step does not allocate.

#include "core/world.h"
#include "script/bindings.h"
#include "script/hot_reload.h"
#include "script/vm.h"

namespace apex::script {

struct ScriptHostStats {
    u32 loads = 0;
    u32 reloads = 0;
    u32 updates = 0;
    u32 triggers = 0;
    u32 errors = 0;
};

class ScriptHost {
public:
    ScriptHost() = default;
    ScriptHost(const ScriptHost &) = delete;
    ScriptHost &operator=(const ScriptHost &) = delete;

    // Sets the bindings (may be null for a headless script) and VM limits.
    void init(ScriptBindings *bindings, const ScriptLimits &limits = ScriptLimits{}) noexcept;

    // Loads path as a fresh script and starts watching it for hot reload.
    [[nodiscard]] bool load(const char *path, ScriptError *error = nullptr);
    void shutdown() noexcept;

    // Fixed-step phase 4: calls on_update(dt) when the function exists.
    void fixedUpdate(f32 dt);

    // Fixed-step phase 4: calls on_trigger(trigger, other, type) when the
    // function exists. type: 0 enter, 1 stay, 2 exit.
    void dispatchTrigger(Entity trigger, Entity other, u32 type);

    // Cheap content-hash poll; unchanged file allocates nothing.
    [[nodiscard]] ScriptHotReload::PollResult pollHotReload(ScriptError *error = nullptr);

    [[nodiscard]] bool loaded() const noexcept { return loaded_; }
    [[nodiscard]] VM &vm() noexcept { return vm_; }
    [[nodiscard]] const VM &vm() const noexcept { return vm_; }
    [[nodiscard]] const ScriptHostStats &stats() const noexcept { return stats_; }
    [[nodiscard]] const ScriptError &lastError() const noexcept { return lastError_; }

private:
    VM vm_;
    ScriptHotReload hotReload_;
    ScriptBindings *bindings_ = nullptr;
    ScriptHostStats stats_{};
    ScriptError lastError_{};
    bool loaded_ = false;
};

} // namespace apex::script
