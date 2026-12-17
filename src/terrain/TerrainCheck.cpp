// Headless terrain check: generation, node heights, normals, chunk mesh, LOD
// with hysteresis, heightfield raycast/contact, scene save/load in text and
// binary, and a CPU reference capture in docs/terrain.bmp.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "backend_cpu/cpu_raster.h"
#include "core/arena.h"
#include "core/camera.h"
#include "core/world.h"
#include "physics/physics_world.h"
#include "physics/shape.h"
#include "renderer/mesh.h"
#include "renderer/renderer.h"
#include "scene/scene_format.h"
#include "terrain/terrain.h"

namespace {

using namespace apex;

int failures = 0;

void check(bool condition, const char *label) noexcept
{
    if (!condition) {
        ++failures;
        std::printf("[terrain check] FAIL: %s\n", label);
    }
}

bool near(f32 a, f32 b, f32 eps = 1e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

void writeBmp(const char *path, const u32 *pixels, u32 width, u32 height) noexcept
{
    std::FILE *f = std::fopen(path, "wb");
    if (f == nullptr) {
        return;
    }
    const u32 rowBytes = (width * 3u + 3u) & ~3u;
    const u32 imageBytes = rowBytes * height;
    u8 header[54]{};
    header[0] = 'B';
    header[1] = 'M';
    const u32 fileSize = 54u + imageBytes;
    std::memcpy(header + 2, &fileSize, 4);
    const u32 offset = 54u;
    std::memcpy(header + 10, &offset, 4);
    const u32 dib = 40u;
    std::memcpy(header + 14, &dib, 4);
    std::memcpy(header + 18, &width, 4);
    std::memcpy(header + 22, &height, 4);
    const u16 planes = 1u;
    const u16 bpp = 24u;
    std::memcpy(header + 26, &planes, 2);
    std::memcpy(header + 28, &bpp, 2);
    std::memcpy(header + 34, &imageBytes, 4);
    std::fwrite(header, 1, 54, f);
    std::vector<u8> row(rowBytes, 0u);
    for (u32 y = 0; y < height; ++y) {
        const u32 sy = height - 1u - y;
        for (u32 x = 0; x < width; ++x) {
            const u32 p = pixels[static_cast<usize>(sy) * width + x];
            row[x * 3u + 0u] = static_cast<u8>(p & 0xFFu);
            row[x * 3u + 1u] = static_cast<u8>((p >> 8) & 0xFFu);
            row[x * 3u + 2u] = static_cast<u8>((p >> 16) & 0xFFu);
        }
        std::fwrite(row.data(), 1, rowBytes, f);
    }
    std::fclose(f);
}

void fillHills(terrain::Terrain &terrain) noexcept
{
    const u32 res = terrain.resolution();
    const f32 cells = static_cast<f32>(res - 1u);
    std::vector<f32> heights(static_cast<usize>(res) * res, 0.0f);
    for (u32 z = 0; z < res; ++z) {
        for (u32 x = 0; x < res; ++x) {
            const f32 u = static_cast<f32>(x) / cells * 6.2831853f;
            const f32 v = static_cast<f32>(z) / cells * 6.2831853f;
            heights[static_cast<usize>(z) * res + x] =
                1.8f * std::sin(u) * std::cos(v) + 0.6f * std::sin(u * 2.0f + v);
        }
    }
    (void)terrain.setHeights(heights);
}

void testGenerationAndMesh()
{
    terrain::TerrainDesc desc;
    desc.size = 32.0f;
    desc.resolution = 33u;
    desc.origin = Vec3(0.0f, 0.0f, 0.0f);
    desc.layerCount = 2u;
    desc.material = renderer::TextureId::Grass;
    terrain::Terrain terrain;
    check(terrain.init(desc), "terrain init");
    check(terrain.valid() && terrain.resolution() == 33u && terrain.size() == 32.0f,
          "terrain parameters");
    check(terrain.heights().size() == 33u * 33u && terrain.layers().size() == 33u * 33u * 2u,
          "terrain storage sizes");
    fillHills(terrain);

    // Height at grid nodes must match the stored float heights.
    const f32 half = terrain.size() * 0.5f;
    const f32 cells = static_cast<f32>(terrain.resolution() - 1u);
    bool nodesOk = true;
    for (u32 z = 0; z < terrain.resolution(); z += 4u) {
        for (u32 x = 0; x < terrain.resolution(); x += 4u) {
            const f32 wx = terrain.origin().x - half + static_cast<f32>(x) / cells * terrain.size();
            const f32 wz = terrain.origin().z - half + static_cast<f32>(z) / cells * terrain.size();
            const f32 expected = terrain.heights()[static_cast<usize>(z) * terrain.resolution() + x];
            if (!near(terrain.heightAt(wx, wz), expected, 1e-4f)) {
                nodesOk = false;
            }
        }
    }
    check(nodesOk, "height at grid nodes matches stored heights");

    // Bilinear midpoint on a simple ramp and its analytical normal.
    terrain::Terrain ramp;
    terrain::TerrainDesc rampDesc;
    rampDesc.size = 8.0f;
    rampDesc.resolution = 5u;
    rampDesc.layerCount = 1u;
    check(ramp.init(rampDesc), "ramp terrain init");
    std::vector<f32> rampHeights(5u * 5u, 0.0f);
    for (u32 z = 0; z < 5u; ++z) {
        for (u32 x = 0; x < 5u; ++x) {
            rampHeights[static_cast<usize>(z) * 5u + x] = static_cast<f32>(x) * 0.5f;
        }
    }
    check(ramp.setHeights(rampHeights), "ramp heights");
    // Size 8 with 4 cells -> 2 m per cell, height slope 0.25 per metre in X.
    check(near(ramp.heightAt(0.0f, 0.0f), 1.0f, 1e-4f), "ramp midpoint height");
    const Vec3 rampNormal = ramp.normalAt(0.0f, 0.0f);
    const Vec3 expectedNormal = normalize(Vec3(-0.25f, 1.0f, 0.0f));
    check(near(rampNormal.x, expectedNormal.x, 1e-3f) &&
              near(rampNormal.y, expectedNormal.y, 1e-3f) &&
              near(rampNormal.z, expectedNormal.z, 1e-3f),
          "ramp normal matches slope");

    bool normalsOk = true;
    for (const terrain::TerrainChunk &chunk : terrain.mesh().chunks) {
        (void)chunk;
    }
    for (u32 i = 0; i < 16u; ++i) {
        const f32 wx = -12.0f + static_cast<f32>(i) * 1.5f;
        const f32 wz = 7.0f - static_cast<f32>(i) * 0.9f;
        const Vec3 n = terrain.normalAt(wx, wz);
        if (!near(length(n), 1.0f, 1e-4f) || n.y <= 0.0f) {
            normalsOk = false;
        }
    }
    check(normalsOk, "surface normals are unit and face up");

    const terrain::TerrainMesh &mesh = terrain.mesh();
    check(mesh.chunkCountX == 2u && mesh.chunkCountZ == 2u && mesh.chunks.size() == 4u,
          "chunk grid generated");
    bool chunksOk = !mesh.vertices.empty() && !mesh.indices.empty();
    for (const terrain::TerrainChunk &chunk : mesh.chunks) {
        if (chunk.ranges[0].indexCount == 0u || chunk.ranges[1].indexCount == 0u ||
            chunk.ranges[2].indexCount == 0u) {
            chunksOk = false;
        }
        if (!(chunk.ranges[0].vertexCount > chunk.ranges[1].vertexCount &&
              chunk.ranges[1].vertexCount > chunk.ranges[2].vertexCount)) {
            chunksOk = false;
        }
        if (!(chunk.minY <= chunk.maxY)) {
            chunksOk = false;
        }
    }
    check(chunksOk, "chunk LOD ranges and bounds");
    bool meshDataOk = true;
    for (const renderer::Vertex &v : mesh.vertices) {
        if (!near(length(v.normal), 1.0f, 1e-3f) || !std::isfinite(v.uv.x) ||
            !std::isfinite(v.uv.y) || !std::isfinite(v.position.y)) {
            meshDataOk = false;
        }
    }
    check(meshDataOk, "mesh vertices have normals and UVs");

    // LOD selection by distance with hysteresis.
    terrain::Terrain lodTerrain;
    check(lodTerrain.init(desc), "lod terrain init");
    fillHills(lodTerrain);
    const terrain::TerrainChunk *first = lodTerrain.activeChunk(0u);
    check(first != nullptr, "lod chunk exists");
    if (first != nullptr) {
        const f32 cx = first->centerX;
        const f32 cz = first->centerZ;
        lodTerrain.updateLod(Vec3(cx + 10.0f, 4.0f, cz), 4.0f);
        first = lodTerrain.activeChunk(0u);
        check(first->lod == 0u, "lod 0 near the camera");
        lodTerrain.updateLod(Vec3(cx + 25.0f, 4.0f, cz), 4.0f);
        first = lodTerrain.activeChunk(0u);
        check(first->lod == 0u, "lod hysteresis keeps lod 0 at 25 m");
        lodTerrain.updateLod(Vec3(cx + 29.0f, 4.0f, cz), 4.0f);
        first = lodTerrain.activeChunk(0u);
        check(first->lod == 1u, "lod switches to 1 past 24 m plus hysteresis");
        lodTerrain.updateLod(Vec3(cx + 25.0f, 4.0f, cz), 4.0f);
        first = lodTerrain.activeChunk(0u);
        check(first->lod == 1u, "lod hysteresis keeps lod 1 at 25 m");
        lodTerrain.updateLod(Vec3(cx + 19.0f, 4.0f, cz), 4.0f);
        first = lodTerrain.activeChunk(0u);
        check(first->lod == 0u, "lod returns to 0 below 24 m minus hysteresis");
        const auto *vertexData = lodTerrain.mesh().vertices.data();
        const usize vertexBytes = lodTerrain.mesh().vertices.size();
        lodTerrain.updateLod(Vec3(200.0f, 4.0f, 200.0f), 4.0f);
        first = lodTerrain.activeChunk(0u);
        check(first->lod == 2u && lodTerrain.mesh().vertices.data() == vertexData &&
                  lodTerrain.mesh().vertices.size() == vertexBytes,
              "lod 2 far away without reallocating the mesh");
    }

    // Sculpt and paint tools.
    const f32 before = terrain.heightAt(0.0f, 0.0f);
    const u32 versionBefore = terrain.version();
    check(terrain.sculpt(0.0f, 0.0f, 4.0f, 1.0f, terrain::BrushMode::Raise),
          "sculpt raise changes terrain");
    check(terrain.heightAt(0.0f, 0.0f) > before + 0.5f, "sculpt raise height");
    check(terrain.version() > versionBefore, "sculpt bumps the terrain version");
    const f32 raised = terrain.heightAt(0.0f, 0.0f);
    check(terrain.sculpt(0.0f, 0.0f, 4.0f, 1.0f, terrain::BrushMode::Lower),
          "sculpt lower changes terrain");
    check(terrain.heightAt(0.0f, 0.0f) < raised - 0.5f, "sculpt lower height");
    check(terrain.sculpt(0.0f, 0.0f, 4.0f, 0.5f, terrain::BrushMode::Smooth),
          "sculpt smooth changes terrain");
    check(terrain.paint(0.0f, 0.0f, 4.0f, 1u, 0.8f), "paint layer changes terrain");
    check(terrain.layerAt(0.0f, 0.0f, 1u) > 0.6f, "paint layer weight");
}

void testRaycastAndPhysics()
{
    terrain::Terrain terrain;
    terrain::TerrainDesc desc;
    desc.size = 16.0f;
    desc.resolution = 17u;
    desc.origin = Vec3(0.0f, 0.5f, 0.0f);
    desc.layerCount = 2u;
    desc.material = renderer::TextureId::Asphalt;
    check(terrain.init(desc), "physics terrain init");
    std::vector<f32> heights(17u * 17u, 1.0f);
    check(terrain.setHeights(heights), "physics terrain heights");
    const f32 surface = terrain.origin().y + 1.0f;

    terrain::TerrainRayHit hit;
    check(terrain.raycast(Vec3(0.0f, 10.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f), 30.0f, hit),
          "terrain raycast hits flat ground");
    check(hit.hit && near(hit.point.y, surface, 0.02f) &&
              near(hit.distance, 10.0f - surface, 0.02f),
          "terrain raycast height and distance");
    check(near(hit.normal.y, 1.0f, 0.02f), "terrain raycast normal");
    terrain::TerrainRayHit miss;
    check(!terrain.raycast(Vec3(30.0f, 10.0f, 30.0f), Vec3(0.0f, -1.0f, 0.0f), 30.0f, miss),
          "terrain raycast misses outside bounds");

    physics::PhysicsWorld world;
    physics::PhysicsConfig config;
    config.gravity = Vec3(0.0f, -9.81f, 0.0f);
    check(world.init(config), "physics init");
    physics::BodyDesc ground;
    ground.type = physics::BodyType::Static;
    ground.shape = physics::Shape::heightfield(terrain.resolution(), terrain.size(),
                                               terrain.heights());
    ground.position = terrain.origin();
    ground.friction = 0.85f;
    const physics::BodyId groundId = world.addBody(ground);
    check(groundId != physics::kInvalidBody, "heightfield body added");

    f32 queried = 0.0f;
    Vec3 queriedNormal(0.0f, 0.0f, 0.0f);
    physics::BodyId queriedBody = physics::kInvalidBody;
    check(world.heightAt(0.0f, 0.0f, queried, &queriedNormal, &queriedBody),
          "physics height query hits");
    check(near(queried, surface, 1e-3f) && near(queriedNormal.y, 1.0f, 1e-3f) &&
              queriedBody == groundId,
          "physics height query value and body");
    f32 outside = 0.0f;
    check(!world.heightAt(20.0f, 0.0f, outside), "physics height query outside bounds");

    physics::RaycastHit rayHit;
    check(world.raycastStatic(Vec3(0.0f, 10.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f), 30.0f, rayHit),
          "physics raycast hits heightfield");
    check(rayHit.body == groundId && near(rayHit.point.y, surface, 0.02f),
          "physics raycast point and body");

    physics::BodyDesc ball;
    ball.type = physics::BodyType::Dynamic;
    ball.shape = physics::Shape::sphere(0.5f);
    ball.position = Vec3(0.0f, surface + 1.2f, 0.0f);
    ball.friction = 0.8f;
    ball.restitution = 0.0f;
    const physics::BodyId ballId = world.addBody(ball);
    check(ballId != physics::kInvalidBody, "dynamic sphere added");
    bool sawContact = false;
    for (u32 step = 0; step < 180u; ++step) {
        world.step(1.0f / 60.0f);
        for (const physics::Contact &contact : world.contacts()) {
            if ((contact.a == groundId && contact.b == ballId) ||
                (contact.a == ballId && contact.b == groundId)) {
                sawContact = true;
                if (contact.normal.y < 0.5f) {
                    check(false, "heightfield contact normal points up");
                }
            }
        }
    }
    check(sawContact, "heightfield contact generated");
    const physics::Body *settled = world.body(ballId);
    check(settled != nullptr && settled->position.y > surface + 0.35f &&
              settled->position.y < surface + 0.95f,
          "dynamic sphere rests on the heightfield");
}

void testSaveLoad()
{
    terrain::Terrain terrain;
    terrain::TerrainDesc desc;
    desc.size = 24.0f;
    desc.resolution = 17u;
    desc.origin = Vec3(2.0f, -1.0f, 3.0f);
    desc.layerCount = 2u;
    desc.material = renderer::TextureId::Asphalt;
    check(terrain.init(desc), "save terrain init");
    fillHills(terrain);
    check(terrain.paint(1.0f, 1.0f, 5.0f, 1u, 0.7f), "save terrain paint");
    terrain.setMaterial(renderer::TextureId::Asphalt);

    memory::ArenaAllocator arenaA(4u * 1024u * 1024u);
    memory::ArenaAllocator arenaB(4u * 1024u * 1024u);
    World world;
    check(world.init(arenaA, 64u), "world A init");
    world.setTerrain(terrain);
    const Entity entity = world.spawnEntity(renderer::MeshId::Box, Vec3(0.0f, 1.0f, 0.0f),
                                            Vec3(1.0f, 1.0f, 1.0f));
    check(entity.valid(), "scene entity with terrain");

    const std::string textPath = "apex_terrain_check.apex";
    const std::string binPath = "apex_terrain_check.apxs";
    scene::SceneError error;
    check(scene::saveSceneText(world, textPath.c_str(), "terrain scene", &error),
          "save terrain text scene");
    check(scene::saveSceneBinary(world, binPath.c_str(), "terrain scene", &error),
          "save terrain binary scene");

    auto compareTerrain = [&](const terrain::Terrain &loaded, f32 eps, const char *label) {
        bool ok = loaded.valid() && loaded.resolution() == terrain.resolution() &&
                  near(loaded.size(), terrain.size(), 1e-4f) &&
                  near(loaded.origin().x, terrain.origin().x, 1e-4f) &&
                  near(loaded.origin().y, terrain.origin().y, 1e-4f) &&
                  near(loaded.origin().z, terrain.origin().z, 1e-4f) &&
                  loaded.layerCount() == terrain.layerCount() &&
                  loaded.material() == terrain.material() &&
                  loaded.heights().size() == terrain.heights().size() &&
                  loaded.layers() == terrain.layers();
        if (ok) {
            for (usize i = 0; i < terrain.heights().size(); ++i) {
                if (!near(loaded.heights()[i], terrain.heights()[i], eps)) {
                    ok = false;
                    break;
                }
            }
        }
        check(ok, label);
    };

    World loadedText;
    check(loadedText.init(arenaB, 64u), "world B init");
    scene::SceneInfo info;
    check(scene::loadSceneText(loadedText, textPath.c_str(), &info, &error),
          "load terrain text scene");
    check(loadedText.hasTerrain() && loadedText.aliveCount() == 1u, "text scene terrain present");
    if (loadedText.hasTerrain()) {
        compareTerrain(loadedText.terrain(), 1e-4f, "text scene round-trips terrain data");
    }

    memory::ArenaAllocator arenaC(4u * 1024u * 1024u);
    World loadedBin;
    check(loadedBin.init(arenaC, 64u), "world C init");
    check(scene::loadSceneBinary(loadedBin, binPath.c_str(), &info, &error),
          "load terrain binary scene");
    check(loadedBin.hasTerrain() && loadedBin.aliveCount() == 1u,
          "binary scene terrain present");
    if (loadedBin.hasTerrain()) {
        compareTerrain(loadedBin.terrain(), 1e-6f, "binary scene round-trips terrain data");
    }
    std::remove(textPath.c_str());
    std::remove(binPath.c_str());
}

void testCapture()
{
    const u32 width = 320u;
    const u32 height = 200u;
    memory::ArenaAllocator arena(32u * 1024u * 1024u);
    renderer::Geometry geometry;
    check(renderer::buildGeometry(arena, geometry), "capture geometry");
    renderer::LinearAtlas *atlas =
        renderer::buildLinearAtlas(arena, renderer::buildTextureAtlas(arena));
    check(atlas != nullptr, "capture atlas");
    renderer::Renderer cmd;
    check(cmd.init(arena, 64u), "capture command buffer");
    renderer::ShadowConfig shadow;
    shadow.quality = renderer::ShadowQuality::Off;
    backend::CpuRaster raster;
    check(raster.init(arena, width, height, backend::CpuRaster::AntiAliasing::Off, shadow),
          "capture raster init");

    terrain::Terrain terrain;
    terrain::TerrainDesc desc;
    desc.size = 32.0f;
    desc.resolution = 33u;
    desc.layerCount = 2u;
    desc.material = renderer::TextureId::Grass;
    check(terrain.init(desc), "capture terrain init");
    fillHills(terrain);
    const terrain::TerrainMesh &mesh = terrain.mesh();
    check(mesh.vertices.size() <= geometry.terrainVertexCapacity &&
              mesh.indices.size() <= geometry.terrainIndexCapacity,
          "capture terrain mesh fits the geometry region");
    if (mesh.vertices.size() <= geometry.terrainVertexCapacity &&
        mesh.indices.size() <= geometry.terrainIndexCapacity) {
        std::memcpy(geometry.vertices + geometry.terrainVertexBase, mesh.vertices.data(),
                    mesh.vertices.size() * sizeof(renderer::Vertex));
        std::memcpy(geometry.indices + geometry.terrainIndexBase, mesh.indices.data(),
                    mesh.indices.size() * sizeof(u32));
        geometry.terrainVertexCount = static_cast<u32>(mesh.vertices.size());
        geometry.terrainIndexCount = static_cast<u32>(mesh.indices.size());
    }

    Camera camera;
    camera.setPerspective(55.0f);
    camera.setAspect(static_cast<f32>(width) / static_cast<f32>(height));
    camera.setClipPlanes(0.1f, 200.0f);
    camera.lookFrom(Vec3(0.0f, 16.0f, 26.0f), Vec3(0.0f, 1.5f, 0.0f));
    const ViewInfo view = camera.viewInfo();
    const Mat4 viewProjection = camera.viewProjection();
    terrain.updateLod(camera.position(), 4.0f);

    renderer::LightBuffer lights;
    lights.count = 1u;
    lights.lights[0].type = renderer::LightType::Directional;
    lights.lights[0].direction = normalize(Vec3(0.4f, -0.75f, -0.5f));
    lights.lights[0].color = Vec3(1.0f, 1.0f, 1.0f);
    lights.lights[0].intensity = 3.2f;

    const Vec3 sky(0.07f, 0.09f, 0.13f);
    cmd.begin(sky);
    renderer::Material material;
    material.roughness = 0.85f;
    material.metallic = 0.0f;
    const Mat4 identity = Mat4::identity();
    const u32 color = packColor(Vec3(1.0f, 1.0f, 1.0f));
    for (u32 i = 0u; i < terrain.activeChunkCount(); ++i) {
        const terrain::TerrainChunk *chunk = terrain.activeChunk(i);
        if (chunk == nullptr || chunk->active.indexCount == 0u) {
            continue;
        }
        cmd.drawImported(geometry.terrainVertexBase + chunk->active.firstVertex,
                         geometry.terrainIndexBase + chunk->active.firstIndex,
                         chunk->active.indexCount, static_cast<u32>(terrain.material()), color,
                         identity, viewProjection, material, false);
    }
    cmd.end();
    std::vector<u32> target(static_cast<usize>(width) * height, 0u);
    raster.execute(cmd.commands(), cmd.commandCount(), target.data(), geometry, atlas, lights, sky,
                   view, nullptr);
    std::vector<u32> background(static_cast<usize>(width) * height, 0u);
    renderer::Renderer empty;
    (void)empty;
    {
        backend::CpuRaster clearRaster;
        renderer::ShadowConfig off;
        off.quality = renderer::ShadowQuality::Off;
        if (clearRaster.init(arena, width, height, backend::CpuRaster::AntiAliasing::Off, off)) {
            renderer::Renderer clearCmd;
            if (clearCmd.init(arena, 8u)) {
                clearCmd.begin(sky);
                clearCmd.end();
                clearRaster.execute(clearCmd.commands(), clearCmd.commandCount(),
                                    background.data(), geometry, atlas, lights, sky, view,
                                    nullptr);
            }
        }
    }
    u32 lit = 0u;
    for (u32 i = 0u; i < width * height; ++i) {
        if (target[i] != background[i]) {
            ++lit;
        }
    }
    check(lit > width * height / 3u, "terrain CPU capture shows shaded terrain");
    writeBmp("docs/terrain.bmp", target.data(), width, height);
}

} // namespace

int main()
{
    testGenerationAndMesh();
    testRaycastAndPhysics();
    testSaveLoad();
    testCapture();
    if (failures != 0) {
        std::fprintf(stderr, "[terrain check] %d failure(s)\n", failures);
        return 1;
    }
    std::printf("[terrain check] generation, node heights, normals, chunk LOD+hysteresis, "
                "raycast/contact, text/binary save-load, capture: all rules ok\n");
    return 0;
}
