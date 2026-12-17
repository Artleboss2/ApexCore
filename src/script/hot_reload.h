#pragma once

// File-based hot reload for scripts: polls the source file, recompiles on
// change and swaps the VM program while keeping globals and tables alive.
// A broken edit leaves the previous program running and reports a localized error.

#include <string>

#include "script/error.h"

namespace apex::script {

class VM;

class ScriptHotReload {
public:
    enum class PollResult : u8 {
        Unchanged = 0,
        Reloaded = 1,
        Failed = 2,
    };

    [[nodiscard]] bool init(VM &vm, const char *path, ScriptError *error = nullptr);
    [[nodiscard]] PollResult poll(ScriptError *error = nullptr);

    [[nodiscard]] const std::string &path() const noexcept { return path_; }
    [[nodiscard]] u32 reloadCount() const noexcept { return reloadCount_; }
    [[nodiscard]] bool isWatching() const noexcept { return vm_ != nullptr && hasHash_; }

private:
    VM *vm_ = nullptr;
    std::string path_;
    u64 lastHash_ = 0;
    bool hasHash_ = false;
    u32 reloadCount_ = 0;
};

} // namespace apex::script
