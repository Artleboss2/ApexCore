#include "apex/Renderbud.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "backend_cpu/cpu_raster.h"
#include "backend_gpu/gpu_backend.h"
#include "core/arena.h"
#include "core/fixed_timestep.h"
#include "core/frame_stats.h"
#include "platform/gamepad.h"
#include "platform/window.h"
#include "renderer/mesh.h"
#include "renderer/renderer.h"

namespace apex {

namespace {

// Writes a 24-bit BMP. Used by the APEX_SHOT hook below: it lets a script grab
// a frame for the documentation without touching the mouse or the keyboard.
bool saveBmp(const char *path, const u32 *pixels, u32 width, u32 height) noexcept
{
    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        return false;
    }

    const u32 rowBytes = width * 3u;
    const u32 padding = (4u - (rowBytes % 4u)) % 4u;
    const u32 imageBytes = (rowBytes + padding) * height;
    const u32 fileBytes = 54u + imageBytes;

    u8 header[54]{};
    header[0] = 'B';
    header[1] = 'M';
    header[2] = static_cast<u8>(fileBytes);
    header[3] = static_cast<u8>(fileBytes >> 8);
    header[4] = static_cast<u8>(fileBytes >> 16);
    header[5] = static_cast<u8>(fileBytes >> 24);
    header[10] = 54u;
    header[14] = 40u;
    header[18] = static_cast<u8>(width);
    header[19] = static_cast<u8>(width >> 8);
    header[20] = static_cast<u8>(width >> 16);
    header[21] = static_cast<u8>(width >> 24);
    header[22] = static_cast<u8>(height);
    header[23] = static_cast<u8>(height >> 8);
    header[24] = static_cast<u8>(height >> 16);
    header[25] = static_cast<u8>(height >> 24);
    header[26] = 1u;
    header[28] = 24u;
    header[34] = static_cast<u8>(imageBytes);
    header[35] = static_cast<u8>(imageBytes >> 8);
    header[36] = static_cast<u8>(imageBytes >> 16);
    header[37] = static_cast<u8>(imageBytes >> 24);

    bool ok = std::fwrite(header, 1, sizeof(header), file) == sizeof(header);
    const u8 pad[3] = {0, 0, 0};
    for (u32 y = height; ok && y > 0; --y) {
        const u32 *row = pixels + static_cast<usize>(y - 1u) * width;
        for (u32 x = 0; ok && x < width; ++x) {
            const u32 texel = row[x];
            const u8 bgr[3] = {static_cast<u8>(texel), static_cast<u8>(texel >> 8),
                               static_cast<u8>(texel >> 16)};
            ok = std::fwrite(bgr, 1, 3, file) == 3;
        }
        if (ok && padding > 0) {
            ok = std::fwrite(pad, 1, padding, file) == padding;
        }
    }

    std::fclose(file);
    return ok;
}

void assetHotReloadCallback(void *user, const char *source, const char *product) noexcept
{
    (void)source;
    auto *assets = static_cast<assets::RuntimeAssets *>(user);
    if (assets != nullptr && product != nullptr) {
        (void)assets->reloadProduct(product, nullptr);
    }
}

} // namespace

// Engine internals, kept out of the public header.
struct Engine::Impl {
    explicit Impl(const Config &cfg) noexcept
        : arena(cfg.arenaBytes),
          config(cfg)
    {
        // Documentation hook: APEX_SHOT=frame.bmp renders a few frames, writes
        // the buffer and quits. APEX_SHOT_FRAMES sets the warm-up length.
        shotPath = std::getenv("APEX_SHOT");
        if (const char *frames = std::getenv("APEX_SHOT_FRAMES")) {
            const int parsed = std::atoi(frames);
            if (parsed > 0) {
                shotFrames = static_cast<u32>(parsed);
            }
        }
        if (const char *frames = std::getenv("APEX_BENCH")) {
            const int parsed = std::atoi(frames);
            if (parsed > 0) {
                benchFrames = static_cast<u32>(parsed);
            }
        }
        // Linear HDR pipeline: exposure before the ACES tone map, and a debug
        // view of the linear buffer (1 = linear view, 2 = gradient mire).
        if (const char *value = std::getenv("APEX_EXPOSURE")) {
            const f32 parsed = static_cast<f32>(std::atof(value));
            if (parsed > 0.0f) {
                exposure = parsed;
            }
        }
        if (const char *value = std::getenv("APEX_DEBUG_LINEAR")) {
            const int parsed = std::atoi(value);
            if (parsed == 1) {
                debugView = 1;
            } else if (parsed == 2) {
                debugView = 2;
            }
        }
        if (const char *value = std::getenv("APEX_DEBUG_VIEW")) {
            if (std::strcmp(value, "off") == 0) {
                debugView = 0;
            } else if (std::strcmp(value, "linear") == 0) {
                debugView = 1;
            } else if (std::strcmp(value, "mire") == 0) {
                debugView = 2;
            } else if (std::strcmp(value, "albedo") == 0) {
                debugView = 3;
            } else if (std::strcmp(value, "normals") == 0) {
                debugView = 4;
            } else if (std::strcmp(value, "depth") == 0) {
                debugView = 5;
            } else if (std::strcmp(value, "roughness") == 0) {
                debugView = 6;
            } else if (std::strcmp(value, "overdraw") == 0) {
                debugView = 7;
            } else if (std::strcmp(value, "wireframe") == 0) {
                debugView = 8;
            }
        }
    }

    // One allocation for the whole engine graph. Everything else is carved from
    // the arena: geometry, atlas, command buffer, world arrays, depth buffer.
    memory::ArenaAllocator arena;
    Config config;

    platform::Window window;
    renderer::Geometry geometry;
    assets::RuntimeAssets runtimeAssets;
    animation::RuntimeAnimator runtimeAnimations;
    renderer::Renderer renderer;
    // Tessellated Bezier patches, cached across frames.
    renderer::PatchScene patches;
    backend::CpuRaster raster;
    u32 *atlas = nullptr;
    renderer::LinearAtlas *linearAtlas = nullptr;
    u32 *target = nullptr; // window-owned back buffer, zero copy
    const backend::GpuBackend *gpu = nullptr;
    bool gpuActive = false;
    f32 exposure = 1.0f;
    u32 debugView = 0;

    World world;
    Camera camera;
    ::apex::ui::Context uiSystem;
    ::apex::audio::Audio audioSystem;
    physics::PhysicsWorld physicsWorld;
    physics::SceneBridge sceneBridge;
    bool physicsEnabled = false;
    u32 terrainUploadedVersion = 0u;
    u32 terrainBodyId = physics::kInvalidBody;
    u32 terrainBodyVersion = 0u;
    script::ScriptBindings scriptBindings;
    script::ScriptHost scriptHost;
    bool scriptsEnabled = false;
    assets::HotReloader assetHotReloader;
    bool assetHotReloadEnabled = false;
    FixedTimestep timestep{kFixedTimestep};
    FrameStats stats;

    char status[96]{};
    u32 viewportWidth = 0;
    u32 viewportHeight = 0;
    Vec3 clearColor{0.05f, 0.07f, 0.10f};

    const char *shotPath = nullptr;
    u32 shotFrames = 90;
    u32 shotCounter = 0;

    // APEX_BENCH=<frames> renders without the window blit and prints the frame
    // time. The window presents on the monitor clock, so a fast renderer still
    // shows 60 fps on screen; the bench reports what the machine can do.
    u32 benchFrames = 0;
    u32 benchCounter = 0;
    double benchBuildMs = 0.0;
    double benchRasterMs = 0.0;
};

Engine::~Engine()
{
    shutdown();
}

bool Engine::init(const Config &config) noexcept
{
    if (impl_ != nullptr) {
        return true;
    }

    Config cfg = config;
    if (cfg.width == 0 || cfg.height == 0) {
        cfg.width = 960;
        cfg.height = 540;
    }
    if (cfg.renderWidth == 0) {
        cfg.renderWidth = 640;
    }
    if (cfg.renderHeight == 0) {
        cfg.renderHeight = 360;
    }
    if (cfg.renderWidth > 1920) {
        cfg.renderWidth = 1920;
    }
    if (cfg.renderHeight > 1080) {
        cfg.renderHeight = 1080;
    }
    if (cfg.entityCapacity == 0) {
        cfg.entityCapacity = 1;
    }
    if (cfg.entityCapacity > World::kMaxEntities) {
        cfg.entityCapacity = World::kMaxEntities;
    }
    if (cfg.title == nullptr) {
        cfg.title = "Renderbud";
    }

    // Documentation hook: APEX_RENDER_WIDTH / APEX_RENDER_HEIGHT let a capture
    // script raise the internal resolution without touching game code.
    if (const char *rw = std::getenv("APEX_RENDER_WIDTH")) {
        const int parsed = std::atoi(rw);
        if (parsed > 0 && parsed <= 1920) {
            cfg.renderWidth = static_cast<u32>(parsed);
        }
    }
    if (const char *rh = std::getenv("APEX_RENDER_HEIGHT")) {
        const int parsed = std::atoi(rh);
        if (parsed > 0 && parsed <= 1080) {
            cfg.renderHeight = static_cast<u32>(parsed);
        }
    }

    // Quality setting: off, fxaa (default), msaa2 or msaa4 (APEX_AA).
    backend::CpuRaster::AntiAliasing aa = backend::CpuRaster::AntiAliasing::Fxaa;
    if (const char *setting = std::getenv("APEX_AA")) {
        if (std::strcmp(setting, "off") == 0) {
            aa = backend::CpuRaster::AntiAliasing::Off;
        } else if (std::strcmp(setting, "fxaa") == 0) {
            aa = backend::CpuRaster::AntiAliasing::Fxaa;
        } else if (std::strcmp(setting, "msaa2") == 0) {
            aa = backend::CpuRaster::AntiAliasing::Msaa2;
        } else if (std::strcmp(setting, "msaa4") == 0) {
            aa = backend::CpuRaster::AntiAliasing::Msaa4;
        }
    } else if (cfg.antiAliasing <= 3u) {
        aa = static_cast<backend::CpuRaster::AntiAliasing>(cfg.antiAliasing);
    }
    // Shadow configuration: Config fields, overridden by APEX_SHADOWS=0,
    // APEX_SHADOW_QUALITY=off|low|medium|high, APEX_SHADOW_RES=256..2048 and
    // APEX_SHADOW_BAKE=0|1.
    renderer::ShadowConfig shadowCfg;
    shadowCfg.resolution = cfg.shadowResolution;
    if (shadowCfg.resolution < 256u) {
        shadowCfg.resolution = 256u;
    }
    if (shadowCfg.resolution > 2048u) {
        shadowCfg.resolution = 2048u;
    }
    const u32 quality = cfg.shadowQuality > 3u ? 3u : cfg.shadowQuality;
    shadowCfg.quality = static_cast<renderer::ShadowQuality>(quality);
    shadowCfg.staticBake = cfg.shadowStaticBake;
    if (const char *setting = std::getenv("APEX_SHADOWS")) {
        if (std::atoi(setting) == 0) {
            shadowCfg.quality = renderer::ShadowQuality::Off;
        }
    }
    if (const char *setting = std::getenv("APEX_SHADOW_QUALITY")) {
        if (std::strcmp(setting, "off") == 0) {
            shadowCfg.quality = renderer::ShadowQuality::Off;
        } else if (std::strcmp(setting, "low") == 0) {
            shadowCfg.quality = renderer::ShadowQuality::Low;
        } else if (std::strcmp(setting, "medium") == 0) {
            shadowCfg.quality = renderer::ShadowQuality::Medium;
        } else if (std::strcmp(setting, "high") == 0) {
            shadowCfg.quality = renderer::ShadowQuality::High;
        }
    }
    if (const char *setting = std::getenv("APEX_SHADOW_RES")) {
        const int parsed = std::atoi(setting);
        if (parsed >= 256 && parsed <= 2048) {
            shadowCfg.resolution = static_cast<u32>(parsed);
        }
    }
    if (const char *setting = std::getenv("APEX_SHADOW_BAKE")) {
        shadowCfg.staticBake = std::atoi(setting) != 0;
    }
    // Post-process configuration: Config fields, overridden by APEX_BLOOM and
    // APEX_SSAO (off|low|medium|high or 0..3), APEX_BLOOM_THRESHOLD,
    // APEX_BLOOM_INTENSITY, APEX_SSAO_RADIUS and APEX_SSAO_STRENGTH.
    backend::PostConfig postCfg;
    postCfg.bloomQuality = cfg.bloomQuality > 3u ? 3u : cfg.bloomQuality;
    postCfg.ssaoQuality = cfg.ssaoQuality > 3u ? 3u : cfg.ssaoQuality;
    postCfg.bloomThreshold = cfg.bloomThreshold >= 0.0f ? cfg.bloomThreshold : 0.5f;
    postCfg.bloomIntensity = cfg.bloomIntensity >= 0.0f ? cfg.bloomIntensity : 0.75f;
    postCfg.ssaoRadius = cfg.ssaoRadius > 0.01f ? cfg.ssaoRadius : 0.6f;
    postCfg.ssaoStrength = cfg.ssaoStrength < 0.0f ? 0.0f
                                                     : (cfg.ssaoStrength > 1.0f ? 1.0f : cfg.ssaoStrength);
    auto parsePostQuality = [](const char *setting, u32 &target) {
        if (setting == nullptr) {
            return;
        }
        if (std::strcmp(setting, "off") == 0) {
            target = 0u;
        } else if (std::strcmp(setting, "low") == 0) {
            target = 1u;
        } else if (std::strcmp(setting, "medium") == 0) {
            target = 2u;
        } else if (std::strcmp(setting, "high") == 0) {
            target = 3u;
        } else {
            const int parsed = std::atoi(setting);
            if (parsed >= 0 && parsed <= 3) {
                target = static_cast<u32>(parsed);
            }
        }
    };
    parsePostQuality(std::getenv("APEX_BLOOM"), postCfg.bloomQuality);
    parsePostQuality(std::getenv("APEX_SSAO"), postCfg.ssaoQuality);
    if (const char *setting = std::getenv("APEX_BLOOM_THRESHOLD")) {
        const f32 parsed = static_cast<f32>(std::atof(setting));
        if (parsed >= 0.0f) {
            postCfg.bloomThreshold = parsed;
        }
    }
    if (const char *setting = std::getenv("APEX_BLOOM_INTENSITY")) {
        const f32 parsed = static_cast<f32>(std::atof(setting));
        if (parsed >= 0.0f) {
            postCfg.bloomIntensity = parsed;
        }
    }
    if (const char *setting = std::getenv("APEX_SSAO_RADIUS")) {
        const f32 parsed = static_cast<f32>(std::atof(setting));
        if (parsed > 0.01f) {
            postCfg.ssaoRadius = parsed;
        }
    }
    if (const char *setting = std::getenv("APEX_SSAO_STRENGTH")) {
        const f32 parsed = static_cast<f32>(std::atof(setting));
        if (parsed >= 0.0f && parsed <= 1.0f) {
            postCfg.ssaoStrength = parsed;
        }
    }

    // Raise the arena when the resolution or the AA mode needs more than the
    // caller reserved: geometry + colour/normal atlases + commands + world
    // (~8 MiB), then colour and depth (FXAA works in place with a few scratch
    // rows), or the MSAA samples, plus the shadow depth planes.
    const u32 samples =
        aa == backend::CpuRaster::AntiAliasing::Msaa4
            ? 4u
            : (aa == backend::CpuRaster::AntiAliasing::Msaa2 ? 2u : 1u);
    const usize aaPixels = static_cast<usize>(cfg.renderWidth) * cfg.renderHeight;
    const usize perPixel = samples > 1u ? static_cast<usize>(samples) * 8u : 12u + 4u;
    const usize shadowPlanes = shadowCfg.quality != renderer::ShadowQuality::Off
                                  ? renderer::kMaxShadowCascades
                                  : 0u;
    const usize shadowBytes = shadowPlanes * static_cast<usize>(shadowCfg.resolution) *
                              shadowCfg.resolution * sizeof(f32);
    // Post-process buffers: SSAO half-res planes (~2 B/px), bloom quarter and
    // eighth pyramids (~1.9 B/px) and the u16 overdraw map (2 B/px); budget
    // 8 B/px to keep headroom.
    const usize postBytes = aaPixels * 8u;
    const usize neededArena = aaPixels * perPixel + 8u * 1024u * 1024u + shadowBytes +
                              postBytes;
    if (cfg.arenaBytes < neededArena) {
        cfg.arenaBytes = neededArena;
    }

    auto *impl = new Impl(cfg);

    if (!impl->window.create(cfg.title, cfg.width, cfg.height)) {
        std::fprintf(stderr, "[Renderbud] cannot create the window\n");
        delete impl;
        return false;
    }

    if (!renderer::buildGeometry(impl->arena, impl->geometry)) {
        std::fprintf(stderr, "[Renderbud] geometry build failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }
    impl->runtimeAssets.attachGeometry(impl->geometry);
    if (!impl->runtimeAnimations.init(impl->geometry)) {
        std::fprintf(stderr, "[Renderbud] animation system init failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    impl->atlas = renderer::buildTextureAtlas(impl->arena);
    if (impl->atlas == nullptr) {
        std::fprintf(stderr, "[Renderbud] texture atlas build failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }
    // Linear light conversion and mip chain, built once at load.
    impl->linearAtlas = renderer::buildLinearAtlas(impl->arena, impl->atlas);
    if (impl->linearAtlas == nullptr) {
        std::fprintf(stderr, "[Renderbud] linear atlas build failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    // Two frame markers, one command per entity and one per patch, plus a
    // little headroom.
    if (!impl->renderer.init(impl->arena,
                             cfg.entityCapacity + renderer::kPatchMaxInstances + 8u)) {
        std::fprintf(stderr, "[Renderbud] command buffer allocation failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    // The patch cache writes into the spare room of the shared arrays, so it
    // reserves nothing of its own.
    if (!impl->patches.init(impl->arena, impl->geometry)) {
        std::fprintf(stderr, "[Renderbud] patch cache init failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    if (!impl->raster.init(impl->arena, cfg.renderWidth, cfg.renderHeight, aa, shadowCfg,
                           postCfg)) {
        std::fprintf(stderr, "[Renderbud] colour or depth buffer allocation failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }
    {
        const renderer::ShadowConfig active = impl->raster.shadowConfig();
        if (active.quality != renderer::ShadowQuality::Off) {
            std::printf("[Renderbud] shadows: %s | %u px | %u cascades | PCF %ux%u%s\n",
                        active.quality == renderer::ShadowQuality::High
                            ? "high"
                            : (active.quality == renderer::ShadowQuality::Medium ? "medium" : "low"),
                        static_cast<unsigned>(active.resolution),
                        static_cast<unsigned>(renderer::shadowCascadeCount(active.quality)),
                        static_cast<unsigned>(renderer::shadowPcfTaps(active.quality)),
                        static_cast<unsigned>(renderer::shadowPcfTaps(active.quality)),
                        active.staticBake ? " | static bake" : "");
        }
    }
    {
        const backend::PostConfig active = impl->raster.postConfig();
        if (active.bloomQuality > 0u || active.ssaoQuality > 0u) {
            auto qualityName = [](u32 q) {
                return q == 3u ? "high" : (q == 2u ? "medium" : (q == 1u ? "low" : "off"));
            };
            std::printf("[Renderbud] post: bloom %s (threshold %.2f, intensity %.2f) | "
                        "ssao %s (radius %.2f, strength %.2f)\n",
                        qualityName(active.bloomQuality), active.bloomThreshold,
                        active.bloomIntensity, qualityName(active.ssaoQuality),
                        active.ssaoRadius, active.ssaoStrength);
        }
    }
    impl->raster.setExposure(impl->exposure);
    impl->raster.setDebugView(static_cast<backend::CpuRaster::DebugView>(impl->debugView));

    if (!impl->world.init(impl->arena, cfg.entityCapacity)) {
        std::fprintf(stderr, "[Renderbud] world allocation failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    impl->target = impl->window.backBuffer(cfg.renderWidth, cfg.renderHeight);
    if (impl->target == nullptr) {
        std::fprintf(stderr, "[Renderbud] back buffer creation failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    impl->camera.lookFrom(Vec3(0.0f, 12.0f, 20.0f), Vec3(0.0f, 2.0f, 0.0f));

    // SDF font atlas, UI node/state tables. Built once, freed by shutdown().
    if (!impl->uiSystem.init()) {
        std::fprintf(stderr, "[Renderbud] UI context allocation failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    impl->gpu = backend::gpuBackend();
    bool gpuAllowed = true;
    if (const char *renderer = std::getenv("APEX_RENDERER")) {
        if (std::strcmp(renderer, "cpu") == 0) {
            gpuAllowed = false;
        }
    }
    if (const char *gpuSetting = std::getenv("APEX_GPU")) {
        if (std::atoi(gpuSetting) == 0) {
            gpuAllowed = false;
        }
    }
    if (impl->gpu != nullptr && gpuAllowed) {
        if (impl->gpu->create(&impl->window, cfg.renderWidth, cfg.renderHeight)) {
            impl->gpuActive = true;
        } else {
            std::printf("[Renderbud] GPU backend unavailable, falling back to CPU rasterizer\n");
        }
    }
    if (impl->audioSystem.init()) {
        std::printf("[Renderbud] audio: %s | latency %.1f ms\n", impl->audioSystem.backendName(),
                    static_cast<double>(impl->audioSystem.latency()) * 1000.0);
    } else {
        std::fprintf(stderr, "[Renderbud] audio init failed, continuing silently\n");
    }
    std::printf("[Renderbud] mode: %s | render %ux%u | window %ux%u\n",
                impl->gpuActive ? impl->gpu->name : "CPU rasterizer (software)",
                cfg.renderWidth, cfg.renderHeight, cfg.width, cfg.height);
    std::printf("[Renderbud] arena %.2f Mo, %u slots, %zu bytes of scene state\n",
                static_cast<double>(impl->arena.capacity()) / (1024.0 * 1024.0),
                cfg.entityCapacity, static_cast<size_t>(impl->world.byteSize()));

    impl_ = impl;
    return true;
}

void Engine::shutdown() noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    if (impl_->gpu != nullptr && impl_->gpu->destroy != nullptr) {
        impl_->gpu->destroy();
    }
    impl_->gpuActive = false;
    impl_->assetHotReloader.shutdown();
    impl_->scriptHost.shutdown();
    impl_->sceneBridge.shutdown();
    impl_->physicsWorld.clear();
    impl_->runtimeAnimations.shutdown();
    impl_->runtimeAssets.shutdown();
    impl_->audioSystem.shutdown();
    impl_->window.destroy();
    delete impl_;
    impl_ = nullptr;
}

bool Engine::run(Game &game) noexcept
{
    if (impl_ == nullptr) {
        return false;
    }

    Impl &engine = *impl_;
    game.onStart(*this);

    char title[160];

    while (engine.window.pump()) {
        // Window resize: the camera keeps square pixels.
        const u32 width = engine.window.width();
        const u32 height = engine.window.height();
        if (width != engine.viewportWidth || height != engine.viewportHeight) {
            engine.viewportWidth = width;
            engine.viewportHeight = height;
            engine.camera.setAspect(static_cast<f32>(width) / static_cast<f32>(height));
            if (engine.gpuActive && engine.gpu->resize != nullptr) {
                if (!engine.gpu->resize(width, height)) {
                    std::printf("[Renderbud] GPU resize failed, falling back to CPU rasterizer\n");
                    engine.gpuActive = false;
                    if (engine.gpu->destroy != nullptr) {
                        engine.gpu->destroy();
                    }
                }
            }
        }

        engine.timestep.beginFrame();

        while (engine.timestep.nextStep()) {
            const f32 dt = engine.timestep.stepSeconds();
            // 1. Inputs and gameplay: platform input is pumped before the
            // loop; the game callback consumes it here.
            engine.world.beginStep();
            game.onFixedUpdate(*this, dt);
            // 2. Physics: sync terrain and Collider entities into bodies, then step.
            if (engine.physicsEnabled) {
                if (engine.world.hasTerrain()) {
                    const terrain::Terrain &t = engine.world.terrain();
                    if (engine.terrainBodyId == physics::kInvalidBody ||
                        engine.terrainBodyVersion != t.version()) {
                        if (engine.terrainBodyId != physics::kInvalidBody) {
                            engine.physicsWorld.removeBody(engine.terrainBodyId);
                        }
                        physics::BodyDesc desc;
                        desc.type = physics::BodyType::Static;
                        desc.shape = physics::Shape::heightfield(t.resolution(), t.size(),
                                                                 t.heights());
                        desc.position = t.origin();
                        desc.friction = 0.85f;
                        engine.terrainBodyId = engine.physicsWorld.addBody(desc);
                        engine.terrainBodyVersion = t.version();
                    }
                } else if (engine.terrainBodyId != physics::kInvalidBody) {
                    engine.physicsWorld.removeBody(engine.terrainBodyId);
                    engine.terrainBodyId = physics::kInvalidBody;
                }
                engine.sceneBridge.syncBodies(engine.world, engine.physicsWorld);
                engine.physicsWorld.step(dt);
            }
            // 3. Scene transforms: dynamic poses back to entities, refresh.
            if (engine.physicsEnabled) {
                engine.sceneBridge.syncDynamicTransforms(engine.world, engine.physicsWorld);
                engine.world.updateTransforms();
            }
            // 4. Scripts: triggers from the physics step, then on_update(dt).
            if (engine.scriptsEnabled) {
                if (engine.physicsEnabled) {
                    engine.sceneBridge.dispatchTriggers(
                        engine.world, engine.physicsWorld,
                        [](void *user, const physics::SceneTriggerEvent &event) {
                            static_cast<script::ScriptHost *>(user)->dispatchTrigger(
                                event.trigger, event.other, static_cast<u32>(event.type));
                        },
                        &engine.scriptHost);
                }
                engine.scriptHost.fixedUpdate(dt);
            }
            // 5. Animation: advance bound skeletons by dt.
            engine.runtimeAnimations.fixedUpdate(dt, engine.world);
            // 6. Audio: camera listener last, after gameplay and animation.
            const ViewInfo view = engine.camera.viewInfo();
            engine.audioSystem.setListener(view.position, view.forward, view.up);
        }

        // Hot reload polling is per rendered frame, never inside the fixed step:
        // the script poll hashes the source with a stack buffer, the asset poll
        // runs only when its interval is due and recooks changed files.
        if (engine.scriptsEnabled) {
            (void)engine.scriptHost.pollHotReload(nullptr);
        }
        if (engine.assetHotReloadEnabled && engine.assetHotReloader.due()) {
            (void)engine.assetHotReloader.poll();
        }

        const f32 alpha = engine.timestep.alpha();
        game.onFrame(*this, engine.timestep.frameSeconds(), alpha);

        // ---- Frame: build the command buffer, then execute it.
        const auto profileStart = std::chrono::steady_clock::now();
        engine.renderer.begin(engine.clearColor);
        engine.world.updateRenderTransforms(alpha);
        const Mat4 viewProjection = engine.camera.viewProjection();
        engine.runtimeAnimations.prepareRender(engine.world, viewProjection);
        const u32 count = engine.world.count();

        for (u32 i = 0; i < count; ++i) {
            if (!engine.world.hasRenderAt(i)) {
                continue;
            }
            const Mat4 &model = engine.world.renderMatrixAt(i);

            // Texture repeat count from the world size of the entity and the
            // scale of its material: a 2 m brick face shows 25 cm bricks, a
            // 20 m lawn shows five repeats, whatever the object.
            const f32 sx = std::sqrt(model.m[0] * model.m[0] + model.m[1] * model.m[1] +
                                     model.m[2] * model.m[2]);
            const f32 sy = std::sqrt(model.m[4] * model.m[4] + model.m[5] * model.m[5] +
                                     model.m[6] * model.m[6]);
            const f32 sz = std::sqrt(model.m[8] * model.m[8] + model.m[9] * model.m[9] +
                                     model.m[10] * model.m[10]);
            const f32 extent = std::fmax(sx, std::fmax(sy, sz));
            const f32 meters = renderer::textureMeters(engine.world.textureAt(i));
            const f32 repeat = extent > 0.0f ? extent / meters : 1.0f;
            u32 assetToken = engine.world.assetTokenAt(i);
            const char *assetPath = engine.world.assetPathAt(i);
            if (assetToken == 0u && assetPath[0] != '\0') {
                assets::AssetError assetError;
                const assets::RuntimeModelHandle loaded =
                    engine.runtimeAssets.loadModel(assetPath, &assetError);
                if (loaded.valid()) {
                    assetToken = loaded.token();
                    engine.world.setAssetTokenRaw(engine.world.entityAt(i), assetToken);
                } else {
                    static bool assetErrorReported = false;
                    if (!assetErrorReported) {
                        assetErrorReported = true;
                        std::fprintf(stderr, "[Renderbud] asset '%s': %s\n", assetPath,
                                     assetError.message);
                    }
                }
            }
            const scene::SkinnedAnimationComponent *skinned =
                engine.world.skinnedAnimationAt(engine.world.entityAt(i));
            const animation::RuntimeAnimHandle animHandle =
                skinned != nullptr && skinned->animatorToken != 0u
                    ? animation::RuntimeAnimHandle::fromToken(skinned->animatorToken)
                    : animation::RuntimeAnimHandle{};
            if (animHandle.valid()) {
                if (!engine.runtimeAnimations.isVisible(animHandle)) {
                    continue;
                }
                const u32 animParts = engine.runtimeAnimations.partCount(animHandle);
                const u32 assetParts = assetToken != 0u
                                           ? engine.runtimeAssets.partCountForToken(assetToken)
                                           : 0u;
                for (u32 p = 0u; p < animParts; ++p) {
                    animation::RuntimeAnimPartRange range;
                    if (!engine.runtimeAnimations.partRange(animHandle, p, range)) {
                        continue;
                    }
                    u32 texture = static_cast<u32>(renderer::TextureId::White);
                    u32 color = 0xCCCCCCu;
                    renderer::Material material;
                    bool doubleSided = false;
                    if (assetToken != 0u && p < assetParts) {
                        const assets::RuntimeDrawPart *part =
                            engine.runtimeAssets.partAt(assetToken, p);
                        if (part != nullptr) {
                            texture = part->texture;
                            color = packColor(part->baseColor);
                            material = renderer::Material{part->roughness, part->metallic,
                                                          part->emissive};
                            material.alphaMode = part->alphaMode;
                            material.alphaCutoff = part->alphaCutoff;
                            material.opacity = part->opacity;
                            material.doubleSided = part->doubleSided;
                            material.emissiveIntensity = part->emissiveIntensity;
                            material.uvScale = part->uvScale;
                            material.preset = part->preset;
                            doubleSided = part->doubleSided;
                        }
                    }
                    engine.renderer.drawImported(range.firstVertex, range.firstIndex,
                                                 range.indexCount, texture, color,
                                                 Mat4::identity(), viewProjection, material,
                                                 doubleSided);
                }
                continue;
            }
            if (assetToken != 0u) {
                const u32 partCount = engine.runtimeAssets.partCountForToken(assetToken);
                u32 p = 0u;
                while (p < partCount) {
                    const assets::RuntimeDrawPart *part =
                        engine.runtimeAssets.partAt(assetToken, p);
                    if (part == nullptr) {
                        ++p;
                        continue;
                    }
                    renderer::LodRange lods[4]{};
                    u32 lodCount = part->lodCount > 0u ? part->lodCount : 1u;
                    if (lodCount > 4u) {
                        lodCount = 4u;
                    }
                    u32 built = 0u;
                    for (u32 l = 0u; l < lodCount; ++l) {
                        const assets::RuntimeDrawPart *lodPart =
                            engine.runtimeAssets.partAt(assetToken, p + l);
                        if (lodPart == nullptr || lodPart->lodGroup != part->lodGroup) {
                            break;
                        }
                        lods[built].firstVertex = lodPart->firstVertex;
                        lods[built].firstIndex = lodPart->firstIndex;
                        lods[built].indexCount = lodPart->indexCount;
                        lods[built].boundsMin = lodPart->boundsMin;
                        lods[built].boundsMax = lodPart->boundsMax;
                        ++built;
                    }
                    if (built == 0u) {
                        ++p;
                        continue;
                    }
                    renderer::Material material{part->roughness, part->metallic,
                                                part->emissive};
                    material.alphaMode = part->alphaMode;
                    material.alphaCutoff = part->alphaCutoff;
                    material.opacity = part->opacity;
                    material.doubleSided = part->doubleSided;
                    material.emissiveIntensity = part->emissiveIntensity;
                    material.uvScale = part->uvScale;
                    material.preset = part->preset;
                    engine.renderer.drawImportedLod(lods, built, part->texture,
                                                    packColor(part->baseColor), model,
                                                    viewProjection, material,
                                                    part->doubleSided);
                    p += built;
                }
                continue;
            }
            if (assetPath[0] != '\0') {
                continue;
            }
            renderer::Material material{engine.world.roughnessAt(i),
                                        engine.world.metallicAt(i),
                                        engine.world.emissiveAt(i)};
            if (const scene::RenderComponent *rc =
                    engine.world.getComponent<scene::RenderComponent>(engine.world.entityAt(i))) {
                material.alphaMode = rc->alphaMode;
                material.alphaCutoff = rc->alphaCutoff;
                material.opacity = rc->opacity;
                material.doubleSided = rc->doubleSided;
                material.emissiveIntensity = rc->emissiveIntensity;
                material.uvScale = rc->uvScale;
                material.preset = rc->preset;
            }
            engine.renderer.draw(engine.geometry, engine.world.meshAt(i),
                                 engine.world.textureAt(i), engine.world.colorAt(i), model,
                                 viewProjection, Vec2(repeat, repeat), meters, material);
        }
        // Bezier patches: cull, sync the cache, submit one draw per patch.
        engine.patches.submit(engine.renderer, viewProjection, engine.camera.position());
        // Terrain: upload the chunk mesh only after an edit, select chunk LODs
        // from the camera distance and draw the active range of every chunk.
        if (engine.world.hasTerrain()) {
            terrain::Terrain &t = engine.world.terrain();
            if (engine.terrainUploadedVersion != t.version()) {
                const terrain::TerrainMesh &mesh = t.mesh();
                if (mesh.vertices.size() <= engine.geometry.terrainVertexCapacity &&
                    mesh.indices.size() <= engine.geometry.terrainIndexCapacity) {
                    std::memcpy(engine.geometry.vertices + engine.geometry.terrainVertexBase,
                                mesh.vertices.data(),
                                mesh.vertices.size() * sizeof(renderer::Vertex));
                    std::memcpy(engine.geometry.indices + engine.geometry.terrainIndexBase,
                                mesh.indices.data(), mesh.indices.size() * sizeof(u32));
                    engine.geometry.terrainVertexCount = static_cast<u32>(mesh.vertices.size());
                    engine.geometry.terrainIndexCount = static_cast<u32>(mesh.indices.size());
                }
                engine.terrainUploadedVersion = t.version();
            }
            t.updateLod(engine.camera.position(), 4.0f);
            renderer::Material terrainMaterial;
            terrainMaterial.roughness = 0.85f;
            terrainMaterial.metallic = 0.0f;
            const Mat4 identity = Mat4::identity();
            const u32 color = packColor(Vec3(1.0f, 1.0f, 1.0f));
            const u32 chunkCount = t.activeChunkCount();
            for (u32 ci = 0u; ci < chunkCount; ++ci) {
                const terrain::TerrainChunk *chunk = t.activeChunk(ci);
                if (chunk == nullptr || chunk->active.indexCount == 0u) {
                    continue;
                }
                engine.renderer.drawImported(
                    engine.geometry.terrainVertexBase + chunk->active.firstVertex,
                    engine.geometry.terrainIndexBase + chunk->active.firstIndex,
                    chunk->active.indexCount, static_cast<u32>(t.material()), color, identity,
                    viewProjection, terrainMaterial, false);
            }
        }

        engine.renderer.end();
        const auto profileRasterStart = std::chrono::steady_clock::now();

        // Sort the scene lights by influence for the current view, capped to
        // the per-pixel light budget (or the default key light).
        renderer::LightBuffer lightBuffer;
        engine.world.buildLightBuffer(engine.camera.position(), lightBuffer);
        bool rendered = false;
        const bool runtimeTexturesActive = engine.runtimeAssets.texturePages().count() > 0u;
        const bool importedOnGpu = engine.gpu != nullptr && engine.gpu->supportsImportedMeshes;
        if (engine.gpuActive &&
            (engine.world.hasTerrain() || runtimeTexturesActive ||
             (engine.runtimeAssets.hasRenderableAssets() && !importedOnGpu))) {
            std::printf("[Renderbud] terrain/runtime assets: CPU rasterizer path active\n");
            engine.gpuActive = false;
            if (engine.gpu->destroy != nullptr) {
                engine.gpu->destroy();
            }
        }
        if (engine.gpuActive) {
            backend::GpuFrame frame{};
            frame.commands = engine.renderer.commands();
            frame.count = engine.renderer.commandCount();
            frame.geometry = &engine.geometry;
            frame.atlas = engine.linearAtlas;
            frame.lights = &lightBuffer;
            frame.skyColor = engine.clearColor;
            frame.view = engine.camera.viewInfo();
            frame.width = engine.config.renderWidth;
            frame.height = engine.config.renderHeight;
            frame.exposure = engine.exposure;
            frame.debugView = engine.debugView;
            const renderer::ShadowConfig shadow = engine.raster.shadowConfig();
            frame.shadowQuality = static_cast<u32>(shadow.quality);
            frame.shadowResolution = shadow.resolution;
            frame.shadowStaticBake = shadow.staticBake;
            frame.target = engine.target;
            if (engine.gpu->execute(frame)) {
                rendered = true;
            } else {
                std::printf("[Renderbud] GPU backend lost, falling back to CPU rasterizer\n");
                engine.gpuActive = false;
                if (engine.gpu->destroy != nullptr) {
                    engine.gpu->destroy();
                }
            }
        }
        if (!rendered) {
            engine.raster.execute(engine.renderer.commands(), engine.renderer.commandCount(),
                                  engine.target, engine.geometry, engine.linearAtlas, lightBuffer,
                                  engine.clearColor, engine.camera.viewInfo(),
                                  engine.runtimeAssets.textureTable());
        }
        const auto profileRasterEnd = std::chrono::steady_clock::now();

        if (engine.benchFrames > 0) {
            using millis = std::chrono::duration<double, std::milli>;
            engine.benchBuildMs += millis(profileRasterStart - profileStart).count();
            engine.benchRasterMs += millis(profileRasterEnd - profileRasterStart).count();
            if (++engine.benchCounter >= engine.benchFrames) {
                const backend::CpuRaster::FrameStats work = engine.raster.frameStats();
                u64 benchTriangles = work.triangles;
                u64 benchPixels = work.pixels;
                if (engine.gpuActive && engine.gpu->stats != nullptr) {
                    backend::GpuStats gpuStats;
                    engine.gpu->stats(gpuStats);
                    const u64 gpuFrames = gpuStats.frames > 0 ? gpuStats.frames : 1;
                    benchTriangles = gpuStats.triangles / gpuFrames;
                    benchPixels = gpuStats.pixels / gpuFrames;
                }
                const double frames = static_cast<double>(engine.benchCounter);
                const double total = engine.benchBuildMs + engine.benchRasterMs;
                std::printf("[bench] %u frames | build %.2f ms | raster %.2f ms"
                            " | total %.2f ms | %.0f fps render"
                            " | %llu triangles, %llu pixels"
                            " | render %ux%u, %u threads\n",
                            static_cast<unsigned>(engine.benchCounter),
                            engine.benchBuildMs / frames, engine.benchRasterMs / frames,
                            total / frames, 1000.0 * frames / total,
                            static_cast<unsigned long long>(benchTriangles),
                            static_cast<unsigned long long>(benchPixels),
                            engine.config.renderWidth, engine.config.renderHeight,
                            static_cast<unsigned>(engine.raster.workerCount() + 1u));
                const renderer::RenderStats rs = engine.renderer.stats();
                std::printf("[render] draws %u -> %u | instances %u | batches %u | "
                            "culledBoxes %u | lod %u/%u/%u/%u\n",
                            static_cast<unsigned>(rs.drawsSubmitted),
                            static_cast<unsigned>(rs.drawCalls),
                            static_cast<unsigned>(rs.instances),
                            static_cast<unsigned>(rs.batches),
                            static_cast<unsigned>(rs.culledBoxes),
                            static_cast<unsigned>(rs.lodSelected[0]),
                            static_cast<unsigned>(rs.lodSelected[1]),
                            static_cast<unsigned>(rs.lodSelected[2]),
                            static_cast<unsigned>(rs.lodSelected[3]));
                std::fflush(stdout);
                engine.window.requestClose();
            }
            continue;
        }

        // UI frame: the engine feeds the back buffer and the platform input,
        // the game draws widgets in onOverlay(), then the context lays out and
        // renders the overlay before the window blit.
        ::apex::ui::Input uiInput;
        uiInput.mouse = Vec2(static_cast<f32>(engine.window.mouseX()),
                             static_cast<f32>(engine.window.mouseY()));
        uiInput.mouseClick = Vec2(static_cast<f32>(engine.window.clickX()),
                                  static_cast<f32>(engine.window.clickY()));
        uiInput.mouseDown = engine.window.mouseDown(0);
        uiInput.mousePressed = engine.window.mouseClicked(0);
        for (u32 k = 0; k < 256u; ++k) {
            uiInput.keys[k] = engine.window.keyDown(static_cast<int>(k));
        }
        uiInput.nextChar = [](void *user) -> char {
            return static_cast<platform::Window *>(user)->nextChar();
        };
        uiInput.charUser = &engine.window;
        platform::GamepadState pad;
        platform::pollGamepad(pad);
        uiInput.gamepad.connected = pad.connected;
        uiInput.gamepad.leftX = pad.leftX;
        uiInput.gamepad.leftY = pad.leftY;
        uiInput.gamepad.up = pad.up;
        uiInput.gamepad.down = pad.down;
        uiInput.gamepad.left = pad.left;
        uiInput.gamepad.right = pad.right;
        uiInput.gamepad.confirm = pad.confirm;
        uiInput.gamepad.cancel = pad.cancel;
        engine.uiSystem.beginFrame(engine.target, engine.config.renderWidth,
                                   engine.config.renderHeight, uiInput);
        game.onOverlay(*this);
        engine.uiSystem.endFrame();
        if (engine.gpuActive) {
            if (!engine.gpu->present()) {
                std::printf("[Renderbud] GPU present failed, falling back to CPU rasterizer\n");
                engine.gpuActive = false;
                if (engine.gpu->destroy != nullptr) {
                    engine.gpu->destroy();
                }
                engine.window.present();
            }
        } else {
            engine.window.present();
        }
        if (std::getenv("APEX_PROFILE") != nullptr) {
            static double buildMs = 0.0;
            static double rasterMs = 0.0;
            static double restMs = 0.0;
            static u32 frames = 0;
            const auto profileEnd = std::chrono::steady_clock::now();
            using ms = std::chrono::duration<double, std::milli>;
            rasterMs += ms(profileRasterEnd - profileRasterStart).count();
            buildMs += ms(profileRasterStart - profileStart).count();
            restMs += ms(profileEnd - profileRasterEnd).count();
            if (++frames == 120u) {
                const backend::CpuRaster::FrameStats work = engine.raster.frameStats();
                std::fprintf(stderr,
                             "[profile] build %.2f ms | raster %.2f ms | overlay+blit %.2f ms"
                             " | %llu triangles, %llu pixels"
                             " | patches %u tesselles, %u en cache, %u hors champ\n",
                             buildMs / 120.0, rasterMs / 120.0, restMs / 120.0,
                             static_cast<unsigned long long>(work.triangles),
                             static_cast<unsigned long long>(work.pixels),
                             static_cast<unsigned>(engine.patches.stats().tessellated),
                             static_cast<unsigned>(engine.patches.stats().cached),
                             static_cast<unsigned>(engine.patches.stats().culled));
                buildMs = rasterMs = restMs = 0.0;
                frames = 0;
            }
        }

        if (engine.shotPath != nullptr && ++engine.shotCounter >= engine.shotFrames) {
            saveBmp(engine.shotPath, engine.target, engine.config.renderWidth,
                    engine.config.renderHeight);
            engine.shotPath = nullptr;
            engine.window.requestClose();
        }

        engine.stats.sample(engine.timestep.frameSeconds());
        if (engine.stats.titleDue()) {
            formatWindowTitle(title, sizeof(title), engine.stats.fps(),
                              engine.stats.frameMs(), engine.arena.used(), engine.status);
            engine.window.setTitle(title);
        }
    }

    game.onShutdown(*this);
    return true;
}

void Engine::quit() noexcept
{
    if (impl_ != nullptr) {
        impl_->window.requestClose();
    }
}

bool Engine::isKeyDown(Key key) const noexcept
{
    return impl_ != nullptr && impl_->window.keyDown(static_cast<int>(key));
}

void Engine::setMouseCaptured(bool captured) noexcept
{
    // A documentation capture must not take the pointer away from the person
    // using the machine: in shot mode the game keeps its starting camera.
    if (impl_ != nullptr && impl_->shotPath == nullptr) {
        impl_->window.captureMouse(captured);
    }
}

Vec2 Engine::mouseDelta() const noexcept
{
    if (impl_ == nullptr || impl_->shotPath != nullptr) {
        return Vec2(0.0f, 0.0f);
    }
    return Vec2(impl_->window.mouseDeltaX(), impl_->window.mouseDeltaY());
}

Vec2 Engine::mousePosition() const noexcept
{
    if (impl_ == nullptr) {
        return Vec2(0.0f, 0.0f);
    }
    return Vec2(static_cast<f32>(impl_->window.mouseX()),
                static_cast<f32>(impl_->window.mouseY()));
}

Vec2 Engine::mouseClickPosition() const noexcept
{
    if (impl_ == nullptr) {
        return Vec2(0.0f, 0.0f);
    }
    return Vec2(static_cast<f32>(impl_->window.clickX()),
                static_cast<f32>(impl_->window.clickY()));
}

bool Engine::isMouseDown(MouseButton button) const noexcept
{
    return impl_ != nullptr && impl_->window.mouseDown(static_cast<int>(button));
}

bool Engine::mouseClicked(MouseButton button) const noexcept
{
    return impl_ != nullptr && impl_->window.mouseClicked(static_cast<int>(button));
}

World &Engine::world() noexcept
{
    return impl_->world;
}

Camera &Engine::camera() noexcept
{
    return impl_->camera;
}

::apex::audio::Audio &Engine::audio() noexcept
{
    return impl_->audioSystem;
}

::apex::ui::Context &Engine::ui() noexcept
{
    return impl_->uiSystem;
}

renderer::PatchScene &Engine::patches() noexcept
{
    return impl_->patches;
}

assets::RuntimeAssets &Engine::assets() noexcept
{
    return impl_->runtimeAssets;
}

animation::RuntimeAnimator &Engine::animations() noexcept
{
    return impl_->runtimeAnimations;
}

bool Engine::enablePhysics(const physics::PhysicsConfig &config) noexcept
{
    if (impl_ == nullptr) {
        return false;
    }
    if (impl_->physicsEnabled) {
        return true;
    }
    if (!impl_->physicsWorld.init(config)) {
        return false;
    }
    if (!impl_->sceneBridge.init(impl_->physicsWorld, impl_->config.entityCapacity)) {
        impl_->physicsWorld.clear();
        return false;
    }
    impl_->physicsEnabled = true;
    return true;
}

physics::PhysicsWorld *Engine::physics() noexcept
{
    return impl_ != nullptr && impl_->physicsEnabled ? &impl_->physicsWorld : nullptr;
}

const physics::PhysicsWorld *Engine::physics() const noexcept
{
    return impl_ != nullptr && impl_->physicsEnabled ? &impl_->physicsWorld : nullptr;
}

bool Engine::loadScript(const char *path, script::ScriptError *error) noexcept
{
    if (impl_ == nullptr || path == nullptr) {
        return false;
    }
    if (!impl_->scriptsEnabled) {
        impl_->scriptBindings.attachEngine(*this);
        impl_->scriptHost.init(&impl_->scriptBindings);
    }
    if (!impl_->scriptHost.load(path, error)) {
        if (!impl_->scriptsEnabled) {
            impl_->scriptHost.shutdown();
        }
        return false;
    }
    impl_->scriptsEnabled = true;
    return true;
}

script::ScriptHost *Engine::scripts() noexcept
{
    return impl_ != nullptr && impl_->scriptsEnabled ? &impl_->scriptHost : nullptr;
}

const script::ScriptHost *Engine::scripts() const noexcept
{
    return impl_ != nullptr && impl_->scriptsEnabled ? &impl_->scriptHost : nullptr;
}

bool Engine::enableAssetHotReload(const char *sourceDir,
                                  const assets::CookOptions &options) noexcept
{
    if (impl_ == nullptr) {
        return false;
    }
    if (impl_->assetHotReloadEnabled) {
        return true;
    }
    impl_->assetHotReloader.setCallback(&assetHotReloadCallback, &impl_->runtimeAssets);
    if (!impl_->assetHotReloader.init(sourceDir, options)) {
        impl_->assetHotReloader.setCallback(nullptr, nullptr);
        return false;
    }
    impl_->assetHotReloadEnabled = true;
    return true;
}

Entity Engine::spawnModel(const char *path, Vec3 position, Vec3 scale,
                          assets::AssetError *error) noexcept
{
    if (impl_ == nullptr) {
        return Entity::invalid();
    }
    const assets::RuntimeModelHandle handle =
        impl_->runtimeAssets.loadModel(path, error);
    if (!handle.valid()) {
        return Entity::invalid();
    }
    const Entity entity =
        impl_->world.spawnModelAsset(path, handle.token(), position, scale);
    if (!entity.valid()) {
        (void)impl_->runtimeAssets.releaseModel(handle);
    }
    return entity;
}

Entity Engine::spawnModel(assets::RuntimeModelHandle handle, Vec3 position,
                          Vec3 scale) noexcept
{
    if (impl_ == nullptr || !impl_->runtimeAssets.addRefModel(handle)) {
        return Entity::invalid();
    }
    const Entity entity = impl_->world.spawnModelAsset(
        impl_->runtimeAssets.modelPath(handle), handle.token(), position, scale);
    if (!entity.valid()) {
        (void)impl_->runtimeAssets.releaseModel(handle);
    }
    return entity;
}

Entity Engine::spawnAnimatedModel(const char *path, Vec3 position, Vec3 scale,
                                  assets::AssetError *error) noexcept
{
    if (impl_ == nullptr) {
        return Entity::invalid();
    }
    const assets::RuntimeModelHandle handle =
        impl_->runtimeAssets.loadModel(path, error);
    if (!handle.valid()) {
        return Entity::invalid();
    }
    const assets::ModelData *data = impl_->runtimeAssets.modelData(handle);
    const Entity entity = impl_->world.spawnModelAsset(path, handle.token(), position, scale);
    if (data == nullptr || !entity.valid()) {
        (void)impl_->runtimeAssets.releaseModel(handle);
        if (entity.valid()) {
            impl_->world.destroyEntity(entity);
        }
        return Entity::invalid();
    }
    const animation::RuntimeAnimHandle anim =
        impl_->runtimeAnimations.bind(entity.index, entity.generation, *data);
    if (!anim.valid()) {
        impl_->world.destroyEntity(entity);
        (void)impl_->runtimeAssets.releaseModel(handle);
        if (error != nullptr) {
            assets::clearAssetError(error);
            assets::setAssetError(error, assets::AssetErrorCode::Validation, path,
                                  "animation: model has no skinned mesh or skin");
        }
        return Entity::invalid();
    }
    scene::SkinnedAnimationComponent component;
    component.animatorToken = anim.token();
    component.loop = true;
    component.speed = 1.0f;
    component.applyRootMotion = true;
    impl_->world.setSkinnedAnimation(entity, component);
    return entity;
}

void Engine::setClearColor(Vec3 rgb) noexcept
{
    if (impl_ != nullptr) {
        impl_->clearColor = rgb;
    }
}

void Engine::setExposure(f32 exposure) noexcept
{
    if (impl_ != nullptr && exposure > 0.0f) {
        impl_->exposure = exposure;
        impl_->raster.setExposure(exposure);
    }
}

void Engine::setShadowQuality(u32 quality) noexcept
{
    if (impl_ != nullptr) {
        const u32 clamped = quality > 3u ? 3u : quality;
        impl_->config.shadowQuality = clamped;
        impl_->raster.setShadowQuality(static_cast<renderer::ShadowQuality>(clamped));
    }
}

void Engine::setShadowResolution(u32 resolution) noexcept
{
    if (impl_ != nullptr) {
        impl_->raster.setShadowResolution(resolution);
    }
}

void Engine::setBloomQuality(u32 quality) noexcept
{
    if (impl_ != nullptr) {
        impl_->raster.setBloomQuality(quality);
    }
}

void Engine::setSsaoQuality(u32 quality) noexcept
{
    if (impl_ != nullptr) {
        impl_->raster.setSsaoQuality(quality);
    }
}

void Engine::setFxaaEnabled(bool enabled) noexcept
{
    if (impl_ != nullptr) {
        impl_->raster.setFxaaEnabled(enabled);
    }
}

void Engine::setOcclusionEnabled(bool enabled) noexcept
{
    if (impl_ != nullptr) {
        impl_->raster.setOcclusionEnabled(enabled);
    }
}

physics::BodyId Engine::terrainPhysicsBody() const noexcept
{
    if (impl_ == nullptr || !impl_->physicsEnabled) {
        return physics::kInvalidBody;
    }
    return static_cast<physics::BodyId>(impl_->terrainBodyId);
}

void Engine::setViewport(i32 x, i32 y, i32 width, i32 height) noexcept
{
    if (impl_ != nullptr) {
        impl_->raster.setScissor(x, y, width, height);
    }
}

void Engine::setStatus(const char *text) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    char *dst = impl_->status;
    constexpr usize capacity = sizeof(impl_->status);
    usize i = 0;
    if (text != nullptr) {
        for (; text[i] != '\0' && i + 1 < capacity; ++i) {
            dst[i] = text[i];
        }
    }
    dst[i] = '\0';
}

u32 Engine::fps() const noexcept
{
    return impl_ != nullptr ? impl_->stats.fps() : 0;
}

f32 Engine::frameMs() const noexcept
{
    return impl_ != nullptr ? impl_->stats.frameMs() : 0.0f;
}

renderer::RenderStats Engine::renderStats() const noexcept
{
    return impl_ != nullptr ? impl_->renderer.stats() : renderer::RenderStats{};
}

void Engine::fillRect(i32 x, i32 y, i32 width, i32 height, Vec3 color) noexcept
{
    if (impl_ == nullptr || impl_->target == nullptr) {
        return;
    }
    const backend::overlay::Clip clip{0, 0, static_cast<i32>(impl_->config.renderWidth),
                                      static_cast<i32>(impl_->config.renderHeight)};
    backend::overlay::fillRect(impl_->target, impl_->config.renderWidth,
                               impl_->config.renderHeight, clip, static_cast<f32>(x),
                               static_cast<f32>(y), static_cast<f32>(width),
                               static_cast<f32>(height), packColor(color), 255u);
}

void Engine::drawText(i32 x, i32 y, Vec3 color, const char *text, i32 pixelSize,
                      bool bold) noexcept
{
    if (impl_ == nullptr || impl_->target == nullptr) {
        return;
    }
    impl_->uiSystem.drawTextPixels(impl_->target, impl_->config.renderWidth,
                                   impl_->config.renderHeight, x, y, text, pixelSize,
                                   packColor(color), 255u, bold);
}

i32 Engine::textWidth(const char *text, i32 pixelSize) const noexcept
{
    return impl_ != nullptr ? impl_->uiSystem.textWidth(text, pixelSize) : 0;
}

char Engine::nextChar() noexcept
{
    return impl_ != nullptr ? impl_->window.nextChar() : 0;
}

usize Engine::arenaUsedBytes() const noexcept
{
    return impl_ != nullptr ? impl_->arena.used() : 0;
}

const char *Engine::renderMode() const noexcept
{
    if (impl_ != nullptr && impl_->gpuActive && impl_->gpu != nullptr) {
        return impl_->gpu->name;
    }
    return "CPU rasterizer";
}

const Config &Engine::config() const noexcept
{
    return impl_->config;
}

} // namespace apex
