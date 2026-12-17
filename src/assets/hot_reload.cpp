#include "assets/hot_reload.h"

#include <algorithm>
#include <chrono>

#include "assets/io.h"

namespace apex::assets {

namespace {

f64 nowSeconds() noexcept
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration<f64>(now).count();
}

} // namespace

bool HotReloader::init(const char *sourceDir, const CookOptions &options) noexcept
{
    sourceDir_ = sourceDir != nullptr && sourceDir[0] != '\0' ? sourceDir : ".";
    if (!cooker_.init(sourceDir_.c_str(), options)) {
        return false;
    }
    files_.clear();
    (void)scan(files_);
    lastReport_ = CookReport{};
    reloadCount_ = 0;
    lastPollTime_ = nowSeconds();
    return true;
}

void HotReloader::shutdown() noexcept
{
    files_.clear();
    lastReport_ = CookReport{};
}

void HotReloader::setInterval(f32 seconds) noexcept
{
    intervalSeconds_ = seconds > 0.0f ? static_cast<f64>(seconds) : 0.0;
}

bool HotReloader::due() const noexcept
{
    return intervalSeconds_ <= 0.0 || nowSeconds() - lastPollTime_ >= intervalSeconds_;
}

bool HotReloader::scan(std::vector<WatchedFile> &out) const noexcept
{
    out.clear();
    std::vector<std::string> paths;
    if (!listFilesRecursive(sourceDir_.c_str(), paths)) {
        return false;
    }
    out.reserve(paths.size());
    for (const std::string &path : paths) {
        WatchedFile file;
        file.path = path;
        file.hash = hashFile(path.c_str());
        out.push_back(std::move(file));
    }
    return true;
}

u32 HotReloader::poll() noexcept
{
    const f64 now = nowSeconds();
    if (intervalSeconds_ > 0.0 && now - lastPollTime_ < intervalSeconds_) {
        return 0;
    }
    lastPollTime_ = now;

    std::vector<WatchedFile> current;
    if (!scan(current)) {
        return 0;
    }
    bool changed = current.size() != files_.size();
    if (!changed) {
        for (usize i = 0; i < current.size(); ++i) {
            if (current[i].path != files_[i].path || current[i].hash != files_[i].hash) {
                changed = true;
                break;
            }
        }
    }
    files_ = std::move(current);
    if (!changed) {
        return 0;
    }

    lastReport_ = cooker_.cookDirectory(sourceDir_.c_str());
    u32 reloaded = 0;
    for (const CookFileResult &result : lastReport_.files) {
        if (!result.ok || result.skipped) {
            continue;
        }
        ++reloaded;
        ++reloadCount_;
        if (callback_ != nullptr) {
            callback_(user_, result.source.c_str(), result.product.c_str());
        }
    }
    return reloaded;
}

} // namespace apex::assets
