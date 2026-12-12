#include "renderer/Renderer.h"

#include <cstdio>

#include <glm/gtc/type_ptr.hpp>

#include "memory/ArenaAllocator.h"
#include "renderer/GL.h"

#ifndef APEX_SHADER_DIR
#define APEX_SHADER_DIR "shaders"
#endif

namespace apex::renderer {

namespace {

// 24 vertices / 36 indices: every face keeps its own normal, so a single
// forward-lit pass needs no normal-map tangent frame.
constexpr MeshVertex kBoxVertices[24] = {
    // +X
    {0.5f, -0.5f, -0.5f, 1.0f, 0.0f, 0.0f},
    {0.5f, 0.5f, -0.5f, 1.0f, 0.0f, 0.0f},
    {0.5f, 0.5f, 0.5f, 1.0f, 0.0f, 0.0f},
    {0.5f, -0.5f, 0.5f, 1.0f, 0.0f, 0.0f},
    // -X
    {-0.5f, -0.5f, 0.5f, -1.0f, 0.0f, 0.0f},
    {-0.5f, 0.5f, 0.5f, -1.0f, 0.0f, 0.0f},
    {-0.5f, 0.5f, -0.5f, -1.0f, 0.0f, 0.0f},
    {-0.5f, -0.5f, -0.5f, -1.0f, 0.0f, 0.0f},
    // +Y
    {-0.5f, 0.5f, -0.5f, 0.0f, 1.0f, 0.0f},
    {-0.5f, 0.5f, 0.5f, 0.0f, 1.0f, 0.0f},
    {0.5f, 0.5f, 0.5f, 0.0f, 1.0f, 0.0f},
    {0.5f, 0.5f, -0.5f, 0.0f, 1.0f, 0.0f},
    // -Y
    {-0.5f, -0.5f, 0.5f, 0.0f, -1.0f, 0.0f},
    {-0.5f, -0.5f, -0.5f, 0.0f, -1.0f, 0.0f},
    {0.5f, -0.5f, -0.5f, 0.0f, -1.0f, 0.0f},
    {0.5f, -0.5f, 0.5f, 0.0f, -1.0f, 0.0f},
    // +Z
    {-0.5f, -0.5f, 0.5f, 0.0f, 0.0f, 1.0f},
    {0.5f, -0.5f, 0.5f, 0.0f, 0.0f, 1.0f},
    {0.5f, 0.5f, 0.5f, 0.0f, 0.0f, 1.0f},
    {-0.5f, 0.5f, 0.5f, 0.0f, 0.0f, 1.0f},
    // -Z
    {0.5f, -0.5f, -0.5f, 0.0f, 0.0f, -1.0f},
    {-0.5f, -0.5f, -0.5f, 0.0f, 0.0f, -1.0f},
    {-0.5f, 0.5f, -0.5f, 0.0f, 0.0f, -1.0f},
    {0.5f, 0.5f, -0.5f, 0.0f, 0.0f, -1.0f},
};

constexpr u32 kBoxIndices[36] = {
    0,  1,  2,  0,  2,  3,  4,  5,  6,  4,  6,  7,  8,  9,  10, 8,  10, 11,
    12, 13, 14, 12, 14, 15, 16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23,
};

// The ground is a single quad: 4 vertices, 6 indices, 96 bytes on the CPU. The
// grid lines come from the fragment shader, so no texture and no dense line
// geometry is needed.
constexpr f32 kGroundExtent = 60.0f;
constexpr MeshVertex kGroundVertices[4] = {
    {-kGroundExtent, 0.0f, -kGroundExtent, 0.0f, 1.0f, 0.0f},
    {kGroundExtent, 0.0f, -kGroundExtent, 0.0f, 1.0f, 0.0f},
    {kGroundExtent, 0.0f, kGroundExtent, 0.0f, 1.0f, 0.0f},
    {-kGroundExtent, 0.0f, kGroundExtent, 0.0f, 1.0f, 0.0f},
};
constexpr u32 kGroundIndices[6] = {0, 1, 2, 0, 2, 3};

constexpr const char *kVertexShaderPaths[] = {
    "shaders/basic.vert",
    "../shaders/basic.vert",
    APEX_SHADER_DIR "/basic.vert",
};

constexpr const char *kFragmentShaderPaths[] = {
    "shaders/basic.frag",
    "../shaders/basic.frag",
    APEX_SHADER_DIR "/basic.frag",
};

// Reads a text file straight into the arena. The returned buffer is valid until
// the arena is reset, which happens right after the shader is compiled.
char *readTextFile(memory::ArenaAllocator &arena, const char *path, usize &outSize) noexcept
{
    std::FILE *file = std::fopen(path, "rb");
    if (file == nullptr) {
        return nullptr;
    }

    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (size <= 0) {
        std::fclose(file);
        return nullptr;
    }

    // size + 1 for the terminating zero, so the source can be passed directly
    // to glShaderSource and printed in an error message.
    char *buffer = arena.allocateArray<char>(static_cast<usize>(size) + 1u);
    if (buffer == nullptr) {
        std::fclose(file);
        return nullptr;
    }

    const usize read = std::fread(buffer, 1, static_cast<usize>(size), file);
    std::fclose(file);
    if (read != static_cast<usize>(size)) {
        return nullptr;
    }

    buffer[size] = '\0';
    outSize = static_cast<usize>(size);
    return buffer;
}

template <usize N>
char *readFirstAvailable(memory::ArenaAllocator &arena, const char *const (&paths)[N],
                         usize &outSize) noexcept
{
    for (usize i = 0; i < N; ++i) {
        char *source = readTextFile(arena, paths[i], outSize);
        if (source != nullptr) {
            return source;
        }
    }
    return nullptr;
}

} // namespace

Renderer::~Renderer()
{
    shutdown();
}

bool Renderer::init(memory::ArenaAllocator &arena) noexcept
{
    // ---- Shaders: read into the arena, compiled, then the arena is reset so the
    // ---- sources never stay in system RAM.
    usize vertexSize = 0;
    usize fragmentSize = 0;
    char *vertexSource = readFirstAvailable(arena, kVertexShaderPaths, vertexSize);
    char *fragmentSource = readFirstAvailable(arena, kFragmentShaderPaths, fragmentSize);

    if (vertexSource == nullptr || fragmentSource == nullptr) {
        std::fprintf(stderr, "[ApexCore] shader sources not found (looked in shaders/)\n");
        arena.reset();
        return false;
    }

    const bool compiled = program_.compile(vertexSource, fragmentSource);
    arena.reset(); // RAM cost of the GLSL text: only during start-up
    if (!compiled) {
        return false;
    }

    uViewProjection_ = program_.uniformLocation("uViewProjection");
    uLightDirection_ = program_.uniformLocation("uLightDirection");
    uCameraPosition_ = program_.uniformLocation("uCameraPosition");
    uMode_ = program_.uniformLocation("uMode");

    // ---- Meshes come from a static pool: no heap, stable handles.
    box_ = meshPool_.create();
    ground_ = meshPool_.create();
    if (box_ == nullptr || ground_ == nullptr) {
        shutdown();
        return false;
    }

    if (!uploadMesh(*box_, kBoxVertices, 24, kBoxIndices, 36) ||
        !uploadMesh(*ground_, kGroundVertices, 4, kGroundIndices, 6)) {
        shutdown();
        return false;
    }

    // ---- Instance stream.
    // Immutable size, dynamic content. The driver may keep this allocation in
    // VRAM only; we never create or grow a buffer per frame.
    glCreateBuffers(1, &instanceBuffer_);
    glNamedBufferStorage(instanceBuffer_,
                         static_cast<GLsizeiptr>(kMaxInstances * sizeof(InstanceData)),
                         nullptr, GL_DYNAMIC_STORAGE_BIT);
    if (!bindInstanceBuffer(*box_, instanceBuffer_, 1)) {
        shutdown();
        return false;
    }

    // The ground uses one constant record (identity transform, white): it is
    // data, not a generic vertex attribute, so no global GL state is involved.
    const InstanceData identity{0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0xFFFFFFFFu};
    glCreateBuffers(1, &groundInstanceBuffer_);
    glNamedBufferStorage(groundInstanceBuffer_, static_cast<GLsizeiptr>(sizeof(InstanceData)),
                         &identity, 0);
    if (!bindInstanceBuffer(*ground_, groundInstanceBuffer_, 0)) {
        shutdown();
        return false;
    }

    // ---- Fixed pipeline state, set once. Direct State Access keeps the calls
    // local instead of relying on the current binding.
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDisable(GL_BLEND);
    // Culling stays off: the demo geometry has no material that needs it, and
    // two-sided draws avoid winding mistakes on the ground quad.
    glDisable(GL_CULL_FACE);
    glClearColor(clearR_, clearG_, clearB_, 1.0f);

    return true;
}

void Renderer::shutdown() noexcept
{
    if (instanceBuffer_ != 0) {
        glDeleteBuffers(1, &instanceBuffer_);
        instanceBuffer_ = 0;
    }
    if (groundInstanceBuffer_ != 0) {
        glDeleteBuffers(1, &groundInstanceBuffer_);
        groundInstanceBuffer_ = 0;
    }
    if (box_ != nullptr) {
        box_->destroy();
        meshPool_.destroy(box_);
        box_ = nullptr;
    }
    if (ground_ != nullptr) {
        ground_->destroy();
        meshPool_.destroy(ground_);
        ground_ = nullptr;
    }
    program_.destroy();
}

void Renderer::setClearColor(f32 r, f32 g, f32 b) noexcept
{
    clearR_ = r;
    clearG_ = g;
    clearB_ = b;
}

void Renderer::drawWorld(const core::World &world, f32 alpha, const math::Camera &camera,
                         u32 framebufferWidth, u32 framebufferHeight) noexcept
{
    const u32 width = framebufferWidth > 0 ? framebufferWidth : 1;
    const u32 height = framebufferHeight > 0 ? framebufferHeight : 1;

    if (width != viewportWidth_ || height != viewportHeight_) {
        viewportWidth_ = width;
        viewportHeight_ = height;
        glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    }

    glClearColor(clearR_, clearG_, clearB_, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    program_.bind();
    glUniformMatrix4fv(uViewProjection_, 1, GL_FALSE,
                       glm::value_ptr(camera.viewProjection()));
    glUniform3f(uLightDirection_, 0.35f, -0.85f, 0.25f);
    const glm::vec3 &eye = camera.position();
    glUniform3f(uCameraPosition_, eye.x, eye.y, eye.z);

    // ---- Ground grid: one draw, no instancing.
    if (gridVisible_) {
        glUniform1i(uMode_, 1);
        glBindVertexArray(ground_->vao);
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(ground_->indexCount),
                       GL_UNSIGNED_INT, nullptr);
    }

    // ---- Boxes: fill the staging array, upload once, draw instanced.
    const u32 count = world.count();
    if (count > 0 && count <= kMaxInstances) {
        world.writeInstances(staging_, alpha);
        glNamedBufferSubData(instanceBuffer_, 0,
                             static_cast<GLsizeiptr>(count * sizeof(InstanceData)),
                             staging_);

        glUniform1i(uMode_, 0);
        glBindVertexArray(box_->vao);
        glDrawElementsInstanced(GL_TRIANGLES, static_cast<GLsizei>(box_->indexCount),
                                GL_UNSIGNED_INT, nullptr, static_cast<GLsizei>(count));
    }

    glBindVertexArray(0);
}

} // namespace apex::renderer
