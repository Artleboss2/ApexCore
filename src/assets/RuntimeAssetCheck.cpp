// Headless runtime asset check: registry, stable handles, refcounts, hot
// reload, spawn references, scene round-trip, missing/corrupt assets and a
// no-allocation frame loop. Also renders the cooked model through the CPU
// reference path and counts shaded pixels.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "apex/Renderbud.h"
#include "assets/runtime.h"
#include "backend_cpu/cpu_raster.h"
#include "core/arena.h"
#include "renderer/mesh.h"
#include "renderer/renderer.h"

// Custom global new/delete below pair malloc/free; GCC's inlined mismatch lint
// cannot see through the replacement allocator.
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"

// Global allocation counter for the no-frame-allocation check.
static bool g_countAllocations = false;
static unsigned long long g_allocations = 0;

void *operator new(std::size_t size)
{
    if (g_countAllocations) {
        ++g_allocations;
    }
    void *p = std::malloc(size == 0 ? 1 : size);
    if (p == nullptr) {
        std::abort();
    }
    return p;
}

void *operator new[](std::size_t size)
{
    if (g_countAllocations) {
        ++g_allocations;
    }
    void *p = std::malloc(size == 0 ? 1 : size);
    if (p == nullptr) {
        std::abort();
    }
    return p;
}

void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }

namespace {

using apex::u8;
using apex::u32;
using apex::usize;

int failures = 0;

void check(bool condition, const char *label) noexcept
{
    if (!condition) {
        ++failures;
        std::printf("[runtime check] FAIL: %s\n", label);
    }
}

bool near(apex::f32 a, apex::f32 b, apex::f32 eps = 1e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

apex::assets::ModelData makeTestModel(apex::u32 tint) noexcept
{
    apex::assets::ModelData model;
    apex::assets::Material material;
    std::snprintf(material.name, sizeof(material.name), "RuntimeMaterial");
    material.baseColor = apex::Vec3(0.8f, 0.45f, 0.2f);
    material.metallic = 0.3f;
    material.roughness = 0.35f;
    material.emissive = apex::Vec3(0.05f, 0.02f, 0.01f);
    material.baseColorTexture = 0;
    material.doubleSided = false;
    model.materials.push_back(material);

    apex::assets::Mesh mesh;
    std::snprintf(mesh.name, sizeof(mesh.name), "QuadMesh");
    apex::assets::MeshPrimitive primitive;
    primitive.material = 0;
    // Two triangles forming a unit square centered at the origin.
    const apex::Vec3 positions[4] = {
        apex::Vec3(-0.5f, -0.5f, 0.0f), apex::Vec3(0.5f, -0.5f, 0.0f),
        apex::Vec3(0.5f, 0.5f, 0.0f), apex::Vec3(-0.5f, 0.5f, 0.0f)};
    const apex::Vec2 uvs[4] = {apex::Vec2(0.0f, 1.0f), apex::Vec2(1.0f, 1.0f),
                               apex::Vec2(1.0f, 0.0f), apex::Vec2(0.0f, 0.0f)};
    for (u32 i = 0; i < 4u; ++i) {
        apex::assets::MeshVertex v;
        v.position = positions[i];
        v.normal = apex::Vec3(0.0f, 0.0f, 1.0f);
        v.uv = uvs[i];
        v.tangent = apex::Vec3(1.0f, 0.0f, 0.0f);
        v.tangentSign = 1.0f;
        primitive.vertices.push_back(v);
    }
    primitive.indices = {0u, 1u, 2u, 0u, 2u, 3u};
    mesh.primitives.push_back(primitive);
    model.meshes.push_back(mesh);

    apex::assets::TextureData texture;
    apex::assets::MipLevel base;
    base.width = 4;
    base.height = 4;
    base.pixels.resize(4u * 4u * 4u);
    for (u32 y = 0; y < 4u; ++y) {
        for (u32 x = 0; x < 4u; ++x) {
            const bool bright = ((x + y) & 1u) == 0u;
            const u8 r = static_cast<u8>(bright ? 230u : 40u);
            const u8 g = static_cast<u8>(bright ? (tint & 0xFFu) : 80u);
            const u8 b = static_cast<u8>(bright ? 60u : 170u);
            const usize o = (static_cast<usize>(y) * 4u + x) * 4u;
            base.pixels[o + 0u] = r;
            base.pixels[o + 1u] = g;
            base.pixels[o + 2u] = b;
            base.pixels[o + 3u] = 255u;
        }
    }
    texture.mips.push_back(base);
    apex::assets::Image image;
    image.width = 4;
    image.height = 4;
    image.pixels = base.pixels;
    apex::assets::TextureData mipChain;
    apex::assets::generateMipmaps(image, mipChain);
    model.textures.push_back(mipChain);
    return model;
}

void writeFileRaw(const char *path, const char *text) noexcept
{
    std::FILE *f = std::fopen(path, "wb");
    if (f != nullptr) {
        std::fwrite(text, 1, std::strlen(text), f);
        std::fclose(f);
    }
}

} // namespace

int main()
{
    using namespace apex;
    using namespace apex::assets;

    const char *modelPath = "apex_runtime_model.apxb";
    const char *modelPath2 = "apex_runtime_model2.apxb";
    const char *texturePath = "apex_runtime_tex.apxt";
    const char *missingPath = "apex_runtime_missing_asset.apxb";
    const char *corruptPath = "apex_runtime_corrupt.apxb";

    AssetError error;
    // 1. Cooked texture (.apxt) load, cache, refcount and reload.
    {
        ModelData source = makeTestModel(200u);
        check(saveCookedTexture(source.textures[0], texturePath, &error),
              "write cooked texture");
        check(saveCookedModel(source, modelPath, &error), "write cooked model v1");
        check(saveCookedModel(makeTestModel(120u), modelPath2, &error),
              "write cooked model v2");

        memory::ArenaAllocator arena(16u * 1024u * 1024u);
        renderer::Geometry geometry;
        check(renderer::buildGeometry(arena, geometry), "build geometry");
        RuntimeAssets assets;
        assets.attachGeometry(geometry);

        RuntimeTextureHandle tex = assets.loadTexture(texturePath, &error);
        check(tex.valid(), "load .apxt");
        const renderer::RuntimeTexture *rt = assets.runtimeTexture(tex);
        check(rt != nullptr && rt->mipCount == 3u && rt->mipSize[0] == 4u &&
                  rt->mipSize[2] == 1u && rt->pixels != nullptr,
              ".apxt converted with mip chain");
        check(rt != nullptr && rt->pixels != nullptr && rt->pixels[0] >= 0.0f,
              ".apxt linear pixels");
        RuntimeTextureHandle texAgain = assets.loadTexture(texturePath, &error);
        check(texAgain.valid() && texAgain.index == tex.index, ".apxt path cache");
        check(assets.textureRefCount(tex) == 2u, ".apxt refcount increments");
        check(assets.findTexture(texturePath).index == tex.index, "findTexture");

        // 2. Cooked model load, stable handle and cached second load.
        RuntimeModelHandle model = assets.loadModel(modelPath, &error);
        check(model.valid(), "load .apxb");
        RuntimeModelHandle same = assets.loadModel(modelPath, &error);
        check(same.valid() && same == model, "model path cache stable handle");
        check(assets.modelRefCount(model) == 2u, "model refcount increments");
        RuntimeModelInfo info = assets.modelInfo(model);
        check(info.primitiveCount == 1u && info.materialCount == 1u &&
                  info.textureCount == 1u && info.radius > 0.6f,
              "model info primitives/material/texture/radius");
        u32 partCount = 0u;
        const RuntimeDrawPart *parts = assets.parts(model, partCount);
        check(parts != nullptr && partCount == 1u && parts[0].indexCount == 6u &&
                  parts[0].texture >= renderer::kRuntimeTextureBase &&
                  parts[0].doubleSided == false && near(parts[0].roughness, 0.35f) &&
                  near(parts[0].metallic, 0.3f) && near(parts[0].baseColor.y, 0.45f),
              "model primitive references runtime texture and PBR material");
        check(parts != nullptr && geometry.runtimeVertexCount == 4u &&
                  geometry.runtimeIndexCount == 6u &&
                  parts[0].firstVertex >= geometry.runtimeVertexBase &&
                  parts[0].firstIndex >= geometry.runtimeIndexBase,
              "model geometry appended in runtime region");
        check(assets.hasRenderableAssets() && assets.modelCount() == 1u,
              "registry notifies renderable assets");

        // 3. Hot reload: same handle, new pixels/material and geometry updated.
        const u32 originalToken = model.token();
        const u32 originalVertexBase = parts != nullptr ? parts[0].firstVertex : 0u;
        char backupPath[260];
        std::snprintf(backupPath, sizeof(backupPath), "%s", modelPath);
        check(saveCookedModel(makeTestModel(120u), backupPath, &error),
              "overwrite cooked model for hot reload");
        check(assets.reload(modelPath, &error), "hot reload by path");
        check(assets.findModel(modelPath) == model && model.token() == originalToken,
              "hot reload keeps handle token");
        check(assets.modelRefCount(model) == 2u, "hot reload keeps refcount");
        parts = assets.parts(model, partCount);
        check(parts != nullptr && partCount == 1u &&
                  parts[0].firstVertex == originalVertexBase &&
                  parts[0].indexCount == 6u,
              "hot reload keeps geometry stable");
        RuntimeTextureHandle modelTextureHandle;
        modelTextureHandle.index = parts != nullptr && parts[0].texture >= renderer::kRuntimeTextureBase
                                       ? parts[0].texture - renderer::kRuntimeTextureBase
                                       : 0xFFFFFFFFu;
        check(modelTextureHandle.index < kMaxRuntimeTextures, "model texture slot valid");
        // Reload texture alone by path.
        check(saveCookedTexture(makeTestModel(90u).textures[0], texturePath, &error),
              "overwrite cooked texture for hot reload");
        check(assets.reload(texturePath, &error), "texture hot reload");
        check(assets.findTexture(texturePath).index == tex.index,
              "texture hot reload keeps handle");

        // 4. Missing and corrupt asset errors are clear and do not crash.
        AssetError missingError;
        RuntimeModelHandle missing = assets.loadModel(missingPath, &missingError);
        check(!missing.valid() && missingError.code != AssetErrorCode::None &&
                  missingError.message[0] != '\0',
              "missing model reports clear error");
        writeFileRaw(corruptPath, "not a cooked model");
        AssetError corruptError;
        RuntimeModelHandle corrupt = assets.loadModel(corruptPath, &corruptError);
        check(!corrupt.valid() && corruptError.code != AssetErrorCode::None &&
                  corruptError.message[0] != '\0',
              "corrupt model reports clear error");
        AssetError missingTexError;
        check(!assets.loadTexture("apex_runtime_missing.apxt", &missingTexError).valid() &&
                  missingTexError.code != AssetErrorCode::None,
              "missing texture reports clear error");
        check(!assets.reload("apex_runtime_not_loaded.apxb", &error),
              "reload unknown asset fails");

        // 5. World reference, scene text/binary round-trip, backward compat.
        World world;
        check(world.init(arena, 128), "world init");
        const Entity entity = world.spawnModelAsset(modelPath, model.token(),
                                                     Vec3(0.0f, 0.0f, 0.0f), Vec3(1.0f));
        check(entity.valid() && world.hasAssetAt(entity.index) &&
                  std::strcmp(world.assetPathAt(entity.index), modelPath) == 0 &&
                  world.assetTokenAt(entity.index) == model.token(),
              "world stores model asset reference");
        world.updateTransforms();
        check(world.hasRenderAt(entity.index), "asset entity has render component");
        const char *sceneTextPath = "apex_runtime_scene.apex";
        const char *sceneBinPath = "apex_runtime_scene.apxs";
        scene::SceneError sceneError;
        check(scene::saveSceneText(world, sceneTextPath, "runtime", &sceneError),
              "save scene text with asset");
        World loadedText;
        check(loadedText.init(arena, 128), "loaded text world init");
        check(scene::loadSceneText(loadedText, sceneTextPath, nullptr, &sceneError),
              "load scene text with asset");
        check(loadedText.aliveCount() == 1u &&
                  std::strcmp(loadedText.assetPathAt(loadedText.entityAt(0)),
                              modelPath) == 0 &&
                  loadedText.assetTokenAt(loadedText.entityAt(0)) == 0u,
              "text round-trip keeps asset path and clears runtime token");
        check(scene::saveSceneBinary(world, sceneBinPath, "runtime", &sceneError),
              "save scene binary with asset");
        World loadedBin;
        check(loadedBin.init(arena, 128), "loaded bin world init");
        check(scene::loadSceneBinary(loadedBin, sceneBinPath, nullptr, &sceneError),
              "load scene binary with asset");
        check(loadedBin.aliveCount() == 1u &&
                  std::strcmp(loadedBin.assetPathAt(loadedBin.entityAt(0)),
                              modelPath) == 0,
              "binary round-trip keeps asset path");
        // Legacy scene (no asset reference) still loads.
        const char *legacyText = "box 0 1 0 2 2 2 brick .9 .5 .4\n";
        World legacy;
        check(legacy.init(arena, 32), "legacy world init");
        check(scene::parseSceneText(legacy, legacyText,
                                    static_cast<u32>(std::strlen(legacyText)), nullptr,
                                    &sceneError) &&
                  legacy.aliveCount() == 1u && !legacy.hasAssetAt(0u),
              "legacy scene stays compatible");

        // 6. CPU draw path: command buffer format, raster pixels, no allocation.
        renderer::Renderer cmdRenderer;
        check(cmdRenderer.init(arena, 64u), "command renderer init");
        backend::CpuRaster raster;
        renderer::ShadowConfig shadowCfg;
        shadowCfg.quality = renderer::ShadowQuality::Off;
        check(raster.init(arena, 160u, 120u, backend::CpuRaster::AntiAliasing::Off,
                          shadowCfg),
              "cpu raster init");
        u32 target[160u * 120u]{};
        renderer::LinearAtlas *linearAtlas =
            renderer::buildLinearAtlas(arena, renderer::buildTextureAtlas(arena));
        check(linearAtlas != nullptr, "linear atlas");
        renderer::LightBuffer lights;
        lights.count = 1u;
        lights.lights[0].type = renderer::LightType::Directional;
        lights.lights[0].direction = normalize(Vec3(0.3f, -0.6f, -0.8f));
        lights.lights[0].color = Vec3(1.0f, 1.0f, 1.0f);
        lights.lights[0].intensity = 3.0f;
        Camera cam;
        cam.setPerspective(60.0f);
        cam.setAspect(160.0f / 120.0f);
        cam.setClipPlanes(0.1f, 100.0f);
        cam.lookFrom(Vec3(0.0f, 0.0f, 2.5f), Vec3(0.0f, 0.0f, 0.0f));
        const Mat4 modelMatrix = Mat4::identity();
        const Mat4 vp = cam.viewProjection();

        const u32 framePartCount = assets.partCountForToken(model.token());
        check(framePartCount == 1u, "token resolves parts");
        // Reference frame: background only, to count pixels actually covered
        // by the cooked model rather than the clear colour.
        u32 background[160u * 120u]{};
        cmdRenderer.begin(Vec3(0.02f, 0.02f, 0.03f));
        cmdRenderer.end();
        raster.execute(cmdRenderer.commands(), cmdRenderer.commandCount(), background,
                       geometry, linearAtlas, lights, Vec3(0.02f, 0.02f, 0.03f),
                       cam.viewInfo(), assets.textureTable());
        // Warm up the rasterizer's growable tile bins once, then measure frames.
        cmdRenderer.begin(Vec3(0.02f, 0.02f, 0.03f));
        if (const assets::RuntimeDrawPart *p = assets.partAt(model.token(), 0u)) {
            const renderer::Material mat{p->roughness, p->metallic, p->emissive};
            cmdRenderer.drawImported(p->firstVertex, p->firstIndex, p->indexCount,
                                     p->texture, packColor(p->baseColor), modelMatrix, vp,
                                     mat, p->doubleSided);
        }
        cmdRenderer.end();
        raster.execute(cmdRenderer.commands(), cmdRenderer.commandCount(), target,
                       geometry, linearAtlas, lights, Vec3(0.02f, 0.02f, 0.03f),
                       cam.viewInfo(), assets.textureTable());
        g_allocations = 0;
        g_countAllocations = true;
        for (u32 frame = 0; frame < 3u; ++frame) {
            cmdRenderer.begin(Vec3(0.02f, 0.02f, 0.03f));
            const assets::RuntimeDrawPart *p =
                assets.partAt(model.token(), 0u);
            if (p != nullptr) {
                const renderer::Material mat{p->roughness, p->metallic, p->emissive};
                cmdRenderer.drawImported(p->firstVertex, p->firstIndex, p->indexCount,
                                         p->texture, packColor(p->baseColor), modelMatrix,
                                         vp, mat, p->doubleSided);
            }
            cmdRenderer.end();
            raster.execute(cmdRenderer.commands(), cmdRenderer.commandCount(), target,
                           geometry, linearAtlas, lights, Vec3(0.02f, 0.02f, 0.03f),
                           cam.viewInfo(), assets.textureTable());
        }
        g_countAllocations = false;
        check(g_allocations == 0u, "zero allocations per frame + raster execute");
        check(cmdRenderer.commandCount() == 4u && !cmdRenderer.overflowed(),
              "command buffer keeps clear/pipeline/draw/present format");
        const renderer::RenderCommand *cmds = cmdRenderer.commands();
        check(cmds != nullptr &&
                  (cmds[2].flags & renderer::kRenderImportedMesh) != 0u &&
                  (cmds[2].flags & renderer::kRenderRuntimeTexture) != 0u &&
                  (cmds[2].flags & renderer::kRenderKeepUv) != 0u,
              "imported command carries runtime asset flags");
        // Count pixels covered by the cooked model (different from background).
        u32 litPixels = 0u;
        for (u32 i = 0; i < 160u * 120u; ++i) {
            if (target[i] != background[i]) {
                ++litPixels;
            }
        }
        check(litPixels > 1500u, "cooked model visibly rasterized on CPU");
        check(raster.frameStats().triangles >= 2u, "model triangles submitted");
        std::printf("[runtime check] CPU draw: %u lit pixels, %llu triangles, %llu shaded pixels\n",
                    static_cast<unsigned>(litPixels),
                    static_cast<unsigned long long>(raster.frameStats().triangles),
                    static_cast<unsigned long long>(raster.frameStats().pixels));

        // 7. Release / slot reuse invalidates the old handle.
        check(assets.releaseModel(model), "release model once");
        check(assets.modelRefCount(model) == 1u && assets.findModel(modelPath) == model,
              "release keeps slot alive while referenced");
        check(assets.releaseModel(model), "release model to zero");
        check(assets.modelCount() == 0u && !assets.findModel(modelPath).valid(),
              "release to zero unloads slot");
        u32 staleCount = 0u;
        check(assets.parts(model, staleCount) == nullptr && staleCount == 0u,
              "released handle no longer resolves");
        check(assets.releaseTexture(tex) && assets.releaseTexture(texAgain),
              "release texture twice");
        check(assets.textureCount() == 0u && !assets.findTexture(texturePath).valid(),
              "texture slot unloaded");
        raster.shutdown();

        std::remove(sceneTextPath);
        std::remove(sceneBinPath);
        std::remove(corruptPath);
    }

    std::remove(modelPath);
    std::remove(modelPath2);
    std::remove(texturePath);

    if (failures == 0) {
        std::printf("[runtime check] registry, handles, reload, world/scene refs, "
                    "errors, CPU draw, no-allocation frames: all rules ok\n");
        return 0;
    }
    std::printf("[runtime check] %d failure(s)\n", failures);
    return 1;
}
