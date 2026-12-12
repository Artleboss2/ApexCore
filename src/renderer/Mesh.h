#pragma once

#include "core/Types.h"
#include "renderer/GL.h"

namespace apex::renderer {

// Interleaved vertex: position + normal, 24 bytes. One buffer, one binding.
struct MeshVertex {
    f32 px = 0.0f;
    f32 py = 0.0f;
    f32 pz = 0.0f;
    f32 nx = 0.0f;
    f32 ny = 0.0f;
    f32 nz = 0.0f;
};

// GPU mesh handles only. The CPU-side vertex/index arrays are the caller's, and
// they are dropped right after uploadMesh() returns: the GPU copy is all that
// stays in memory.
struct Mesh {
    u32 vao = 0;
    u32 vbo = 0;
    u32 ibo = 0;
    u32 indexCount = 0;

    void destroy() noexcept;
};

// Uploads vertices and indices into immutable buffers (glNamedBufferStorage) and
// wires the VAO through DSA. No glBindBuffer, no GL_ARRAY_BUFFER state change.
[[nodiscard]] bool uploadMesh(Mesh &mesh, const MeshVertex *vertices, u32 vertexCount,
                              const u32 *indices, u32 indexCount) noexcept;

// Adds a per-instance vertex stream to an existing mesh.
//   divisor 1: one record per drawn instance (instanced boxes)
//   divisor 0: the same record for every vertex (static props such as the ground)
[[nodiscard]] bool bindInstanceBuffer(Mesh &mesh, u32 buffer, u32 divisor = 1) noexcept;

} // namespace apex::renderer
