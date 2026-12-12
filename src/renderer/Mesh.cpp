#include "renderer/Mesh.h"

#include <cstddef>

#include "renderer/InstanceData.h"

namespace apex::renderer {

void Mesh::destroy() noexcept
{
    if (vao != 0) {
        glDeleteVertexArrays(1, &vao);
        vao = 0;
    }
    if (vbo != 0) {
        glDeleteBuffers(1, &vbo);
        vbo = 0;
    }
    if (ibo != 0) {
        glDeleteBuffers(1, &ibo);
        ibo = 0;
    }
    indexCount = 0;
}

bool uploadMesh(Mesh &mesh, const MeshVertex *vertices, u32 vertexCount,
                const u32 *indices, u32 indexCount) noexcept
{
    if (vertices == nullptr || indices == nullptr || vertexCount == 0 || indexCount == 0) {
        return false;
    }

    glCreateVertexArrays(1, &mesh.vao);
    glCreateBuffers(1, &mesh.vbo);
    glCreateBuffers(1, &mesh.ibo);

    // Immutable storage with no mapping flag: the driver is free to keep the
    // data GPU-side only and to drop its CPU shadow copy. Geometry is uploaded
    // once, so a mappable or dynamic buffer would only waste RAM.
    glNamedBufferStorage(mesh.vbo, static_cast<GLsizeiptr>(vertexCount * sizeof(MeshVertex)),
                         vertices, 0);
    glNamedBufferStorage(mesh.ibo, static_cast<GLsizeiptr>(indexCount * sizeof(u32)),
                         indices, 0);

    // Direct State Access: the VAO is edited without being bound.
    glVertexArrayVertexBuffer(mesh.vao, 0, mesh.vbo, 0,
                              static_cast<GLsizei>(sizeof(MeshVertex)));
    glVertexArrayElementBuffer(mesh.vao, mesh.ibo);

    glEnableVertexArrayAttrib(mesh.vao, 0);
    glVertexArrayAttribFormat(mesh.vao, 0, 3, GL_FLOAT, GL_FALSE,
                              static_cast<GLuint>(offsetof(MeshVertex, px)));
    glVertexArrayAttribBinding(mesh.vao, 0, 0);

    glEnableVertexArrayAttrib(mesh.vao, 1);
    glVertexArrayAttribFormat(mesh.vao, 1, 3, GL_FLOAT, GL_FALSE,
                              static_cast<GLuint>(offsetof(MeshVertex, nx)));
    glVertexArrayAttribBinding(mesh.vao, 1, 0);

    mesh.indexCount = indexCount;
    return true;
}

bool bindInstanceBuffer(Mesh &mesh, u32 buffer, u32 divisor) noexcept
{
    if (mesh.vao == 0 || buffer == 0) {
        return false;
    }

    glVertexArrayVertexBuffer(mesh.vao, 1, buffer, 0,
                              static_cast<GLsizei>(sizeof(InstanceData)));

    // location 2: vec4 world position + rotation around Y
    glEnableVertexArrayAttrib(mesh.vao, 2);
    glVertexArrayAttribFormat(mesh.vao, 2, 4, GL_FLOAT, GL_FALSE, 0);
    glVertexArrayAttribBinding(mesh.vao, 2, 1);

    // location 3: vec3 scale
    glEnableVertexArrayAttrib(mesh.vao, 3);
    glVertexArrayAttribFormat(mesh.vao, 3, 3, GL_FLOAT, GL_FALSE,
                              static_cast<GLuint>(offsetof(InstanceData, scaleX)));
    glVertexArrayAttribBinding(mesh.vao, 3, 1);

    // location 4: RGBA colour packed in four bytes, normalised by the GPU
    glEnableVertexArrayAttrib(mesh.vao, 4);
    glVertexArrayAttribFormat(mesh.vao, 4, 4, GL_UNSIGNED_BYTE, GL_TRUE,
                              static_cast<GLuint>(offsetof(InstanceData, color)));
    glVertexArrayAttribBinding(mesh.vao, 4, 1);

    // Divisor applies to the whole instance binding (DSA form).
    glVertexArrayBindingDivisor(mesh.vao, 1, divisor);

    return true;
}

} // namespace apex::renderer
