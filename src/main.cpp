// ApexCore entry point.
//
// Memory rules enforced in this file and in the frame path:
//   * no new / malloc / std::vector / std::string inside update() or draw
//   * every buffer is reserved at start-up (arena + static pools)
//   * one OS allocation for the arena, one static pool for GPU handles

#include <cstdio>

#include "core/FixedTimestep.h"
#include "core/FrameStats.h"
#include "core/Types.h"
#include "core/Window.h"
#include "core/World.h"
#include "memory/ArenaAllocator.h"
#include "renderer/GL.h"
#include "renderer/Renderer.h"

namespace {

constexpr apex::u32 kEntityCount = 1024;
constexpr apex::u32 kWindowWidth = 1280;
constexpr apex::u32 kWindowHeight = 720;

// 8 MiB of linear memory, reserved once. The world uses 32 KiB of it; the rest
// is headroom for mesh/texture staging data that is uploaded and released.
constexpr apex::usize kArenaBytes = 8u * 1024u * 1024u;

} // namespace

int main()
{
    apex::memory::ArenaAllocator arena(kArenaBytes);

    apex::core::Window window;
    if (!window.create(kWindowWidth, kWindowHeight, "ApexCore")) {
        return 1;
    }

    // The renderer is initialised first: it compiles the shaders from arena
    // memory and resets the arena before returning.
    apex::renderer::Renderer renderer;
    if (!renderer.init(arena)) {
        std::fprintf(stderr, "[ApexCore] renderer initialisation failed\n");
        window.destroy();
        return 1;
    }

    apex::core::World world;
    if (!world.init(arena, kEntityCount)) {
        std::fprintf(stderr, "[ApexCore] world initialisation failed\n");
        renderer.shutdown();
        window.destroy();
        return 1;
    }

    const GLubyte *glVersion = glGetString(GL_VERSION);
    const GLubyte *glRenderer = glGetString(GL_RENDERER);
    std::printf("[ApexCore] %s | %s\n",
                glVersion != nullptr ? reinterpret_cast<const char *>(glVersion) : "?",
                glRenderer != nullptr ? reinterpret_cast<const char *>(glRenderer) : "?");
    std::printf("[ApexCore] arena %.2f Mo reserved, %zu entities, %zu bytes of SoA state\n",
                static_cast<double>(arena.capacity()) / (1024.0 * 1024.0),
                static_cast<size_t>(world.count()), static_cast<size_t>(world.byteSize()));

    apex::core::FixedTimestep timestep(apex::kFixedTimestep);
    apex::core::FrameStats stats;

    // Stack buffer, 160 bytes: formatting the title never touches the heap.
    char title[160];

    while (!window.shouldClose()) {
        window.pollEvents();
        if (window.isKeyPressed(apex::core::kKeyEscape)) {
            window.requestClose();
            break;
        }

        timestep.beginFrame();

        // Simulation: zero or more exact 1/60 s steps.
        while (timestep.nextStep()) {
            world.update(apex::kFixedTimestep);
        }

        // Rendering: uncapped, interpolated between the last two states.
        renderer.drawWorld(world, timestep.alpha(), window.width(), window.height());
        window.swapBuffers();

        stats.sample(timestep.frameSeconds());
        if (stats.titleDue()) {
            apex::core::formatWindowTitle(title, sizeof(title), stats.fps(),
                                          stats.frameMs(), arena.used());
            window.setTitle(title);
        }
    }

    renderer.shutdown();
    window.destroy();
    return 0;
}
