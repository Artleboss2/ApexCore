// Baker: turns a 3D model exported from Forgent3D (STL) into engine geometry.
//
//   bake <model.stl> <header.h>
//
// The engine loads no file at run time: a model becomes a C++ header of
// vertices and indices, compiled into the program. This tool is the whole
// importer, and it takes either STL flavour:
//   * ASCII  "solid ... facet normal ... vertex ..."
//   * binary 80-byte header, u32 triangle count, 50 bytes per triangle
//
// What it does to the mesh:
//   * centre it on its bounding box and scale it so the longest side is 1,
//     which is the engine convention: an entity scale of 1 is one unit;
//   * keep the facet normal as the vertex normal, so a crate stays sharp and a
//     curved part keeps the normals the CAD tool computed;
//   * give each vertex a 0..1 UV from its position, so a wood or metal tile
//     covers each face instead of stretching over the whole part.
//
// Small on purpose: no library, no allocation beyond one vector, and a clear
// message instead of a crash on a file it cannot read.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Triangle {
    Vec3 normal;
    Vec3 a;
    Vec3 b;
    Vec3 c;
};

bool readWholeFile(const char *path, std::vector<unsigned char> &out) noexcept
{
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        std::fprintf(stderr, "bake: cannot open %s\n", path);
        return false;
    }
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (size <= 0) {
        std::fclose(file);
        std::fprintf(stderr, "bake: %s is empty\n", path);
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    const std::size_t read = std::fread(out.data(), 1, out.size(), file);
    std::fclose(file);
    if (read != out.size()) {
        std::fprintf(stderr, "bake: short read on %s\n", path);
        return false;
    }
    return true;
}

float readFloat(const unsigned char *p) noexcept
{
    float value = 0.0f;
    std::memcpy(&value, p, sizeof(value));
    return value;
}

std::uint32_t readU32(const unsigned char *p) noexcept
{
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8u) |
           (static_cast<std::uint32_t>(p[2]) << 16u) | (static_cast<std::uint32_t>(p[3]) << 24u);
}

bool isBinaryStl(const std::vector<unsigned char> &data) noexcept
{
    if (data.size() < 84) {
        return false;
    }
    const std::uint32_t count = readU32(data.data() + 80);
    // The two sizes must agree, otherwise the file is ASCII that happens to have
    // a readable byte count at offset 80.
    return 84ull + 50ull * static_cast<unsigned long long>(count) == data.size();
}

bool parseBinary(const std::vector<unsigned char> &data, std::vector<Triangle> &out) noexcept
{
    const std::uint32_t count = readU32(data.data() + 80);
    out.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const unsigned char *p = data.data() + 84 + static_cast<std::size_t>(i) * 50;
        Triangle triangle;
        triangle.normal = Vec3{readFloat(p), readFloat(p + 4), readFloat(p + 8)};
        triangle.a = Vec3{readFloat(p + 12), readFloat(p + 16), readFloat(p + 20)};
        triangle.b = Vec3{readFloat(p + 24), readFloat(p + 28), readFloat(p + 32)};
        triangle.c = Vec3{readFloat(p + 36), readFloat(p + 40), readFloat(p + 44)};
        out.push_back(triangle);
    }
    return true;
}

bool parseAscii(const std::vector<unsigned char> &data, std::vector<Triangle> &out) noexcept
{
    std::string text(reinterpret_cast<const char *>(data.data()), data.size());
    std::size_t at = 0;
    Triangle triangle;
    int vertices = 0;
    bool inFacet = false;

    // Reads one number from the line and moves the cursor past it. The cursor is
    // an index into that line, not into the whole file.
    const auto readNumber = [](const std::string &line, std::size_t &cursor,
                               float &value) noexcept {
        while (cursor < line.size() &&
               (line[cursor] == ' ' || line[cursor] == '\t' || line[cursor] == '\r')) {
            ++cursor;
        }
        char *end = nullptr;
        value = std::strtof(line.c_str() + cursor, &end);
        if (end == line.c_str() + cursor) {
            return false;
        }
        cursor = static_cast<std::size_t>(end - line.c_str());
        return true;
    };

    while (at < text.size()) {
        const std::size_t lineEnd = text.find('\n', at);
        const std::size_t end = lineEnd == std::string::npos ? text.size() : lineEnd;
        std::string line = text.substr(at, end - at);
        at = end + 1;

        std::size_t cursor = 0;
        const auto skipSpace = [&line](std::size_t &c) noexcept {
            while (c < line.size() && (line[c] == ' ' || line[c] == '\t' || line[c] == '\r')) {
                ++c;
            }
        };
        skipSpace(cursor);

        if (line.compare(cursor, 5, "facet") == 0) {
            inFacet = true;
            vertices = 0;
            cursor += 5;
            skipSpace(cursor);
            if (line.compare(cursor, 6, "normal") == 0) {
                cursor += 6;
                float nx = 0.0f;
                float ny = 0.0f;
                float nz = 0.0f;
                if (readNumber(line, cursor, nx) && readNumber(line, cursor, ny) &&
                    readNumber(line, cursor, nz)) {
                    triangle.normal = Vec3{nx, ny, nz};
                }
            }
        } else if (inFacet && line.compare(cursor, 6, "vertex") == 0) {
            cursor += 6;
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
            if (!readNumber(line, cursor, x) || !readNumber(line, cursor, y) ||
                !readNumber(line, cursor, z)) {
                return false;
            }
            const Vec3 point{x, y, z};
            if (vertices == 0) {
                triangle.a = point;
            } else if (vertices == 1) {
                triangle.b = point;
            } else {
                triangle.c = point;
            }
            ++vertices;
        } else if (line.compare(cursor, 8, "endfacet") == 0) {
            if (vertices == 3) {
                out.push_back(triangle);
            }
            inFacet = false;
            vertices = 0;
        }
    }
    return !out.empty();
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: bake <model.stl> <generated header.h>\n");
        return 1;
    }

    std::vector<unsigned char> data;
    if (!readWholeFile(argv[1], data)) {
        return 1;
    }

    std::vector<Triangle> triangles;
    if (isBinaryStl(data)) {
        if (!parseBinary(data, triangles)) {
            return 1;
        }
    } else if (!parseAscii(data, triangles) || triangles.empty()) {
        std::fprintf(stderr, "bake: %s is not an STL I can read\n", argv[1]);
        return 1;
    }
    if (triangles.empty()) {
        std::fprintf(stderr, "bake: %s holds no triangle\n", argv[1]);
        return 1;
    }

    Vec3 low{triangles[0].a.x, triangles[0].a.y, triangles[0].a.z};
    Vec3 high = low;
    for (const Triangle &t : triangles) {
        const Vec3 points[3] = {t.a, t.b, t.c};
        for (const Vec3 &p : points) {
            low.x = std::fmin(low.x, p.x);
            low.y = std::fmin(low.y, p.y);
            low.z = std::fmin(low.z, p.z);
            high.x = std::fmax(high.x, p.x);
            high.y = std::fmax(high.y, p.y);
            high.z = std::fmax(high.z, p.z);
        }
    }
    const Vec3 centre{(low.x + high.x) * 0.5f, (low.y + high.y) * 0.5f, (low.z + high.z) * 0.5f};
    const float extent = std::fmax(high.x - low.x, std::fmax(high.y - low.y, high.z - low.z));
    if (extent <= 0.0f) {
        std::fprintf(stderr, "bake: %s has no volume\n", argv[1]);
        return 1;
    }
    const float scale = 1.0f / extent;

    std::FILE *header = std::fopen(argv[2], "wb");
    if (header == nullptr) {
        std::fprintf(stderr, "bake: cannot write %s\n", argv[2]);
        return 1;
    }

    std::fprintf(header,
                 "// Generated by packaging/models/bake.cpp from %s: do not edit.\n"
                 "// %zu triangles, centred on the bounding box, longest side 1.\n"
                 "// Rebuild with packaging/models/bake_models.sh.\n"
                 "#pragma once\n\n"
                 "namespace apex::renderer {\n\n"
                 "inline constexpr u32 kPropVertexCount = %zu;\n"
                 "inline constexpr u32 kPropIndexCount = %zu;\n\n"
                 "inline const Vertex kPropVertices[] = {\n",
                 argv[1], triangles.size(), triangles.size() * 3, triangles.size() * 3);

    for (const Triangle &t : triangles) {
        const Vec3 points[3] = {t.a, t.b, t.c};
        for (const Vec3 &p : points) {
            const float x = (p.x - centre.x) * scale;
            const float y = (p.y - centre.y) * scale;
            const float z = (p.z - centre.z) * scale;
            std::fprintf(header,
                         "    {Vec3(%.6ff, %.6ff, %.6ff), Vec3(%.6ff, %.6ff, %.6ff), "
                         "Vec2(%.6ff, %.6ff)},\n",
                         x, y, z, t.normal.x, t.normal.y, t.normal.z, x + 0.5f, 0.5f - z);
        }
    }
    std::fprintf(header, "};\n\ninline constexpr u32 kPropIndices[] = {\n");
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        std::fprintf(header, "    %zu, %zu, %zu,\n", t * 3, t * 3 + 1, t * 3 + 2);
    }
    std::fprintf(header, "};\n\n} // namespace apex::renderer\n");
    std::fclose(header);

    std::printf("bake: %s -> %s, %zu triangles\n", argv[1], argv[2], triangles.size());
    return 0;
}
