#include "editor/SceneParser.h"

#include "scene/scene_format.h"

namespace apex::editor {

SceneStats parseScene(const char *text, u32 length, World &world) noexcept
{
    scene::SceneInfo info;
    scene::SceneError error;
    const bool ok = scene::parseSceneText(world, text, length, &info, &error);
    SceneStats stats;
    stats.entities = info.entities;
    stats.lines = info.lines;
    stats.malformed = info.malformed + (ok ? 0u : 1u);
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
    case renderer::MeshId::Track:
        return "track";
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
