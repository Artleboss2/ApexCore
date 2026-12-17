#include "assets/model.h"

#include <cmath>

namespace apex::assets {

void computeNormalsAndTangents(MeshPrimitive &primitive) noexcept
{
    const usize vertexCount = primitive.vertices.size();
    if (vertexCount == 0) {
        return;
    }
    if (primitive.indices.empty()) {
        primitive.indices.reserve(vertexCount);
        for (usize i = 0; i < vertexCount; ++i) {
            primitive.indices.push_back(static_cast<u32>(i));
        }
    }

    bool needNormals = false;
    for (const MeshVertex &vertex : primitive.vertices) {
        if (length(vertex.normal) < 1e-6f) {
            needNormals = true;
            break;
        }
    }
    if (needNormals) {
        for (MeshVertex &vertex : primitive.vertices) {
            vertex.normal = Vec3(0.0f, 0.0f, 0.0f);
        }
        for (usize i = 0; i + 2 < primitive.indices.size(); i += 3) {
            const u32 i0 = primitive.indices[i];
            const u32 i1 = primitive.indices[i + 1];
            const u32 i2 = primitive.indices[i + 2];
            if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) {
                continue;
            }
            const Vec3 e1 = primitive.vertices[i1].position - primitive.vertices[i0].position;
            const Vec3 e2 = primitive.vertices[i2].position - primitive.vertices[i0].position;
            const Vec3 faceNormal = cross(e1, e2);
            primitive.vertices[i0].normal += faceNormal;
            primitive.vertices[i1].normal += faceNormal;
            primitive.vertices[i2].normal += faceNormal;
        }
        for (MeshVertex &vertex : primitive.vertices) {
            const Vec3 n = normalize(vertex.normal);
            vertex.normal = length(n) > 0.5f ? n : Vec3(0.0f, 1.0f, 0.0f);
        }
    } else {
        for (MeshVertex &vertex : primitive.vertices) {
            vertex.normal = normalize(vertex.normal);
        }
    }

    std::vector<Vec3> tangentAccum(vertexCount, Vec3(0.0f, 0.0f, 0.0f));
    std::vector<Vec3> bitangentAccum(vertexCount, Vec3(0.0f, 0.0f, 0.0f));
    for (usize i = 0; i + 2 < primitive.indices.size(); i += 3) {
        const u32 i0 = primitive.indices[i];
        const u32 i1 = primitive.indices[i + 1];
        const u32 i2 = primitive.indices[i + 2];
        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) {
            continue;
        }
        const MeshVertex &v0 = primitive.vertices[i0];
        const MeshVertex &v1 = primitive.vertices[i1];
        const MeshVertex &v2 = primitive.vertices[i2];
        const Vec3 e1 = v1.position - v0.position;
        const Vec3 e2 = v2.position - v0.position;
        const f32 du1 = v1.uv.x - v0.uv.x;
        const f32 dv1 = v1.uv.y - v0.uv.y;
        const f32 du2 = v2.uv.x - v0.uv.x;
        const f32 dv2 = v2.uv.y - v0.uv.y;
        const f32 det = du1 * dv2 - du2 * dv1;
        if (std::fabs(det) < 1e-12f) {
            continue;
        }
        const f32 inv = 1.0f / det;
        const Vec3 tangent = (e1 * dv2 - e2 * dv1) * inv;
        const Vec3 bitangent = (e2 * du1 - e1 * du2) * inv;
        tangentAccum[i0] += tangent;
        tangentAccum[i1] += tangent;
        tangentAccum[i2] += tangent;
        bitangentAccum[i0] += bitangent;
        bitangentAccum[i1] += bitangent;
        bitangentAccum[i2] += bitangent;
    }

    for (usize i = 0; i < vertexCount; ++i) {
        MeshVertex &vertex = primitive.vertices[i];
        const Vec3 n = vertex.normal;
        Vec3 tangent = tangentAccum[i] - n * dot(n, tangentAccum[i]);
        const f32 tangentLength = length(tangent);
        if (tangentLength > 1e-5f) {
            tangent = tangent / tangentLength;
        } else {
            const Vec3 axis = std::fabs(n.y) < 0.9f ? Vec3(0.0f, 1.0f, 0.0f)
                                                     : Vec3(1.0f, 0.0f, 0.0f);
            tangent = normalize(cross(axis, n));
            if (length(tangent) < 0.5f) {
                tangent = Vec3(1.0f, 0.0f, 0.0f);
            }
        }
        vertex.tangent = tangent;
        vertex.tangentSign = dot(cross(n, tangent), bitangentAccum[i]) < 0.0f ? -1.0f : 1.0f;
    }
}

} // namespace apex::assets
