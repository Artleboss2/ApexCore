// Headless material check: runtime texture pages, alpha mask, sorted alpha
// blend, double-sided faces, hard-coded presets, scene/cooked material fields,
// CPU reference image comparison and docs captures.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "assets/cooked.h"
#include "assets/runtime.h"
#include "backend_cpu/cpu_raster.h"
#include "core/arena.h"
#include "core/camera.h"
#include "core/world.h"
#include "renderer/mesh.h"
#include "renderer/renderer.h"
#include "scene/scene_format.h"

namespace {

using namespace apex;

int failures = 0;

void check(bool condition, const char *label) noexcept
{
    if (!condition) {
        ++failures;
        std::printf("[material check] FAIL: %s\n", label);
    }
}

bool near(f32 a, f32 b, f32 eps = 1e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

assets::TextureData makeTexture(u8 r, u8 g, u8 b, u32 mode) noexcept
{
    assets::TextureData tex;
    assets::MipLevel base;
    base.width = 8;
    base.height = 8;
    base.pixels.resize(8u * 8u * 4u);
    for (u32 y = 0; y < 8u; ++y) {
        for (u32 x = 0; x < 8u; ++x) {
            const usize o = (static_cast<usize>(y) * 8u + x) * 4u;
            base.pixels[o + 0u] = r;
            base.pixels[o + 1u] = g;
            base.pixels[o + 2u] = b;
            u8 a = 255u;
            if (mode == 1u) {  // left half opaque, right half transparent
                a = x < 4u ? 255u : 0u;
            } else if (mode == 2u) {  // half transparent
                a = 128u;
            }
            base.pixels[o + 3u] = a;
        }
    }
    tex.mips.push_back(base);
    return tex;
}

assets::ModelData makeQuadModel(const assets::Material &material,
                                const assets::TextureData &texture) noexcept
{
    assets::ModelData model;
    model.materials.push_back(material);
    assets::Mesh mesh;
    std::snprintf(mesh.name, sizeof(mesh.name), "Quad");
    assets::MeshPrimitive primitive;
    primitive.material = 0;
    const Vec3 positions[4] = {Vec3(-0.5f, -0.5f, 0.0f), Vec3(0.5f, -0.5f, 0.0f),
                               Vec3(0.5f, 0.5f, 0.0f), Vec3(-0.5f, 0.5f, 0.0f)};
    const Vec2 uvs[4] = {Vec2(0.0f, 0.0f), Vec2(1.0f, 0.0f), Vec2(1.0f, 1.0f),
                         Vec2(0.0f, 1.0f)};
    for (u32 i = 0; i < 4u; ++i) {
        assets::MeshVertex v;
        v.position = positions[i];
        v.normal = Vec3(0.0f, 0.0f, 1.0f);
        v.uv = uvs[i];
        v.tangent = Vec3(1.0f, 0.0f, 0.0f);
        v.tangentSign = 1.0f;
        primitive.vertices.push_back(v);
    }
    primitive.indices = {0u, 1u, 2u, 0u, 2u, 3u};
    mesh.primitives.push_back(primitive);
    model.meshes.push_back(mesh);
    model.textures.push_back(texture);
    return model;
}

assets::Material makeMaterial(const char *name, Vec3 base, f32 roughness, f32 metallic,
                              Vec3 emissive) noexcept
{
    assets::Material m;
    std::snprintf(m.name, sizeof(m.name), "%s", name);
    m.baseColor = base;
    m.roughness = roughness;
    m.metallic = metallic;
    m.emissive = emissive;
    m.baseColorTexture = 0;
    return m;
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

struct Scene {
    memory::ArenaAllocator arena{64u * 1024u * 1024u};
    renderer::Geometry geometry;
    renderer::LinearAtlas *atlas = nullptr;
    renderer::Renderer cmd;
    backend::CpuRaster raster;
    renderer::LightBuffer lights;
    Camera camera;
    assets::RuntimeAssets assets;
    u32 width = 160;
    u32 height = 120;
    std::vector<u32> target;

    bool init(u32 w, u32 h) noexcept
    {
        width = w;
        height = h;
        if (!renderer::buildGeometry(arena, geometry)) {
            return false;
        }
        atlas = renderer::buildLinearAtlas(arena, renderer::buildTextureAtlas(arena));
        if (atlas == nullptr || !cmd.init(arena, 128u)) {
            return false;
        }
        renderer::ShadowConfig shadow;
        shadow.quality = renderer::ShadowQuality::Off;
        if (!raster.init(arena, w, h, backend::CpuRaster::AntiAliasing::Off, shadow)) {
            return false;
        }
        assets.attachGeometry(geometry);
        lights.count = 1u;
        lights.lights[0].type = renderer::LightType::Directional;
        lights.lights[0].direction = normalize(Vec3(0.3f, -0.6f, -0.8f));
        lights.lights[0].color = Vec3(1.0f, 1.0f, 1.0f);
        lights.lights[0].intensity = 3.0f;
        camera.setPerspective(60.0f);
        camera.setAspect(static_cast<f32>(w) / static_cast<f32>(h));
        camera.setClipPlanes(0.1f, 100.0f);
        camera.lookFrom(Vec3(0.0f, 0.0f, 2.5f), Vec3(0.0f, 0.0f, 0.0f));
        target.assign(static_cast<usize>(w) * h, 0u);
        return true;
    }

    void render(const std::vector<u32> &tokens, const std::vector<Mat4> &models,
                const std::vector<renderer::Material> &materials,
                const std::vector<bool> &doubleSided, const std::vector<u32> &textures,
                const Mat4 &viewProjection, const ViewInfo &view, u32 *out) noexcept
    {
        cmd.begin(Vec3(0.02f, 0.02f, 0.03f));
        for (usize i = 0; i < tokens.size(); ++i) {
            u32 count = 0u;
            const assets::RuntimeDrawPart *part = assets.partAt(tokens[i], 0u);
            (void)count;
            if (part == nullptr) {
                continue;
            }
            u32 tex = textures[i];
            if (tex == 0u) {
                tex = part->texture;
            }
            cmd.drawImported(part->firstVertex, part->firstIndex, part->indexCount, tex,
                             packColor(part->baseColor), models[i], viewProjection,
                             materials[i], doubleSided[i]);
        }
        cmd.end();
        raster.execute(cmd.commands(), cmd.commandCount(), out, geometry, atlas, lights,
                       Vec3(0.02f, 0.02f, 0.03f), view, assets.textureTable());
    }
};

u32 countLit(const u32 *image, const u32 *background, u32 w, u32 h) noexcept
{
    u32 lit = 0u;
    for (u32 i = 0; i < w * h; ++i) {
        if (image[i] != background[i]) {
            ++lit;
        }
    }
    return lit;
}

u32 countLitRegion(const u32 *image, const u32 *background, u32 w, u32 h, u32 x0, u32 x1,
                   u32 y0, u32 y1) noexcept
{
    (void)h;
    u32 lit = 0u;
    for (u32 y = y0; y < y1; ++y) {
        for (u32 x = x0; x < x1; ++x) {
            const usize i = static_cast<usize>(y) * w + x;
            if (image[i] != background[i]) {
                ++lit;
            }
        }
    }
    return lit;
}

f32 luminance(u32 pixel) noexcept
{
    const f32 r = static_cast<f32>((pixel >> 16) & 0xFFu);
    const f32 g = static_cast<f32>((pixel >> 8) & 0xFFu);
    const f32 b = static_cast<f32>(pixel & 0xFFu);
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

} // namespace

int main()
{
    using namespace apex;
    using namespace apex::assets;

    Scene scene;
    check(scene.init(160u, 120u), "scene init");
    const Mat4 identity = Mat4::identity();
    const Mat4 vp = scene.camera.viewProjection();
    const ViewInfo view = scene.camera.viewInfo();
    std::vector<u32> background(scene.target.size(), 0u);
    scene.render({}, {}, {}, {}, {}, vp, view, background.data());

    AssetError error;
    const char *maskPath = "apex_material_mask.apxb";
    const char *blendPath = "apex_material_blend.apxb";
    const char *solidPath = "apex_material_solid.apxb";
    const char *bluePath = "apex_material_blue.apxb";
    const char *doublePath = "apex_material_double.apxb";
    const char *redBlendPath = "apex_material_redblend.apxb";
    const char *presetPaths[5] = {"apex_material_p0.apxb", "apex_material_p1.apxb",
                                  "apex_material_p2.apxb", "apex_material_p3.apxb",
                                  "apex_material_p4.apxb"};

    const TextureData maskTex = makeTexture(255u, 255u, 255u, 1u);
    const TextureData blendTex = makeTexture(255u, 255u, 255u, 2u);
    const TextureData whiteTex = makeTexture(255u, 255u, 255u, 0u);

    Material maskMat = makeMaterial("Mask", Vec3(1.0f, 1.0f, 1.0f), 1.0f, 0.0f, Vec3(0.0f));
    maskMat.alphaMode = 1u;
    maskMat.alphaCutoff = 0.5f;
    check(saveCookedModel(makeQuadModel(maskMat, maskTex), maskPath, &error),
          "write mask model");
    Material blendMat = makeMaterial("Blend", Vec3(1.0f, 1.0f, 1.0f), 1.0f, 0.0f, Vec3(0.0f));
    blendMat.alphaMode = 2u;
    blendMat.opacity = 1.0f;
    check(saveCookedModel(makeQuadModel(blendMat, blendTex), blendPath, &error),
          "write blend model");
    Material solidMat = makeMaterial("Solid", Vec3(1.0f, 1.0f, 1.0f), 1.0f, 0.0f, Vec3(0.0f));
    check(saveCookedModel(makeQuadModel(solidMat, whiteTex), solidPath, &error),
          "write solid model");
    Material blueMat = makeMaterial("Blue", Vec3(0.1f, 0.2f, 1.0f), 1.0f, 0.0f, Vec3(0.0f));
    check(saveCookedModel(makeQuadModel(blueMat, whiteTex), bluePath, &error),
          "write blue model");
    Material doubleMat = makeMaterial("Double", Vec3(1.0f, 1.0f, 1.0f), 1.0f, 0.0f,
                                      Vec3(0.0f));
    doubleMat.doubleSided = true;
    check(saveCookedModel(makeQuadModel(doubleMat, whiteTex), doublePath, &error),
          "write double-sided model");
    Material redBlendMat = makeMaterial("RedBlend", Vec3(1.0f, 0.1f, 0.1f), 1.0f, 0.0f,
                                        Vec3(0.0f));
    redBlendMat.alphaMode = 2u;
    redBlendMat.opacity = 1.0f;
    check(saveCookedModel(makeQuadModel(redBlendMat, blendTex), redBlendPath, &error),
          "write red blend model");

    const RuntimeModelHandle maskModel = scene.assets.loadModel(maskPath, &error);
    const RuntimeModelHandle blendModel = scene.assets.loadModel(blendPath, &error);
    const RuntimeModelHandle solidModel = scene.assets.loadModel(solidPath, &error);
    const RuntimeModelHandle blueModel = scene.assets.loadModel(bluePath, &error);
    const RuntimeModelHandle doubleModel = scene.assets.loadModel(doublePath, &error);
    const RuntimeModelHandle redBlendModel = scene.assets.loadModel(redBlendPath, &error);
    check(maskModel.valid() && blendModel.valid() && solidModel.valid() &&
              blueModel.valid() && doubleModel.valid() && redBlendModel.valid(),
          "load material models");

    // 1. Runtime texture page registry: id, dimensions, mips, optional normal.
    const renderer::TexturePageRegistry &pages = scene.assets.texturePages();
    check(pages.count() >= 5u, "texture page registry populated");
    const RuntimeDrawPart *maskPart = scene.assets.partAt(maskModel.token(), 0u);
    check(maskPart != nullptr && maskPart->texture >= renderer::kRuntimeTextureBase,
          "mask part references runtime page");
    const renderer::TexturePage *maskPage =
        maskPart != nullptr ? scene.assets.texturePage(maskPart->texture) : nullptr;
    check(maskPage != nullptr && maskPage->id == maskPart->texture &&
              maskPage->width == 8u && maskPage->height == 8u &&
              maskPage->mipCount >= 3u && maskPage->hasNormal &&
              maskPage->normalPixels != nullptr && maskPage->pixels != nullptr,
          "texture page has id/dimensions/mips/normal");
    check(maskPart != nullptr && maskPart->alphaMode == renderer::AlphaMode::Mask &&
              near(maskPart->alphaCutoff, 0.5f),
          "cooked material keeps alpha mode and cutoff");
    // 2. Alpha mask: left half visible, right half discarded.
    std::vector<u32> maskImage(scene.target.size(), 0u);
    renderer::Material maskDraw;
    maskDraw.roughness = maskPart->roughness;
    maskDraw.metallic = maskPart->metallic;
    maskDraw.emissive = maskPart->emissive;
    maskDraw.alphaMode = maskPart->alphaMode;
    maskDraw.alphaCutoff = maskPart->alphaCutoff;
    scene.render({maskModel.token()}, {identity}, {maskDraw}, {false}, {0u}, vp, view,
                 maskImage.data());
    const u32 leftLit = countLitRegion(maskImage.data(), background.data(), scene.width,
                                       scene.height, 0u, scene.width / 2u, 0u,
                                       scene.height);
    const u32 rightLit = countLitRegion(maskImage.data(), background.data(), scene.width,
                                        scene.height, scene.width / 2u, scene.width, 0u,
                                        scene.height);
    check(leftLit > 400u && rightLit < 20u, "alpha mask keeps opaque half, discards rest");

    // 3. Alpha blend: sorted back-to-front, independent of submission order.
    std::vector<u32> blendA(scene.target.size(), 0u);
    std::vector<u32> blendB(scene.target.size(), 0u);
    renderer::Material blendDraw;
    blendDraw.roughness = 1.0f;
    blendDraw.metallic = 0.0f;
    blendDraw.alphaMode = renderer::AlphaMode::Blend;
    blendDraw.opacity = 1.0f;
    renderer::Material blueDraw;
    blueDraw.roughness = 1.0f;
    blueDraw.metallic = 0.0f;
    const Mat4 nearModel = identity;
    const Mat4 farModel = Mat4::translation(Vec3(0.0f, 0.0f, -0.6f));
    // Near blend submitted first, far blue second.
    scene.render({blendModel.token(), blueModel.token()}, {nearModel, farModel},
                 {blendDraw, blueDraw}, {false, false}, {0u, 0u}, vp, view, blendA.data());
    // Far blue submitted first, near blend second.
    scene.render({blueModel.token(), blendModel.token()}, {farModel, nearModel},
                 {blueDraw, blendDraw}, {false, false}, {0u, 0u}, vp, view, blendB.data());
    check(blendA == blendB, "alpha blend order is deterministic");
    const u32 center = blendA[static_cast<usize>(scene.height / 2u) * scene.width +
                              scene.width / 2u];
    std::vector<u32> whiteOnly(scene.target.size(), 0u);
    std::vector<u32> blueOnly(scene.target.size(), 0u);
    scene.render({solidModel.token()}, {identity}, {renderer::Material{1.0f, 0.0f, Vec3(0.0f)}},
                 {false}, {0u}, vp, view, whiteOnly.data());
    scene.render({blueModel.token()}, {identity}, {blueDraw}, {false}, {0u}, vp, view,
                 blueOnly.data());
    const u32 whitePx = whiteOnly[static_cast<usize>(scene.height / 2u) * scene.width +
                                  scene.width / 2u];
    const u32 bluePx = blueOnly[static_cast<usize>(scene.height / 2u) * scene.width +
                                scene.width / 2u];
    check(center != whitePx && center != bluePx, "alpha blend mixes both layers");
    check(((center >> 16) & 0xFFu) > ((bluePx >> 16) & 0xFFu) &&
              ((center >> 16) & 0xFFu) < ((whitePx >> 16) & 0xFFu),
          "alpha blend lies between blue and white");
    // Two blended layers: the back-to-front order must not depend on submission.
    std::vector<u32> twoBlendA(scene.target.size(), 0u);
    std::vector<u32> twoBlendB(scene.target.size(), 0u);
    scene.render({blendModel.token(), redBlendModel.token()}, {nearModel, farModel},
                 {blendDraw, blendDraw}, {false, false}, {0u, 0u}, vp, view,
                 twoBlendA.data());
    scene.render({redBlendModel.token(), blendModel.token()}, {farModel, nearModel},
                 {blendDraw, blendDraw}, {false, false}, {0u, 0u}, vp, view,
                 twoBlendB.data());
    check(twoBlendA == twoBlendB &&
              twoBlendA[static_cast<usize>(scene.height / 2u) * scene.width +
                        scene.width / 2u] != background[static_cast<usize>(scene.height / 2u) *
                                                             scene.width + scene.width / 2u],
          "two blended layers sort back-to-front deterministically");

    // 4. Double-sided: back face culled when single-sided, visible when double-sided.
    Camera backCam;
    backCam.setPerspective(60.0f);
    backCam.setAspect(static_cast<f32>(scene.width) / static_cast<f32>(scene.height));
    backCam.setClipPlanes(0.1f, 100.0f);
    backCam.lookFrom(Vec3(0.0f, 0.0f, -2.5f), Vec3(0.0f, 0.0f, 0.0f));
    std::vector<u32> backSingle(scene.target.size(), 0u);
    std::vector<u32> backDouble(scene.target.size(), 0u);
    scene.render({solidModel.token()}, {identity},
                 {renderer::Material{1.0f, 0.0f, Vec3(0.0f)}}, {false}, {0u},
                 backCam.viewProjection(), backCam.viewInfo(), backSingle.data());
    scene.render({doubleModel.token()}, {identity},
                 {renderer::Material{1.0f, 0.0f, Vec3(0.0f)}}, {true}, {0u},
                 backCam.viewProjection(), backCam.viewInfo(), backDouble.data());
    check(countLit(backSingle.data(), background.data(), scene.width, scene.height) == 0u,
          "single-sided back face is culled");
    check(countLit(backDouble.data(), background.data(), scene.width, scene.height) > 1000u,
          "double-sided back face is visible");

    // 5. Presets: hard-coded parameter sets and visible differences.
    const renderer::Material pDefault =
        renderer::materialPreset(renderer::MaterialPreset::DefaultPbr);
    const renderer::Material pFoliage =
        renderer::materialPreset(renderer::MaterialPreset::Foliage);
    const renderer::Material pWater =
        renderer::materialPreset(renderer::MaterialPreset::Water);
    const renderer::Material pEmissive =
        renderer::materialPreset(renderer::MaterialPreset::Emissive);
    const renderer::Material pGlass =
        renderer::materialPreset(renderer::MaterialPreset::Glass);
    check(pDefault.alphaMode == renderer::AlphaMode::Opaque &&
              pFoliage.alphaMode == renderer::AlphaMode::Mask && pFoliage.doubleSided &&
              pWater.alphaMode == renderer::AlphaMode::Blend && pWater.doubleSided &&
              pEmissive.emissiveIntensity > 1.0f &&
              pGlass.alphaMode == renderer::AlphaMode::Blend && pGlass.opacity < 0.5f,
          "preset parameter sets");
    check(std::strcmp(renderer::materialPresetName(renderer::MaterialPreset::Foliage),
                      "foliage") == 0 &&
              std::strcmp(renderer::alphaModeName(renderer::AlphaMode::Blend), "blend") == 0,
          "preset and alpha names");

    for (u32 i = 0; i < 5u; ++i) {
        const renderer::Material pm =
            renderer::materialPreset(static_cast<renderer::MaterialPreset>(i));
        Material am = makeMaterial("Preset", Vec3(1.0f, 1.0f, 1.0f), pm.roughness, pm.metallic,
                                   pm.emissive);
        am.alphaMode = static_cast<u32>(pm.alphaMode);
        am.alphaCutoff = pm.alphaCutoff;
        am.opacity = pm.opacity;
        am.doubleSided = pm.doubleSided;
        am.emissiveIntensity = pm.emissiveIntensity;
        am.uvScaleX = pm.uvScale.x;
        am.uvScaleY = pm.uvScale.y;
        am.preset = static_cast<u32>(pm.preset);
        check(saveCookedModel(makeQuadModel(am, maskTex), presetPaths[i], &error),
              "write preset model");
    }
    RuntimeModelHandle presetModels[5]{};
    for (u32 i = 0; i < 5u; ++i) {
        presetModels[i] = scene.assets.loadModel(presetPaths[i], &error);
        check(presetModels[i].valid(), "load preset model");
    }
    std::vector<u32> foliageImage(scene.target.size(), 0u);
    std::vector<u32> defaultImage(scene.target.size(), 0u);
    std::vector<u32> water0(scene.target.size(), 0u);
    std::vector<u32> water1(scene.target.size(), 0u);
    std::vector<u32> emissiveImage(scene.target.size(), 0u);
    std::vector<u32> glassImage(scene.target.size(), 0u);
    renderer::Material foliageDraw = pFoliage;
    renderer::Material defaultDraw = pDefault;
    renderer::Material waterDraw = pWater;
    renderer::Material emissiveDraw = pEmissive;
    renderer::Material glassDraw = pGlass;
    scene.render({presetModels[1].token()}, {identity}, {foliageDraw}, {true}, {0u}, vp, view,
                 foliageImage.data());
    scene.render({presetModels[0].token()}, {identity}, {defaultDraw}, {false}, {0u}, vp, view,
                 defaultImage.data());
    scene.render({presetModels[2].token()}, {identity}, {waterDraw}, {true}, {0u}, vp, view,
                 water0.data());
    waterDraw.time = 1.0f;
    scene.render({presetModels[2].token()}, {identity}, {waterDraw}, {true}, {0u}, vp, view,
                 water1.data());
    scene.render({presetModels[3].token()}, {identity}, {emissiveDraw}, {false}, {0u}, vp, view,
                 emissiveImage.data());
    scene.render({presetModels[4].token()}, {identity}, {glassDraw}, {true}, {0u}, vp, view,
                 glassImage.data());
    check(countLit(foliageImage.data(), background.data(), scene.width, scene.height) <
              countLit(defaultImage.data(), background.data(), scene.width, scene.height),
          "foliage preset masks pixels");
    check(water0 != water1, "water preset animates UV/normal with time");
    check(luminance(emissiveImage[static_cast<usize>(scene.height / 2u) * scene.width +
                                  scene.width / 2u]) >
              luminance(defaultImage[static_cast<usize>(scene.height / 2u) * scene.width +
                                     scene.width / 2u]),
          "emissive preset is brighter");
    check(glassImage != defaultImage, "glass preset blends");

    // 6. Built-in procedural atlas still works.
    std::vector<u32> atlasImage(scene.target.size(), 0u);
    scene.cmd.begin(Vec3(0.02f, 0.02f, 0.03f));
    scene.cmd.draw(scene.geometry, renderer::MeshId::Box, renderer::TextureId::Brick,
                   packColor(Vec3(1.0f, 1.0f, 1.0f)), identity, vp, Vec2(1.0f, 1.0f));
    scene.cmd.end();
    scene.raster.execute(scene.cmd.commands(), scene.cmd.commandCount(), atlasImage.data(),
                         scene.geometry, scene.atlas, scene.lights, Vec3(0.02f, 0.02f, 0.03f),
                         view, scene.assets.textureTable());
    check(countLit(atlasImage.data(), background.data(), scene.width, scene.height) > 500u,
          "procedural atlas still renders");

    // 7. Scene text format references extended material fields.
    const char *sceneText =
        "scene \"mat\" version 2\n"
        "entity 1 \"panel\" parent 0\n"
        "  mesh box material brick color 1 1 1 roughness 0.4 metallic 0.1 "
        "emissive 0.2 0.1 0.0 alpha mask cutoff 0.35 opacity 0.8 doubleSided "
        "emissiveIntensity 2.5 uvScale 2 3 preset foliage\n";
    World world;
    check(world.init(scene.arena, 32u), "scene world init");
    scene::SceneError sceneError;
    check(scene::parseSceneText(world, sceneText, static_cast<u32>(std::strlen(sceneText)),
                                nullptr, &sceneError),
          "parse extended material scene");
    const scene::RenderComponent *rc = world.getComponent<scene::RenderComponent>(world.entityAt(0));
    check(rc != nullptr && rc->alphaMode == renderer::AlphaMode::Mask &&
              near(rc->alphaCutoff, 0.35f) && near(rc->opacity, 0.8f) && rc->doubleSided &&
              near(rc->emissiveIntensity, 2.5f) && near(rc->uvScale.x, 2.0f) &&
              near(rc->uvScale.y, 3.0f) &&
              rc->preset == renderer::MaterialPreset::Foliage,
          "scene material fields parsed");
    const char *scenePath = "apex_material_scene.apex";
    check(scene::saveSceneText(world, scenePath, "mat", &sceneError),
          "serialize extended material scene");
    World world2;
    check(world2.init(scene.arena, 32u), "scene world2 init");
    check(scene::loadSceneText(world2, scenePath, nullptr, &sceneError),
          "reparse serialized material scene");
    std::remove(scenePath);
    const scene::RenderComponent *rc2 =
        world2.getComponent<scene::RenderComponent>(world2.entityAt(0));
    check(rc2 != nullptr && rc2->alphaMode == renderer::AlphaMode::Mask &&
              near(rc2->alphaCutoff, 0.35f) && near(rc2->opacity, 0.8f) && rc2->doubleSided &&
              near(rc2->emissiveIntensity, 2.5f) && near(rc2->uvScale.x, 2.0f) &&
              near(rc2->uvScale.y, 3.0f) &&
              rc2->preset == renderer::MaterialPreset::Foliage,
          "scene material fields round-trip");

    // 8. Captures for docs: presets and alpha/double-sided.
    {
        Scene cap;
        check(cap.init(320u, 180u), "capture scene init");
        Camera cam;
        cam.setPerspective(50.0f);
        cam.setAspect(320.0f / 180.0f);
        cam.setClipPlanes(0.1f, 100.0f);
        cam.lookFrom(Vec3(0.0f, 0.0f, 5.0f), Vec3(0.0f, 0.0f, 0.0f));
        const Mat4 capVp = cam.viewProjection();
        const ViewInfo capView = cam.viewInfo();
        std::vector<u32> capBg(320u * 180u, 0u);
        cap.render({}, {}, {}, {}, {}, capVp, capView, capBg.data());
        std::vector<u32> capImage(320u * 180u, 0u);
        std::vector<u32> tokens;
        std::vector<Mat4> models;
        std::vector<renderer::Material> mats;
        std::vector<bool> ds;
        std::vector<u32> texs;
        for (u32 i = 0; i < 5u; ++i) {
            const RuntimeModelHandle h = cap.assets.loadModel(presetPaths[i], &error);
            tokens.push_back(h.token());
            models.push_back(Mat4::translation(Vec3(-2.0f + static_cast<f32>(i), 0.0f, 0.0f)) *
                              Mat4::scaling(Vec3(0.85f, 0.85f, 0.85f)));
            const renderer::Material pm =
                renderer::materialPreset(static_cast<renderer::MaterialPreset>(i));
            mats.push_back(pm);
            ds.push_back(pm.doubleSided);
            texs.push_back(0u);
        }
        cap.render(tokens, models, mats, ds, texs, capVp, capView, capImage.data());
        writeBmp("docs/material-presets.bmp", capImage.data(), 320u, 180u);

        std::vector<u32> alphaImage(320u * 180u, 0u);
        const RuntimeModelHandle mh = cap.assets.loadModel(maskPath, &error);
        const RuntimeModelHandle bh = cap.assets.loadModel(blendPath, &error);
        const RuntimeModelHandle dh = cap.assets.loadModel(doublePath, &error);
        const RuntimeModelHandle blh = cap.assets.loadModel(bluePath, &error);
        renderer::Material mDraw;
        mDraw.roughness = 1.0f;
        mDraw.metallic = 0.0f;
        mDraw.alphaMode = renderer::AlphaMode::Mask;
        mDraw.alphaCutoff = 0.5f;
        renderer::Material bDraw;
        bDraw.roughness = 1.0f;
        bDraw.metallic = 0.0f;
        bDraw.alphaMode = renderer::AlphaMode::Blend;
        bDraw.opacity = 1.0f;
        renderer::Material blDraw;
        blDraw.roughness = 1.0f;
        blDraw.metallic = 0.0f;
        renderer::Material dDraw;
        dDraw.roughness = 1.0f;
        dDraw.metallic = 0.0f;
        dDraw.doubleSided = true;
        const Mat4 rotBack = Mat4::rotationY(3.14159265f);
        cap.render({mh.token(), blh.token(), bh.token(), dh.token()},
                   {Mat4::translation(Vec3(-1.6f, 0.0f, 0.0f)) *
                        Mat4::scaling(Vec3(0.9f, 0.9f, 0.9f)),
                    Mat4::translation(Vec3(0.0f, 0.0f, -0.5f)) *
                        Mat4::scaling(Vec3(0.9f, 0.9f, 0.9f)),
                    Mat4::translation(Vec3(0.0f, 0.0f, 0.0f)) *
                        Mat4::scaling(Vec3(0.9f, 0.9f, 0.9f)),
                    Mat4::translation(Vec3(1.6f, 0.0f, 0.0f)) * rotBack *
                        Mat4::scaling(Vec3(0.9f, 0.9f, 0.9f))},
                   {mDraw, blDraw, bDraw, dDraw}, {false, false, false, true},
                   {0u, 0u, 0u, 0u}, capVp, capView, alphaImage.data());
        writeBmp("docs/material-alpha.bmp", alphaImage.data(), 320u, 180u);
        cap.raster.shutdown();
    }

    scene.raster.shutdown();
    for (const char *path : {maskPath, blendPath, solidPath, bluePath, doublePath,
                             redBlendPath}) {
        std::remove(path);
    }
    for (const char *path : presetPaths) {
        std::remove(path);
    }

    if (failures == 0) {
        std::printf("[material check] texture pages, alpha mask, sorted alpha blend, "
                    "double-sided, presets, scene/cooked fields, CPU reference: all rules ok\n");
        return 0;
    }
    std::printf("[material check] %d failure(s)\n", failures);
    return 1;
}
