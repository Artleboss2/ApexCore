#include "apex/ApexCore.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "backend_cpu/cpu_raster.h"
#include "backend_gpu/gpu_backend.h"
#include "core/arena.h"
#include "core/fixed_timestep.h"
#include "core/frame_stats.h"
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
    }

    // One allocation for the whole engine graph. Everything else is carved from
    // the arena: geometry, atlas, command buffer, world arrays, depth buffer.
    memory::ArenaAllocator arena;
    Config config;

    platform::Window window;
    renderer::Geometry geometry;
    renderer::Renderer renderer;
    // Tessellated Bezier patches, cached across frames.
    renderer::PatchScene patches;
    backend::CpuRaster raster;
    u32 *atlas = nullptr;
    u32 *target = nullptr; // window-owned back buffer, zero copy

    World world;
    Camera camera;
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
        cfg.title = "ApexCore";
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

    auto *impl = new Impl(cfg);

    if (!impl->window.create(cfg.title, cfg.width, cfg.height)) {
        std::fprintf(stderr, "[ApexCore] cannot create the window\n");
        delete impl;
        return false;
    }

    if (!renderer::buildGeometry(impl->arena, impl->geometry)) {
        std::fprintf(stderr, "[ApexCore] geometry build failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    impl->atlas = renderer::buildTextureAtlas(impl->arena);
    if (impl->atlas == nullptr) {
        std::fprintf(stderr, "[ApexCore] texture atlas build failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    // Two frame markers, one command per entity and one per patch, plus a
    // little headroom.
    if (!impl->renderer.init(impl->arena,
                             cfg.entityCapacity + renderer::kPatchMaxInstances + 8u)) {
        std::fprintf(stderr, "[ApexCore] command buffer allocation failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    // The patch cache writes into the spare room of the shared arrays, so it
    // reserves nothing of its own.
    if (!impl->patches.init(impl->arena, impl->geometry)) {
        std::fprintf(stderr, "[ApexCore] patch cache init failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    if (!impl->raster.init(impl->arena, cfg.renderWidth, cfg.renderHeight)) {
        std::fprintf(stderr, "[ApexCore] depth buffer allocation failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    if (!impl->world.init(impl->arena, cfg.entityCapacity)) {
        std::fprintf(stderr, "[ApexCore] world allocation failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    impl->target = impl->window.backBuffer(cfg.renderWidth, cfg.renderHeight);
    if (impl->target == nullptr) {
        std::fprintf(stderr, "[ApexCore] back buffer creation failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    impl->camera.lookFrom(Vec3(0.0f, 12.0f, 20.0f), Vec3(0.0f, 2.0f, 0.0f));

    const backend::GpuBackend *gpu = backend::gpuBackend();
    std::printf("[ApexCore] mode: %s | render %ux%u | window %ux%u\n",
                gpu != nullptr ? gpu->name : "CPU rasterizer (software)",
                cfg.renderWidth, cfg.renderHeight, cfg.width, cfg.height);
    std::printf("[ApexCore] arena %.2f Mo, %u slots, %zu bytes of scene state\n",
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
        }

        engine.timestep.beginFrame();

        while (engine.timestep.nextStep()) {
            engine.world.beginStep();
            game.onFixedUpdate(*this, engine.timestep.stepSeconds());
        }

        // ---- Frame: build the command buffer, then execute it.
        const auto profileStart = std::chrono::steady_clock::now();
        engine.renderer.begin(engine.clearColor);
        const f32 alpha = engine.timestep.alpha();
        const Mat4 viewProjection = engine.camera.viewProjection();
        const u32 count = engine.world.count();

        for (u32 i = 0; i < count; ++i) {
            Vec3 position;
            Vec3 rotation;
            engine.world.renderState(i, alpha, position, rotation);
            const Vec3 scale = engine.world.scaleAt(i);

            const Mat4 model = Mat4::translation(position) * Mat4::rotationY(rotation.y) *
                               Mat4::rotationX(rotation.x) * Mat4::rotationZ(rotation.z) *
                               Mat4::scaling(scale);

            // Texture repeat count from the size of the entity and the scale of
            // its material: a 2 m brick face shows 25 cm bricks, a 20 m lawn
            // shows five repeats, whatever the object.
            const f32 extent = std::fmax(std::fabs(scale.x),
                                         std::fmax(std::fabs(scale.y), std::fabs(scale.z)));
            const f32 meters = renderer::textureMeters(engine.world.textureAt(i));
            const f32 repeat = extent > 0.0f ? extent / meters : 1.0f;
            engine.renderer.draw(engine.geometry, engine.world.meshAt(i),
                                 engine.world.textureAt(i), engine.world.colorAt(i), model,
                                 viewProjection, Vec2(repeat, repeat), meters);
        }
        // Bezier patches: cull, sync the cache, submit one draw per patch.
        engine.patches.submit(engine.renderer, viewProjection, engine.camera.position());

        engine.renderer.end();
        const auto profileRasterStart = std::chrono::steady_clock::now();

        engine.raster.execute(engine.renderer.commands(), engine.renderer.commandCount(),
                              engine.target, engine.geometry, engine.atlas, engine.clearColor,
                              engine.camera.position());
        const auto profileRasterEnd = std::chrono::steady_clock::now();

        if (engine.benchFrames > 0) {
            using millis = std::chrono::duration<double, std::milli>;
            engine.benchBuildMs += millis(profileRasterStart - profileStart).count();
            engine.benchRasterMs += millis(profileRasterEnd - profileRasterStart).count();
            if (++engine.benchCounter >= engine.benchFrames) {
                const backend::CpuRaster::FrameStats work = engine.raster.frameStats();
                const double frames = static_cast<double>(engine.benchCounter);
                const double total = engine.benchBuildMs + engine.benchRasterMs;
                std::printf("[bench] %u frames | build %.2f ms | raster %.2f ms"
                            " | total %.2f ms | %.0f fps render"
                            " | %llu triangles, %llu pixels"
                            " | render %ux%u, %u threads\n",
                            static_cast<unsigned>(engine.benchCounter),
                            engine.benchBuildMs / frames, engine.benchRasterMs / frames,
                            total / frames, 1000.0 * frames / total,
                            static_cast<unsigned long long>(work.triangles),
                            static_cast<unsigned long long>(work.pixels),
                            engine.config.renderWidth, engine.config.renderHeight,
                            static_cast<unsigned>(engine.raster.workerCount() + 1u));
                std::fflush(stdout);
                engine.window.requestClose();
            }
            continue;
        }

        game.onOverlay(*this);
        engine.window.present();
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

renderer::PatchScene &Engine::patches() noexcept
{
    return impl_->patches;
}

void Engine::setClearColor(Vec3 rgb) noexcept
{
    if (impl_ != nullptr) {
        impl_->clearColor = rgb;
    }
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

void Engine::fillRect(i32 x, i32 y, i32 width, i32 height, Vec3 color) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    impl_->window.fillRect(x, y, width, height, packColor(color));
}

void Engine::drawText(i32 x, i32 y, Vec3 color, const char *text, i32 pixelSize,
                      bool bold) noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    impl_->window.drawText(x, y, packColor(color), text, pixelSize, bold);
}

i32 Engine::textWidth(const char *text, i32 pixelSize) const noexcept
{
    return impl_ != nullptr ? impl_->window.textWidth(text, pixelSize) : 0;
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
    return "CPU rasterizer";
}

const Config &Engine::config() const noexcept
{
    return impl_->config;
}

} // namespace apex
