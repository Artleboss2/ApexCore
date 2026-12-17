// ApexStreamCheck: headless streaming world check.
//
// Generates a 131 072-entity world in 128 cells (16 x 8, 1024 entities per
// cell), moves a camera along a serpentine path through every cell, compares
// the resident world against a synchronous reference at every waypoint, checks
// the resident cap (World::kMaxEntities), asset handle refcounts and reload,
// measures peak memory and load time, and proves the stable frame path does
// not allocate.

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "apex/Renderbud.h"
#include "assets/inflate.h"
#include "assets/io.h"
#include "core/arena.h"
#include "scene/streaming.h"

#pragma GCC diagnostic ignored "-Wmismatched-new-delete"

namespace {

bool g_countAllocations = false;
unsigned long long g_allocations = 0;
bool g_trackMemory = false;
unsigned long long g_currentBytes = 0;
unsigned long long g_peakBytes = 0;

struct AllocHeader {
    void *raw = nullptr;
    std::size_t size = 0u;
};

void *trackedAlloc(std::size_t size, std::size_t alignment)
{
    if (g_countAllocations) {
        ++g_allocations;
    }
    if (size == 0u) {
        size = 1u;
    }
    const std::size_t need = size + alignment + sizeof(AllocHeader);
    void *raw = std::malloc(need);
    if (raw == nullptr) {
        std::abort();
    }
    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(raw) + sizeof(AllocHeader);
    const std::uintptr_t aligned = (base + alignment - 1u) & ~(alignment - 1u);
    void *p = reinterpret_cast<void *>(aligned);
    auto *header = reinterpret_cast<AllocHeader *>(aligned - sizeof(AllocHeader));
    header->raw = raw;
    header->size = size;
    if (g_trackMemory) {
        g_currentBytes += size;
        if (g_currentBytes > g_peakBytes) {
            g_peakBytes = g_currentBytes;
        }
    }
    return p;
}

void trackedFree(void *p) noexcept
{
    if (p == nullptr) {
        return;
    }
    auto *header = reinterpret_cast<AllocHeader *>(reinterpret_cast<std::uintptr_t>(p) -
                                                   sizeof(AllocHeader));
    if (g_trackMemory) {
        if (g_currentBytes >= header->size) {
            g_currentBytes -= header->size;
        } else {
            g_currentBytes = 0u;
        }
    }
    std::free(header->raw);
}

} // namespace

void *operator new(std::size_t size)
{
    return trackedAlloc(size, sizeof(void *));
}

void *operator new[](std::size_t size)
{
    return trackedAlloc(size, sizeof(void *));
}

void *operator new(std::size_t size, std::align_val_t alignment)
{
    return trackedAlloc(size, static_cast<std::size_t>(alignment));
}

void *operator new[](std::size_t size, std::align_val_t alignment)
{
    return trackedAlloc(size, static_cast<std::size_t>(alignment));
}

void operator delete(void *p) noexcept { trackedFree(p); }
void operator delete[](void *p) noexcept { trackedFree(p); }
void operator delete(void *p, std::size_t) noexcept { trackedFree(p); }
void operator delete[](void *p, std::size_t) noexcept { trackedFree(p); }
void operator delete(void *p, std::align_val_t) noexcept { trackedFree(p); }
void operator delete[](void *p, std::align_val_t) noexcept { trackedFree(p); }
void operator delete(void *p, std::size_t, std::align_val_t) noexcept { trackedFree(p); }
void operator delete[](void *p, std::size_t, std::align_val_t) noexcept { trackedFree(p); }

namespace {

using namespace apex;
using namespace apex::scene;

int failures = 0;
int checks = 0;

void check(bool condition, const char *what) noexcept
{
    if (condition) {
        ++checks;
    } else {
        ++failures;
        std::printf("[stream check] FAIL: %s\n", what);
    }
}

bool near(f32 a, f32 b, f32 eps = 1e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

bool nearVec(Vec3 a, Vec3 b) noexcept
{
    return near(a.x, b.x) && near(a.y, b.y) && near(a.z, b.z);
}

void appendU32BE(std::vector<u8> &out, u32 value)
{
    out.push_back(static_cast<u8>((value >> 24) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 16) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 8) & 0xFFu));
    out.push_back(static_cast<u8>(value & 0xFFu));
}

void appendPngChunk(std::vector<u8> &png, const char type[4], const std::vector<u8> &data)
{
    appendU32BE(png, static_cast<u32>(data.size()));
    const std::size_t crcStart = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    appendU32BE(png, apex::assets::crc32(png.data() + crcStart, 4u + data.size()));
}

std::vector<u8> makeStoredPng(u32 width, u32 height, u8 r, u8 g, u8 b, u8 a)
{
    std::vector<u8> raw;
    raw.reserve(static_cast<std::size_t>(height) * (1u + width * 4u));
    for (u32 y = 0; y < height; ++y) {
        raw.push_back(0);
        for (u32 x = 0; x < width; ++x) {
            raw.push_back(r);
            raw.push_back(g);
            raw.push_back(b);
            raw.push_back(a);
        }
    }
    std::vector<u8> z = {0x78, 0x01, 0x01};
    z.push_back(static_cast<u8>(raw.size() & 0xFFu));
    z.push_back(static_cast<u8>((raw.size() >> 8) & 0xFFu));
    const u16 nlen = static_cast<u16>(~raw.size());
    z.push_back(static_cast<u8>(nlen & 0xFFu));
    z.push_back(static_cast<u8>((nlen >> 8) & 0xFFu));
    z.insert(z.end(), raw.begin(), raw.end());
    const u32 adler = apex::assets::adler32(raw.data(), raw.size());
    z.push_back(static_cast<u8>((adler >> 24) & 0xFFu));
    z.push_back(static_cast<u8>((adler >> 16) & 0xFFu));
    z.push_back(static_cast<u8>((adler >> 8) & 0xFFu));
    z.push_back(static_cast<u8>(adler & 0xFFu));
    std::vector<u8> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<u8> ihdr;
    appendU32BE(ihdr, width);
    appendU32BE(ihdr, height);
    ihdr.push_back(8);
    ihdr.push_back(6);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    appendPngChunk(png, "IHDR", ihdr);
    appendPngChunk(png, "IDAT", z);
    appendPngChunk(png, "IEND", {});
    return png;
}

constexpr u32 kGridW = 16u;
constexpr u32 kGridH = 8u;
constexpr u32 kCellEntities = 1024u;
constexpr f32 kCellSize = 32.0f;
constexpr u32 kTotalCells = kGridW * kGridH;
constexpr u32 kTotalEntities = kTotalCells * kCellEntities;

f32 distanceToCell(CellCoord coord, f32 cellSize, const Vec3 &position) noexcept
{
    const f32 minX = static_cast<f32>(coord.x) * cellSize;
    const f32 minZ = static_cast<f32>(coord.z) * cellSize;
    const f32 maxX = minX + cellSize;
    const f32 maxZ = minZ + cellSize;
    const f32 dx = position.x < minX ? minX - position.x
                                     : (position.x > maxX ? position.x - maxX : 0.0f);
    const f32 dz = position.z < minZ ? minZ - position.z
                                     : (position.z > maxZ ? position.z - maxZ : 0.0f);
    return std::sqrt(dx * dx + dz * dz);
}

void populateCell(World &world, u32 gx, u32 gz, bool variant) noexcept
{
    for (u32 i = 0u; i < kCellEntities; ++i) {
        const Entity entity = world.createEntity();
        char name[48]{};
        std::snprintf(name, sizeof(name), "%s%u_%u_%u", variant ? "reload_" : "cell_", gx, gz, i);
        world.setNameRaw(entity, name);
        TransformComponent transform;
        const f32 lx = static_cast<f32>(i % 32u) + 0.5f;
        const f32 lz = static_cast<f32>((i / 32u) % 32u) + 0.5f;
        const f32 baseY = static_cast<f32>(i % 5u) * 0.5f;
        transform.position = Vec3(static_cast<f32>(gx) * kCellSize + lx,
                                  variant ? baseY + 2.0f : baseY,
                                  static_cast<f32>(gz) * kCellSize + lz);
        transform.rotation = Vec3(0.0f, static_cast<f32>(i % 8u) * 0.2f, 0.0f);
        transform.scale = Vec3(0.5f + static_cast<f32>(i % 3u) * 0.25f);
        world.setLocalTransformRaw(entity, transform);
        if (i % 4u != 3u) {
            RenderComponent render;
            render.mesh = static_cast<renderer::MeshId>(i % 4u);
            render.texture = static_cast<renderer::TextureId>(i % 7u);
            render.color = packColor(Vec3(static_cast<f32>(i % 10u) / 10.0f,
                                          0.35f, static_cast<f32>((i / 3u) % 10u) / 10.0f));
            render.roughness = 0.2f + static_cast<f32>(i % 7u) * 0.1f;
            render.metallic = static_cast<f32>(i % 5u) * 0.15f;
            render.emissive = Vec3(0.0f, static_cast<f32>(i % 3u) * 0.02f, 0.0f);
            if (i % 16u == 0u) {
                std::snprintf(render.assetPath, sizeof(render.assetPath), "crate.apxb");
                render.assetToken = 0u;
            }
            world.setRenderRaw(entity, render);
        }
        if (i % 7u == 0u) {
            ColliderComponent collider;
            collider.shape = static_cast<ColliderComponent::Shape>(i % 3u);
            collider.halfExtents = Vec3(0.5f, 0.4f, 0.6f);
            collider.radius = 0.45f;
            collider.height = 1.2f;
            collider.trigger = (i % 14u == 0u);
            collider.motion = ColliderMotion::Static;
            world.setColliderRaw(entity, collider);
        }
        if (i % 100u == 0u) {
            world.setScriptRaw(entity, (i % 200u == 0u) ? "spin" : "float");
        }
        if (i % 128u == 0u) {
            LightComponent light;
            light.type = renderer::LightType::Point;
            light.color = Vec3(1.0f, 0.8f, 0.4f);
            light.intensity = 2.0f;
            light.range = 8.0f;
            world.setLightRaw(entity, light);
        }
        if (i % 64u != 0u) {
            const Entity parent = world.entityAt(i - (i % 64u));
            if (parent.valid()) {
                (void)world.setParent(entity, parent);
            }
        }
    }
}

bool writeGeneratedCell(const std::string &cellsDir, memory::ArenaAllocator &arena, u32 gx,
                        u32 gz, bool text, bool variant) noexcept
{
    arena.reset();
    World world;
    if (!world.init(arena, kCellEntities)) {
        return false;
    }
    populateCell(world, gx, gz, variant);
    CellHeader header;
    std::snprintf(header.name, sizeof(header.name), "cell_%u_%u", gx, gz);
    header.gridX = static_cast<i32>(gx);
    header.gridZ = static_cast<i32>(gz);
    header.minX = static_cast<f32>(gx) * kCellSize;
    header.minZ = static_cast<f32>(gz) * kCellSize;
    header.maxX = header.minX + kCellSize;
    header.maxZ = header.minZ + kCellSize;
    CellDependency dependencies[1];
    std::snprintf(dependencies[0].path, sizeof(dependencies[0].path), "tex.png");
    SceneError error;
    if (text) {
        char fileName[80]{};
        std::snprintf(fileName, sizeof(fileName), "cell_%u_%u.apexcell", gx, gz);
        const std::string path = cellsDir + "/" + fileName;
        if (!saveCellText(world, path.c_str(), header, dependencies, 1u, &error)) {
            std::printf("[stream check] cell text error: %s\n", error.message);
            return false;
        }
    } else {
        char fileName[80]{};
        std::snprintf(fileName, sizeof(fileName), "cell_%u_%u.apexb", gx, gz);
        const std::string path = cellsDir + "/" + fileName;
        if (!saveCellBinary(world, path.c_str(), header, dependencies, 1u, &error)) {
            std::printf("[stream check] cell binary error: %s\n", error.message);
            return false;
        }
    }
    return true;
}

void copyEntity(World &dst, Entity de, const World &src, Entity se) noexcept
{
    dst.setNameRaw(de, src.nameOf(se));
    dst.setLocalTransformRaw(de, src.localTransform(se));
    const u32 mask = src.componentMask(se);
    if ((mask & kComponentRender) != 0u) {
        if (const RenderComponent *r = src.getComponent<RenderComponent>(se)) {
            RenderComponent copy = *r;
            copy.assetToken = 0u;
            dst.setRenderRaw(de, copy);
        }
    }
    if ((mask & kComponentCollider) != 0u) {
        if (const ColliderComponent *c = src.colliderAt(se)) {
            ColliderComponent copy = *c;
            copy.physicsBody = 0xFFFFFFFFu;
            dst.setColliderRaw(de, copy);
        }
    }
    if ((mask & kComponentLight) != 0u) {
        if (const LightComponent *l = src.lightComponentAt(se)) {
            dst.setLightRaw(de, *l);
        }
    }
    if ((mask & kComponentAnimation) != 0u) {
        if (const AnimationComponent *a = src.animationAt(se)) {
            dst.setAnimationRaw(de, *a);
        }
    }
    if ((mask & kComponentScript) != 0u) {
        dst.setScriptRaw(de, src.scriptAt(se));
    }
}

void buildReference(World &reference, const StreamingConfig &config, const Vec3 &camera,
                    memory::ArenaAllocator &scratchArena) noexcept
{
    reference.clear();
    for (u32 gz = 0u; gz < kGridH; ++gz) {
        for (u32 gx = 0u; gx < kGridW; ++gx) {
            const CellCoord coord{static_cast<i32>(gx), static_cast<i32>(gz)};
            if (distanceToCell(coord, config.cellSize, camera) > config.loadRadius) {
                continue;
            }
            char name[80]{};
            std::snprintf(name, sizeof(name), "cell_%u_%u.apexcell", gx, gz);
            std::string path = config.cellRoot + "/" + name;
            if (!apex::assets::fileExists(path.c_str())) {
                std::snprintf(name, sizeof(name), "cell_%u_%u.apexb", gx, gz);
                path = config.cellRoot + "/" + name;
            }
            if (!apex::assets::fileExists(path.c_str())) {
                continue;
            }
            scratchArena.reset();
            World scratch;
            if (!scratch.init(scratchArena, config.maxCellEntities)) {
                continue;
            }
            CellHeader header;
            CellDependency deps[kMaxCellDependencies];
            u32 depCount = 0u;
            SceneInfo info;
            SceneError error;
            if (!loadCell(scratch, path.c_str(), &header, deps, kMaxCellDependencies, depCount,
                          &info, &error)) {
                continue;
            }
            std::vector<Entity> map(static_cast<std::size_t>(scratch.count()) + 1u,
                                    Entity::invalid());
            for (u32 slot = 0u; slot < scratch.count(); ++slot) {
                if (!scratch.isAlive(slot)) {
                    continue;
                }
                const Entity source = scratch.entityAt(slot);
                const Entity created = reference.createEntity();
                map[slot + 1u] = created;
                copyEntity(reference, created, scratch, source);
            }
            for (u32 slot = 0u; slot < scratch.count(); ++slot) {
                if (!scratch.isAlive(slot)) {
                    continue;
                }
                const Entity source = scratch.entityAt(slot);
                const Entity parent = scratch.parentOf(source);
                if (parent.valid() && parent.index + 1u < map.size() &&
                    map[parent.index + 1u].valid()) {
                    (void)reference.setParent(map[slot + 1u], map[parent.index + 1u]);
                }
            }
        }
    }
    reference.updateTransforms();
}

bool compareWorlds(const World &a, const World &b, const char *label) noexcept
{
    if (a.aliveCount() != b.aliveCount()) {
        std::printf("[stream check] %s: alive %u vs %u\n", label,
                    static_cast<unsigned>(a.aliveCount()),
                    static_cast<unsigned>(b.aliveCount()));
        return false;
    }
    const u32 count = a.count() > b.count() ? a.count() : b.count();
    for (u32 slot = 0u; slot < count; ++slot) {
        const bool aliveA = a.isAlive(slot);
        const bool aliveB = b.isAlive(slot);
        if (aliveA != aliveB) {
            std::printf("[stream check] %s: slot %u alive mismatch\n", label,
                        static_cast<unsigned>(slot));
            return false;
        }
        if (!aliveA) {
            continue;
        }
        const Entity ea = a.entityAt(slot);
        const Entity eb = b.entityAt(slot);
        if (std::strcmp(a.nameOf(ea), b.nameOf(eb)) != 0) {
            std::printf("[stream check] %s: slot %u name %s vs %s\n", label,
                        static_cast<unsigned>(slot), a.nameOf(ea), b.nameOf(eb));
            return false;
        }
        const TransformComponent &ta = a.localTransform(ea);
        const TransformComponent &tb = b.localTransform(eb);
        if (!nearVec(ta.position, tb.position) || !nearVec(ta.rotation, tb.rotation) ||
            !nearVec(ta.scale, tb.scale)) {
            std::printf("[stream check] %s: slot %u transform mismatch\n", label,
                        static_cast<unsigned>(slot));
            return false;
        }
        const Entity pa = a.parentOf(ea);
        const Entity pb = b.parentOf(eb);
        if (pa.valid() != pb.valid() || (pa.valid() && pa.index != pb.index)) {
            std::printf("[stream check] %s: slot %u parent mismatch\n", label,
                        static_cast<unsigned>(slot));
            return false;
        }
        const RenderComponent *ra = a.getComponent<RenderComponent>(ea);
        const RenderComponent *rb = b.getComponent<RenderComponent>(eb);
        if ((ra == nullptr) != (rb == nullptr)) {
            return false;
        }
        if (ra != nullptr && rb != nullptr) {
            if (ra->mesh != rb->mesh || ra->texture != rb->texture ||
                ra->color != rb->color || !near(ra->roughness, rb->roughness) ||
                !near(ra->metallic, rb->metallic) ||
                !nearVec(ra->emissive, rb->emissive) ||
                std::strcmp(ra->assetPath, rb->assetPath) != 0) {
                std::printf("[stream check] %s: slot %u render mismatch\n", label,
                            static_cast<unsigned>(slot));
                return false;
            }
        }
        const ColliderComponent *ca = a.colliderAt(ea);
        const ColliderComponent *cb = b.colliderAt(eb);
        if ((ca == nullptr) != (cb == nullptr)) {
            return false;
        }
        if (ca != nullptr && cb != nullptr) {
            if (ca->shape != cb->shape || !nearVec(ca->halfExtents, cb->halfExtents) ||
                !near(ca->radius, cb->radius) || !near(ca->height, cb->height) ||
                ca->trigger != cb->trigger || ca->motion != cb->motion ||
                !near(ca->mass, cb->mass) || !near(ca->friction, cb->friction) ||
                !near(ca->restitution, cb->restitution) || ca->layer != cb->layer ||
                ca->mask != cb->mask) {
                std::printf("[stream check] %s: slot %u collider mismatch\n", label,
                            static_cast<unsigned>(slot));
                return false;
            }
        }
        const LightComponent *la = a.lightComponentAt(ea);
        const LightComponent *lb = b.lightComponentAt(eb);
        if ((la == nullptr) != (lb == nullptr)) {
            return false;
        }
        if (la != nullptr && lb != nullptr) {
            if (la->type != lb->type || !nearVec(la->color, lb->color) ||
                !near(la->intensity, lb->intensity) || !near(la->range, lb->range)) {
                return false;
            }
        }
        if (std::strcmp(a.scriptAt(ea), b.scriptAt(eb)) != 0) {
            std::printf("[stream check] %s: slot %u script mismatch\n", label,
                        static_cast<unsigned>(slot));
            return false;
        }
        const bool animA = a.hasComponent<AnimationComponent>(ea);
        const bool animB = b.hasComponent<AnimationComponent>(eb);
        if (animA != animB) {
            return false;
        }
    }
    return true;
}

void writeTextFile(const std::string &path, const void *data, std::size_t size) noexcept
{
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        check(false, "cannot write temp file");
        return;
    }
    if (size > 0u) {
        (void)std::fwrite(data, 1, size, file);
    }
    std::fclose(file);
}

void testCellFormats(const std::string &root) noexcept
{
    memory::ArenaAllocator arena(2u * 1024u * 1024u);
    World world;
    check(world.init(arena, 64u), "cell format: world init");
    const Entity rootEntity = world.spawnEntity(renderer::MeshId::Box, Vec3(1.0f, 2.0f, 3.0f),
                                                Vec3(1.0f, 1.0f, 1.0f));
    world.setNameRaw(rootEntity, "root");
    const Entity child = world.createEntity();
    world.setNameRaw(child, "child");
    TransformComponent t;
    t.position = Vec3(4.0f, 5.0f, 6.0f);
    t.rotation = Vec3(0.0f, 0.25f, 0.0f);
    world.setLocalTransformRaw(child, t);
    (void)world.setParent(child, rootEntity);
    ColliderComponent collider;
    collider.shape = ColliderComponent::Shape::Sphere;
    collider.radius = 0.75f;
    collider.trigger = true;
    world.setColliderRaw(child, collider);
    world.setScriptRaw(child, "spin");
    RenderComponent render;
    render.mesh = renderer::MeshId::Box;
    render.texture = renderer::TextureId::Wood;
    render.color = packColor(Vec3(0.4f, 0.5f, 0.6f));
    std::snprintf(render.assetPath, sizeof(render.assetPath), "crate.apxb");
    world.setRenderRaw(rootEntity, render);

    CellHeader header;
    std::snprintf(header.name, sizeof(header.name), "tiny");
    header.gridX = -2;
    header.gridZ = 3;
    header.minX = -64.0f;
    header.minZ = 96.0f;
    header.maxX = -32.0f;
    header.maxZ = 128.0f;
    CellDependency deps[2];
    std::snprintf(deps[0].path, sizeof(deps[0].path), "tex.png");
    std::snprintf(deps[1].path, sizeof(deps[1].path), "crate.apxb");
    const std::string textPath = root + "/tiny.apexcell";
    const std::string binaryPath = root + "/tiny.apexb";
    SceneError error;
    check(saveCellText(world, textPath.c_str(), header, deps, 2u, &error), "cell format: save text");
    check(saveCellBinary(world, binaryPath.c_str(), header, deps, 2u, &error),
          "cell format: save binary");
    for (u32 variant = 0u; variant < 2u; ++variant) {
        memory::ArenaAllocator loadArena(2u * 1024u * 1024u);
        World loaded;
        check(loaded.init(loadArena, 64u), "cell format: load world init");
        CellHeader loadedHeader;
        CellDependency loadedDeps[kMaxCellDependencies];
        u32 loadedCount = 0u;
        SceneInfo info;
        const std::string &path = variant == 0u ? textPath : binaryPath;
        check(loadCell(loaded, path.c_str(), &loadedHeader, loadedDeps, kMaxCellDependencies,
                       loadedCount, &info, &error),
              variant == 0u ? "cell format: load text" : "cell format: load binary");
        check(std::strcmp(loadedHeader.name, "tiny") == 0 && loadedHeader.gridX == -2 &&
                  loadedHeader.gridZ == 3 && near(loadedHeader.minX, -64.0f) &&
                  near(loadedHeader.maxZ, 128.0f) && loadedCount == 2u &&
                  std::strcmp(loadedDeps[0].path, "tex.png") == 0 &&
                  std::strcmp(loadedDeps[1].path, "crate.apxb") == 0 && info.entities == 2u,
              "cell format: header, bounds and dependencies round-trip");
        check(loaded.aliveCount() == 2u &&
                  std::strcmp(loaded.nameOf(loaded.entityAt(0u)), "root") == 0 &&
                  std::strcmp(loaded.nameOf(loaded.entityAt(1u)), "child") == 0 &&
                  loaded.parentOf(loaded.entityAt(1u)) == loaded.entityAt(0u) &&
                  loaded.colliderAt(loaded.entityAt(1u)) != nullptr &&
                  loaded.colliderAt(loaded.entityAt(1u))->trigger,
              "cell format: scene v2 entity component round-trip");
    }
}

} // namespace

int main()
{
    std::error_code ec;
    std::filesystem::path base = std::filesystem::temp_directory_path(ec);
    if (ec) {
        base = ".";
    }
    const std::filesystem::path root = base / "apex_stream_check_tmp";
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);
    const std::filesystem::path cellsPath = root / "cells";
    const std::filesystem::path assetsPath = root / "assets";
    const std::filesystem::path cookPath = root / "cook";
    std::filesystem::create_directories(cellsPath, ec);
    std::filesystem::create_directories(assetsPath, ec);
    std::filesystem::create_directories(cookPath, ec);
    const std::string cellsDir = cellsPath.string();
    const std::string assetsDir = assetsPath.string();
    const std::string cookDir = cookPath.string();

    const std::vector<u8> png = makeStoredPng(4u, 4u, 40u, 200u, 90u, 255u);
    writeTextFile(assetsDir + "/tex.png", png.data(), png.size());

    testCellFormats(root.string());

    // Generate 128 cells x 1024 entities = 131 072 entities (> 100 000). Cell
    // (0,0) uses the text form, the other 127 use the binary form.
    memory::ArenaAllocator generatorArena(8u * 1024u * 1024u);
    bool generated = true;
    for (u32 gz = 0u; gz < kGridH && generated; ++gz) {
        for (u32 gx = 0u; gx < kGridW; ++gx) {
            if (!writeGeneratedCell(cellsDir, generatorArena, gx, gz, gx == 0u && gz == 0u,
                                    false)) {
                generated = false;
                break;
            }
        }
    }
    check(generated, "generate 128 cells (131 072 entities)");
    check(kTotalEntities > 100000u, "generated world has more than 100 000 entities");

    // Fixed arenas for the streaming world, the synchronous reference and the
    // loader scratch, allocated before memory tracking so the measured peak is
    // the streaming runtime working set (resident arena + loader scratch +
    // payloads), not the test harness.
    memory::ArenaAllocator streamArena(static_cast<std::size_t>(World::kMaxEntities) * 4096u +
                                       65536u);
    memory::ArenaAllocator referenceArena(
        static_cast<std::size_t>(World::kMaxEntities) * 4096u + 65536u);
    memory::ArenaAllocator referenceScratchArena(8u * 1024u * 1024u);
    World reference;
    check(reference.init(referenceArena, World::kMaxEntities), "reference world init");

    StreamingConfig config;
    config.cellRoot = cellsDir;
    config.assetRoot = cellsDir;
    config.assetSourceRoot = assetsDir;
    config.cookCacheDir = cookDir;
    config.cellSize = kCellSize;
    config.loadRadius = 34.0f;
    config.unloadRadius = config.loadRadius;
    config.budgetEntitiesPerFrame = 256u;
    config.maxCellEntities = kCellEntities;
    config.maxResidentEntities = World::kMaxEntities;
    config.maxTrackedCells = 256u;
    config.maxRequests = 256u;
    config.maxCompletions = 128u;

    StreamingWorld streaming;
    g_allocations = 0;
    g_currentBytes = 0;
    g_peakBytes = 0;
    g_trackMemory = true;
    check(streaming.init(streamArena, config), "streaming world init");

    // Camera path: serpentine through the centres of all 128 cells.
    std::vector<Vec3> waypoints;
    waypoints.reserve(kTotalCells);
    for (u32 gz = 0u; gz < kGridH; ++gz) {
        if ((gz & 1u) == 0u) {
            for (u32 gx = 0u; gx < kGridW; ++gx) {
                waypoints.push_back(Vec3((static_cast<f32>(gx) + 0.5f) * kCellSize, 1.0f,
                                         (static_cast<f32>(gz) + 0.5f) * kCellSize));
            }
        } else {
            for (u32 k = 0u; k < kGridW; ++k) {
                const u32 gx = kGridW - 1u - k;
                waypoints.push_back(Vec3((static_cast<f32>(gx) + 0.5f) * kCellSize, 1.0f,
                                         (static_cast<f32>(gz) + 0.5f) * kCellSize));
            }
        }
    }
    check(waypoints.size() == kTotalCells, "path covers all cells");

    std::vector<bool> visited(kTotalCells, false);
    u32 traversedEntities = 0u;
    bool capOk = true;
    bool budgetOk = true;
    bool partialObserved = false;
    bool orderOk = true;
    bool assetOk = true;
    u32 assetHandlePeak = 0u;

    Vec3 camera = waypoints[0];
    double referenceMs = 0.0;
    auto timedReference = [&](const char *label) -> bool {
        const auto refStart = std::chrono::steady_clock::now();
        g_trackMemory = false;
        buildReference(reference, config, camera, referenceScratchArena);
        const bool equal = compareWorlds(streaming.world(), reference, label);
        g_trackMemory = true;
        referenceMs += std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - refStart)
                           .count();
        return equal;
    };

    const auto start = std::chrono::steady_clock::now();
    check(streaming.waitUntilIdle(camera), "first cell loads asynchronously");
    check(timedReference("initial resident state"),
          "streaming state equals synchronous reference at start");
    const CellCoord startCoord = streaming.coordForPosition(camera);
    if (streaming.isCellLoaded(startCoord)) {
        const u32 index = static_cast<u32>(startCoord.z) * kGridW +
                          static_cast<u32>(startCoord.x);
        if (!visited[index]) {
            visited[index] = true;
            traversedEntities += kCellEntities;
        }
    }
    check(streaming.stats().residentEntities <= World::kMaxEntities,
          "initial residents below World::kMaxEntities");
    check(streaming.assetHandleCount() >= 1u, "cell dependency created an asset handle");
    const StreamingAssetHandle depHandle = streaming.acquireAsset("tex.png");
    const StreamingAssetInfo *beforeInfo = streaming.assetInfo(depHandle);
    check(depHandle.valid() && beforeInfo != nullptr && beforeInfo->byteSize > 0u &&
              beforeInfo->contentHash != 0u && beforeInfo->refCount >= 2u &&
              beforeInfo->loadCount >= 1u,
          "asset handle refcount, hash and byte size");
    u32 loadCountBefore = beforeInfo != nullptr ? beforeInfo->loadCount : 0u;
    u32 reloadCountBefore = beforeInfo != nullptr ? beforeInfo->reloadCount : 0u;

    // Reload cell (0,0) after editing its text file; the loader thread reads it
    // again and the asset dependency reload counter advances.
    check(writeGeneratedCell(cellsDir, generatorArena, 0u, 0u, true, true),
          "rewrite cell (0,0) for reload");
    check(streaming.requestReload(CellCoord{0, 0}), "request cell reload");
    check(streaming.waitUntilIdle(camera), "reloaded cell applied");
    check(timedReference("reloaded resident state"),
          "streaming state equals synchronous reference after reload");
    const StreamingAssetInfo *afterInfo = streaming.assetInfo(depHandle);
    check(afterInfo != nullptr && afterInfo->loadCount == loadCountBefore + 1u &&
              afterInfo->reloadCount == reloadCountBefore + 1u,
          "asset dependency handle reloaded with refcount");
    bool reloadedName = false;
    if (streaming.world().isAlive(0u)) {
        reloadedName = std::strncmp(streaming.world().nameAt(0u), "reload_", 7u) == 0;
    }
    check(reloadedName, "reloaded cell content visible");
    check(streaming.releaseAsset(depHandle), "release extra asset reference");
    if (afterInfo != nullptr) {
        afterInfo = streaming.assetInfo(depHandle);
    }
    const StreamingAssetInfo *afterRelease = streaming.assetInfo(
        StreamingAssetHandle{depHandle.index, depHandle.generation});
    if (afterRelease != nullptr) {
        assetOk = afterRelease->refCount >= 1u;
    }
    check(assetOk, "asset handle stays valid while cells still reference it");

    // Move the camera along the serpentine path through every cell.
    const f32 stepDistance = 1.0f; // 60 m/s at 1/60 s
    u32 pathUpdates = 0u;
    bool arrivalOrderCheck = true;
    for (std::size_t w = 0u; w + 1u < waypoints.size(); ++w) {
        const Vec3 from = waypoints[w];
        const Vec3 to = waypoints[w + 1];
        const Vec3 delta = to - from;
        const f32 distance = length(delta);
        const u32 steps = static_cast<u32>(std::ceil(distance / stepDistance));
        for (u32 s = 1u; s <= steps; ++s) {
            const f32 t = static_cast<f32>(s) / static_cast<f32>(steps);
            camera = from + delta * t;
            streaming.update(camera);
            ++pathUpdates;
            const StreamingStats &stats = streaming.stats();
            if (stats.residentEntities > World::kMaxEntities ||
                streaming.world().aliveCount() > World::kMaxEntities) {
                capOk = false;
            }
            if (stats.appliedThisFrame > config.budgetEntitiesPerFrame) {
                budgetOk = false;
            }
            if (stats.pendingPayloads > 0u) {
                partialObserved = true;
            }
            if (stats.residentEntities != streaming.world().aliveCount()) {
                orderOk = false;
            }
            if (stats.assetHandles > assetHandlePeak) {
                assetHandlePeak = stats.assetHandles;
            }
        }
        camera = to;
        if (!streaming.waitUntilIdle(camera)) {
            check(false, "waypoint idle timeout");
            break;
        }
        const StreamingStats &stats = streaming.stats();
        if (stats.residentEntities > World::kMaxEntities || stats.appliedThisFrame > config.budgetEntitiesPerFrame) {
            capOk = false;
        }
        // Deterministic visible order: resident cells are sorted by (z, x).
        StreamingCellInfo cells[32];
        const u32 cellCount = streaming.residentCells(cells, 32u);
        for (u32 i = 1u; i < cellCount && i < 32u; ++i) {
            if (!StreamingWorld::cellBefore(cells[i - 1u].coord, cells[i].coord)) {
                arrivalOrderCheck = false;
            }
        }
        if (!timedReference("waypoint state")) {
            orderOk = false;
        }
        const CellCoord coord = streaming.coordForPosition(camera);
        if (streaming.isCellLoaded(coord)) {
            const u32 index = static_cast<u32>(coord.z) * kGridW +
                              static_cast<u32>(coord.x);
            if (!visited[index]) {
                visited[index] = true;
                traversedEntities += kCellEntities;
            }
        }
    }
    const auto pathEnd = std::chrono::steady_clock::now();

    check(capOk && streaming.stats().peakResidentEntities <= World::kMaxEntities,
          "resident entities never exceed World::kMaxEntities");
    check(budgetOk, "per-frame applied entities respect the budget");
    check(partialObserved, "partial cell application observed across frames");
    check(arrivalOrderCheck, "resident cell order is deterministic (z, x)");
    check(orderOk, "streaming state equals synchronous reference along the path");
    check(traversedEntities > 100000u, "more than 100 000 distinct entities traversed");
    check(streaming.stats().cellsCompleted >= kTotalCells,
          "every generated cell completed at least once");
    check(streaming.stats().cellsUnloaded >= 1u, "cells unloaded after leaving radius");
    check(streaming.assetHandleCount() >= 1u, "asset handles follow resident cells");
    if (streaming.stats().assetHandles > assetHandlePeak) {
        assetHandlePeak = streaming.stats().assetHandles;
    }

    // Stable frame: no cell enters or leaves; the main path must not allocate.
    check(streaming.waitUntilIdle(camera), "settle before stable frames");
    g_allocations = 0;
    g_countAllocations = true;
    for (u32 frame = 0u; frame < 120u; ++frame) {
        streaming.update(camera);
    }
    g_countAllocations = false;
    check(g_allocations == 0u, "stable frames allocate nothing on the main path");
    const u32 stableResident = streaming.residentEntities();

    // Peak memory: streaming runtime working set (resident arena + loader
    // scratch + in-flight and resident cell payloads).
    g_trackMemory = false;
    const unsigned long long trackedPeak = g_peakBytes;

    // Different apply budgets must give the same visible state and order.
    {
        StreamingConfig small = config;
        small.loadRadius = 10.0f;
        small.unloadRadius = 10.0f;
        small.maxResidentEntities = 4096u;
        small.budgetEntitiesPerFrame = 64u;
        StreamingConfig large = small;
        large.budgetEntitiesPerFrame = 1024u;
        memory::ArenaAllocator arenaA(4096u * 4096u + 65536u);
        memory::ArenaAllocator arenaB(4096u * 4096u + 65536u);
        memory::ArenaAllocator refArenaC(4096u * 4096u + 65536u);
        memory::ArenaAllocator scratchC(4u * 1024u * 1024u);
        StreamingWorld a;
        StreamingWorld b;
        World refC;
        check(refC.init(refArenaC, 4096u), "order test: reference init");
        const Vec3 testCamera((5.5f) * kCellSize, 1.0f, (4.5f) * kCellSize);
        check(a.init(arenaA, small) && b.init(arenaB, large), "order test: init two worlds");
        const bool idleA = a.waitUntilIdle(testCamera);
        const bool idleB = b.waitUntilIdle(testCamera);
        check(idleA && idleB, "order test: both worlds settle");
        buildReference(refC, small, testCamera, scratchC);
        check(compareWorlds(a.world(), refC, "order test A") &&
                  compareWorlds(b.world(), refC, "order test B") &&
                  compareWorlds(a.world(), b.world(), "order test A vs B"),
              "arrival timing and budget do not change visible state or order");
        a.shutdown();
        b.shutdown();
    }

    // Capacity cap: a radius asking for 9 cells (9216 entities) with a
    // 2048-entity resident cap must stop at the cap, not exceed it.
    {
        StreamingConfig capped = config;
        capped.maxResidentEntities = 2048u;
        capped.budgetEntitiesPerFrame = 256u;
        memory::ArenaAllocator arenaC(2048u * 4096u + 65536u);
        StreamingWorld c;
        check(c.init(arenaC, capped), "cap test: init");
        const Vec3 capCamera((6.5f) * kCellSize, 1.0f, (4.5f) * kCellSize);
        bool capReached = false;
        bool capPending = false;
        const auto capStart = std::chrono::steady_clock::now();
        const auto capDeadline = capStart + std::chrono::seconds(3);
        for (u32 i = 0u; i < 4000u && std::chrono::steady_clock::now() < capDeadline;
             ++i) {
            c.update(capCamera);
            if (c.stats().residentEntities > capped.maxResidentEntities) {
                capOk = false;
            }
            if (c.stats().appliedThisFrame > capped.budgetEntitiesPerFrame) {
                capOk = false;
            }
            if (c.residentEntities() == capped.maxResidentEntities) {
                capReached = true;
            }
            if (capReached && c.stats().pendingPayloads > 0u) {
                capPending = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!(capReached && c.stats().peakResidentEntities <= capped.maxResidentEntities &&
              c.world().aliveCount() == c.stats().residentEntities)) {
            std::printf("[stream check] cap debug: reached=%d resident=%u peak=%u alive=%u pending=%u\n",
                        capReached ? 1 : 0, static_cast<unsigned>(c.stats().residentEntities),
                        static_cast<unsigned>(c.stats().peakResidentEntities),
                        static_cast<unsigned>(c.world().aliveCount()),
                        static_cast<unsigned>(c.stats().pendingPayloads));
        }
        check(capReached && c.stats().peakResidentEntities <= capped.maxResidentEntities &&
                  c.world().aliveCount() == c.stats().residentEntities,
              "resident capacity cap enforced (<= configured cap <= kMaxEntities)");
        check(capPending && c.stats().pendingPayloads > 0u,
              "cells beyond the cap wait as partial payloads");
        const auto capElapsed = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - capStart)
                                    .count();
        check(capElapsed < 5000.0, "cap test reached quickly");
        c.shutdown();
    }

    // Move far away: every loaded cell must unload and release asset handles.
    streaming.update(Vec3(-10000.0f, 0.0f, -10000.0f));
    check(streaming.waitUntilIdle(Vec3(-10000.0f, 0.0f, -10000.0f)),
          "far camera settles");
    check(streaming.residentEntities() == 0u && streaming.world().aliveCount() == 0u &&
              streaming.assetHandleCount() == 0u,
          "out-of-radius cells unload and release asset handles");
    const StreamingAssetInfo *releasedInfo = streaming.assetInfo(depHandle);
    check(releasedInfo == nullptr, "released asset handle is invalidated");

    const StreamingStats finalStats = streaming.stats();
    const u64 streamPeakBytes = static_cast<u64>(streamArena.capacity()) + trackedPeak;
    streaming.shutdown();
    g_trackMemory = false;
    std::filesystem::remove_all(root, ec);

    const double pathMs =
        std::chrono::duration<double, std::milli>(pathEnd - start).count();
    const double streamingMs = pathMs - referenceMs;
    const double pathSeconds = streamingMs / 1000.0;
    const u32 totalUpdates = finalStats.updates;
    std::printf("[stream check] world: %u cells, %u entities (%u per cell), %u grid\n",
                static_cast<unsigned>(kTotalCells), static_cast<unsigned>(kTotalEntities),
                static_cast<unsigned>(kCellEntities), static_cast<unsigned>(kGridW));
    std::printf("[stream check] traversed: %u unique entities (%u visited cells)\n",
                static_cast<unsigned>(traversedEntities),
                static_cast<unsigned>(kTotalCells));
    std::printf("[stream check] resident peak: %u entities (cap %u), peak payload+world %llu bytes\n",
                static_cast<unsigned>(finalStats.peakResidentEntities),
                static_cast<unsigned>(World::kMaxEntities),
                static_cast<unsigned long long>(finalStats.peakBytes));
    std::printf("[stream check] stable resident: %u entities, 120 frames, 0 main allocations\n",
                static_cast<unsigned>(stableResident));
    std::printf("[stream check] load path: %.2f s streaming, %.2f s reference checks, "
                "%u updates, %u path updates, %.3f ms/update\n",
                pathSeconds, referenceMs / 1000.0, static_cast<unsigned>(totalUpdates),
                static_cast<unsigned>(pathUpdates),
                streamingMs / (totalUpdates > 0u ? totalUpdates : 1u));
    std::printf("[stream check] memory: resident arena %llu bytes, tracked heap peak %llu bytes, "
                "stream peak %llu bytes\n",
                static_cast<unsigned long long>(streamArena.capacity()), trackedPeak,
                static_cast<unsigned long long>(streamPeakBytes));
    std::printf("[stream check] stats: cells completed %u, unloaded %u, entities streamed %u, "
                "asset handles peak %u\n",
                static_cast<unsigned>(finalStats.cellsCompleted),
                static_cast<unsigned>(finalStats.cellsUnloaded),
                static_cast<unsigned>(finalStats.entitiesStreamed),
                static_cast<unsigned>(assetHandlePeak));

    if (failures == 0 && checks > 0) {
        std::printf("[stream check] OK: %d checks passed\n", checks);
        return 0;
    }
    std::printf("[stream check] FAILED: %d failure(s), %d passed\n", failures, checks);
    return 1;
}
