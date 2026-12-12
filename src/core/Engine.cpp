#include "apex/ApexCore.h"

#include <cstdio>

#include "core/FixedTimestep.h"
#include "core/FrameStats.h"
#include "core/Window.h"
#include "memory/ArenaAllocator.h"
#include "renderer/GL.h"
#include "renderer/Renderer.h"

namespace apex {

// Engine internals. Kept out of the public header so game code never includes
// the OpenGL loader.
struct Engine::Impl {
    explicit Impl(const Config &cfg) noexcept
        : arena(cfg.arenaBytes),
          config(cfg)
    {
    }

    // One allocation for the whole engine object graph, created in init().
    // Everything that grows at run time comes from the arena below.
    memory::ArenaAllocator arena;
    Config config;
    core::Window window;
    renderer::Renderer renderer;
    core::World world;
    math::Camera camera;
    core::FixedTimestep timestep{apex::kFixedTimestep};
    core::FrameStats stats;

    // Game-provided title suffix, copied so no pointer outlives the call.
    char status[96]{};
    u32 viewportWidth = 0;
    u32 viewportHeight = 0;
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
    if (cfg.width == 0) {
        cfg.width = 1280;
    }
    if (cfg.height == 0) {
        cfg.height = 720;
    }
    if (cfg.entityCapacity == 0) {
        cfg.entityCapacity = 1;
    }
    if (cfg.entityCapacity > core::World::kMaxEntities) {
        cfg.entityCapacity = core::World::kMaxEntities;
    }
    if (cfg.title == nullptr) {
        cfg.title = "ApexCore";
    }

    auto *impl = new Impl(cfg);

    if (!impl->window.create(cfg.width, cfg.height, cfg.title)) {
        delete impl;
        return false;
    }

    // The renderer is initialised first: it reads the shader sources into the
    // arena, compiles them and resets the arena before returning.
    if (!impl->renderer.init(impl->arena)) {
        std::fprintf(stderr, "[ApexCore] renderer initialisation failed\n");
        impl->window.destroy();
        delete impl;
        return false;
    }

    if (!impl->world.init(impl->arena, cfg.entityCapacity)) {
        std::fprintf(stderr, "[ApexCore] world initialisation failed\n");
        impl->renderer.shutdown();
        impl->window.destroy();
        delete impl;
        return false;
    }

    impl->camera.lookFrom(glm::vec3(0.0f, 14.0f, 26.0f), glm::vec3(0.0f, 2.0f, 0.0f));

    const GLubyte *glVersion = glGetString(GL_VERSION);
    const GLubyte *glRenderer = glGetString(GL_RENDERER);
    std::printf("[ApexCore] %s | %s\n",
                glVersion != nullptr ? reinterpret_cast<const char *>(glVersion) : "?",
                glRenderer != nullptr ? reinterpret_cast<const char *>(glRenderer) : "?");
    std::printf("[ApexCore] arena %.2f Mo, %u entity slots, %zu bytes of SoA state\n",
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
    impl_->renderer.shutdown();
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

    // 160-byte stack buffer: formatting the title never touches the heap.
    char title[160];

    while (!engine.window.shouldClose()) {
        engine.window.pollEvents();
        if (engine.window.isKeyPressed(core::kKeyEscape)) {
            engine.window.requestClose();
        }

        // Window resize: the camera keeps the pixels square.
        const u32 width = engine.window.width();
        const u32 height = engine.window.height();
        if (width != engine.viewportWidth || height != engine.viewportHeight) {
            engine.viewportWidth = width;
            engine.viewportHeight = height;
            engine.camera.setAspect(static_cast<f32>(width) / static_cast<f32>(height));
        }

        engine.timestep.beginFrame();

        // Simulation: zero or more exact 1/60 s steps.
        while (engine.timestep.nextStep()) {
            engine.world.beginStep();
            game.onFixedUpdate(*this, engine.timestep.stepSeconds());
        }

        // Rendering: uncapped, interpolated between the last two states.
        engine.renderer.drawWorld(engine.world, engine.timestep.alpha(), engine.camera,
                                  engine.window.width(), engine.window.height());
        engine.window.swapBuffers();

        engine.stats.sample(engine.timestep.frameSeconds());
        if (engine.stats.titleDue()) {
            core::formatWindowTitle(title, sizeof(title), engine.stats.fps(),
                                    engine.stats.frameMs(), engine.arena.used(),
                                    engine.status);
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
    return impl_ != nullptr && impl_->window.isKeyPressed(static_cast<int>(key));
}

void Engine::setMouseCaptured(bool captured) noexcept
{
    if (impl_ != nullptr) {
        impl_->window.setCursorCaptured(captured);
    }
}

glm::vec2 Engine::mouseDelta() const noexcept
{
    if (impl_ == nullptr) {
        return glm::vec2(0.0f);
    }
    return glm::vec2(impl_->window.mouseDeltaX(), impl_->window.mouseDeltaY());
}

bool Engine::isMouseDown(MouseButton button) const noexcept
{
    return impl_ != nullptr && impl_->window.isMouseButtonDown(static_cast<int>(button));
}

bool Engine::mouseClicked(MouseButton button) const noexcept
{
    return impl_ != nullptr && impl_->window.wasMouseButtonPressed(static_cast<int>(button));
}

World &Engine::world() noexcept
{
    return impl_->world;
}

Camera &Engine::camera() noexcept
{
    return impl_->camera;
}

void Engine::setGridVisible(bool visible) noexcept
{
    if (impl_ != nullptr) {
        impl_->renderer.setGridVisible(visible);
    }
}

void Engine::setClearColor(glm::vec3 rgb) noexcept
{
    if (impl_ != nullptr) {
        impl_->renderer.setClearColor(rgb.r, rgb.g, rgb.b);
    }
}

void Engine::setStatus(const char *text) noexcept
{
    if (impl_ == nullptr) {
        return;
    }

    // Plain copy into a fixed buffer: no std::string, no allocation, and the
    // caller can pass a stack buffer that dies right after the call.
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

usize Engine::arenaUsedBytes() const noexcept
{
    return impl_ != nullptr ? impl_->arena.used() : 0;
}

const Config &Engine::config() const noexcept
{
    // init() always runs before the getters are reachable, and the reference
    // must stay valid for the lifetime of the engine.
    return impl_->config;
}

} // namespace apex
