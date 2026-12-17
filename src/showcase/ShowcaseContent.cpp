#include "showcase/ShowcaseContent.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "animation/gltf_anim.h"
#include "animation/rig_asset.h"
#include "assets/cooked.h"
#include "core/arena.h"
#include "scene/scene_format.h"

namespace apex::showcase {

namespace {

bool fileExists(const std::string &path) noexcept
{
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    std::fclose(file);
    return true;
}

std::string joinRoot(const char *rootDir, const char *relative) noexcept
{
    std::string out = rootDir != nullptr && rootDir[0] != '\0' ? rootDir : ".";
    out += '/';
    out += relative;
    return out;
}

void addStaticBox(World &world, const char *name, renderer::MeshId mesh, Vec3 position,
                  Vec3 scale, renderer::TextureId texture, Vec3 color, Vec3 halfExtents) noexcept
{
    const Entity entity = world.spawnEntity(mesh, position, scale);
    world.setName(entity, name);
    world.setTexture(entity, texture);
    world.setColor(entity, color);
    scene::ColliderComponent collider;
    collider.shape = scene::ColliderComponent::Shape::Box;
    collider.halfExtents = halfExtents;
    collider.motion = scene::ColliderMotion::Static;
    collider.layer = 1u;
    world.setCollider(entity, collider);
}

bool writeScene(const char *rootDir, const terrain::Terrain &terrain) noexcept
{
    memory::ArenaAllocator arena(8u * 1024u * 1024u);
    World world;
    if (!world.init(arena, 512u)) {
        return false;
    }
    world.setTerrain(terrain);

    const Entity hero = world.spawnModelAsset(kHeroAsset, 0u,
                                              Vec3(0.0f, terrain.heightAt(0.0f, 0.0f) + 0.02f,
                                                   0.0f),
                                              Vec3(1.0f));
    if (hero.valid()) {
        world.setName(hero, "hero");
    }

    // Editable props around the spawn point. The runtime mirrors the streamed
    // cells on top of this base layout.
    addStaticBox(world, "marker_west", renderer::MeshId::Cylinder,
                 Vec3(-7.0f, terrain.heightAt(-7.0f, -6.0f) + 1.4f, -6.0f),
                 Vec3(0.9f, 2.8f, 0.9f), renderer::TextureId::Metal,
                 Vec3(0.78f, 0.62f, 0.28f), Vec3(0.55f, 1.4f, 0.55f));
    addStaticBox(world, "marker_east", renderer::MeshId::Cylinder,
                 Vec3(7.5f, terrain.heightAt(7.5f, -5.0f) + 1.4f, -5.0f),
                 Vec3(0.9f, 2.8f, 0.9f), renderer::TextureId::Metal,
                 Vec3(0.30f, 0.62f, 0.78f), Vec3(0.55f, 1.4f, 0.55f));
    addStaticBox(world, "crate_floor", renderer::MeshId::Box,
                 Vec3(4.0f, terrain.heightAt(4.0f, 4.0f) + 0.55f, 4.0f),
                 Vec3(1.1f, 1.1f, 1.1f), renderer::TextureId::Wood,
                 Vec3(0.72f, 0.48f, 0.26f), Vec3(0.55f, 0.55f, 0.55f));
    addStaticBox(world, "crate_stack", renderer::MeshId::Box,
                 Vec3(-4.5f, terrain.heightAt(-4.5f, 5.0f) + 0.55f, 5.0f),
                 Vec3(1.1f, 1.1f, 1.1f), renderer::TextureId::Wood,
                 Vec3(0.66f, 0.42f, 0.22f), Vec3(0.55f, 0.55f, 0.55f));

    const Entity sun = world.createEntity();
    if (sun.valid()) {
        world.setName(sun, "sun");
        scene::LightComponent light;
        light.type = renderer::LightType::Directional;
        light.color = Vec3(1.0f, 0.93f, 0.80f);
        light.intensity = 2.4f;
        world.setLightComponent(sun, light);
    }
    const Entity lamp = world.createEntity();
    if (lamp.valid()) {
        world.setName(lamp, "lamp_spawn");
        world.setPosition(lamp, Vec3(0.0f, 3.0f, 2.0f));
        scene::LightComponent light;
        light.type = renderer::LightType::Point;
        light.color = Vec3(1.0f, 0.62f, 0.28f);
        light.intensity = 22.0f;
        light.range = 14.0f;
        world.setLightComponent(lamp, light);
    }

    const std::string path = joinRoot(rootDir, kScenePath);
    scene::SceneError error;
    if (!scene::saveSceneText(world, path.c_str(), "RenderbudShow", &error)) {
        std::fprintf(stderr, "[showcase] scene write failed: %s\n", error.message);
        return false;
    }
    return true;
}

bool writeRigSidecar(const char *rootDir) noexcept
{
    assets::ModelData model;
    assets::AssetError assetError;
    const std::string modelPath = joinRoot(rootDir, kHeroAsset);
    if (!assets::loadCookedModel(modelPath.c_str(), model, &assetError)) {
        std::fprintf(stderr, "[showcase] hero cook missing: %s\n", assetError.message);
        return false;
    }
    animation::ImportedAnimation imported;
    if (!animation::importGltfAnimation(model, imported)) {
        std::fprintf(stderr, "[showcase] hero model has no importable skin\n");
        return false;
    }
    animation::RigAsset rig;
    if (!animation::buildRigFromImported(imported, rig)) {
        std::fprintf(stderr, "[showcase] rig build failed\n");
        return false;
    }
    rig.states.clear();
    rig.transitions.clear();
    buildShowcaseStates(rig.states, rig.transitions);
    rig.initialState = 0u;

    std::string rigText;
    if (!animation::saveRigAssetText(rig, rigText)) {
        return false;
    }
    std::string sidecar = "apexrigscene 1\nnode \"hero\"\n";
    sidecar += rigText;
    sidecar += "endnode\n";
    const std::string path = joinRoot(rootDir, kRigSidecarPath);
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const bool ok = std::fwrite(sidecar.data(), 1, sidecar.size(), file) == sidecar.size();
    return std::fclose(file) == 0 && ok;
}

bool writeCell(const char *rootDir, const terrain::Terrain &terrain, i32 gx, i32 gz) noexcept
{
    memory::ArenaAllocator arena(4u * 1024u * 1024u);
    World world;
    if (!world.init(arena, 64u)) {
        return false;
    }
    const f32 baseX = static_cast<f32>(gx) * kCellSize;
    const f32 baseZ = static_cast<f32>(gz) * kCellSize;
    const u32 salt = static_cast<u32>((gx + 2) * 7 + (gz + 2) * 13 + 5);
    const f32 ox = std::fmod(hash01(1u, salt) * 5.0f, 5.0f);
    const f32 oz = std::fmod(hash01(2u, salt) * 5.0f, 5.0f);

    const Vec3 p0(baseX + 6.0f + ox, 0.0f, baseZ + 7.0f + oz);
    const Vec3 s0(0.85f, 2.4f, 0.85f);
    addStaticBox(world, "cell_pillar", renderer::MeshId::Cylinder,
                 Vec3(p0.x, terrain.heightAt(p0.x, p0.z) + s0.y * 0.5f, p0.z), s0,
                 renderer::TextureId::Metal, Vec3(0.46f, 0.52f, 0.58f),
                 Vec3(0.5f, s0.y * 0.5f, 0.5f));

    const Vec3 p1(baseX + 16.0f - ox * 0.6f, 0.0f, baseZ + 14.0f - oz * 0.5f);
    addStaticBox(world, "cell_crate", renderer::MeshId::Box,
                 Vec3(p1.x, terrain.heightAt(p1.x, p1.z) + 0.6f, p1.z),
                 Vec3(1.2f, 1.2f, 1.2f), renderer::TextureId::Wood,
                 Vec3(0.66f, 0.44f + 0.04f * static_cast<f32>(salt % 3u), 0.24f),
                 Vec3(0.6f, 0.6f, 0.6f));

    const Vec3 p2(baseX + 11.0f + ox * 0.4f, 0.0f, baseZ + 20.0f - oz * 0.4f);
    addStaticBox(world, "cell_wall", renderer::MeshId::Box,
                 Vec3(p2.x, terrain.heightAt(p2.x, p2.z) + 0.9f, p2.z),
                 Vec3(3.2f, 1.8f, 0.7f), renderer::TextureId::Brick,
                 Vec3(0.55f, 0.46f, 0.40f), Vec3(1.6f, 0.9f, 0.35f));

    scene::CellHeader header;
    std::snprintf(header.name, sizeof(header.name), "showcase_%d_%d",
                  static_cast<int>(gx), static_cast<int>(gz));
    header.gridX = gx;
    header.gridZ = gz;
    header.minX = baseX;
    header.minZ = baseZ;
    header.maxX = baseX + kCellSize;
    header.maxZ = baseZ + kCellSize;
    header.dependencyCount = 1u;
    scene::CellDependency dependency;
    std::snprintf(dependency.path, sizeof(dependency.path), "runtime_crate.apxb");

    char fileName[64]{};
    std::snprintf(fileName, sizeof(fileName), "cell_%d_%d.apexcell",
                  static_cast<int>(gx), static_cast<int>(gz));
    const std::string path = joinRoot(rootDir, kCellDir) + "/" + fileName;
    scene::SceneError error;
    if (!scene::saveCellText(world, path.c_str(), header, &dependency, 1u, &error)) {
        std::fprintf(stderr, "[showcase] cell write failed: %s: %s\n", path.c_str(), error.message);
        return false;
    }
    return true;
}

} // namespace

terrain::Terrain buildShowcaseTerrain() noexcept
{
    terrain::TerrainDesc desc;
    desc.size = kTerrainSize;
    desc.resolution = kTerrainResolution;
    // Terrain::heightAt and buildMesh treat origin as the centre of the square.
    desc.origin = Vec3(0.0f, 0.0f, 0.0f);
    desc.layerCount = 2u;
    desc.material = renderer::TextureId::Grass;
    desc.baseHeight = 0.0f;
    terrain::Terrain terrain;
    if (!terrain.init(desc)) {
        return terrain;
    }
    std::vector<f32> heights(static_cast<usize>(desc.resolution) * desc.resolution, 0.0f);
    for (u32 z = 0u; z < desc.resolution; ++z) {
        for (u32 x = 0u; x < desc.resolution; ++x) {
            const f32 half = desc.size * 0.5f;
            const f32 wx = desc.origin.x - half + static_cast<f32>(x) /
                                                    static_cast<f32>(desc.resolution - 1u) * desc.size;
            const f32 wz = desc.origin.z - half + static_cast<f32>(z) /
                                                    static_cast<f32>(desc.resolution - 1u) * desc.size;
            const f32 r = std::sqrt(wx * wx + wz * wz);
            f32 h = 0.34f * std::sin(wx * 0.17f) * std::cos(wz * 0.14f) +
                    0.16f * std::sin((wx + wz) * 0.23f);
            // Keep the spawn arena calm while the outer ring rolls.
            const f32 arenaBlend = clampf((r - 6.0f) / 8.0f, 0.0f, 1.0f);
            h *= arenaBlend;
            h += 0.45f * std::sin(r * 0.21f) * arenaBlend;
            heights[static_cast<usize>(z) * desc.resolution + x] = h;
        }
    }
    (void)terrain.setHeights(heights);
    return terrain;
}

void buildShowcaseStates(std::vector<animation::StateDef> &states,
                         std::vector<animation::TransitionDef> &transitions) noexcept
{
    states.clear();
    transitions.clear();
    animation::StateDef idle;
    std::snprintf(idle.name, sizeof(idle.name), "idle");
    idle.clip = 0u;
    idle.loop = true;
    idle.speed = 1.0f;
    states.push_back(idle);
    animation::StateDef walk;
    std::snprintf(walk.name, sizeof(walk.name), "walk");
    walk.clip = 1u;
    walk.loop = true;
    walk.speed = 1.25f;
    states.push_back(walk);

    animation::TransitionDef toWalk;
    toWalk.from = 0u;
    toWalk.to = 1u;
    toWalk.duration = 0.18f;
    std::snprintf(toWalk.trigger, sizeof(toWalk.trigger), "walk");
    transitions.push_back(toWalk);
    animation::TransitionDef toIdle;
    toIdle.from = 1u;
    toIdle.to = 0u;
    toIdle.duration = 0.22f;
    std::snprintf(toIdle.trigger, sizeof(toIdle.trigger), "stop");
    transitions.push_back(toIdle);
}

bool ensureShowcaseContent(const char *rootDir) noexcept
{
    const char *regenEnv = std::getenv("APEX_SHOWCASE_REGEN");
    const bool regen = regenEnv != nullptr && regenEnv[0] != '\0' && regenEnv[0] != '0';
    const terrain::Terrain terrain = buildShowcaseTerrain();
    if (!terrain.valid()) {
        return false;
    }

    const std::string cellDir = joinRoot(rootDir, kCellDir);
    std::error_code ec;
    std::filesystem::create_directories(cellDir, ec);

    bool ok = true;
    const std::string scenePath = joinRoot(rootDir, kScenePath);
    if (regen || !fileExists(scenePath)) {
        ok = writeScene(rootDir, terrain) && ok;
    }
    const std::string rigPath = joinRoot(rootDir, kRigSidecarPath);
    if (regen || !fileExists(rigPath)) {
        ok = writeRigSidecar(rootDir) && ok;
    }
    for (i32 gz = kCellMin; gz <= kCellMax; ++gz) {
        for (i32 gx = kCellMin; gx <= kCellMax; ++gx) {
            char fileName[64]{};
            std::snprintf(fileName, sizeof(fileName), "cell_%d_%d.apexcell",
                          static_cast<int>(gx), static_cast<int>(gz));
            const std::string cellPath = cellDir + "/" + fileName;
            if (regen || !fileExists(cellPath)) {
                ok = writeCell(rootDir, terrain, gx, gz) && ok;
            }
        }
    }
    return ok;
}

} // namespace apex::showcase
