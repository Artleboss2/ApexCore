// ApexSceneCheck: parses scene files and prints what the engine got.
//
// Proof that the scene language works without a window, a keyboard or a person:
//   ApexSceneCheck scenes/second.apex
// It prints the entity count, the line count, malformed lines and every entity
// the parser spawned, so a CI job or a human can read the result.

#include <cstdio>
#include <cstdlib>

#include "apex/Renderbud.h"
#include "core/arena.h"
#include "editor/SceneParser.h"

namespace {

char *readFile(const char *path, apex::u32 &size) noexcept
{
    size = 0;
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        return nullptr;
    }
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        return nullptr;
    }
    const long length = std::ftell(file);
    if (length <= 0) {
        std::fclose(file);
        return nullptr;
    }
    std::rewind(file);
    auto *text = static_cast<char *>(std::malloc(static_cast<size_t>(length) + 1u));
    if (text == nullptr) {
        std::fclose(file);
        return nullptr;
    }
    const size_t read = std::fread(text, 1, static_cast<size_t>(length), file);
    std::fclose(file);
    text[read] = '\0';
    size = static_cast<apex::u32>(read);
    return text;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::printf("usage: ApexSceneCheck <scene.apex> [other.apex ...]\n");
        return 2;
    }

    int failures = 0;

    for (int file = 1; file < argc; ++file) {
        apex::u32 size = 0;
        char *text = readFile(argv[file], size);
        if (text == nullptr) {
            std::printf("[fail] %s: cannot read the file\n", argv[file]);
            ++failures;
            continue;
        }

        apex::memory::ArenaAllocator arena(4u * 1024u * 1024u);
        apex::World world;
        if (!world.init(arena, 1024)) {
            std::printf("[fail] %s: world allocation failed\n", argv[file]);
            std::free(text);
            ++failures;
            continue;
        }

        const apex::editor::SceneStats stats =
            apex::editor::parseScene(text, size, world);
        std::free(text);

        std::printf("%s: %u entities, %u lines, %u malformed\n", argv[file],
                    static_cast<unsigned>(stats.entities),
                    static_cast<unsigned>(stats.lines),
                    static_cast<unsigned>(stats.malformed));

        for (apex::u32 i = 0; i < world.count(); ++i) {
            if (!world.isAlive(i)) {
                continue;
            }
            const apex::Entity entity = world.entityAt(i);
            const apex::Vec3 position = world.worldPosition(entity);
            const apex::Vec3 scale = world.localScale(entity);
            const apex::Entity parent = world.parentOf(entity);
            std::printf("  %2u  %-8s %-8s pos %6.2f %6.2f %6.2f   size %6.2f %6.2f %6.2f%s%.16s\n",
                        static_cast<unsigned>(i),
                        apex::editor::meshName(world.meshAt(i)),
                        apex::editor::textureName(world.textureAt(i)),
                        static_cast<double>(position.x), static_cast<double>(position.y),
                        static_cast<double>(position.z), static_cast<double>(scale.x),
                        static_cast<double>(scale.y), static_cast<double>(scale.z),
                        parent.valid() ? "  parent " : "  ",
                        world.nameOf(entity));
        }

        if (stats.entities == 0 || stats.malformed > 0) {
            ++failures;
        }
    }

    return failures == 0 ? 0 : 1;
}
