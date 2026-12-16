#include "editor/SceneParser.h"

#include <cstdlib>
#include <cstring>

#include "apex/Renderbud.h"

namespace apex::editor {

namespace {

constexpr u32 kMaxTokens = 12;

bool parseMesh(const char *token, renderer::MeshId &mesh) noexcept
{
    if (std::strcmp(token, "box") == 0) {
        mesh = renderer::MeshId::Box;
    } else if (std::strcmp(token, "sphere") == 0) {
        mesh = renderer::MeshId::Sphere;
    } else if (std::strcmp(token, "cylinder") == 0) {
        mesh = renderer::MeshId::Cylinder;
    } else if (std::strcmp(token, "quad") == 0) {
        mesh = renderer::MeshId::Quad;
    } else if (std::strcmp(token, "car") == 0) {
        mesh = renderer::MeshId::CarBody;
    } else if (std::strcmp(token, "canopy") == 0) {
        mesh = renderer::MeshId::CarCanopy;
    } else if (std::strcmp(token, "crate") == 0) {
        mesh = renderer::MeshId::Prop;
    } else {
        return false;
    }
    return true;
}

renderer::TextureId parseTexture(const char *token) noexcept
{
    if (std::strcmp(token, "checker") == 0) {
        return renderer::TextureId::Checker;
    }
    if (std::strcmp(token, "brick") == 0) {
        return renderer::TextureId::Brick;
    }
    if (std::strcmp(token, "grass") == 0) {
        return renderer::TextureId::Grass;
    }
    if (std::strcmp(token, "asphalt") == 0) {
        return renderer::TextureId::Asphalt;
    }
    if (std::strcmp(token, "metal") == 0) {
        return renderer::TextureId::Metal;
    }
    if (std::strcmp(token, "target") == 0) {
        return renderer::TextureId::Target;
    }
    if (std::strcmp(token, "wood") == 0) {
        return renderer::TextureId::Wood;
    }
    return renderer::TextureId::White;
}

} // namespace

SceneStats parseScene(const char *text, u32 length, World &world) noexcept
{
    SceneStats stats;
    world.clear();

    char line[256];
    u32 lineLength = 0;
    u32 cursor = 0;

    while (cursor <= length) {
        const char c = cursor < length ? text[cursor] : '\n';
        if (c == '\n') {
            line[lineLength] = '\0';
            ++stats.lines;

            // Strip the comment, then split on spaces.
            for (u32 i = 0; i < lineLength; ++i) {
                if (line[i] == '#') {
                    line[i] = '\0';
                    lineLength = i;
                    break;
                }
            }

            char *tokens[kMaxTokens]{};
            u32 tokenCount = 0;
            u32 i = 0;
            while (i < lineLength && tokenCount < kMaxTokens) {
                while (i < lineLength && line[i] == ' ') {
                    ++i;
                }
                if (i >= lineLength) {
                    break;
                }
                tokens[tokenCount++] = &line[i];
                while (i < lineLength && line[i] != ' ') {
                    ++i;
                }
                if (i < lineLength) {
                    line[i] = '\0';
                    ++i;
                }
            }

            renderer::MeshId mesh = renderer::MeshId::Box;
            if (tokenCount > 0 && parseMesh(tokens[0], mesh)) {
                if (tokenCount < 8) {
                    ++stats.malformed;
                } else {
                    const Vec3 position(std::strtof(tokens[1], nullptr),
                                        std::strtof(tokens[2], nullptr),
                                        std::strtof(tokens[3], nullptr));
                    const Vec3 size(std::strtof(tokens[4], nullptr),
                                    std::strtof(tokens[5], nullptr),
                                    std::strtof(tokens[6], nullptr));
                    const renderer::TextureId texture = parseTexture(tokens[7]);

                    Vec3 color(1.0f, 1.0f, 1.0f);
                    if (tokenCount >= 11) {
                        color = Vec3(std::strtof(tokens[8], nullptr),
                                     std::strtof(tokens[9], nullptr),
                                     std::strtof(tokens[10], nullptr));
                    }

                    const u32 entity = world.spawn(mesh, position, size);
                    if (entity != World::kInvalidEntity) {
                        world.setTexture(entity, texture);
                        world.setColor(entity, color);
                        ++stats.entities;
                    }
                }
            }

            lineLength = 0;
        } else if (lineLength + 1u < sizeof(line)) {
            line[lineLength++] = c;
        }
        ++cursor;
    }

    return stats;
}

const char *meshName(renderer::MeshId mesh) noexcept
{
    switch (mesh) {
    case renderer::MeshId::Box:
        return "box";
    case renderer::MeshId::Sphere:
        return "sphere";
    case renderer::MeshId::Cylinder:
        return "cylinder";
    case renderer::MeshId::Quad:
        return "quad";
    case renderer::MeshId::CarBody:
        return "car";
    case renderer::MeshId::CarCanopy:
        return "canopy";
    case renderer::MeshId::Prop:
        return "crate";
    default:
        return "?";
    }
}

const char *textureName(renderer::TextureId texture) noexcept
{
    switch (texture) {
    case renderer::TextureId::White:
        return "white";
    case renderer::TextureId::Checker:
        return "checker";
    case renderer::TextureId::Brick:
        return "brick";
    case renderer::TextureId::Grass:
        return "grass";
    case renderer::TextureId::Asphalt:
        return "asphalt";
    case renderer::TextureId::Metal:
        return "metal";
    case renderer::TextureId::Target:
        return "target";
    case renderer::TextureId::Wood:
        return "wood";
    default:
        return "?";
    }
}

} // namespace apex::editor
