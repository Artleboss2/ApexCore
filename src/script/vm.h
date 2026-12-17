#pragma once

// Deterministic bytecode VM: nil, bool, number, string and table values,
// function calls, sandbox limits, runtime errors with file/line/column and
// hot reload of the program while keeping globals and tables alive.

#include <string>
#include <vector>

#include "script/bytecode.h"
#include "script/error.h"
#include "script/value.h"

namespace apex::script {

struct ScriptBindings;

struct ScriptLimits {
    u64 maxSteps = 1000000;
    u32 maxFrames = 64;
    u32 maxTables = 4096;
    u32 maxTableEntries = 65536;
    u32 maxStringBytes = 262144;
};

struct ScriptTableEntry {
    Value key;
    Value value;
};

struct ScriptTable {
    std::vector<Value> array;
    std::vector<ScriptTableEntry> entries;
};

class VM {
public:
    VM() = default;

    void setBindings(ScriptBindings *bindings) noexcept { bindings_ = bindings; }
    [[nodiscard]] ScriptBindings *bindings() const noexcept { return bindings_; }
    void setLimits(const ScriptLimits &limits) noexcept { limits_ = limits; }
    [[nodiscard]] const ScriptLimits &limits() const noexcept { return limits_; }

    // Compiles and loads a fresh script, runs its top-level initializers.
    [[nodiscard]] bool load(const char *source, const char *file,
                            ScriptError *error = nullptr);
    // Compiles a new version and swaps it in while keeping matching globals
    // and all existing tables. On a compile or init error the old program and
    // state stay untouched.
    [[nodiscard]] bool reload(const char *source, const char *file,
                              ScriptError *error = nullptr);

    [[nodiscard]] bool call(const char *function, const std::vector<Value> &args,
                            Value &result, ScriptError *error = nullptr);
    // Allocation-free overload used by the fixed-step host: args live on the
    // caller stack and the VM reuses its internal stack/frame scratch.
    [[nodiscard]] bool call(const char *function, const Value *args, usize argc,
                            Value &result, ScriptError *error = nullptr);
    [[nodiscard]] bool call(const char *function, Value &result,
                            ScriptError *error = nullptr);
    [[nodiscard]] bool call(const char *function, ScriptError *error = nullptr);
    [[nodiscard]] bool hasFunction(const char *name) const noexcept;

    [[nodiscard]] bool getGlobal(const char *name, Value &out) const noexcept;
    [[nodiscard]] bool setGlobal(const char *name, const Value &value) noexcept;
    [[nodiscard]] bool getNumber(const char *name, f64 &out) const noexcept;
    [[nodiscard]] bool getBool(const char *name, bool &out) const noexcept;
    [[nodiscard]] bool getString(const char *name, std::string &out) const;

    [[nodiscard]] bool tableGet(const Value &table, const Value &key,
                                Value &out) const noexcept;
    [[nodiscard]] bool tableGet(const Value &table, const char *key, Value &out);
    [[nodiscard]] bool tableSet(const Value &table, const Value &key, const Value &value);

    [[nodiscard]] Value makeNil() const noexcept { return Value::nil(); }
    [[nodiscard]] Value makeBool(bool b) const noexcept { return Value::makeBool(b); }
    [[nodiscard]] Value makeNumber(f64 n) const noexcept { return Value::makeNumber(n); }
    [[nodiscard]] Value makeString(const std::string &text);
    [[nodiscard]] Value makeTable(bool *ok = nullptr);

    [[nodiscard]] const std::string &stringValue(u32 id) const noexcept;
    [[nodiscard]] const ScriptTable *tableAt(u32 id) const noexcept;
    [[nodiscard]] bool toString(const Value &value, std::string &out) const;
    [[nodiscard]] bool truthy(const Value &value) const noexcept;
    [[nodiscard]] bool valueEquals(const Value &a, const Value &b) const noexcept;
    [[nodiscard]] bool keyExists(const ScriptTable &table, const Value &key) const noexcept;

    void appendLog(const std::string &text);
    [[nodiscard]] const std::string &log() const noexcept { return log_; }
    void clearLog() noexcept { log_.clear(); }

    [[nodiscard]] bool isLoaded() const noexcept { return loaded_; }
    [[nodiscard]] u32 reloadCount() const noexcept { return reloadCount_; }
    [[nodiscard]] u64 lastStepCount() const noexcept { return lastStepCount_; }
    [[nodiscard]] const ScriptError &lastError() const noexcept { return lastError_; }
    [[nodiscard]] const Program &program() const noexcept { return program_; }

    // Deterministic pseudo-random number in [0, 1); seed is fixed on load and
    // preserved across hot reload.
    [[nodiscard]] Value nextRandom() noexcept;

private:
    struct Frame {
        const Function *function = nullptr;
        u32 ip = 0;
        usize stackBase = 0;
        std::vector<Value> locals;
    };

    [[nodiscard]] bool execute(const Function &function, const Value *args, usize argc,
                               Value &result, ScriptError &error);
    void prepareScratch() noexcept;
    [[nodiscard]] u32 internString(const std::string &text) noexcept;
    [[nodiscard]] bool tableLookup(const ScriptTable &table, const Value &key,
                                   Value &out) const noexcept;
    bool tableSetInternal(ScriptTable &table, const Value &key, const Value &value) noexcept;
    bool tableAppendInternal(ScriptTable &table, const Value &value) noexcept;

    Program program_;
    std::vector<Value> globals_;
    std::vector<ScriptTable> tables_;
    std::vector<std::string> strings_;
    usize stringBytes_ = 0;
    usize tableEntries_ = 0;
    ScriptBindings *bindings_ = nullptr;
    ScriptLimits limits_;
    ScriptError lastError_;
    std::string log_;
    u64 steps_ = 0;
    u64 lastStepCount_ = 0;
    u64 rngState_ = 0x9E3779B97F4A7C15ULL;
    u32 reloadCount_ = 0;
    bool loaded_ = false;
    std::vector<Value> stackScratch_;
    std::vector<Frame> frameScratch_;
    u32 frameCount_ = 0u;
};

} // namespace apex::script
