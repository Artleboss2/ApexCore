#pragma once

// Streaming worlds by cells.
//
// A cell is a bounded square of the world loaded from a cell file (.apexcell
// text or .apexb binary, both wrapping scene v2 entities and an asset
// dependency list). The StreamingWorld keeps a small resident World whose
// entities are always rebuilt in a deterministic order: cells sorted by
// (gridZ, gridX), then entity order inside the cell file. The visible entity
// order therefore does not depend on when a background load finishes.
//
// The loader thread reads cell files, parses them into a scratch World and
// cooks/reads their asset dependencies off the main thread. Completed payloads
// cross to the main thread through a lock-free SPSC ring. The main thread
// applies at most budgetEntitiesPerFrame entities per update, enforces the
// resident cap (World::kMaxEntities), owns the refcounted asset handles and
// unloads cells outside the unload radius. A steady frame (no cell entering,
// leaving or changing) does not allocate on the main thread.

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "core/types.h"
#include "core/world.h"
#include "scene/scene_format.h"

namespace apex::memory {
class ArenaAllocator;
}

namespace apex::scene {

struct StreamingCellPayload;

struct CellCoord {
    i32 x = 0;
    i32 z = 0;
    constexpr bool operator==(const CellCoord &other) const noexcept
    {
        return x == other.x && z == other.z;
    }
    constexpr bool operator!=(const CellCoord &other) const noexcept { return !(*this == other); }
};

struct StreamingConfig {
    // Directory holding cell_<x>_<z>.apexcell or cell_<x>_<z>.apexb files.
    std::string cellRoot = ".";
    f32 cellSize = 32.0f;
    f32 loadRadius = 64.0f;
    // 0 selects loadRadius + cellSize * 0.5, giving hysteresis.
    f32 unloadRadius = 0.0f;
    // Maximum number of new entities committed to the resident World per update.
    u32 budgetEntitiesPerFrame = 256u;
    // Largest cell accepted; also the scratch World capacity of the loader.
    u32 maxCellEntities = 1024u;
    // Resident cap, clamped to World::kMaxEntities.
    u32 maxResidentEntities = World::kMaxEntities;
    // Maximum cells tracked at once (desired + hysteresis + loading).
    u32 maxTrackedCells = 256u;
    // Lock-free request/completion ring capacities (rounded up to power of two).
    u32 maxRequests = 256u;
    u32 maxCompletions = 128u;
    // Asset dependencies: cooked files live under assetRoot (default cellRoot);
    // source files under assetSourceRoot are cooked by the loader thread into
    // cookCacheDir before their bytes are read.
    std::string assetRoot;
    std::string assetSourceRoot;
    std::string cookCacheDir = ".apex-stream-cache";
};

struct StreamingAssetHandle {
    static constexpr u32 kInvalid = 0xFFFFFFFFu;
    u32 index = kInvalid;
    u32 generation = 0u;
    [[nodiscard]] constexpr bool valid() const noexcept
    {
        return index != kInvalid && generation != 0u;
    }
};

struct StreamingAssetInfo {
    char path[kMaxAssetPath]{};
    u32 refCount = 0u;
    u32 loadCount = 0u;
    u32 reloadCount = 0u;
    u64 byteSize = 0u;
    u64 contentHash = 0u;
    bool alive = false;
};

struct StreamingCellInfo {
    CellCoord coord{};
    u32 entities = 0u;
    bool loaded = false;
    bool missing = false;
};

struct StreamingStats {
    u32 activeCells = 0u;
    u32 loadedCells = 0u;
    u32 loadingCells = 0u;
    u32 missingCells = 0u;
    u32 residentEntities = 0u;
    u32 peakResidentEntities = 0u;
    u32 pendingPayloads = 0u;
    u32 appliedThisFrame = 0u;
    u32 cellsCompleted = 0u;
    u32 cellsUnloaded = 0u;
    u32 entitiesStreamed = 0u;
    u32 failedLoads = 0u;
    u32 assetHandles = 0u;
    u32 skippedCells = 0u;
    u64 residentBytes = 0u;
    u64 peakBytes = 0u;
    u32 updates = 0u;
};

class StreamingWorld {
public:
    StreamingWorld() = default;
    ~StreamingWorld();
    StreamingWorld(const StreamingWorld &) = delete;
    StreamingWorld &operator=(const StreamingWorld &) = delete;

    // Allocates the fixed resident World from arena and starts the loader thread.
    [[nodiscard]] bool init(memory::ArenaAllocator &arena,
                            const StreamingConfig &config) noexcept;
    void shutdown() noexcept;

    // Camera position in world space; only X and Z are used. Call once per frame.
    void update(const Vec3 &cameraPosition) noexcept;
    // Test/tool helper: calls update until every desired cell is loaded or
    // missing, with no request or partial apply left. Not used on the frame path.
    [[nodiscard]] bool waitUntilIdle(const Vec3 &cameraPosition, u32 maxFrames = 200000) noexcept;

    [[nodiscard]] World &world() noexcept { return world_; }
    [[nodiscard]] const World &world() const noexcept { return world_; }
    [[nodiscard]] const StreamingConfig &config() const noexcept { return config_; }

    [[nodiscard]] CellCoord coordForPosition(const Vec3 &position) const noexcept;
    [[nodiscard]] static bool cellBefore(CellCoord a, CellCoord b) noexcept;

    // Resident (fully applied) cells in deterministic sorted order.
    u32 residentCells(StreamingCellInfo *out, u32 capacity) const noexcept;
    [[nodiscard]] u32 residentCellCount() const noexcept;
    [[nodiscard]] u32 residentEntities() const noexcept;
    [[nodiscard]] bool isCellLoaded(CellCoord coord) const noexcept;
    [[nodiscard]] bool cellInfo(CellCoord coord, StreamingCellInfo &out) const noexcept;

    // Re-reads a loaded cell from disk through the loader thread. The old
    // content stays until the new payload starts applying.
    bool requestReload(CellCoord coord) noexcept;
    // Prefetches a cell without moving the camera (same request queue).
    bool requestCell(CellCoord coord) noexcept;

    // Asset handles: path-keyed generation handles with refcounts. Cell
    // dependencies acquire on completion and release on unload/reload.
    [[nodiscard]] StreamingAssetHandle acquireAsset(const char *path) noexcept;
    bool releaseAsset(StreamingAssetHandle handle) noexcept;
    [[nodiscard]] const StreamingAssetInfo *assetInfo(StreamingAssetHandle handle) const noexcept;
    [[nodiscard]] u32 assetHandleCount() const noexcept;

    [[nodiscard]] const StreamingStats &stats() const noexcept { return stats_; }
    [[nodiscard]] const char *lastError() const noexcept { return lastError_; }

private:
    struct CellState {
        CellCoord coord{};
        bool active = false;
        bool requested = false;
        bool missing = false;
        bool depsAcquired = false;
        u32 version = 0u;
        StreamingCellPayload *payload = nullptr;
        u32 applied = 0u;
        u32 total = 0u;
    };
    struct CellRequest {
        CellCoord coord{};
        u32 version = 0u;
    };
    struct AssetSlot {
        StreamingAssetInfo info{};
        u32 generation = 0u;
    };

    static void loaderMain(StreamingWorld *self) noexcept;

    [[nodiscard]] CellState *findCell(CellCoord coord) noexcept;
    [[nodiscard]] const CellState *findCell(CellCoord coord) const noexcept;
    [[nodiscard]] CellState *findFreeCell() noexcept;
    [[nodiscard]] bool pushRequest(const CellRequest &request) noexcept;
    [[nodiscard]] bool popRequest(CellRequest &request) noexcept;
    [[nodiscard]] bool pushCompletion(StreamingCellPayload *payload) noexcept;
    [[nodiscard]] bool popCompletion(StreamingCellPayload *&payload) noexcept;

    bool acquireDependencies(const StreamingCellPayload &payload) noexcept;
    void releaseDependencies(const StreamingCellPayload &payload) noexcept;
    void setError(const char *message) noexcept;
    void rebuildWorld() noexcept;
    void refreshStats() noexcept;

    StreamingConfig config_{};
    World world_;
    std::vector<CellState> states_;
    std::vector<AssetSlot> assets_;
    std::vector<u32> orderScratch_;
    std::vector<Entity> entityMapScratch_;

    u32 maxResident_ = 0u;
    u32 residentEntities_ = 0u;
    u32 nextVersion_ = 1u;
    u32 nextAssetGeneration_ = 1u;
    u64 payloadBytes_ = 0u;

    // Lock-free SPSC request ring (main -> loader) and completion ring
    // (loader -> main). Monotonic counters, indices masked by power-of-two sizes.
    std::vector<CellRequest> requests_;
    std::vector<StreamingCellPayload *> completions_;
    u32 requestMask_ = 0u;
    u32 completionMask_ = 0u;
    std::atomic<u32> requestHead_{0u};
    std::atomic<u32> requestTail_{0u};
    std::atomic<u32> completionHead_{0u};
    std::atomic<u32> completionTail_{0u};
    std::atomic<bool> stop_{false};
    std::thread loader_;

    StreamingStats stats_{};
    char lastError_[128]{};
    bool initialized_ = false;
};

} // namespace apex::scene
