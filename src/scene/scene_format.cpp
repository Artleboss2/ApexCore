#include "scene/scene_format.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace apex::scene {

namespace {

constexpr u32 kMaxTokens = 32;
constexpr u32 kTokenChars = 96;

struct BinaryRecord {
    u32 fileId = 0;
    u32 parentId = 0;
    char name[48]{};
    f32 position[3]{};
    f32 rotation[3]{};
    f32 scale[3]{};
    u32 mask = 0;
    u32 mesh = 0;
    u32 texture = 0;
    u32 color = 0;
    f32 roughness = 0.0f;
    f32 metallic = 0.0f;
    f32 emissive[3]{};
    u32 colliderShape = 0;
    f32 halfExtents[3]{};
    f32 radius = 0.0f;
    f32 height = 0.0f;
    u32 trigger = 0;
    u32 lightType = 0;
    f32 lightColor[3]{};
    f32 intensity = 0.0f;
    f32 range = 0.0f;
    f32 inner = 0.0f;
    f32 outer = 0.0f;
    char script[32]{};
};
static_assert(sizeof(BinaryRecord) == 220u, "binary scene record layout");

struct Token {
    char text[kTokenChars]{};
    u32 column = 1;
};

void setError(SceneError *error, u32 line, u32 column, const char *message) noexcept
{
    if (error == nullptr) {
        return;
    }
    error->line = line;
    error->column = column;
    std::snprintf(error->message, sizeof(error->message), "%s", message);
}

void copyText(char *dst, usize capacity, const char *src) noexcept
{
    if (dst == nullptr || capacity == 0) {
        return;
    }
    usize i = 0;
    if (src != nullptr) {
        for (; src[i] != '\0' && i + 1u < capacity; ++i) {
            dst[i] = src[i];
        }
    }
    dst[i] = '\0';
}

bool parseFloat(const char *token, f32 &value) noexcept
{
    if (token == nullptr || token[0] == '\0') {
        return false;
    }
    char *end = nullptr;
    const float parsed = std::strtof(token, &end);
    if (end == token || *end != '\0' || !std::isfinite(parsed)) {
        return false;
    }
    value = static_cast<f32>(parsed);
    return true;
}

bool parseU32(const char *token, u32 &value) noexcept
{
    if (token == nullptr || token[0] == '\0' || token[0] == '-') {
        return false;
    }
    char *end = nullptr;
    const unsigned long parsed = std::strtoul(token, &end, 10);
    if (end == token || *end != '\0' || parsed > 0xFFFFFFFFul) {
        return false;
    }
    value = static_cast<u32>(parsed);
    return true;
}

bool parseMeshToken(const char *token, renderer::MeshId &mesh) noexcept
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
    } else if (std::strcmp(token, "track") == 0) {
        mesh = renderer::MeshId::Track;
    } else if (std::strcmp(token, "crate") == 0) {
        mesh = renderer::MeshId::Prop;
    } else {
        return false;
    }
    return true;
}

bool parseTextureToken(const char *token, renderer::TextureId &texture) noexcept
{
    if (std::strcmp(token, "white") == 0) {
        texture = renderer::TextureId::White;
    } else if (std::strcmp(token, "checker") == 0) {
        texture = renderer::TextureId::Checker;
    } else if (std::strcmp(token, "brick") == 0) {
        texture = renderer::TextureId::Brick;
    } else if (std::strcmp(token, "grass") == 0) {
        texture = renderer::TextureId::Grass;
    } else if (std::strcmp(token, "asphalt") == 0) {
        texture = renderer::TextureId::Asphalt;
    } else if (std::strcmp(token, "metal") == 0) {
        texture = renderer::TextureId::Metal;
    } else if (std::strcmp(token, "target") == 0) {
        texture = renderer::TextureId::Target;
    } else if (std::strcmp(token, "wood") == 0) {
        texture = renderer::TextureId::Wood;
    } else {
        return false;
    }
    return true;
}

const char *meshToken(renderer::MeshId mesh) noexcept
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
        return "box";
    }
}

const char *textureToken(renderer::TextureId texture) noexcept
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
        return "white";
    }
}

bool tokenizeLine(const char *line, u32 length, Token *tokens, u32 &count,
                  SceneError *error, u32 lineNumber) noexcept
{
    count = 0;
    u32 i = 0;
    while (i < length) {
        while (i < length && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) {
            ++i;
        }
        if (i >= length || line[i] == '#') {
            break;
        }
        if (count >= kMaxTokens) {
            setError(error, lineNumber, i + 1u, "too many tokens");
            return false;
        }
        Token &token = tokens[count];
        token.column = i + 1u;
        u32 out = 0;
        if (line[i] == '"') {
            ++i;
            bool closed = false;
            while (i < length) {
                char c = line[i++];
                if (c == '"') {
                    closed = true;
                    break;
                }
                if (c == '\\' && i < length) {
                    const char esc = line[i++];
                    switch (esc) {
                    case 'n':
                        c = '\n';
                        break;
                    case 'r':
                        c = '\r';
                        break;
                    case 't':
                        c = '\t';
                        break;
                    default:
                        c = esc;
                        break;
                    }
                }
                if (out + 1u >= kTokenChars) {
                    setError(error, lineNumber, token.column, "token too long");
                    return false;
                }
                token.text[out++] = c;
            }
            if (!closed) {
                setError(error, lineNumber, token.column, "unterminated string");
                return false;
            }
        } else {
            while (i < length && line[i] != ' ' && line[i] != '\t' && line[i] != '\r' &&
                   line[i] != '#') {
                if (out + 1u >= kTokenChars) {
                    setError(error, lineNumber, token.column, "token too long");
                    return false;
                }
                token.text[out++] = line[i++];
            }
        }
        token.text[out] = '\0';
        ++count;
    }
    return true;
}

bool parseVec3(const Token *tokens, u32 first, Vec3 &out) noexcept
{
    return parseFloat(tokens[first].text, out.x) && parseFloat(tokens[first + 1u].text, out.y) &&
           parseFloat(tokens[first + 2u].text, out.z);
}

bool parseTransformLine(World &world, Entity entity, const Token *tokens, u32 count,
                        SceneError *error, u32 lineNumber) noexcept
{
    if (count < 14u || std::strcmp(tokens[1].text, "position") != 0 ||
        std::strcmp(tokens[5].text, "rotation") != 0 ||
        std::strcmp(tokens[10].text, "scale") != 0) {
        setError(error, lineNumber, tokens[0].column,
                 "expected: transform position x y z rotation qx qy qz qw scale sx sy sz");
        return false;
    }
    TransformComponent t;
    Quat q;
    if (!parseVec3(tokens, 2u, t.position) || !parseFloat(tokens[6].text, q.x) ||
        !parseFloat(tokens[7].text, q.y) || !parseFloat(tokens[8].text, q.z) ||
        !parseFloat(tokens[9].text, q.w) || !parseVec3(tokens, 11u, t.scale)) {
        setError(error, lineNumber, tokens[1].column, "invalid number in transform");
        return false;
    }
    t.rotation = eulerYXZFromQuat(q);
    world.setLocalTransformRaw(entity, t);
    return true;
}

bool parseMeshLine(World &world, Entity entity, const Token *tokens, u32 count,
                   SceneError *error, u32 lineNumber) noexcept
{
    if (count < 4u || std::strcmp(tokens[2].text, "material") != 0) {
        setError(error, lineNumber, tokens[0].column,
                 "expected: mesh <mesh> material <texture> [color r g b] [roughness f] "
                 "[metallic f] [emissive r g b]");
        return false;
    }
    RenderComponent render;
    if (const RenderComponent *existing = world.getComponent<RenderComponent>(entity)) {
        render = *existing;
    }
    if (!parseMeshToken(tokens[1].text, render.mesh)) {
        setError(error, lineNumber, tokens[1].column, "unknown mesh");
        return false;
    }
    if (!parseTextureToken(tokens[3].text, render.texture)) {
        setError(error, lineNumber, tokens[3].column, "unknown texture");
        return false;
    }
    render.color = packColor(Vec3(1.0f, 1.0f, 1.0f));
    render.roughness = renderer::materialRoughness(render.texture);
    render.metallic = renderer::materialMetallic(render.texture);
    render.emissive = Vec3(0.0f);
    render.alphaMode = renderer::AlphaMode::Opaque;
    render.alphaCutoff = 0.5f;
    render.opacity = 1.0f;
    render.doubleSided = false;
    render.emissiveIntensity = 1.0f;
    render.uvScale = Vec2(1.0f, 1.0f);
    render.preset = renderer::MaterialPreset::DefaultPbr;
    u32 explicitFields = 0u;
    constexpr u32 kExpRoughness = 1u << 0;
    constexpr u32 kExpMetallic = 1u << 1;
    constexpr u32 kExpEmissive = 1u << 2;
    constexpr u32 kExpAlpha = 1u << 3;
    constexpr u32 kExpCutoff = 1u << 4;
    constexpr u32 kExpOpacity = 1u << 5;
    constexpr u32 kExpDoubleSided = 1u << 6;
    constexpr u32 kExpEmissiveIntensity = 1u << 7;
    constexpr u32 kExpUvScale = 1u << 8;

    u32 i = 4u;
    while (i < count) {
        if (std::strcmp(tokens[i].text, "color") == 0) {
            if (i + 3u >= count) {
                setError(error, lineNumber, tokens[i].column, "color needs 3 values");
                return false;
            }
            Vec3 c;
            if (!parseVec3(tokens, i + 1u, c)) {
                setError(error, lineNumber, tokens[i].column, "invalid color");
                return false;
            }
            render.color = packColor(c);
            i += 4u;
        } else if (std::strcmp(tokens[i].text, "roughness") == 0) {
            if (i + 1u >= count || !parseFloat(tokens[i + 1u].text, render.roughness)) {
                setError(error, lineNumber, tokens[i].column, "invalid roughness");
                return false;
            }
            explicitFields |= kExpRoughness;
            i += 2u;
        } else if (std::strcmp(tokens[i].text, "metallic") == 0) {
            if (i + 1u >= count || !parseFloat(tokens[i + 1u].text, render.metallic)) {
                setError(error, lineNumber, tokens[i].column, "invalid metallic");
                return false;
            }
            explicitFields |= kExpMetallic;
            i += 2u;
        } else if (std::strcmp(tokens[i].text, "emissive") == 0) {
            if (i + 3u >= count || !parseVec3(tokens, i + 1u, render.emissive)) {
                setError(error, lineNumber, tokens[i].column, "invalid emissive");
                return false;
            }
            explicitFields |= kExpEmissive;
            i += 4u;
        } else if (std::strcmp(tokens[i].text, "alpha") == 0) {
            if (i + 1u >= count ||
                !renderer::parseAlphaMode(tokens[i + 1u].text, render.alphaMode)) {
                setError(error, lineNumber, tokens[i].column, "invalid alpha mode");
                return false;
            }
            explicitFields |= kExpAlpha;
            i += 2u;
        } else if (std::strcmp(tokens[i].text, "cutoff") == 0) {
            if (i + 1u >= count || !parseFloat(tokens[i + 1u].text, render.alphaCutoff)) {
                setError(error, lineNumber, tokens[i].column, "invalid alpha cutoff");
                return false;
            }
            explicitFields |= kExpCutoff;
            i += 2u;
        } else if (std::strcmp(tokens[i].text, "opacity") == 0) {
            if (i + 1u >= count || !parseFloat(tokens[i + 1u].text, render.opacity)) {
                setError(error, lineNumber, tokens[i].column, "invalid opacity");
                return false;
            }
            explicitFields |= kExpOpacity;
            i += 2u;
        } else if (std::strcmp(tokens[i].text, "doubleSided") == 0) {
            render.doubleSided = true;
            explicitFields |= kExpDoubleSided;
            ++i;
        } else if (std::strcmp(tokens[i].text, "emissiveIntensity") == 0) {
            if (i + 1u >= count ||
                !parseFloat(tokens[i + 1u].text, render.emissiveIntensity)) {
                setError(error, lineNumber, tokens[i].column, "invalid emissive intensity");
                return false;
            }
            explicitFields |= kExpEmissiveIntensity;
            i += 2u;
        } else if (std::strcmp(tokens[i].text, "uvScale") == 0) {
            if (i + 2u >= count || !parseFloat(tokens[i + 1u].text, render.uvScale.x) ||
                !parseFloat(tokens[i + 2u].text, render.uvScale.y)) {
                setError(error, lineNumber, tokens[i].column, "invalid uv scale");
                return false;
            }
            explicitFields |= kExpUvScale;
            i += 3u;
        } else if (std::strcmp(tokens[i].text, "preset") == 0) {
            if (i + 1u >= count ||
                !renderer::parseMaterialPreset(tokens[i + 1u].text, render.preset)) {
                setError(error, lineNumber, tokens[i].column, "invalid material preset");
                return false;
            }
            i += 2u;
        } else {
            setError(error, lineNumber, tokens[i].column, "unknown mesh property");
            return false;
        }
    }
    if (render.preset != renderer::MaterialPreset::DefaultPbr) {
        const renderer::Material pm = renderer::materialPreset(render.preset);
        if ((explicitFields & kExpRoughness) == 0u) render.roughness = pm.roughness;
        if ((explicitFields & kExpMetallic) == 0u) render.metallic = pm.metallic;
        if ((explicitFields & kExpEmissive) == 0u &&
            (pm.emissive.x > 0.0f || pm.emissive.y > 0.0f || pm.emissive.z > 0.0f)) {
            render.emissive = pm.emissive;
        }
        if ((explicitFields & kExpAlpha) == 0u) render.alphaMode = pm.alphaMode;
        if ((explicitFields & kExpCutoff) == 0u) render.alphaCutoff = pm.alphaCutoff;
        if ((explicitFields & kExpOpacity) == 0u) render.opacity = pm.opacity;
        if ((explicitFields & kExpDoubleSided) == 0u) render.doubleSided = pm.doubleSided;
        if ((explicitFields & kExpEmissiveIntensity) == 0u) {
            render.emissiveIntensity = pm.emissiveIntensity;
        }
        if ((explicitFields & kExpUvScale) == 0u) render.uvScale = pm.uvScale;
    }
    world.setRenderRaw(entity, render);
    return true;
}

bool parseAssetLine(World &world, Entity entity, const Token *tokens, u32 count,
                    SceneError *error, u32 lineNumber) noexcept
{
    if (count != 2u) {
        setError(error, lineNumber, tokens[0].column,
                 "expected: asset \"path/to/model.apxb\"");
        return false;
    }
    const usize length = std::strlen(tokens[1].text);
    if (length == 0u || length >= kMaxAssetPath) {
        setError(error, lineNumber, tokens[1].column, "asset path is empty or too long");
        return false;
    }
    RenderComponent render;
    if (const RenderComponent *existing = world.getComponent<RenderComponent>(entity)) {
        render = *existing;
    }
    copyText(render.assetPath, sizeof(render.assetPath), tokens[1].text);
    render.assetToken = 0u;
    world.setRenderRaw(entity, render);
    return true;
}

bool parseColliderLine(World &world, Entity entity, const Token *tokens, u32 count,
                       SceneError *error, u32 lineNumber) noexcept
{
    if (count < 2u) {
        setError(error, lineNumber, tokens[0].column, "collider needs a shape");
        return false;
    }
    ColliderComponent collider;
    u32 i = 2u;
    if (std::strcmp(tokens[1].text, "box") == 0) {
        collider.shape = ColliderComponent::Shape::Box;
        if (count < 5u || !parseVec3(tokens, 2u, collider.halfExtents)) {
            setError(error, lineNumber, tokens[1].column, "box collider needs hx hy hz");
            return false;
        }
        i = 5u;
    } else if (std::strcmp(tokens[1].text, "sphere") == 0) {
        collider.shape = ColliderComponent::Shape::Sphere;
        if (count < 3u || !parseFloat(tokens[2].text, collider.radius)) {
            setError(error, lineNumber, tokens[1].column, "sphere collider needs a radius");
            return false;
        }
        i = 3u;
    } else if (std::strcmp(tokens[1].text, "capsule") == 0) {
        collider.shape = ColliderComponent::Shape::Capsule;
        if (count < 4u || !parseFloat(tokens[2].text, collider.radius) ||
            !parseFloat(tokens[3].text, collider.height)) {
            setError(error, lineNumber, tokens[1].column,
                     "capsule collider needs radius and height");
            return false;
        }
        i = 4u;
    } else {
        setError(error, lineNumber, tokens[1].column, "unknown collider shape");
        return false;
    }
    if (i < count) {
        if (std::strcmp(tokens[i].text, "trigger") != 0) {
            setError(error, lineNumber, tokens[i].column, "unknown collider property");
            return false;
        }
        collider.trigger = true;
        ++i;
    }
    if (i != count) {
        setError(error, lineNumber, tokens[i].column, "unexpected token after collider");
        return false;
    }
    world.setColliderRaw(entity, collider);
    return true;
}

bool parseLightLine(World &world, Entity entity, const Token *tokens, u32 count,
                    SceneError *error, u32 lineNumber) noexcept
{
    if (count < 2u) {
        setError(error, lineNumber, tokens[0].column, "light needs a type");
        return false;
    }
    LightComponent light;
    u32 i = 2u;
    if (std::strcmp(tokens[1].text, "directional") == 0) {
        light.type = renderer::LightType::Directional;
        if (count < 6u || !parseVec3(tokens, 2u, light.color) ||
            !parseFloat(tokens[5].text, light.intensity)) {
            setError(error, lineNumber, tokens[1].column,
                     "directional light needs r g b intensity");
            return false;
        }
        i = 6u;
    } else if (std::strcmp(tokens[1].text, "point") == 0) {
        light.type = renderer::LightType::Point;
        if (count < 7u || !parseVec3(tokens, 2u, light.color) ||
            !parseFloat(tokens[5].text, light.intensity) ||
            !parseFloat(tokens[6].text, light.range)) {
            setError(error, lineNumber, tokens[1].column,
                     "point light needs r g b intensity range");
            return false;
        }
        i = 7u;
    } else if (std::strcmp(tokens[1].text, "spot") == 0) {
        light.type = renderer::LightType::Spot;
        if (count < 9u || !parseVec3(tokens, 2u, light.color) ||
            !parseFloat(tokens[5].text, light.intensity) ||
            !parseFloat(tokens[6].text, light.range) ||
            !parseFloat(tokens[7].text, light.innerAngle) ||
            !parseFloat(tokens[8].text, light.outerAngle)) {
            setError(error, lineNumber, tokens[1].column,
                     "spot light needs r g b intensity range inner outer");
            return false;
        }
        i = 9u;
    } else {
        setError(error, lineNumber, tokens[1].column, "unknown light type");
        return false;
    }
    if (i != count) {
        setError(error, lineNumber, tokens[i].column, "unexpected token after light");
        return false;
    }
    world.setLightRaw(entity, light);
    return true;
}

bool parseLegacyLine(World &world, const Token *tokens, u32 count, SceneInfo &info,
                     SceneError *error, u32 lineNumber) noexcept
{
    renderer::MeshId mesh = renderer::MeshId::Box;
    if (count == 0u || !parseMeshToken(tokens[0].text, mesh)) {
        return true;
    }
    if (count < 8u) {
        ++info.malformed;
        return true;
    }
    Vec3 position;
    Vec3 size;
    if (!parseVec3(tokens, 1u, position) || !parseVec3(tokens, 4u, size)) {
        ++info.malformed;
        return true;
    }
    renderer::TextureId texture = renderer::TextureId::White;
    if (!parseTextureToken(tokens[7].text, texture)) {
        texture = renderer::TextureId::White;
    }
    Vec3 color(1.0f, 1.0f, 1.0f);
    if (count >= 11u) {
        Vec3 parsed;
        if (parseVec3(tokens, 8u, parsed)) {
            color = parsed;
        }
    }
    const Entity entity = world.spawnEntity(mesh, position, size);
    if (entity.valid()) {
        world.setTexture(entity, texture);
        world.setColor(entity, color);
        ++info.entities;
    } else {
        setError(error, lineNumber, tokens[0].column, "world is full");
        return false;
    }
    return true;
}

void appendQuoted(std::vector<char> &out, const char *text) noexcept
{
    out.push_back('"');
    for (const char *p = text != nullptr ? text : ""; *p != '\0'; ++p) {
        switch (*p) {
        case '"':
            out.push_back('\\');
            out.push_back('"');
            break;
        case '\\':
            out.push_back('\\');
            out.push_back('\\');
            break;
        case '\n':
            out.push_back('\\');
            out.push_back('n');
            break;
        case '\r':
            out.push_back('\\');
            out.push_back('r');
            break;
        case '\t':
            out.push_back('\\');
            out.push_back('t');
            break;
        default:
            out.push_back(*p);
            break;
        }
    }
    out.push_back('"');
}

void appendFmt(std::vector<char> &out, const char *format, ...) noexcept
{
    char buffer[1024];
    va_list args;
    va_start(args, format);
    const int written = std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (written <= 0) {
        return;
    }
    const usize length = static_cast<usize>(written) < sizeof(buffer)
                             ? static_cast<usize>(written)
                             : sizeof(buffer) - 1u;
    out.insert(out.end(), buffer, buffer + length);
}

void appendU32(std::vector<u8> &out, u32 value) noexcept
{
    out.push_back(static_cast<u8>(value));
    out.push_back(static_cast<u8>(value >> 8));
    out.push_back(static_cast<u8>(value >> 16));
    out.push_back(static_cast<u8>(value >> 24));
}

void appendBytes(std::vector<u8> &out, const void *data, usize size) noexcept
{
    const auto *bytes = static_cast<const u8 *>(data);
    out.insert(out.end(), bytes, bytes + size);
}

bool readU32From(const u8 *&cursor, const u8 *end, u32 &value) noexcept
{
    if (static_cast<usize>(end - cursor) < 4u) {
        return false;
    }
    value = static_cast<u32>(cursor[0]) | (static_cast<u32>(cursor[1]) << 8) |
            (static_cast<u32>(cursor[2]) << 16) | (static_cast<u32>(cursor[3]) << 24);
    cursor += 4;
    return true;
}

bool readBytesFrom(const u8 *&cursor, const u8 *end, void *data, usize size) noexcept
{
    if (static_cast<usize>(end - cursor) < size) {
        return false;
    }
    std::memcpy(data, cursor, size);
    cursor += size;
    return true;
}

bool readWholeFile(const char *path, std::vector<char> &out, SceneError *error) noexcept
{
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        setError(error, 0, 0, "cannot open file");
        return false;
    }
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        setError(error, 0, 0, "cannot read file");
        return false;
    }
    const long length = std::ftell(file);
    if (length < 0) {
        std::fclose(file);
        setError(error, 0, 0, "cannot read file");
        return false;
    }
    std::rewind(file);
    out.resize(static_cast<usize>(length) + 1u);
    const usize read = std::fread(out.data(), 1, static_cast<usize>(length), file);
    std::fclose(file);
    if (read != static_cast<usize>(length)) {
        setError(error, 0, 0, "cannot read file");
        return false;
    }
    out[read] = '\0';
    return true;
}

bool parseTerrainLine(const Token *tokens, u32 count, u32 lineNumber, terrain::Terrain &terrain,
                      bool &started, std::vector<f32> &heights, std::vector<u8> &heightSet,
                      std::vector<u8> &layers, std::vector<u8> &layerSet, u32 &layerCount,
                      renderer::TextureId &material, SceneError *error) noexcept
{
    if (std::strcmp(tokens[1].text, "heights") == 0) {
        if (!started || count < 5u || count > kMaxTokens) {
            setError(error, lineNumber, tokens[0].column, "terrain heights need a terrain");
            return false;
        }
        u32 start = 0u;
        u32 amount = 0u;
        if (!parseU32(tokens[2].text, start) || !parseU32(tokens[3].text, amount) ||
            amount == 0u || count != 4u + amount || start >= heights.size() ||
            start + amount > heights.size()) {
            setError(error, lineNumber, tokens[2].column, "invalid terrain heights range");
            return false;
        }
        for (u32 i = 0u; i < amount; ++i) {
            f32 value = 0.0f;
            if (!parseFloat(tokens[4u + i].text, value)) {
                setError(error, lineNumber, tokens[4u + i].column, "invalid terrain height");
                return false;
            }
            heights[start + i] = value;
            heightSet[start + i] = 1u;
        }
        return true;
    }
    if (std::strcmp(tokens[1].text, "layer") == 0) {
        if (!started || count < 6u || count > kMaxTokens) {
            setError(error, lineNumber, tokens[0].column, "terrain layer needs a terrain");
            return false;
        }
        u32 layer = 0u;
        u32 start = 0u;
        u32 amount = 0u;
        if (!parseU32(tokens[2].text, layer) || !parseU32(tokens[3].text, start) ||
            !parseU32(tokens[4].text, amount) || amount == 0u || count != 5u + amount ||
            layer >= layerCount || start >= layers.size() / layerCount ||
            start + amount > layers.size() / layerCount) {
            setError(error, lineNumber, tokens[2].column, "invalid terrain layer range");
            return false;
        }
        for (u32 i = 0u; i < amount; ++i) {
            u32 value = 0u;
            if (!parseU32(tokens[5u + i].text, value) || value > 255u) {
                setError(error, lineNumber, tokens[5u + i].column, "invalid terrain layer weight");
                return false;
            }
            const usize index = static_cast<usize>(start + i) * layerCount + layer;
            layers[index] = static_cast<u8>(value);
            layerSet[index] = 1u;
        }
        return true;
    }
    if (count < 13u || std::strcmp(tokens[1].text, "size") != 0 ||
        std::strcmp(tokens[3].text, "resolution") != 0 || std::strcmp(tokens[5].text, "origin") != 0 ||
        std::strcmp(tokens[9].text, "material") != 0 || std::strcmp(tokens[11].text, "layers") != 0) {
        setError(error, lineNumber, tokens[0].column,
                 "expected: terrain size <s> resolution <n> origin x y z material <m> layers <n>");
        return false;
    }
    terrain::TerrainDesc desc;
    if (!parseFloat(tokens[2].text, desc.size) || !parseU32(tokens[4].text, desc.resolution) ||
        !parseVec3(tokens, 6u, desc.origin) || !parseTextureToken(tokens[10].text, desc.material) ||
        !parseU32(tokens[12].text, desc.layerCount)) {
        setError(error, lineNumber, tokens[2].column, "invalid terrain header");
        return false;
    }
    if (!terrain.init(desc)) {
        setError(error, lineNumber, tokens[0].column, "invalid terrain parameters");
        return false;
    }
    started = true;
    layerCount = desc.layerCount;
    material = desc.material;
    const usize total = static_cast<usize>(desc.resolution) * desc.resolution;
    heights.assign(total, 0.0f);
    heightSet.assign(total, 0u);
    layers.assign(total * desc.layerCount, 0u);
    layerSet.assign(total * desc.layerCount, 0u);
    return true;
}

} // namespace

bool parseSceneText(World &world, const char *text, u32 length, SceneInfo *info,
                    SceneError *error) noexcept
{
    if (info != nullptr) {
        *info = SceneInfo{};
    }
    if (error != nullptr) {
        *error = SceneError{};
    }
    if (text == nullptr) {
        setError(error, 0, 0, "empty scene");
        return false;
    }
    world.clear();

    bool formatDecided = false;
    bool v2 = false;
    bool headerSeen = false;
    u32 lineNumber = 0;
    Entity current = Entity::invalid();
    u32 animClipIndex = 0xFFFFFFFFu;
    std::vector<Entity> idMap;
    std::vector<u32> parentIds;
    std::vector<u32> parentLines;
    SceneInfo localInfo;
    terrain::Terrain terrain;
    bool terrainStarted = false;
    std::vector<f32> terrainHeights;
    std::vector<u8> terrainHeightSet;
    std::vector<u8> terrainLayers;
    std::vector<u8> terrainLayerSet;
    u32 terrainLayerCount = 0u;
    renderer::TextureId terrainMaterial = renderer::TextureId::Grass;

    auto fail = [&](u32 line, u32 column, const char *message) noexcept -> bool {
        setError(error, line, column, message);
        world.clear();
        return false;
    };

    u32 pos = 0;
    while (pos < length) {
        const u32 start = pos;
        while (pos < length && text[pos] != '\n') {
            ++pos;
        }
        const u32 lineLength = pos - start;
        if (pos < length) {
            ++pos;
        }
        ++lineNumber;

        Token tokens[kMaxTokens]{};
        u32 count = 0;
        if (!tokenizeLine(text + start, lineLength, tokens, count, error, lineNumber)) {
            world.clear();
            return false;
        }
        if (count == 0u) {
            continue;
        }

        if (!formatDecided) {
            formatDecided = true;
            v2 = std::strcmp(tokens[0].text, "scene") == 0;
            if (!v2) {
                localInfo.version = 1u;
            }
        }

        if (!v2) {
            if (!parseLegacyLine(world, tokens, count, localInfo, error, lineNumber)) {
                world.clear();
                return false;
            }
            continue;
        }

        if (!headerSeen) {
            if (std::strcmp(tokens[0].text, "scene") != 0) {
                return fail(lineNumber, tokens[0].column, "expected scene header");
            }
            if (count < 4u || std::strcmp(tokens[2].text, "version") != 0) {
                return fail(lineNumber, tokens[0].column,
                            "expected: scene \"name\" version 2");
            }
            u32 version = 0;
            if (!parseU32(tokens[3].text, version) || version != 2u) {
                return fail(lineNumber, tokens[3].column, "unsupported scene version");
            }
            copyText(localInfo.name, sizeof(localInfo.name), tokens[1].text);
            localInfo.version = 2u;
            headerSeen = true;
            continue;
        }

        if (std::strcmp(tokens[0].text, "terrain") == 0) {
            if (count < 2u ||
                !parseTerrainLine(tokens, count, lineNumber, terrain, terrainStarted,
                                  terrainHeights, terrainHeightSet, terrainLayers, terrainLayerSet,
                                  terrainLayerCount, terrainMaterial, error)) {
                world.clear();
                return false;
            }
            continue;
        }

        if (std::strcmp(tokens[0].text, "entity") == 0) {
            if (count < 5u || std::strcmp(tokens[3].text, "parent") != 0) {
                return fail(lineNumber, tokens[0].column,
                            "expected: entity <id> \"name\" parent <id>");
            }
            u32 id = 0;
            u32 parentId = 0;
            if (!parseU32(tokens[1].text, id) || id == 0u) {
                return fail(lineNumber, tokens[1].column, "invalid entity id");
            }
            if (!parseU32(tokens[4].text, parentId)) {
                return fail(lineNumber, tokens[4].column, "invalid parent id");
            }
            if (id >= idMap.size()) {
                idMap.resize(static_cast<usize>(id) + 1u, Entity::invalid());
                parentIds.resize(static_cast<usize>(id) + 1u, 0u);
                parentLines.resize(static_cast<usize>(id) + 1u, 0u);
            }
            if (idMap[id].valid()) {
                return fail(lineNumber, tokens[1].column, "duplicate entity id");
            }
            const Entity entity = world.createEntity();
            if (!entity.valid()) {
                return fail(lineNumber, tokens[0].column, "world is full");
            }
            world.setNameRaw(entity, tokens[2].text);
            idMap[id] = entity;
            parentIds[id] = parentId;
            parentLines[id] = lineNumber;
            current = entity;
            animClipIndex = 0xFFFFFFFFu;
            continue;
        }

        if (!current.valid()) {
            return fail(lineNumber, tokens[0].column, "component outside an entity");
        }

        if (std::strcmp(tokens[0].text, "transform") == 0) {
            if (!parseTransformLine(world, current, tokens, count, error, lineNumber)) {
                world.clear();
                return false;
            }
        } else if (std::strcmp(tokens[0].text, "mesh") == 0) {
            if (!parseMeshLine(world, current, tokens, count, error, lineNumber)) {
                world.clear();
                return false;
            }
        } else if (std::strcmp(tokens[0].text, "asset") == 0) {
            if (!parseAssetLine(world, current, tokens, count, error, lineNumber)) {
                world.clear();
                return false;
            }
        } else if (std::strcmp(tokens[0].text, "collider") == 0) {
            if (!parseColliderLine(world, current, tokens, count, error, lineNumber)) {
                world.clear();
                return false;
            }
        } else if (std::strcmp(tokens[0].text, "light") == 0) {
            if (!parseLightLine(world, current, tokens, count, error, lineNumber)) {
                world.clear();
                return false;
            }
        } else if (std::strcmp(tokens[0].text, "script") == 0) {
            if (count < 2u) {
                return fail(lineNumber, tokens[0].column, "script needs a name");
            }
            world.setScriptRaw(current, tokens[1].text);
        } else if (std::strcmp(tokens[0].text, "animation") == 0) {
            if (count < 7u || std::strcmp(tokens[1].text, "clip") != 0 ||
                std::strcmp(tokens[3].text, "duration") != 0 ||
                std::strcmp(tokens[5].text, "loop") != 0) {
                return fail(lineNumber, tokens[0].column,
                            "expected: animation clip \"name\" duration <s> loop <0|1>");
            }
            f32 duration = 0.0f;
            u32 loop = 0;
            if (!parseFloat(tokens[4].text, duration) || duration <= 0.0f) {
                return fail(lineNumber, tokens[4].column, "invalid animation duration");
            }
            if (!parseU32(tokens[6].text, loop) || loop > 1u) {
                return fail(lineNumber, tokens[6].column, "animation loop must be 0 or 1");
            }
            if (!world.hasComponent<AnimationComponent>(current)) {
                (void)world.addComponent<AnimationComponent>(current);
            }
            AnimationComponent *anim = world.animationAt(current);
            if (anim == nullptr || anim->clipCount >= kMaxAnimationClips) {
                return fail(lineNumber, tokens[0].column, "too many animation clips");
            }
            AnimationClip &clip = anim->clips[anim->clipCount];
            clip = AnimationClip{};
            copyText(clip.name, sizeof(clip.name), tokens[2].text);
            clip.duration = duration;
            clip.loop = loop != 0u;
            clip.keyCount = 0;
            animClipIndex = anim->clipCount;
            ++anim->clipCount;
        } else if (std::strcmp(tokens[0].text, "key") == 0) {
            if (animClipIndex == 0xFFFFFFFFu) {
                return fail(lineNumber, tokens[0].column, "key outside an animation");
            }
            if (count < 14u || std::strcmp(tokens[2].text, "position") != 0 ||
                std::strcmp(tokens[6].text, "rotation") != 0 ||
                std::strcmp(tokens[10].text, "scale") != 0) {
                return fail(lineNumber, tokens[0].column,
                            "expected: key <time> position x y z rotation rx ry rz scale sx sy sz");
            }
            f32 time = 0.0f;
            Vec3 position{};
            Vec3 rotation{};
            Vec3 scale{};
            if (!parseFloat(tokens[1].text, time) || time < 0.0f) {
                return fail(lineNumber, tokens[1].column, "invalid key time");
            }
            if (!parseVec3(tokens, 3, position) || !parseVec3(tokens, 7, rotation) ||
                !parseVec3(tokens, 11, scale)) {
                return fail(lineNumber, tokens[3].column, "invalid key values");
            }
            AnimationComponent *anim = world.animationAt(current);
            if (anim == nullptr || animClipIndex >= anim->clipCount) {
                return fail(lineNumber, tokens[0].column, "key has no animation clip");
            }
            AnimationClip &clip = anim->clips[animClipIndex];
            if (clip.keyCount >= kMaxAnimationKeys) {
                return fail(lineNumber, tokens[0].column, "too many animation keys");
            }
            AnimationKey &key = clip.keys[clip.keyCount];
            key.time = time;
            key.transform.position = position;
            key.transform.rotation = rotation;
            key.transform.scale = scale;
            ++clip.keyCount;
            // Keep keys sorted by time so sampling is a simple scan.
            for (u32 k = clip.keyCount - 1u; k > 0u; --k) {
                if (clip.keys[k - 1u].time <= clip.keys[k].time) {
                    break;
                }
                const AnimationKey swap = clip.keys[k - 1u];
                clip.keys[k - 1u] = clip.keys[k];
                clip.keys[k] = swap;
            }
        } else {
            return fail(lineNumber, tokens[0].column, "unknown scene keyword");
        }
    }

    if (!formatDecided) {
        return fail(0, 0, "empty scene");
    }
    if (v2 && !headerSeen) {
        return fail(0, 0, "missing scene header");
    }

    if (terrainStarted) {
        for (u8 value : terrainHeightSet) {
            if (value == 0u) {
                return fail(0, 0, "missing terrain height samples");
            }
        }
        bool anyLayer = false;
        for (u8 value : terrainLayerSet) {
            if (value != 0u) {
                anyLayer = true;
                break;
            }
        }
        if (anyLayer) {
            for (u8 value : terrainLayerSet) {
                if (value == 0u) {
                    return fail(0, 0, "incomplete terrain layer weights");
                }
            }
            if (!terrain.setLayers(terrainLayers)) {
                return fail(0, 0, "invalid terrain layer weights");
            }
        }
        if (!terrain.setHeights(terrainHeights)) {
            return fail(0, 0, "invalid terrain heights");
        }
        terrain.setMaterial(terrainMaterial);
        world.setTerrain(terrain);
    }

    if (v2) {
        for (u32 id = 1u; id < idMap.size(); ++id) {
            if (!idMap[id].valid()) {
                continue;
            }
            const u32 parentId = parentIds[id];
            if (parentId == 0u) {
                continue;
            }
            if (parentId >= idMap.size() || !idMap[parentId].valid()) {
                return fail(parentLines[id], 1, "unknown parent id");
            }
            if (!world.setParent(idMap[id], idMap[parentId])) {
                return fail(parentLines[id], 1, "invalid parent link");
            }
        }
    }

    localInfo.entities = world.aliveCount();
    localInfo.lines = lineNumber;
    if (info != nullptr) {
        *info = localInfo;
    }
    return true;
}

bool serializeSceneText(const World &world, const char *sceneName, std::vector<char> &out,
                        SceneError *error) noexcept
{
    if (error != nullptr) {
        *error = SceneError{};
    }
    sceneName = sceneName != nullptr ? sceneName : "scene";
    out.clear();
    out.reserve(128u + static_cast<usize>(world.aliveCount()) * 256u);
    out.insert(out.end(), {'s', 'c', 'e', 'n', 'e', ' '});
    appendQuoted(out, sceneName);
    const char version[] = " version 2\n";
    out.insert(out.end(), version, version + sizeof(version) - 1u);

    if (world.hasTerrain()) {
        const terrain::Terrain &t = world.terrain();
        appendFmt(out,
                  "terrain size %.9g resolution %u origin %.9g %.9g %.9g material %s layers %u\n",
                  static_cast<double>(t.size()), static_cast<unsigned>(t.resolution()),
                  static_cast<double>(t.origin().x), static_cast<double>(t.origin().y),
                  static_cast<double>(t.origin().z), textureToken(t.material()),
                  static_cast<unsigned>(t.layerCount()));
        const std::vector<f32> &heights = t.heights();
        for (usize start = 0; start < heights.size(); start += 16u) {
            const u32 amount = static_cast<u32>(std::min<usize>(16u, heights.size() - start));
            appendFmt(out, "terrain heights %u %u", static_cast<unsigned>(start),
                      static_cast<unsigned>(amount));
            for (u32 i = 0; i < amount; ++i) {
                appendFmt(out, " %.9g", static_cast<double>(heights[start + i]));
            }
            out.push_back('\n');
        }
        const std::vector<u8> &layers = t.layers();
        const u32 layerCount = t.layerCount();
        const usize nodeCount = heights.size();
        for (u32 layer = 0; layer < layerCount; ++layer) {
            for (usize start = 0; start < nodeCount; start += 16u) {
                const u32 amount = static_cast<u32>(std::min<usize>(16u, nodeCount - start));
                appendFmt(out, "terrain layer %u %u %u", static_cast<unsigned>(layer),
                          static_cast<unsigned>(start), static_cast<unsigned>(amount));
                for (u32 i = 0; i < amount; ++i) {
                    appendFmt(out, " %u",
                              static_cast<unsigned>(layers[(start + i) * layerCount + layer]));
                }
                out.push_back('\n');
            }
        }
    }

    std::vector<u32> fileIds(static_cast<usize>(world.count()) + 1u, 0u);
    u32 nextId = 1u;
    for (u32 slot = 0; slot < world.count(); ++slot) {
        if (world.isAlive(slot)) {
            fileIds[slot] = nextId++;
        }
    }

    for (u32 slot = 0; slot < world.count(); ++slot) {
        if (!world.isAlive(slot)) {
            continue;
        }
        const Entity entity = world.entityAt(slot);
        const u32 fileId = fileIds[slot];
        const Entity parent = world.parentOf(entity);
        const u32 parentId = parent.valid() ? fileIds[parent.index] : 0u;
        const TransformComponent &t = world.localTransform(entity);
        const Quat q = quatFromEulerYXZ(t.rotation);

        appendFmt(out, "entity %u ", static_cast<unsigned>(fileId));
        appendQuoted(out, world.nameOf(entity));
        appendFmt(out, " parent %u\n", static_cast<unsigned>(parentId));
        appendFmt(out,
                  "  transform position %.9g %.9g %.9g rotation %.9g %.9g %.9g %.9g "
                  "scale %.9g %.9g %.9g\n",
                  static_cast<double>(t.position.x), static_cast<double>(t.position.y),
                  static_cast<double>(t.position.z), static_cast<double>(q.x),
                  static_cast<double>(q.y), static_cast<double>(q.z),
                  static_cast<double>(q.w), static_cast<double>(t.scale.x),
                  static_cast<double>(t.scale.y), static_cast<double>(t.scale.z));

        if (world.hasRenderAt(slot)) {
            const RenderComponent *render = world.getComponent<RenderComponent>(entity);
            if (render != nullptr) {
                const f32 cr = static_cast<f32>((render->color >> 16) & 0xFFu) / 255.0f;
                const f32 cg = static_cast<f32>((render->color >> 8) & 0xFFu) / 255.0f;
                const f32 cb = static_cast<f32>(render->color & 0xFFu) / 255.0f;
                appendFmt(out,
                          "  mesh %s material %s color %.6f %.6f %.6f roughness %.9g "
                          "metallic %.9g emissive %.9g %.9g %.9g alpha %s cutoff %.9g "
                          "opacity %.9g%s emissiveIntensity %.9g uvScale %.9g %.9g "
                          "preset %s\n",
                          meshToken(render->mesh), textureToken(render->texture),
                          static_cast<double>(cr), static_cast<double>(cg),
                          static_cast<double>(cb), static_cast<double>(render->roughness),
                          static_cast<double>(render->metallic),
                          static_cast<double>(render->emissive.x),
                          static_cast<double>(render->emissive.y),
                          static_cast<double>(render->emissive.z),
                          renderer::alphaModeName(render->alphaMode),
                          static_cast<double>(render->alphaCutoff),
                          static_cast<double>(render->opacity),
                          render->doubleSided ? " doubleSided" : "",
                          static_cast<double>(render->emissiveIntensity),
                          static_cast<double>(render->uvScale.x),
                          static_cast<double>(render->uvScale.y),
                          renderer::materialPresetName(render->preset));
                if (render->assetPath[0] != '\0') {
                    const char assetPrefix[] = "  asset ";
                    out.insert(out.end(), assetPrefix, assetPrefix + sizeof(assetPrefix) - 1u);
                    appendQuoted(out, render->assetPath);
                    out.push_back('\n');
                }
            }
        }
        if (const ColliderComponent *collider = world.colliderAt(entity)) {
            if (collider->shape == ColliderComponent::Shape::Box) {
                appendFmt(out, "  collider box %.9g %.9g %.9g%s\n",
                          static_cast<double>(collider->halfExtents.x),
                          static_cast<double>(collider->halfExtents.y),
                          static_cast<double>(collider->halfExtents.z),
                          collider->trigger ? " trigger" : "");
            } else if (collider->shape == ColliderComponent::Shape::Sphere) {
                appendFmt(out, "  collider sphere %.9g%s\n",
                          static_cast<double>(collider->radius),
                          collider->trigger ? " trigger" : "");
            } else {
                appendFmt(out, "  collider capsule %.9g %.9g%s\n",
                          static_cast<double>(collider->radius),
                          static_cast<double>(collider->height),
                          collider->trigger ? " trigger" : "");
            }
        }
        if (const LightComponent *light = world.lightComponentAt(entity)) {
            if (light->type == renderer::LightType::Directional) {
                appendFmt(out, "  light directional %.9g %.9g %.9g %.9g\n",
                          static_cast<double>(light->color.x),
                          static_cast<double>(light->color.y),
                          static_cast<double>(light->color.z),
                          static_cast<double>(light->intensity));
            } else if (light->type == renderer::LightType::Point) {
                appendFmt(out, "  light point %.9g %.9g %.9g %.9g %.9g\n",
                          static_cast<double>(light->color.x),
                          static_cast<double>(light->color.y),
                          static_cast<double>(light->color.z),
                          static_cast<double>(light->intensity),
                          static_cast<double>(light->range));
            } else {
                appendFmt(out, "  light spot %.9g %.9g %.9g %.9g %.9g %.9g %.9g\n",
                          static_cast<double>(light->color.x),
                          static_cast<double>(light->color.y),
                          static_cast<double>(light->color.z),
                          static_cast<double>(light->intensity),
                          static_cast<double>(light->range),
                          static_cast<double>(light->innerAngle),
                          static_cast<double>(light->outerAngle));
            }
        }
        if (const AnimationComponent *anim = world.animationAt(entity)) {
            for (u32 c = 0; c < anim->clipCount && c < kMaxAnimationClips; ++c) {
                const AnimationClip &clip = anim->clips[c];
                const char clipPrefix[] = "  animation clip ";
                out.insert(out.end(), clipPrefix, clipPrefix + sizeof(clipPrefix) - 1u);
                appendQuoted(out, clip.name);
                appendFmt(out, " duration %.9g loop %u\n",
                          static_cast<double>(clip.duration), clip.loop ? 1u : 0u);
                for (u32 k = 0; k < clip.keyCount && k < kMaxAnimationKeys; ++k) {
                    const AnimationKey &key = clip.keys[k];
                    const TransformComponent &t = key.transform;
                    appendFmt(out,
                              "    key %.9g position %.9g %.9g %.9g rotation %.9g %.9g %.9g "
                              "scale %.9g %.9g %.9g\n",
                              static_cast<double>(key.time),
                              static_cast<double>(t.position.x),
                              static_cast<double>(t.position.y),
                              static_cast<double>(t.position.z),
                              static_cast<double>(t.rotation.x),
                              static_cast<double>(t.rotation.y),
                              static_cast<double>(t.rotation.z),
                              static_cast<double>(t.scale.x),
                              static_cast<double>(t.scale.y),
                              static_cast<double>(t.scale.z));
                }
            }
        }
        const char *script = world.scriptAt(entity);
        if (script != nullptr && script[0] != '\0') {
            const char prefix[] = "  script ";
            out.insert(out.end(), prefix, prefix + sizeof(prefix) - 1u);
            appendQuoted(out, script);
            out.push_back('\n');
        }
    }

    return true;
}

bool saveSceneText(const World &world, const char *path, const char *sceneName,
                   SceneError *error) noexcept
{
    if (error != nullptr) {
        *error = SceneError{};
    }
    if (path == nullptr) {
        setError(error, 0, 0, "no output path");
        return false;
    }
    std::vector<char> out;
    if (!serializeSceneText(world, sceneName, out, error)) {
        return false;
    }
    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        setError(error, 0, 0, "cannot open file for writing");
        return false;
    }
    const bool ok = std::fwrite(out.data(), 1, out.size(), file) == out.size();
    if (std::fclose(file) != 0 || !ok) {
        setError(error, 0, 0, "write failed");
        return false;
    }
    return true;
}

bool loadSceneText(World &world, const char *path, SceneInfo *info,
                   SceneError *error) noexcept
{
    if (error != nullptr) {
        *error = SceneError{};
    }
    std::vector<char> text;
    if (!readWholeFile(path, text, error)) {
        return false;
    }
    return parseSceneText(world, text.data(), static_cast<u32>(text.size() - 1u), info, error);
}

bool serializeSceneBinary(const World &world, const char *sceneName, std::vector<u8> &out,
                          SceneError *error) noexcept
{
    if (error != nullptr) {
        *error = SceneError{};
    }
    char name[64]{};
    copyText(name, sizeof(name), sceneName != nullptr ? sceneName : "scene");
    out.clear();
    out.reserve(76u + static_cast<usize>(world.aliveCount()) * sizeof(BinaryRecord));
    appendBytes(out, "APXS", 4);
    appendU32(out, 2u);
    appendU32(out, world.aliveCount());
    appendBytes(out, name, sizeof(name));

    std::vector<u32> fileIds(static_cast<usize>(world.count()) + 1u, 0u);
    u32 nextId = 1u;
    for (u32 slot = 0; slot < world.count(); ++slot) {
        if (world.isAlive(slot)) {
            fileIds[slot] = nextId++;
        }
    }

    for (u32 slot = 0; slot < world.count(); ++slot) {
        if (!world.isAlive(slot)) {
            continue;
        }
        const Entity entity = world.entityAt(slot);
        const Entity parent = world.parentOf(entity);
        const TransformComponent &t = world.localTransform(entity);
        BinaryRecord rec{};
        rec.fileId = fileIds[slot];
        rec.parentId = parent.valid() ? fileIds[parent.index] : 0u;
        copyText(rec.name, sizeof(rec.name), world.nameOf(entity));
        rec.position[0] = t.position.x;
        rec.position[1] = t.position.y;
        rec.position[2] = t.position.z;
        rec.rotation[0] = t.rotation.x;
        rec.rotation[1] = t.rotation.y;
        rec.rotation[2] = t.rotation.z;
        rec.scale[0] = t.scale.x;
        rec.scale[1] = t.scale.y;
        rec.scale[2] = t.scale.z;
        // Animation clips are text-only: the binary record keeps its 220-byte
        // layout, so the animation bit is cleared in the binary form.
        rec.mask = world.componentMask(entity) & ~kComponentAnimation &
                   ~kComponentSkinnedAnimation;
        if (const RenderComponent *r = world.getComponent<RenderComponent>(entity)) {
            rec.mesh = static_cast<u32>(r->mesh);
            rec.texture = static_cast<u32>(r->texture);
            rec.color = r->color;
            rec.roughness = r->roughness;
            rec.metallic = r->metallic;
            rec.emissive[0] = r->emissive.x;
            rec.emissive[1] = r->emissive.y;
            rec.emissive[2] = r->emissive.z;
        }
        if (const ColliderComponent *c = world.colliderAt(entity)) {
            rec.colliderShape = static_cast<u32>(c->shape);
            rec.halfExtents[0] = c->halfExtents.x;
            rec.halfExtents[1] = c->halfExtents.y;
            rec.halfExtents[2] = c->halfExtents.z;
            rec.radius = c->radius;
            rec.height = c->height;
            rec.trigger = c->trigger ? 1u : 0u;
        }
        if (const LightComponent *l = world.lightComponentAt(entity)) {
            rec.lightType = static_cast<u32>(l->type);
            rec.lightColor[0] = l->color.x;
            rec.lightColor[1] = l->color.y;
            rec.lightColor[2] = l->color.z;
            rec.intensity = l->intensity;
            rec.range = l->range;
            rec.inner = l->innerAngle;
            rec.outer = l->outerAngle;
        }
        copyText(rec.script, sizeof(rec.script), world.scriptAt(entity));
        appendBytes(out, &rec, sizeof(rec));
    }

    // Optional asset extension after the fixed 220-byte records: old scenes
    // have no trailer, and old readers already ignore trailing bytes. Only
    // emitted when at least one entity references a cooked model.
    {
        u32 assetCount = 0u;
        for (u32 slot = 0u; slot < world.count(); ++slot) {
            if (world.isAlive(slot) && world.hasAssetAt(slot)) {
                ++assetCount;
            }
        }
        if (assetCount > 0u) {
            appendBytes(out, "ASET", 4);
            appendU32(out, assetCount);
            for (u32 slot = 0u; slot < world.count(); ++slot) {
                if (!world.isAlive(slot) || !world.hasAssetAt(slot)) {
                    continue;
                }
                const char *assetPath = world.assetPathAt(slot);
                const u32 pathLen = static_cast<u32>(std::strlen(assetPath));
                appendU32(out, fileIds[slot]);
                appendU32(out, pathLen);
                appendBytes(out, assetPath, pathLen);
            }
        }
    }

    // Optional terrain trailer. Old readers ignore trailing bytes.
    if (world.hasTerrain()) {
        const terrain::Terrain &t = world.terrain();
        appendBytes(out, "TERR", 4);
        appendU32(out, t.resolution());
        const f32 size = t.size();
        const Vec3 origin = t.origin();
        appendBytes(out, &size, sizeof(size));
        appendBytes(out, &origin, sizeof(origin));
        appendU32(out, t.layerCount());
        appendU32(out, static_cast<u32>(t.material()));
        const std::vector<f32> &heights = t.heights();
        appendBytes(out, heights.data(), heights.size() * sizeof(f32));
        const std::vector<u8> &layers = t.layers();
        appendBytes(out, layers.data(), layers.size());
    }

    return true;
}

bool saveSceneBinary(const World &world, const char *path, const char *sceneName,
                     SceneError *error) noexcept
{
    if (error != nullptr) {
        *error = SceneError{};
    }
    if (path == nullptr) {
        setError(error, 0, 0, "no output path");
        return false;
    }
    std::vector<u8> out;
    if (!serializeSceneBinary(world, sceneName, out, error)) {
        return false;
    }
    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        setError(error, 0, 0, "cannot open file for writing");
        return false;
    }
    const bool ok = std::fwrite(out.data(), 1, out.size(), file) == out.size();
    if (std::fclose(file) != 0 || !ok) {
        setError(error, 0, 0, "write failed");
        return false;
    }
    return true;
}

bool parseSceneBinary(World &world, const u8 *begin, usize size, SceneInfo *info,
                      SceneError *error) noexcept
{
    if (info != nullptr) {
        *info = SceneInfo{};
    }
    if (error != nullptr) {
        *error = SceneError{};
    }
    const u8 *cursor = begin;
    const u8 *end = begin + size;
    char magic[4]{};
    u32 version = 0;
    u32 entityCount = 0;
    char sceneName[64]{};
    if (!readBytesFrom(cursor, end, magic, 4) || std::memcmp(magic, "APXS", 4) != 0) {
        setError(error, 0, 0, "bad binary scene magic");
        return false;
    }
    if (!readU32From(cursor, end, version) || version != 2u) {
        setError(error, 0, 0, "unsupported binary scene version");
        return false;
    }
    if (!readU32From(cursor, end, entityCount) ||
        !readBytesFrom(cursor, end, sceneName, sizeof(sceneName))) {
        setError(error, 0, 0, "truncated binary scene header");
        return false;
    }
    if (entityCount > world.capacity()) {
        setError(error, 0, 0, "scene exceeds world capacity");
        return false;
    }
    world.clear();

    std::vector<Entity> idMap(static_cast<usize>(entityCount) + 1u, Entity::invalid());
    std::vector<u32> parentIds(static_cast<usize>(entityCount) + 1u, 0u);
    std::vector<std::string> assetPaths(static_cast<usize>(entityCount) + 1u);
    bool ok = true;
    for (u32 i = 0; ok && i < entityCount; ++i) {
        BinaryRecord rec{};
        ok = readBytesFrom(cursor, end, &rec, sizeof(rec));
        if (!ok) {
            break;
        }
        if (rec.fileId == 0u || rec.fileId > entityCount || idMap[rec.fileId].valid()) {
            ok = false;
            break;
        }
        const Entity entity = world.createEntity();
        if (!entity.valid()) {
            ok = false;
            break;
        }
        idMap[rec.fileId] = entity;
        parentIds[rec.fileId] = rec.parentId;
        world.setNameRaw(entity, rec.name);
        TransformComponent t;
        t.position = Vec3(rec.position[0], rec.position[1], rec.position[2]);
        t.rotation = Vec3(rec.rotation[0], rec.rotation[1], rec.rotation[2]);
        t.scale = Vec3(rec.scale[0], rec.scale[1], rec.scale[2]);
        world.setLocalTransformRaw(entity, t);
        if ((rec.mask & kComponentRender) != 0u) {
            RenderComponent render;
            render.mesh = static_cast<renderer::MeshId>(rec.mesh);
            render.texture = static_cast<renderer::TextureId>(rec.texture);
            render.color = rec.color;
            render.roughness = rec.roughness;
            render.metallic = rec.metallic;
            render.emissive = Vec3(rec.emissive[0], rec.emissive[1], rec.emissive[2]);
            world.setRenderRaw(entity, render);
        }
        if ((rec.mask & kComponentCollider) != 0u) {
            ColliderComponent collider;
            collider.shape = static_cast<ColliderComponent::Shape>(rec.colliderShape);
            collider.halfExtents =
                Vec3(rec.halfExtents[0], rec.halfExtents[1], rec.halfExtents[2]);
            collider.radius = rec.radius;
            collider.height = rec.height;
            collider.trigger = rec.trigger != 0u;
            world.setColliderRaw(entity, collider);
        }
        if ((rec.mask & kComponentLight) != 0u) {
            LightComponent light;
            light.type = static_cast<renderer::LightType>(rec.lightType);
            light.color = Vec3(rec.lightColor[0], rec.lightColor[1], rec.lightColor[2]);
            light.intensity = rec.intensity;
            light.range = rec.range;
            light.innerAngle = rec.inner;
            light.outerAngle = rec.outer;
            world.setLightRaw(entity, light);
        }
        if ((rec.mask & kComponentScript) != 0u) {
            world.setScriptRaw(entity, rec.script);
        }
    }
    if (!ok) {
        world.clear();
        setError(error, 0, 0, "truncated or invalid binary scene");
        return false;
    }
    if (static_cast<usize>(end - cursor) >= 8u && std::memcmp(cursor, "ASET", 4) == 0) {
        cursor += 4;
        u32 assetCount = 0u;
        if (!readU32From(cursor, end, assetCount) || assetCount > entityCount) {
            world.clear();
            setError(error, 0, 0, "truncated binary asset extension");
            return false;
        }
        for (u32 a = 0u; a < assetCount; ++a) {
            u32 fileId = 0u;
            u32 pathLen = 0u;
            if (!readU32From(cursor, end, fileId) || !readU32From(cursor, end, pathLen) ||
                fileId == 0u || fileId > entityCount || pathLen == 0u ||
                pathLen >= kMaxAssetPath ||
                static_cast<usize>(end - cursor) < pathLen) {
                world.clear();
                setError(error, 0, 0, "invalid binary asset extension");
                return false;
            }
            if (!idMap[fileId].valid()) {
                world.clear();
                setError(error, 0, 0, "asset references an unknown entity");
                return false;
            }
            assetPaths[fileId].assign(reinterpret_cast<const char *>(cursor), pathLen);
            cursor += pathLen;
        }
        for (u32 id = 1u; id <= entityCount; ++id) {
            if (assetPaths[id].empty()) {
                continue;
            }
            RenderComponent render;
            if (const RenderComponent *existing =
                    world.getComponent<RenderComponent>(idMap[id])) {
                render = *existing;
            }
            copyText(render.assetPath, sizeof(render.assetPath), assetPaths[id].c_str());
            render.assetToken = 0u;
            world.setRenderRaw(idMap[id], render);
        }
    }
    if (static_cast<usize>(end - cursor) >= 4u && std::memcmp(cursor, "TERR", 4) == 0) {
        cursor += 4;
        u32 resolution = 0u;
        f32 size = 0.0f;
        Vec3 origin{};
        u32 layerCount = 0u;
        u32 material = 0u;
        if (!readU32From(cursor, end, resolution) ||
            !readBytesFrom(cursor, end, &size, sizeof(size)) ||
            !readBytesFrom(cursor, end, &origin, sizeof(origin)) ||
            !readU32From(cursor, end, layerCount) || !readU32From(cursor, end, material)) {
            world.clear();
            setError(error, 0, 0, "truncated binary terrain header");
            return false;
        }
        if (resolution < 2u || resolution > terrain::kMaxTerrainResolution ||
            !(size > 0.0f) || layerCount == 0u || layerCount > terrain::kMaxTerrainLayers ||
            material >= static_cast<u32>(renderer::TextureId::Count)) {
            world.clear();
            setError(error, 0, 0, "invalid binary terrain header");
            return false;
        }
        const usize nodeCount = static_cast<usize>(resolution) * resolution;
        const usize heightBytes = nodeCount * sizeof(f32);
        const usize layerBytes = nodeCount * layerCount;
        if (static_cast<usize>(end - cursor) < heightBytes + layerBytes) {
            world.clear();
            setError(error, 0, 0, "truncated binary terrain data");
            return false;
        }
        std::vector<f32> heights(nodeCount);
        std::vector<u8> layers(layerBytes);
        if (!readBytesFrom(cursor, end, heights.data(), heightBytes) ||
            !readBytesFrom(cursor, end, layers.data(), layerBytes)) {
            world.clear();
            setError(error, 0, 0, "truncated binary terrain data");
            return false;
        }
        terrain::TerrainDesc desc;
        desc.size = size;
        desc.resolution = resolution;
        desc.origin = origin;
        desc.layerCount = layerCount;
        desc.material = static_cast<renderer::TextureId>(material);
        terrain::Terrain t;
        if (!t.init(desc) || !t.setHeights(heights) || !t.setLayers(layers)) {
            world.clear();
            setError(error, 0, 0, "invalid binary terrain data");
            return false;
        }
        world.setTerrain(t);
    }

    for (u32 id = 1u; id <= entityCount; ++id) {
        if (!idMap[id].valid()) {
            continue;
        }
        const u32 parentId = parentIds[id];
        if (parentId == 0u) {
            continue;
        }
        if (parentId > entityCount || !idMap[parentId].valid() ||
            !world.setParent(idMap[id], idMap[parentId])) {
            world.clear();
            setError(error, 0, 0, "invalid parent link in binary scene");
            return false;
        }
    }
    if (info != nullptr) {
        *info = SceneInfo{};
        copyText(info->name, sizeof(info->name), sceneName);
        info->version = 2u;
        info->entities = world.aliveCount();
    }
    return true;
}

bool loadSceneBinary(World &world, const char *path, SceneInfo *info,
                     SceneError *error) noexcept
{
    if (info != nullptr) {
        *info = SceneInfo{};
    }
    if (error != nullptr) {
        *error = SceneError{};
    }
    std::vector<char> fileData;
    if (!readWholeFile(path, fileData, error)) {
        return false;
    }
    return parseSceneBinary(world, reinterpret_cast<const u8 *>(fileData.data()),
                            fileData.size() - 1u, info, error);
}

namespace {

bool parseI32Token(const char *token, i32 &value) noexcept
{
    if (token == nullptr || token[0] == '\0') {
        return false;
    }
    char *end = nullptr;
    const long parsed = std::strtol(token, &end, 10);
    if (end == token || *end != '\0' || parsed < -2147483647L || parsed > 2147483647L) {
        return false;
    }
    value = static_cast<i32>(parsed);
    return true;
}

bool writeBinaryFile(const char *path, const std::vector<u8> &bytes, SceneError *error) noexcept
{
    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        setError(error, 0, 0, "cannot open file for writing");
        return false;
    }
    const bool ok = bytes.empty() ||
                    std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    if (std::fclose(file) != 0 || !ok) {
        setError(error, 0, 0, "write failed");
        return false;
    }
    return true;
}

} // namespace

bool saveCellText(const World &world, const char *path, const CellHeader &header,
                  const CellDependency *dependencies, u32 dependencyCount,
                  SceneError *error) noexcept
{
    if (error != nullptr) {
        *error = SceneError{};
    }
    if (path == nullptr) {
        setError(error, 0, 0, "no output path");
        return false;
    }
    if (header.name[0] == '\0') {
        setError(error, 0, 0, "cell name is empty");
        return false;
    }
    if (dependencyCount > kMaxCellDependencies ||
        (dependencyCount > 0u && dependencies == nullptr)) {
        setError(error, 0, 0, "invalid cell dependency list");
        return false;
    }
    if (!(header.minX < header.maxX) || !(header.minZ < header.maxZ)) {
        setError(error, 0, 0, "invalid cell bounds");
        return false;
    }
    std::vector<char> out;
    out.reserve(256u);
    appendFmt(out, "cell ");
    appendQuoted(out, header.name);
    appendFmt(out, " grid %d %d bounds %.9g %.9g %.9g %.9g\n",
              static_cast<int>(header.gridX), static_cast<int>(header.gridZ),
              static_cast<double>(header.minX), static_cast<double>(header.minZ),
              static_cast<double>(header.maxX), static_cast<double>(header.maxZ));
    for (u32 i = 0; i < dependencyCount; ++i) {
        if (dependencies[i].path[0] == '\0') {
            setError(error, 0, 0, "empty cell dependency path");
            return false;
        }
        appendFmt(out, "depends ");
        appendQuoted(out, dependencies[i].path);
        out.push_back('\n');
    }
    std::vector<char> sceneText;
    if (!serializeSceneText(world, header.name, sceneText, error)) {
        return false;
    }
    out.insert(out.end(), sceneText.begin(), sceneText.end());

    std::FILE *file = std::fopen(path, "wb");
    if (file == nullptr) {
        setError(error, 0, 0, "cannot open file for writing");
        return false;
    }
    const bool ok = std::fwrite(out.data(), 1, out.size(), file) == out.size();
    if (std::fclose(file) != 0 || !ok) {
        setError(error, 0, 0, "write failed");
        return false;
    }
    return true;
}

bool saveCellBinary(const World &world, const char *path, const CellHeader &header,
                    const CellDependency *dependencies, u32 dependencyCount,
                    SceneError *error) noexcept
{
    if (error != nullptr) {
        *error = SceneError{};
    }
    if (path == nullptr) {
        setError(error, 0, 0, "no output path");
        return false;
    }
    if (header.name[0] == '\0') {
        setError(error, 0, 0, "cell name is empty");
        return false;
    }
    if (dependencyCount > kMaxCellDependencies ||
        (dependencyCount > 0u && dependencies == nullptr)) {
        setError(error, 0, 0, "invalid cell dependency list");
        return false;
    }
    if (!(header.minX < header.maxX) || !(header.minZ < header.maxZ)) {
        setError(error, 0, 0, "invalid cell bounds");
        return false;
    }
    std::vector<u8> sceneBytes;
    if (!serializeSceneBinary(world, header.name, sceneBytes, error)) {
        return false;
    }
    std::vector<u8> out;
    out.reserve(128u + sceneBytes.size());
    appendBytes(out, "APXC", 4u);
    appendU32(out, 1u);
    char name[64]{};
    copyText(name, sizeof(name), header.name);
    appendBytes(out, name, sizeof(name));
    appendU32(out, static_cast<u32>(header.gridX));
    appendU32(out, static_cast<u32>(header.gridZ));
    const f32 bounds[4] = {header.minX, header.minZ, header.maxX, header.maxZ};
    appendBytes(out, bounds, sizeof(bounds));
    appendU32(out, dependencyCount);
    for (u32 i = 0; i < dependencyCount; ++i) {
        if (dependencies[i].path[0] == '\0') {
            setError(error, 0, 0, "empty cell dependency path");
            return false;
        }
        const u32 length = static_cast<u32>(std::strlen(dependencies[i].path));
        if (length >= kMaxAssetPath) {
            setError(error, 0, 0, "cell dependency path too long");
            return false;
        }
        appendU32(out, length);
        appendBytes(out, dependencies[i].path, length);
    }
    appendU32(out, static_cast<u32>(sceneBytes.size()));
    appendBytes(out, sceneBytes.data(), sceneBytes.size());
    return writeBinaryFile(path, out, error);
}

bool loadCellText(World &world, const char *path, CellHeader *header,
                  CellDependency *dependencies, u32 maxDependencies, u32 &dependencyCount,
                  SceneInfo *info, SceneError *error) noexcept
{
    dependencyCount = 0u;
    if (info != nullptr) {
        *info = SceneInfo{};
    }
    if (error != nullptr) {
        *error = SceneError{};
    }
    if (path == nullptr) {
        setError(error, 0, 0, "no input path");
        return false;
    }
    std::vector<char> text;
    if (!readWholeFile(path, text, error)) {
        return false;
    }
    const char *cursor = text.data();
    const char *end = cursor + (text.size() - 1u);
    CellHeader localHeader;
    bool headerSeen = false;
    const char *sceneStart = nullptr;
    u32 sceneLength = 0u;
    u32 lineNumber = 0u;
    while (cursor < end) {
        const char *lineStart = cursor;
        while (cursor < end && *cursor != '\n') {
            ++cursor;
        }
        const char *lineEnd = cursor;
        if (cursor < end && *cursor == '\n') {
            ++cursor;
        }
        usize lineLength = static_cast<usize>(lineEnd - lineStart);
        if (lineLength > 0u && lineStart[lineLength - 1u] == '\r') {
            --lineLength;
        }
        ++lineNumber;
        Token tokens[kMaxTokens];
        u32 count = 0u;
        if (!tokenizeLine(lineStart, static_cast<u32>(lineLength), tokens, count, error,
                          lineNumber)) {
            return false;
        }
        if (count == 0u) {
            continue;
        }
        if (!headerSeen) {
            if (std::strcmp(tokens[0].text, "cell") != 0 || count != 10u ||
                std::strcmp(tokens[2].text, "grid") != 0 ||
                std::strcmp(tokens[5].text, "bounds") != 0 ||
                !parseI32Token(tokens[3].text, localHeader.gridX) ||
                !parseI32Token(tokens[4].text, localHeader.gridZ) ||
                !parseFloat(tokens[6].text, localHeader.minX) ||
                !parseFloat(tokens[7].text, localHeader.minZ) ||
                !parseFloat(tokens[8].text, localHeader.maxX) ||
                !parseFloat(tokens[9].text, localHeader.maxZ)) {
                setError(error, lineNumber, tokens[0].column,
                         "expected: cell name grid gx gz bounds minX minZ maxX maxZ");
                return false;
            }
            copyText(localHeader.name, sizeof(localHeader.name), tokens[1].text);
            headerSeen = true;
        } else if (std::strcmp(tokens[0].text, "depends") == 0) {
            if (count != 2u) {
                setError(error, lineNumber, tokens[0].column, "expected: depends path");
                return false;
            }
            if (dependencyCount >= kMaxCellDependencies || dependencyCount >= maxDependencies ||
                dependencies == nullptr) {
                setError(error, lineNumber, tokens[0].column, "too many cell dependencies");
                return false;
            }
            const usize length = std::strlen(tokens[1].text);
            if (length == 0u || length >= kMaxAssetPath) {
                setError(error, lineNumber, tokens[1].column,
                         "cell dependency path is empty or too long");
                return false;
            }
            copyText(dependencies[dependencyCount].path, kMaxAssetPath, tokens[1].text);
            ++dependencyCount;
        } else if (std::strcmp(tokens[0].text, "scene") == 0) {
            sceneStart = lineStart;
            sceneLength = static_cast<u32>(end - lineStart);
            break;
        } else {
            setError(error, lineNumber, tokens[0].column, "unexpected cell keyword");
            return false;
        }
    }
    if (!headerSeen || sceneStart == nullptr) {
        setError(error, lineNumber, 1, "missing cell header or scene body");
        return false;
    }
    if (!(localHeader.minX < localHeader.maxX) || !(localHeader.minZ < localHeader.maxZ)) {
        setError(error, 0, 0, "invalid cell bounds");
        return false;
    }
    if (!parseSceneText(world, sceneStart, sceneLength, info, error)) {
        return false;
    }
    localHeader.dependencyCount = dependencyCount;
    if (header != nullptr) {
        *header = localHeader;
    }
    return true;
}

bool loadCellBinary(World &world, const char *path, CellHeader *header,
                    CellDependency *dependencies, u32 maxDependencies, u32 &dependencyCount,
                    SceneInfo *info, SceneError *error) noexcept
{
    dependencyCount = 0u;
    if (info != nullptr) {
        *info = SceneInfo{};
    }
    if (error != nullptr) {
        *error = SceneError{};
    }
    if (path == nullptr) {
        setError(error, 0, 0, "no input path");
        return false;
    }
    std::vector<char> fileData;
    if (!readWholeFile(path, fileData, error)) {
        return false;
    }
    const auto *begin = reinterpret_cast<const u8 *>(fileData.data());
    const u8 *cursor = begin;
    const u8 *end = begin + (fileData.size() - 1u);
    char magic[4]{};
    u32 version = 0u;
    if (!readBytesFrom(cursor, end, magic, 4u) || std::memcmp(magic, "APXC", 4u) != 0 ||
        !readU32From(cursor, end, version) || version != 1u) {
        setError(error, 0, 0, "bad binary cell magic or version");
        return false;
    }
    CellHeader localHeader;
    if (!readBytesFrom(cursor, end, localHeader.name, sizeof(localHeader.name))) {
        setError(error, 0, 0, "truncated binary cell header");
        return false;
    }
    u32 rawGridX = 0u;
    u32 rawGridZ = 0u;
    f32 bounds[4]{};
    u32 depCount = 0u;
    if (!readU32From(cursor, end, rawGridX) || !readU32From(cursor, end, rawGridZ) ||
        !readBytesFrom(cursor, end, bounds, sizeof(bounds)) ||
        !readU32From(cursor, end, depCount)) {
        setError(error, 0, 0, "truncated binary cell header");
        return false;
    }
    localHeader.gridX = static_cast<i32>(rawGridX);
    localHeader.gridZ = static_cast<i32>(rawGridZ);
    localHeader.minX = bounds[0];
    localHeader.minZ = bounds[1];
    localHeader.maxX = bounds[2];
    localHeader.maxZ = bounds[3];
    if (!(localHeader.minX < localHeader.maxX) || !(localHeader.minZ < localHeader.maxZ)) {
        setError(error, 0, 0, "invalid cell bounds");
        return false;
    }
    if (depCount > kMaxCellDependencies || depCount > maxDependencies ||
        (depCount > 0u && dependencies == nullptr)) {
        setError(error, 0, 0, "too many cell dependencies");
        return false;
    }
    for (u32 i = 0u; i < depCount; ++i) {
        u32 length = 0u;
        if (!readU32From(cursor, end, length) || length == 0u || length >= kMaxAssetPath ||
            static_cast<usize>(end - cursor) < length) {
            setError(error, 0, 0, "invalid binary cell dependency");
            return false;
        }
        std::memcpy(dependencies[i].path, cursor, length);
        dependencies[i].path[length] = '\0';
        cursor += length;
    }
    dependencyCount = depCount;
    u32 sceneLength = 0u;
    if (!readU32From(cursor, end, sceneLength) ||
        static_cast<usize>(end - cursor) < sceneLength) {
        setError(error, 0, 0, "truncated binary cell scene");
        return false;
    }
    if (!parseSceneBinary(world, cursor, sceneLength, info, error)) {
        return false;
    }
    localHeader.dependencyCount = depCount;
    if (header != nullptr) {
        *header = localHeader;
    }
    return true;
}

bool loadCell(World &world, const char *path, CellHeader *header, CellDependency *dependencies,
              u32 maxDependencies, u32 &dependencyCount, SceneInfo *info,
              SceneError *error) noexcept
{
    if (path == nullptr) {
        setError(error, 0, 0, "no input path");
        return false;
    }
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        setError(error, 0, 0, "cannot open file");
        return false;
    }
    char magic[4]{};
    const usize read = std::fread(magic, 1, 4, file);
    std::fclose(file);
    if (read == 4 && std::memcmp(magic, "APXC", 4) == 0) {
        return loadCellBinary(world, path, header, dependencies, maxDependencies,
                              dependencyCount, info, error);
    }
    return loadCellText(world, path, header, dependencies, maxDependencies, dependencyCount,
                        info, error);
}

bool loadScene(World &world, const char *path, SceneInfo *info, SceneError *error) noexcept
{
    if (path == nullptr) {
        setError(error, 0, 0, "no input path");
        return false;
    }
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        setError(error, 0, 0, "cannot open file");
        return false;
    }
    char magic[4]{};
    const usize read = std::fread(magic, 1, 4, file);
    std::fclose(file);
    if (read == 4 && std::memcmp(magic, "APXS", 4) == 0) {
        return loadSceneBinary(world, path, info, error);
    }
    return loadSceneText(world, path, info, error);
}

} // namespace apex::scene
