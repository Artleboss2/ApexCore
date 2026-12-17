#include "scene/streaming.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "assets/cooker.h"
#include "assets/io.h"
#include "core/arena.h"

namespace apex::scene {

struct StreamingEntity {
    TransformComponent transform{};
    RenderComponent render{};
    ColliderComponent collider{};
    LightComponent light{};
    AnimationComponent animation{};
    char name[48]{};
    char script[32]{};
    u32 parentLocal = 0u; // 1-based local entity id inside the cell, 0 = root
    bool hasRender = false;
    bool hasCollider = false;
    bool hasLight = false;
    bool hasAnimation = false;
    bool hasScript = false;
};

struct StreamingDependency {
    char path[kMaxAssetPath]{};
    u64 hash = 0u;
    u64 bytes = 0u;
};

struct StreamingCellPayload {
    CellCoord coord{};
    u32 version = 0u;
    bool ok = false;
    bool missing = false;
    char error[128]{};
    std::vector<StreamingEntity> entities;
    std::vector<StreamingDependency> dependencies;
    u64 byteSize = 0u;
};

namespace {

constexpr u32 kMaxStreamingAssets = 64u;
constexpr usize kScratchBytes = 6u * 1024u * 1024u;

void copyText(char *dst, usize capacity, const char *src) noexcept
{
    if (dst == nullptr || capacity == 0u) {
        return;
    }
    usize i = 0u;
    if (src != nullptr) {
        for (; src[i] != '\0' && i + 1u < capacity; ++i) {
            dst[i] = src[i];
        }
    }
    dst[i] = '\0';
}

void setPayloadError(StreamingCellPayload &payload, const char *message) noexcept
{
    std::snprintf(payload.error, sizeof(payload.error), "%s",
                  message != nullptr ? message : "streaming load failed");
}

u32 nextPowerOfTwo(u32 value) noexcept
{
    u32 result = 1u;
    while (result < value && result < (1u << 30)) {
        result <<= 1u;
    }
    return result;
}

f32 distanceToCell(CellCoord coord, const StreamingConfig &config, const Vec3 &position) noexcept
{
    const f32 minX = static_cast<f32>(coord.x) * config.cellSize;
    const f32 minZ = static_cast<f32>(coord.z) * config.cellSize;
    const f32 maxX = minX + config.cellSize;
    const f32 maxZ = minZ + config.cellSize;
    const f32 dx = position.x < minX ? minX - position.x
                                     : (position.x > maxX ? position.x - maxX : 0.0f);
    const f32 dz = position.z < minZ ? minZ - position.z
                                     : (position.z > maxZ ? position.z - maxZ : 0.0f);
    return std::sqrt(dx * dx + dz * dz);
}

bool isSourceAssetExtension(const std::string &extension) noexcept
{
    return extension == ".png" || extension == ".tga" || extension == ".qoi" ||
           extension == ".wav" || extension == ".gltf" || extension == ".glb";
}

bool resolveDependency(const StreamingConfig &config, const char *path,
                       assets::Cooker &cooker, bool &cookerReady,
                       StreamingDependency &out) noexcept
{
    copyText(out.path, sizeof(out.path), path);
    out.hash = 0u;
    out.bytes = 0u;
    std::vector<u8> bytes;
    assets::AssetError error;
    const std::string extension = assets::lowerExtension(path);
    bool loaded = false;
    if (isSourceAssetExtension(extension) && !config.assetSourceRoot.empty()) {
        if (!cookerReady) {
            assets::CookOptions options;
            options.cacheDir = config.cookCacheDir;
            cookerReady = cooker.init(config.assetSourceRoot.c_str(), options);
        }
        if (cookerReady) {
            const std::string source =
                assets::joinPath(config.assetSourceRoot.c_str(), path);
            assets::CookFileResult result;
            if (cooker.cookFile(source.c_str(), result) && result.ok &&
                !result.product.empty()) {
                loaded = assets::readFile(result.product.c_str(), bytes, &error);
            }
        }
    }
    if (!loaded) {
        const std::string base = config.assetRoot.empty() ? config.cellRoot : config.assetRoot;
        const std::string assetPath = assets::joinPath(base.c_str(), path);
        loaded = assets::readFile(assetPath.c_str(), bytes, &error);
    }
    if (!loaded) {
        return false;
    }
    out.bytes = static_cast<u64>(bytes.size());
    out.hash = assets::hashBytes(bytes.data(), bytes.size());
    return true;
}

StreamingCellPayload *buildPayload(const StreamingConfig &config, World &scratch,
                                   CellCoord coord, u32 version, assets::Cooker &cooker,
                                   bool &cookerReady,
                                   std::unordered_map<std::string, StreamingDependency> &cache) noexcept
{
    auto *payload = new StreamingCellPayload();
    payload->coord = coord;
    payload->version = version;

    char fileName[80]{};
    std::snprintf(fileName, sizeof(fileName), "cell_%d_%d.apexcell",
                  static_cast<int>(coord.x), static_cast<int>(coord.z));
    std::string path = assets::joinPath(config.cellRoot.c_str(), fileName);
    if (!assets::fileExists(path.c_str())) {
        std::snprintf(fileName, sizeof(fileName), "cell_%d_%d.apexb",
                      static_cast<int>(coord.x), static_cast<int>(coord.z));
        path = assets::joinPath(config.cellRoot.c_str(), fileName);
    }
    if (!assets::fileExists(path.c_str())) {
        payload->ok = false;
        payload->missing = true;
        setPayloadError(*payload, "cell file not found");
        return payload;
    }

    CellHeader header;
    CellDependency dependencies[kMaxCellDependencies];
    u32 dependencyCount = 0u;
    SceneInfo info;
    SceneError sceneError;
    if (!loadCell(scratch, path.c_str(), &header, dependencies, kMaxCellDependencies,
                  dependencyCount, &info, &sceneError)) {
        payload->ok = false;
        payload->missing = false;
        setPayloadError(*payload, sceneError.message[0] != '\0' ? sceneError.message
                                                                 : "invalid cell file");
        return payload;
    }
    if (header.gridX != coord.x || header.gridZ != coord.z) {
        payload->ok = false;
        setPayloadError(*payload, "cell grid coordinates do not match its file");
        return payload;
    }
    if (scratch.aliveCount() > config.maxCellEntities) {
        payload->ok = false;
        setPayloadError(*payload, "cell exceeds maxCellEntities");
        return payload;
    }

    payload->entities.reserve(scratch.aliveCount());
    for (u32 slot = 0u; slot < scratch.count(); ++slot) {
        if (!scratch.isAlive(slot)) {
            continue;
        }
        const Entity entity = scratch.entityAt(slot);
        StreamingEntity entry;
        copyText(entry.name, sizeof(entry.name), scratch.nameOf(entity));
        entry.transform = scratch.localTransform(entity);
        const u32 mask = scratch.componentMask(entity);
        if ((mask & kComponentRender) != 0u) {
            entry.hasRender = true;
            if (const RenderComponent *render = scratch.getComponent<RenderComponent>(entity)) {
                entry.render = *render;
                entry.render.assetToken = 0u;
            }
        }
        if ((mask & kComponentCollider) != 0u) {
            entry.hasCollider = true;
            if (const ColliderComponent *collider = scratch.colliderAt(entity)) {
                entry.collider = *collider;
                entry.collider.physicsBody = 0xFFFFFFFFu;
            }
        }
        if ((mask & kComponentLight) != 0u) {
            entry.hasLight = true;
            if (const LightComponent *light = scratch.lightComponentAt(entity)) {
                entry.light = *light;
            }
        }
        if ((mask & kComponentAnimation) != 0u) {
            entry.hasAnimation = true;
            if (const AnimationComponent *animation = scratch.animationAt(entity)) {
                entry.animation = *animation;
            }
        }
        if ((mask & kComponentScript) != 0u) {
            entry.hasScript = true;
            copyText(entry.script, sizeof(entry.script), scratch.scriptAt(entity));
        }
        const Entity parent = scratch.parentOf(entity);
        entry.parentLocal = parent.valid() ? parent.index + 1u : 0u;
        payload->entities.push_back(entry);
    }

    payload->dependencies.reserve(dependencyCount);
    for (u32 i = 0u; i < dependencyCount; ++i) {
        const std::string key = dependencies[i].path;
        auto found = cache.find(key);
        if (found == cache.end()) {
            StreamingDependency infoDependency;
            if (!resolveDependency(config, dependencies[i].path, cooker, cookerReady,
                                   infoDependency)) {
                payload->ok = false;
                char message[160]{};
                std::snprintf(message, sizeof(message), "cannot read dependency '%s'",
                              dependencies[i].path);
                setPayloadError(*payload, message);
                return payload;
            }
            found = cache.emplace(key, infoDependency).first;
        }
        payload->dependencies.push_back(found->second);
    }
    payload->ok = true;
    payload->byteSize = sizeof(StreamingCellPayload) +
                        static_cast<u64>(payload->entities.capacity()) *
                            sizeof(StreamingEntity) +
                        static_cast<u64>(payload->dependencies.capacity()) *
                            sizeof(StreamingDependency);
    return payload;
}

} // namespace

StreamingWorld::~StreamingWorld()
{
    shutdown();
}

bool StreamingWorld::init(memory::ArenaAllocator &arena, const StreamingConfig &config) noexcept
{
    if (initialized_) {
        return false;
    }
    if (config.cellSize <= 0.0f || config.loadRadius < 0.0f ||
        config.budgetEntitiesPerFrame == 0u) {
        setError("invalid streaming configuration");
        return false;
    }
    config_ = config;
    if (config_.cellRoot.empty()) {
        config_.cellRoot = ".";
    }
    if (config_.assetRoot.empty()) {
        config_.assetRoot = config_.cellRoot;
    }
    if (config_.unloadRadius <= 0.0f) {
        config_.unloadRadius = config_.loadRadius + config_.cellSize * 0.5f;
    }
    if (config_.unloadRadius < config_.loadRadius) {
        config_.unloadRadius = config_.loadRadius;
    }
    if (config_.maxCellEntities == 0u || config_.maxCellEntities > World::kMaxEntities) {
        config_.maxCellEntities = config_.maxCellEntities == 0u ? 1u : World::kMaxEntities;
    }
    if (config_.maxResidentEntities == 0u ||
        config_.maxResidentEntities > World::kMaxEntities) {
        config_.maxResidentEntities = config_.maxResidentEntities == 0u
                                          ? World::kMaxEntities
                                          : World::kMaxEntities;
    }
    if (config_.maxTrackedCells < 16u) {
        config_.maxTrackedCells = 16u;
    }

    maxResident_ = config_.maxResidentEntities;
    if (!world_.init(arena, maxResident_)) {
        setError("cannot allocate resident world");
        return false;
    }

    const u32 requestCapacity = nextPowerOfTwo(config_.maxRequests < 4u ? 4u : config_.maxRequests);
    const u32 completionCapacity =
        nextPowerOfTwo(config_.maxCompletions < 4u ? 4u : config_.maxCompletions);
    requests_.assign(requestCapacity, CellRequest{});
    completions_.assign(completionCapacity, nullptr);
    requestMask_ = requestCapacity - 1u;
    completionMask_ = completionCapacity - 1u;
    requestHead_.store(0u, std::memory_order_relaxed);
    requestTail_.store(0u, std::memory_order_relaxed);
    completionHead_.store(0u, std::memory_order_relaxed);
    completionTail_.store(0u, std::memory_order_relaxed);
    stop_.store(false, std::memory_order_relaxed);

    states_.assign(config_.maxTrackedCells, CellState{});
    assets_.assign(kMaxStreamingAssets, AssetSlot{});
    orderScratch_.resize(config_.maxTrackedCells);
    entityMapScratch_.resize(static_cast<usize>(config_.maxCellEntities) + 1u,
                             Entity::invalid());
    residentEntities_ = 0u;
    payloadBytes_ = 0u;
    nextVersion_ = 1u;
    nextAssetGeneration_ = 1u;
    stats_ = StreamingStats{};
    stats_.peakBytes = static_cast<u64>(world_.byteSize());
    stats_.residentBytes = stats_.peakBytes;
    lastError_[0] = '\0';
    initialized_ = true;
    loader_ = std::thread(&StreamingWorld::loaderMain, this);
    return true;
}

void StreamingWorld::shutdown() noexcept
{
    if (!initialized_) {
        return;
    }
    stop_.store(true, std::memory_order_release);
    if (loader_.joinable()) {
        loader_.join();
    }
    StreamingCellPayload *payload = nullptr;
    while (popCompletion(payload)) {
        delete payload;
    }
    for (CellState &state : states_) {
        if (state.payload != nullptr) {
            delete state.payload;
            state.payload = nullptr;
        }
    }
    states_.clear();
    assets_.clear();
    requests_.clear();
    completions_.clear();
    orderScratch_.clear();
    entityMapScratch_.clear();
    world_.clear();
    initialized_ = false;
}

void StreamingWorld::loaderMain(StreamingWorld *self) noexcept
{
    memory::ArenaAllocator scratchArena(kScratchBytes);
    World scratch;
    if (!scratch.init(scratchArena, self->config_.maxCellEntities)) {
        return;
    }
    assets::Cooker cooker;
    bool cookerReady = false;
    std::unordered_map<std::string, StreamingDependency> cache;
    while (!self->stop_.load(std::memory_order_acquire)) {
        CellRequest request;
        if (!self->popRequest(request)) {
            std::this_thread::sleep_for(std::chrono::microseconds(80));
            continue;
        }
        StreamingCellPayload *payload =
            buildPayload(self->config_, scratch, request.coord, request.version, cooker,
                         cookerReady, cache);
        while (!self->pushCompletion(payload)) {
            if (self->stop_.load(std::memory_order_acquire)) {
                delete payload;
                return;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(80));
        }
    }
}

bool StreamingWorld::pushRequest(const CellRequest &request) noexcept
{
    const u32 head = requestHead_.load(std::memory_order_acquire);
    const u32 tail = requestTail_.load(std::memory_order_relaxed);
    if (tail - head >= static_cast<u32>(requests_.size())) {
        return false;
    }
    requests_[tail & requestMask_] = request;
    requestTail_.store(tail + 1u, std::memory_order_release);
    return true;
}

bool StreamingWorld::popRequest(CellRequest &request) noexcept
{
    const u32 head = requestHead_.load(std::memory_order_relaxed);
    const u32 tail = requestTail_.load(std::memory_order_acquire);
    if (head == tail) {
        return false;
    }
    request = requests_[head & requestMask_];
    requestHead_.store(head + 1u, std::memory_order_release);
    return true;
}

bool StreamingWorld::pushCompletion(StreamingCellPayload *payload) noexcept
{
    const u32 head = completionHead_.load(std::memory_order_acquire);
    const u32 tail = completionTail_.load(std::memory_order_relaxed);
    if (tail - head >= static_cast<u32>(completions_.size())) {
        return false;
    }
    completions_[tail & completionMask_] = payload;
    completionTail_.store(tail + 1u, std::memory_order_release);
    return true;
}

bool StreamingWorld::popCompletion(StreamingCellPayload *&payload) noexcept
{
    const u32 head = completionHead_.load(std::memory_order_relaxed);
    const u32 tail = completionTail_.load(std::memory_order_acquire);
    if (head == tail) {
        return false;
    }
    payload = completions_[head & completionMask_];
    completions_[head & completionMask_] = nullptr;
    completionHead_.store(head + 1u, std::memory_order_release);
    return true;
}

CellCoord StreamingWorld::coordForPosition(const Vec3 &position) const noexcept
{
    CellCoord coord;
    coord.x = static_cast<i32>(std::floor(position.x / config_.cellSize));
    coord.z = static_cast<i32>(std::floor(position.z / config_.cellSize));
    return coord;
}

bool StreamingWorld::cellBefore(CellCoord a, CellCoord b) noexcept
{
    if (a.z != b.z) {
        return a.z < b.z;
    }
    return a.x < b.x;
}

StreamingWorld::CellState *StreamingWorld::findCell(CellCoord coord) noexcept
{
    for (CellState &state : states_) {
        if (state.active && state.coord == coord) {
            return &state;
        }
    }
    return nullptr;
}

const StreamingWorld::CellState *StreamingWorld::findCell(CellCoord coord) const noexcept
{
    for (const CellState &state : states_) {
        if (state.active && state.coord == coord) {
            return &state;
        }
    }
    return nullptr;
}

StreamingWorld::CellState *StreamingWorld::findFreeCell() noexcept
{
    for (CellState &state : states_) {
        if (!state.active) {
            return &state;
        }
    }
    return nullptr;
}

void StreamingWorld::setError(const char *message) noexcept
{
    copyText(lastError_, sizeof(lastError_), message);
}

bool StreamingWorld::acquireDependencies(const StreamingCellPayload &payload) noexcept
{
    for (const StreamingDependency &dependency : payload.dependencies) {
        AssetSlot *slot = nullptr;
        for (AssetSlot &candidate : assets_) {
            if (candidate.info.alive && std::strcmp(candidate.info.path, dependency.path) == 0) {
                slot = &candidate;
                break;
            }
        }
        if (slot == nullptr) {
            for (AssetSlot &candidate : assets_) {
                if (!candidate.info.alive) {
                    slot = &candidate;
                    break;
                }
            }
            if (slot == nullptr) {
                setError("streaming asset handle table is full");
                return false;
            }
            *slot = AssetSlot{};
            slot->info.alive = true;
            copyText(slot->info.path, sizeof(slot->info.path), dependency.path);
            slot->info.refCount = 1u;
            slot->info.loadCount = 1u;
            slot->info.reloadCount = 0u;
            slot->info.byteSize = dependency.bytes;
            slot->info.contentHash = dependency.hash;
            slot->generation = nextAssetGeneration_++;
            if (slot->generation == 0u) {
                slot->generation = nextAssetGeneration_++;
            }
        } else {
            ++slot->info.refCount;
            ++slot->info.loadCount;
            ++slot->info.reloadCount;
            slot->info.byteSize = dependency.bytes;
            slot->info.contentHash = dependency.hash;
        }
    }
    return true;
}

void StreamingWorld::releaseDependencies(const StreamingCellPayload &payload) noexcept
{
    for (const StreamingDependency &dependency : payload.dependencies) {
        for (AssetSlot &slot : assets_) {
            if (!slot.info.alive || std::strcmp(slot.info.path, dependency.path) != 0) {
                continue;
            }
            if (slot.info.refCount > 0u) {
                --slot.info.refCount;
            }
            if (slot.info.refCount == 0u) {
                slot.info.alive = false;
                slot.generation = nextAssetGeneration_++;
                if (slot.generation == 0u) {
                    slot.generation = nextAssetGeneration_++;
                }
            }
            break;
        }
    }
}

void StreamingWorld::rebuildWorld() noexcept
{
    u32 orderedCount = 0u;
    for (u32 i = 0u; i < static_cast<u32>(states_.size()); ++i) {
        const CellState &state = states_[i];
        if (state.active && state.payload != nullptr && state.applied > 0u) {
            orderScratch_[orderedCount++] = i;
        }
    }
    std::sort(orderScratch_.begin(), orderScratch_.begin() + orderedCount,
              [this](u32 a, u32 b) noexcept {
                  const CellCoord ca = states_[a].coord;
                  const CellCoord cb = states_[b].coord;
                  if (cellBefore(ca, cb)) {
                      return true;
                  }
                  if (cellBefore(cb, ca)) {
                      return false;
                  }
                  return a < b;
              });

    world_.clear();
    for (u32 oi = 0u; oi < orderedCount; ++oi) {
        const CellState &state = states_[orderScratch_[oi]];
        const StreamingCellPayload &payload = *state.payload;
        const u32 count = state.applied < static_cast<u32>(payload.entities.size())
                              ? state.applied
                              : static_cast<u32>(payload.entities.size());
        entityMapScratch_[0] = Entity::invalid();
        u32 created = 0u;
        for (u32 i = 0u; i < count; ++i) {
            const StreamingEntity &entry = payload.entities[i];
            const Entity entity = world_.createEntity();
            if (!entity.valid()) {
                setError("resident world capacity exceeded");
                break;
            }
            entityMapScratch_[i + 1u] = entity;
            ++created;
            world_.setNameRaw(entity, entry.name);
            world_.setLocalTransformRaw(entity, entry.transform);
            if (entry.hasRender) {
                RenderComponent render = entry.render;
                render.assetToken = 0u;
                world_.setRenderRaw(entity, render);
            }
            if (entry.hasCollider) {
                world_.setColliderRaw(entity, entry.collider);
            }
            if (entry.hasLight) {
                world_.setLightRaw(entity, entry.light);
            }
            if (entry.hasAnimation) {
                world_.setAnimationRaw(entity, entry.animation);
            }
            if (entry.hasScript) {
                world_.setScriptRaw(entity, entry.script);
            }
        }
        for (u32 i = 0u; i < created; ++i) {
            const u32 parentLocal = payload.entities[i].parentLocal;
            if (parentLocal >= 1u && parentLocal <= created) {
                const Entity child = entityMapScratch_[i + 1u];
                const Entity parent = entityMapScratch_[parentLocal];
                if (child.valid() && parent.valid() && child != parent) {
                    (void)world_.setParent(child, parent);
                }
            }
        }
    }
    world_.updateTransforms();
}

void StreamingWorld::refreshStats() noexcept
{
    u32 active = 0u;
    u32 loaded = 0u;
    u32 loading = 0u;
    u32 missing = 0u;
    u32 pending = 0u;
    for (const CellState &state : states_) {
        if (!state.active) {
            continue;
        }
        ++active;
        if (state.missing) {
            ++missing;
        }
        if (state.payload != nullptr) {
            if (state.applied >= state.total) {
                ++loaded;
            } else {
                ++loading;
                ++pending;
            }
        } else if (state.requested) {
            ++loading;
        }
    }
    stats_.activeCells = active;
    stats_.loadedCells = loaded;
    stats_.loadingCells = loading;
    stats_.missingCells = missing;
    stats_.pendingPayloads = pending;
    stats_.residentEntities = residentEntities_;
    if (residentEntities_ > stats_.peakResidentEntities) {
        stats_.peakResidentEntities = residentEntities_;
    }
    stats_.assetHandles = assetHandleCount();
    stats_.residentBytes = static_cast<u64>(world_.byteSize()) + payloadBytes_;
    if (stats_.residentBytes > stats_.peakBytes) {
        stats_.peakBytes = stats_.residentBytes;
    }
}

void StreamingWorld::update(const Vec3 &cameraPosition) noexcept
{
    if (!initialized_) {
        return;
    }
    ++stats_.updates;
    stats_.appliedThisFrame = 0u;

    bool worldDirty = false;
    const f32 loadRadius = config_.loadRadius;
    const f32 unloadRadius = config_.unloadRadius;

    // Unload cells outside the unload radius. Cells between loadRadius and
    // unloadRadius stay resident as hysteresis.
    for (CellState &state : states_) {
        if (!state.active) {
            continue;
        }
        const f32 distance = distanceToCell(state.coord, config_, cameraPosition);
        if (distance <= unloadRadius) {
            continue;
        }
        const bool hadContent = state.payload != nullptr || state.applied > 0u;
        if (state.payload != nullptr) {
            if (state.depsAcquired) {
                releaseDependencies(*state.payload);
                state.depsAcquired = false;
            }
            if (payloadBytes_ >= state.payload->byteSize) {
                payloadBytes_ -= state.payload->byteSize;
            } else {
                payloadBytes_ = 0u;
            }
            if (residentEntities_ >= state.applied) {
                residentEntities_ -= state.applied;
            } else {
                residentEntities_ = 0u;
            }
            delete state.payload;
        } else if (state.applied > 0u) {
            if (residentEntities_ >= state.applied) {
                residentEntities_ -= state.applied;
            } else {
                residentEntities_ = 0u;
            }
        }
        if (hadContent) {
            ++stats_.cellsUnloaded;
            worldDirty = true;
        }
        state = CellState{};
    }

    // Request every cell inside the load radius that is not tracked yet.
    const CellCoord center = coordForPosition(cameraPosition);
    const i32 range = static_cast<i32>(std::ceil(loadRadius / config_.cellSize)) + 1;
    for (i32 dz = -range; dz <= range; ++dz) {
        for (i32 dx = -range; dx <= range; ++dx) {
            const CellCoord coord{center.x + dx, center.z + dz};
            if (distanceToCell(coord, config_, cameraPosition) > loadRadius) {
                continue;
            }
            CellState *state = findCell(coord);
            if (state != nullptr) {
                if (state->payload == nullptr && !state->requested && !state->missing) {
                    const u32 version = nextVersion_++;
                    CellRequest request{coord, version};
                    if (pushRequest(request)) {
                        state->version = version;
                        state->requested = true;
                    }
                }
                continue;
            }
            CellState *slot = findFreeCell();
            if (slot == nullptr) {
                ++stats_.skippedCells;
                continue;
            }
            const u32 version = nextVersion_++;
            CellRequest request{coord, version};
            if (!pushRequest(request)) {
                ++stats_.skippedCells;
                continue;
            }
            *slot = CellState{};
            slot->active = true;
            slot->coord = coord;
            slot->version = version;
            slot->requested = true;
        }
    }

    // Accept completed payloads from the loader thread.
    StreamingCellPayload *payload = nullptr;
    while (popCompletion(payload)) {
        if (payload == nullptr) {
            continue;
        }
        CellState *state = findCell(payload->coord);
        if (state == nullptr || !state->active || payload->version != state->version ||
            !state->requested) {
            delete payload;
            continue;
        }
        state->requested = false;
        if (!payload->ok) {
            if (!payload->missing) {
                ++stats_.failedLoads;
                setError(payload->error[0] != '\0' ? payload->error : "cell load failed");
            }
            state->missing = true;
            delete payload;
            continue;
        }
        if (state->payload != nullptr) {
            if (state->depsAcquired) {
                releaseDependencies(*state->payload);
                state->depsAcquired = false;
            }
            if (payloadBytes_ >= state->payload->byteSize) {
                payloadBytes_ -= state->payload->byteSize;
            } else {
                payloadBytes_ = 0u;
            }
            if (residentEntities_ >= state->applied) {
                residentEntities_ -= state->applied;
            } else {
                residentEntities_ = 0u;
            }
            delete state->payload;
            state->payload = nullptr;
            state->applied = 0u;
            state->total = 0u;
            worldDirty = true;
        }
        state->payload = payload;
        state->total = static_cast<u32>(payload->entities.size());
        state->applied = 0u;
        state->missing = false;
        state->depsAcquired = false;
        payloadBytes_ += payload->byteSize;
        if (state->total == 0u) {
            if (acquireDependencies(*payload)) {
                state->depsAcquired = true;
            }
            ++stats_.cellsCompleted;
        }
    }

    // Apply at most budgetEntitiesPerFrame entities, in deterministic cell order.
    u32 budget = config_.budgetEntitiesPerFrame;
    if (budget > 0u) {
        u32 count = 0u;
        for (u32 i = 0u; i < static_cast<u32>(states_.size()); ++i) {
            const CellState &state = states_[i];
            if (state.active && state.payload != nullptr && state.applied < state.total) {
                orderScratch_[count++] = i;
            }
        }
        std::sort(orderScratch_.begin(), orderScratch_.begin() + count,
                  [this](u32 a, u32 b) noexcept {
                      const CellCoord ca = states_[a].coord;
                      const CellCoord cb = states_[b].coord;
                      if (cellBefore(ca, cb)) {
                          return true;
                      }
                      if (cellBefore(cb, ca)) {
                          return false;
                      }
                      return a < b;
                  });
        for (u32 oi = 0u; oi < count && budget > 0u; ++oi) {
            CellState &state = states_[orderScratch_[oi]];
            if (state.payload == nullptr || state.applied >= state.total) {
                continue;
            }
            if (residentEntities_ >= maxResident_) {
                break;
            }
            u32 take = state.total - state.applied;
            if (take > budget) {
                take = budget;
            }
            const u32 room = maxResident_ - residentEntities_;
            if (take > room) {
                take = room;
            }
            if (take == 0u) {
                break;
            }
            state.applied += take;
            residentEntities_ += take;
            budget -= take;
            stats_.appliedThisFrame += take;
            stats_.entitiesStreamed += take;
            worldDirty = true;
            if (state.applied == state.total && !state.depsAcquired) {
                if (acquireDependencies(*state.payload)) {
                    state.depsAcquired = true;
                }
                ++stats_.cellsCompleted;
            }
        }
    }

    if (worldDirty) {
        rebuildWorld();
    }
    refreshStats();
}

bool StreamingWorld::waitUntilIdle(const Vec3 &cameraPosition, u32 maxFrames) noexcept
{
    if (!initialized_) {
        return false;
    }
    for (u32 frame = 0u; frame < maxFrames; ++frame) {
        update(cameraPosition);
        bool busy = requestHead_.load(std::memory_order_acquire) !=
                        requestTail_.load(std::memory_order_acquire) ||
                    completionHead_.load(std::memory_order_acquire) !=
                        completionTail_.load(std::memory_order_acquire);
        for (const CellState &state : states_) {
            if (!state.active) {
                continue;
            }
            if (state.requested) {
                busy = true;
                break;
            }
            if (state.payload != nullptr && state.applied < state.total) {
                busy = true;
                break;
            }
        }
        if (!busy) {
            // One extra update refreshes stats and catches a request pushed by
            // the same camera position at the boundary.
            update(cameraPosition);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(80));
    }
    return false;
}

u32 StreamingWorld::residentCells(StreamingCellInfo *out, u32 capacity) const noexcept
{
    u32 total = 0u;
    for (const CellState &state : states_) {
        if (state.active && state.payload != nullptr && state.applied >= state.total) {
            ++total;
        }
    }
    if (out != nullptr && capacity > 0u) {
        const u32 limit = total < capacity ? total : capacity;
        for (u32 i = 0u; i < limit; ++i) {
            out[i] = StreamingCellInfo{};
        }
        for (const CellState &state : states_) {
            if (!state.active || state.payload == nullptr || state.applied < state.total) {
                continue;
            }
            u32 rank = 0u;
            for (const CellState &other : states_) {
                if (&other == &state || !other.active || other.payload == nullptr ||
                    other.applied < other.total) {
                    continue;
                }
                if (cellBefore(other.coord, state.coord)) {
                    ++rank;
                }
            }
            if (rank < limit) {
                out[rank].coord = state.coord;
                out[rank].entities = state.applied;
                out[rank].loaded = true;
                out[rank].missing = false;
            }
        }
    }
    return total;
}

u32 StreamingWorld::residentCellCount() const noexcept
{
    return residentCells(nullptr, 0u);
}

u32 StreamingWorld::residentEntities() const noexcept
{
    return residentEntities_;
}

bool StreamingWorld::isCellLoaded(CellCoord coord) const noexcept
{
    const CellState *state = findCell(coord);
    return state != nullptr && state->payload != nullptr && state->applied >= state->total;
}

bool StreamingWorld::cellInfo(CellCoord coord, StreamingCellInfo &out) const noexcept
{
    const CellState *state = findCell(coord);
    if (state == nullptr) {
        return false;
    }
    out.coord = coord;
    out.entities = state->applied;
    out.loaded = state->payload != nullptr && state->applied >= state->total;
    out.missing = state->missing;
    return true;
}

bool StreamingWorld::requestReload(CellCoord coord) noexcept
{
    CellState *state = findCell(coord);
    if (state == nullptr || state->payload == nullptr) {
        return false;
    }
    const u32 version = nextVersion_++;
    CellRequest request{coord, version};
    if (!pushRequest(request)) {
        return false;
    }
    state->version = version;
    state->requested = true;
    state->missing = false;
    return true;
}

bool StreamingWorld::requestCell(CellCoord coord) noexcept
{
    CellState *state = findCell(coord);
    if (state != nullptr) {
        if (state->payload != nullptr || state->requested) {
            return true;
        }
        const u32 version = nextVersion_++;
        CellRequest request{coord, version};
        if (!pushRequest(request)) {
            return false;
        }
        state->version = version;
        state->requested = true;
        state->missing = false;
        return true;
    }
    CellState *slot = findFreeCell();
    if (slot == nullptr) {
        ++stats_.skippedCells;
        return false;
    }
    const u32 version = nextVersion_++;
    CellRequest request{coord, version};
    if (!pushRequest(request)) {
        return false;
    }
    *slot = CellState{};
    slot->active = true;
    slot->coord = coord;
    slot->version = version;
    slot->requested = true;
    return true;
}

StreamingAssetHandle StreamingWorld::acquireAsset(const char *path) noexcept
{
    if (path == nullptr || path[0] == '\0') {
        return StreamingAssetHandle{};
    }
    for (u32 i = 0u; i < static_cast<u32>(assets_.size()); ++i) {
        if (assets_[i].info.alive && std::strcmp(assets_[i].info.path, path) == 0) {
            ++assets_[i].info.refCount;
            return StreamingAssetHandle{i, assets_[i].generation};
        }
    }
    for (u32 i = 0u; i < static_cast<u32>(assets_.size()); ++i) {
        if (assets_[i].info.alive) {
            continue;
        }
        assets_[i] = AssetSlot{};
        assets_[i].info.alive = true;
        copyText(assets_[i].info.path, sizeof(assets_[i].info.path), path);
        assets_[i].info.refCount = 1u;
        assets_[i].info.loadCount = 1u;
        assets_[i].generation = nextAssetGeneration_++;
        if (assets_[i].generation == 0u) {
            assets_[i].generation = nextAssetGeneration_++;
        }
        return StreamingAssetHandle{i, assets_[i].generation};
    }
    setError("streaming asset handle table is full");
    return StreamingAssetHandle{};
}

bool StreamingWorld::releaseAsset(StreamingAssetHandle handle) noexcept
{
    if (handle.index >= static_cast<u32>(assets_.size()) || !handle.valid()) {
        return false;
    }
    AssetSlot &slot = assets_[handle.index];
    if (!slot.info.alive || slot.generation != handle.generation) {
        return false;
    }
    if (slot.info.refCount > 0u) {
        --slot.info.refCount;
    }
    if (slot.info.refCount == 0u) {
        slot.info.alive = false;
        slot.generation = nextAssetGeneration_++;
        if (slot.generation == 0u) {
            slot.generation = nextAssetGeneration_++;
        }
    }
    return true;
}

const StreamingAssetInfo *StreamingWorld::assetInfo(StreamingAssetHandle handle) const noexcept
{
    if (handle.index >= static_cast<u32>(assets_.size()) || !handle.valid()) {
        return nullptr;
    }
    const AssetSlot &slot = assets_[handle.index];
    if (!slot.info.alive || slot.generation != handle.generation) {
        return nullptr;
    }
    return &slot.info;
}

u32 StreamingWorld::assetHandleCount() const noexcept
{
    u32 count = 0u;
    for (const AssetSlot &slot : assets_) {
        if (slot.info.alive) {
            ++count;
        }
    }
    return count;
}

} // namespace apex::scene
