// ApexStress: stress scene for model LODs, box culling and instancing.
//
// The scene builds three cooked v4 models (two UV spheres and a torus, with
// vertex-clustering LOD chains), instantiates them around a central ground
// plane with 32 lights (one shadow-casting directional key, 15 points and 16
// spots; the renderer shades the 16 strongest per pixel) and orbits the camera.
//
// Default geometry budget: 50,384 base (LOD0) triangles across 31 instances.
// APEX_STRESS_MULT=5 scales the instance count to 155 and the base budget to
// about 250,000 triangles for the 1080p GPU target.
//
// Capture:  APEX_OFFSCREEN=1 APEX_SHOT=out.bmp ./ApexStress.exe
// Bench:    APEX_OFFSCREEN=1 APEX_BENCH=200 ./ApexStress.exe
// Shadows:  APEX_SHADOW_QUALITY=medium APEX_SHADOW_RES=512 ./ApexStress.exe
// GPU:      APEX_OFFSCREEN=1 APEX_BENCH=200 APEX_RENDER_WIDTH=1920
//           APEX_RENDER_HEIGHT=1080 ./ApexStress.exe

#include "apex/Renderbud.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr apex::f32 kTwoPi = 6.28318530718f;

void appendGridTriangle(apex::assets::MeshPrimitive &p, apex::u32 a, apex::u32 b,
                        apex::u32 c) noexcept
{
    p.indices.push_back(a);
    p.indices.push_back(b);
    p.indices.push_back(c);
}

void addVertex(apex::assets::MeshPrimitive &p, apex::Vec3 pos, apex::Vec3 normal,
               apex::Vec2 uv) noexcept
{
    apex::assets::MeshVertex v;
    v.position = pos;
    v.normal = normal;
    v.uv = uv;
    p.vertices.push_back(v);
}

// UV sphere with duplicated seam columns for clean UVs. 2 * slices * (rings - 1)
// triangles. Winding is outward: (top, row[s+1], row[s]) on the cap and
// (a, c, b), (b, c, d) on the quad grid.
apex::assets::MeshPrimitive makeSphere(apex::u32 rings, apex::u32 slices) noexcept
{
    apex::assets::MeshPrimitive p;
    addVertex(p, apex::Vec3(0.0f, 1.0f, 0.0f), apex::Vec3(0.0f, 1.0f, 0.0f),
              apex::Vec2(0.5f, 0.0f));
    const apex::u32 stride = slices + 1u;
    for (apex::u32 r = 1u; r < rings; ++r) {
        const apex::f32 theta = apex::kPi * static_cast<apex::f32>(r) /
                                static_cast<apex::f32>(rings);
        const apex::f32 st = std::sin(theta);
        const apex::f32 ct = std::cos(theta);
        for (apex::u32 s = 0u; s <= slices; ++s) {
            const apex::f32 phi = kTwoPi * static_cast<apex::f32>(s) /
                                  static_cast<apex::f32>(slices);
            const apex::Vec3 normal(st * std::cos(phi), ct, st * std::sin(phi));
            addVertex(p, normal, normal,
                      apex::Vec2(static_cast<apex::f32>(s) / static_cast<apex::f32>(slices),
                                 static_cast<apex::f32>(r) / static_cast<apex::f32>(rings)));
        }
    }
    const apex::u32 bottom = static_cast<apex::u32>(p.vertices.size());
    addVertex(p, apex::Vec3(0.0f, -1.0f, 0.0f), apex::Vec3(0.0f, -1.0f, 0.0f),
              apex::Vec2(0.5f, 1.0f));
    auto row = [&](apex::u32 r, apex::u32 s) noexcept -> apex::u32 {
        return 1u + (r - 1u) * stride + s;
    };
    for (apex::u32 s = 0u; s < slices; ++s) {
        appendGridTriangle(p, 0u, row(1u, s + 1u), row(1u, s));
    }
    for (apex::u32 r = 1u; r + 1u < rings; ++r) {
        for (apex::u32 s = 0u; s < slices; ++s) {
            const apex::u32 a = row(r, s);
            const apex::u32 b = row(r + 1u, s);
            const apex::u32 c = row(r, s + 1u);
            const apex::u32 d = row(r + 1u, s + 1u);
            appendGridTriangle(p, a, c, b);
            appendGridTriangle(p, b, c, d);
        }
    }
    for (apex::u32 s = 0u; s < slices; ++s) {
        appendGridTriangle(p, row(rings - 1u, s), row(rings - 1u, s + 1u), bottom);
    }
    return p;
}

// Torus around the Y axis, major radius 1, tube radius 0.36. 2 * major * minor
// triangles. Outward winding: (a, c, b), (b, c, d).
apex::assets::MeshPrimitive makeTorus(apex::u32 major, apex::u32 minor) noexcept
{
    apex::assets::MeshPrimitive p;
    const apex::f32 majorRadius = 1.0f;
    const apex::f32 minorRadius = 0.36f;
    const apex::u32 stride = minor + 1u;
    for (apex::u32 i = 0u; i <= major; ++i) {
        const apex::f32 u = kTwoPi * static_cast<apex::f32>(i) /
                            static_cast<apex::f32>(major);
        const apex::f32 cu = std::cos(u);
        const apex::f32 su = std::sin(u);
        for (apex::u32 j = 0u; j <= minor; ++j) {
            const apex::f32 v = kTwoPi * static_cast<apex::f32>(j) /
                                static_cast<apex::f32>(minor);
            const apex::f32 cv = std::cos(v);
            const apex::f32 sv = std::sin(v);
            const apex::Vec3 normal(cv * cu, sv, cv * su);
            const apex::Vec3 pos((majorRadius + minorRadius * cv) * cu,
                                 minorRadius * sv,
                                 (majorRadius + minorRadius * cv) * su);
            addVertex(p, pos, normal,
                      apex::Vec2(static_cast<apex::f32>(i) / static_cast<apex::f32>(major),
                                 static_cast<apex::f32>(j) / static_cast<apex::f32>(minor)));
        }
    }
    auto at = [&](apex::u32 i, apex::u32 j) noexcept -> apex::u32 { return i * stride + j; };
    for (apex::u32 i = 0u; i < major; ++i) {
        for (apex::u32 j = 0u; j < minor; ++j) {
            const apex::u32 a = at(i, j);
            const apex::u32 b = at(i + 1u, j);
            const apex::u32 c = at(i, j + 1u);
            const apex::u32 d = at(i + 1u, j + 1u);
            appendGridTriangle(p, a, c, b);
            appendGridTriangle(p, b, c, d);
        }
    }
    return p;
}

apex::assets::ModelData makeModel(const char *name, apex::assets::MeshPrimitive primitive,
                                  apex::Vec3 baseColor, apex::f32 roughness,
                                  apex::f32 metallic) noexcept
{
    primitive.material = 0;
    apex::assets::computeNormalsAndTangents(primitive);
    apex::assets::ModelData model;
    apex::assets::Mesh mesh;
    std::snprintf(mesh.name, sizeof(mesh.name), "%s", name);
    mesh.primitives.push_back(std::move(primitive));
    model.meshes.push_back(std::move(mesh));
    apex::assets::Material material;
    std::snprintf(material.name, sizeof(material.name), "%sMat", name);
    material.baseColor = baseColor;
    material.roughness = roughness;
    material.metallic = metallic;
    material.baseColorTexture = -1;
    model.materials.push_back(material);
    apex::assets::generateModelLods(model);
    return model;
}

std::string tempAssetPath(const char *tempDir, const char *name) noexcept
{
    std::string path = tempDir != nullptr && tempDir[0] != '\0' ? tempDir : ".";
    path += '/';
    path += name;
    return path;
}

class StressScene final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override
    {
        engine.setClearColor(apex::Vec3(0.025f, 0.032f, 0.050f));
        apex::World &world = engine.world();
        const apex::u32 mult = [](const char *value) noexcept -> apex::u32 {
            const int parsed = value != nullptr ? std::atoi(value) : 1;
            if (parsed < 1) {
                return 1u;
            }
            return parsed > 16 ? 16u : static_cast<apex::u32>(parsed);
        }(std::getenv("APEX_STRESS_MULT"));

        const char *tempDir = std::getenv("TEMP");
        if (tempDir == nullptr || tempDir[0] == '\0') {
            tempDir = std::getenv("TMPDIR");
        }
        if (tempDir == nullptr || tempDir[0] == '\0') {
            tempDir = ".";
        }
        const char *names[3] = {"apex_stress_sphere_a.apxb", "apex_stress_torus.apxb",
                                "apex_stress_sphere_b.apxb"};
        std::string paths[3];
        for (apex::u32 i = 0u; i < 3u; ++i) {
            paths[i] = tempAssetPath(tempDir, names[i]);
            (void)std::remove(paths[i].c_str());
        }

        const apex::assets::ModelData models[3] = {
            makeModel("StressSphereA", makeSphere(24u, 32u), apex::Vec3(0.84f, 0.20f, 0.16f),
                      0.30f, 0.85f),
            makeModel("StressTorus", makeTorus(40u, 16u), apex::Vec3(0.16f, 0.62f, 0.72f),
                      0.46f, 0.25f),
            makeModel("StressSphereB", makeSphere(32u, 40u), apex::Vec3(0.90f, 0.68f, 0.22f),
                      0.26f, 0.70f),
        };
        apex::u64 modelTriangles[3]{};
        for (apex::u32 m = 0u; m < 3u; ++m) {
            apex::assets::AssetError error;
            const apex::assets::MeshPrimitive &primitive = models[m].meshes[0].primitives[0];
            std::printf("[stress] model %u %s: LOD triangles %u /", static_cast<unsigned>(m + 1u),
                        models[m].meshes[0].name,
                        static_cast<unsigned>(primitive.indices.size() / 3u));
            for (const apex::assets::MeshLod &lod : primitive.lods) {
                std::printf(" %u", static_cast<unsigned>(lod.indices.size() / 3u));
            }
            std::printf("\n");
            if (!apex::assets::saveCookedModel(models[m], paths[m].c_str(), &error)) {
                std::fprintf(stderr, "[stress] cook failed for %s: %s\n", paths[m].c_str(),
                             error.message);
                return;
            }
            modelTriangles[m] = primitive.indices.size() / 3u;
        }

        const apex::u32 baseCounts[3] = {12u, 12u, 7u};
        const apex::f32 scales[3] = {1.75f, 1.55f, 1.35f};
        apex::u64 instanceTotal = 0u;
        apex::u64 triangleTotal = 0u;
        for (apex::u32 m = 0u; m < 3u; ++m) {
            apex::assets::AssetError error;
            const apex::assets::RuntimeModelHandle handle =
                engine.assets().loadModel(paths[m].c_str(), &error);
            if (!handle.valid()) {
                std::fprintf(stderr, "[stress] model load failed for %s: %s\n", paths[m].c_str(),
                             error.message);
                continue;
            }
            const apex::u32 count = baseCounts[m] * mult;
            for (apex::u32 k = 0u; k < count; ++k) {
                const apex::f32 f = (static_cast<apex::f32>(k) + 0.5f) /
                                    static_cast<apex::f32>(count);
                const apex::f32 angle = f * kTwoPi * 3.0f + static_cast<apex::f32>(m) * 1.25f;
                const apex::f32 radius = 8.0f + f * 38.0f;
                const apex::f32 bump = std::fmod(static_cast<apex::f32>(k) * 0.37f, 1.0f);
                const apex::f32 y = 1.5f + scales[m] + bump * 4.5f;
                const apex::Vec3 position(std::cos(angle) * radius, y,
                                          std::sin(angle) * radius);
                const apex::Entity entity = engine.spawnModel(handle, position,
                                                              apex::Vec3(scales[m]));
                if (!entity.valid()) {
                    continue;
                }
                world.setRotationY(entity, static_cast<apex::f32>(k) * 0.71f + angle);
                ++instanceTotal;
                triangleTotal += modelTriangles[m];
            }
            (void)std::remove(paths[m].c_str());
        }

        // Ground plane: receives the directional shadow in the shadowed run.
        const apex::u32 ground =
            world.spawn(apex::Mesh::Quad, apex::Vec3(0.0f, 0.0f, 0.0f),
                        apex::Vec3(160.0f, 1.0f, 160.0f));
        world.setTexture(ground, apex::Texture::Asphalt);
        world.setColor(ground, apex::Vec3(0.42f, 0.44f, 0.50f));
        world.setMaterial(ground, 0.82f, 0.0f, apex::Vec3(0.0f));

        // 32 lights: 1 shadow-casting directional key, 15 points and 16 spots.
        world.addDirectionalLight(apex::Vec3(-0.42f, -0.84f, -0.34f),
                                  apex::Vec3(1.0f, 0.95f, 0.86f), 2.5f);
        const apex::Vec3 palette[5] = {
            apex::Vec3(1.00f, 0.45f, 0.18f), apex::Vec3(0.20f, 0.55f, 1.00f),
            apex::Vec3(0.95f, 0.24f, 0.62f), apex::Vec3(0.30f, 0.95f, 0.55f),
            apex::Vec3(1.00f, 0.82f, 0.35f),
        };
        for (apex::u32 i = 0u; i < 15u; ++i) {
            const apex::f32 angle = kTwoPi * static_cast<apex::f32>(i) / 15.0f;
            const apex::f32 radius = 21.0f;
            const apex::Vec3 pos(std::cos(angle) * radius, 4.0f + static_cast<apex::f32>(i % 4u) * 1.6f,
                                 std::sin(angle) * radius);
            world.addPointLight(pos, palette[i % 5u], 95.0f, 38.0f);
        }
        for (apex::u32 i = 0u; i < 16u; ++i) {
            const apex::f32 angle = kTwoPi * (static_cast<apex::f32>(i) + 0.5f) / 16.0f;
            const apex::f32 radius = 29.0f;
            const apex::Vec3 pos(std::cos(angle) * radius, 13.0f,
                                 std::sin(angle) * radius);
            const apex::Vec3 target(0.0f, 2.0f, 0.0f);
            const apex::Vec3 dir = apex::normalize(target - pos);
            world.addSpotLight(pos, dir, palette[(i + 2u) % 5u], 240.0f, 52.0f,
                               16.0f * apex::kPi / 180.0f, 27.0f * apex::kPi / 180.0f);
        }

        std::printf("[stress] %llu instances, %llu base triangles (LOD0), 32 lights "
                    "(16 shaded/pixel), 3 cooked v4 models\n",
                    static_cast<unsigned long long>(instanceTotal),
                    static_cast<unsigned long long>(triangleTotal));
        std::fflush(stdout);
        engine.camera().lookFrom(apex::Vec3(0.0f, 12.5f, 34.0f), apex::Vec3(0.0f, 2.2f, 0.0f));
        engine.setStatus("ApexStress | LOD + box culling + batching");
    }

    void onFixedUpdate(apex::Engine &, apex::f32) noexcept override {}

    void onFrame(apex::Engine &engine, apex::f32 frameSeconds, apex::f32) noexcept override
    {
        const apex::f32 dt = frameSeconds > 0.0f && frameSeconds < 0.1f ? frameSeconds : 0.016f;
        time_ += dt;
        const apex::f32 angle = time_ * 0.24f;
        const apex::Vec3 eye(std::sin(angle) * 34.0f,
                             12.5f + std::sin(time_ * 0.43f) * 2.2f,
                             std::cos(angle) * 34.0f);
        engine.camera().lookFrom(eye, apex::Vec3(0.0f, 2.2f, 0.0f));
    }

private:
    apex::f32 time_ = 0.0f;
};

} // namespace

int main()
{
    apex::Config config;
    config.title = "Renderbud | ApexStress";
    config.width = 1280;
    config.height = 720;
    config.renderWidth = 640;
    config.renderHeight = 360;
    config.entityCapacity = 1024;
    config.antiAliasing = 0u;  // off by default for the stress measurements
    config.shadowQuality = 0u; // off by default; APEX_SHADOW_QUALITY=medium enables
    config.arenaBytes = 96u * 1024u * 1024u;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }
    StressScene scene;
    const bool ran = engine.run(scene);
    engine.shutdown();
    return ran ? 0 : 1;
}
