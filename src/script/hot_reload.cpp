#include "script/hot_reload.h"

#include <cstdio>
#include <string>
#include <utility>

#include "script/vm.h"

namespace apex::script {

namespace {

bool readTextFile(const std::string &path, std::string &out)
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    out.clear();
    char buffer[4096];
    usize read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        out.append(buffer, read);
    }
    const bool ok = std::ferror(file) == 0;
    std::fclose(file);
    return ok;
}

u64 hashText(const std::string &text) noexcept
{
    u64 hash = 1469598103934665603ULL;
    for (unsigned char c : text) {
        hash ^= static_cast<u64>(c);
        hash *= 1099511628211ULL;
    }
    return hash;
}

// Streams the file through a fixed stack buffer: unchanged polls do not
// allocate a source string at all.
bool hashFileStream(const std::string &path, u64 &hashOut) noexcept
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    u64 hash = 1469598103934665603ULL;
    unsigned char buffer[4096];
    usize read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        for (usize i = 0; i < read; ++i) {
            hash ^= static_cast<u64>(buffer[i]);
            hash *= 1099511628211ULL;
        }
    }
    const bool ok = std::ferror(file) == 0;
    std::fclose(file);
    if (ok) {
        hashOut = hash;
    }
    return ok;
}

} // namespace

bool ScriptHotReload::init(VM &vm, const char *path, ScriptError *error)
{
    ScriptError localError;
    vm_ = nullptr;
    hasHash_ = false;
    lastHash_ = 0;
    reloadCount_ = 0;
    path_ = path != nullptr ? path : "";
    std::string source;
    if (!readTextFile(path_, source)) {
        setError(localError, path_.c_str(), nullptr, 0, 0,
                 formatText("cannot read script file '%s'", path_.c_str()));
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    const u64 hash = hashText(source);
    if (!vm.load(source.c_str(), path_.c_str(), &localError)) {
        if (error != nullptr) {
            *error = localError;
        }
        return false;
    }
    vm_ = &vm;
    lastHash_ = hash;
    hasHash_ = true;
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

ScriptHotReload::PollResult ScriptHotReload::poll(ScriptError *error)
{
    ScriptError localError;
    if (vm_ == nullptr || !hasHash_) {
        setError(localError, path_.c_str(), nullptr, 0, 0,
                 "script hot reload is not watching a file");
        if (error != nullptr) {
            *error = localError;
        }
        return PollResult::Failed;
    }
    u64 hash = 0;
    if (!hashFileStream(path_, hash)) {
        setError(localError, path_.c_str(), nullptr, 0, 0,
                 formatText("cannot read script file '%s'", path_.c_str()));
        if (error != nullptr) {
            *error = localError;
        }
        return PollResult::Failed;
    }
    if (hash == lastHash_) {
        if (error != nullptr) {
            error->clear();
        }
        return PollResult::Unchanged;
    }
    std::string source;
    if (!readTextFile(path_, source)) {
        setError(localError, path_.c_str(), nullptr, 0, 0,
                 formatText("cannot read script file '%s'", path_.c_str()));
        if (error != nullptr) {
            *error = localError;
        }
        return PollResult::Failed;
    }
    // Remember the hash of the broken version too, so a syntax error is
    // reported once instead of every poll until the file changes again.
    lastHash_ = hash;
    if (!vm_->reload(source.c_str(), path_.c_str(), &localError)) {
        if (error != nullptr) {
            *error = localError;
        }
        return PollResult::Failed;
    }
    ++reloadCount_;
    if (error != nullptr) {
        error->clear();
    }
    return PollResult::Reloaded;
}

} // namespace apex::script
