#pragma once

// Development hot reload: watches the source directory, recooks incremental
// changes and calls back for every product that changed. The runtime keeps
// handles to assets, not pointers, so replacing a product never invalidates a
// user.

#include <string>
#include <vector>

#include "assets/cooker.h"

namespace apex::assets {

using HotReloadCallback = void (*)(void *user, const char *source, const char *product);

struct WatchedFile {
    std::string path;
    u64 hash = 0;
};

class HotReloader {
public:
    HotReloader() = default;

    bool init(const char *sourceDir, const CookOptions &options = CookOptions{}) noexcept;
    void shutdown() noexcept;

    void setCallback(HotReloadCallback callback, void *user) noexcept
    {
        callback_ = callback;
        user_ = user;
    }

    // Scans the source directory. If any file changed since the last scan,
    // runs the incremental cooker and calls the callback for every recooked
    // asset. Returns the number of reloaded products.
    u32 poll() noexcept;

    void setInterval(f32 seconds) noexcept;
    [[nodiscard]] bool due() const noexcept;
    [[nodiscard]] u32 reloadCount() const noexcept { return reloadCount_; }
    [[nodiscard]] const CookReport &lastReport() const noexcept { return lastReport_; }
    [[nodiscard]] Cooker &cooker() noexcept { return cooker_; }

private:
    bool scan(std::vector<WatchedFile> &out) const noexcept;

    Cooker cooker_;
    std::string sourceDir_ = ".";
    std::vector<WatchedFile> files_;
    HotReloadCallback callback_ = nullptr;
    void *user_ = nullptr;
    f64 lastPollTime_ = 0.0;
    f64 intervalSeconds_ = 0.25;
    u32 reloadCount_ = 0;
    CookReport lastReport_;
};

} // namespace apex::assets
