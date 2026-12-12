#pragma once

#include "core/Types.h"
#include "renderer/GL.h"

namespace apex::renderer {

// One vertex + fragment program pair.
//
// Uniform locations are queried once by the renderer and cached as integers:
// glGetUniformLocation builds an internal name lookup, so calling it every
// frame would burn CPU in the driver for no reason.
class ShaderProgram {
public:
    ShaderProgram() = default;
    ~ShaderProgram();

    ShaderProgram(const ShaderProgram &) = delete;
    ShaderProgram &operator=(const ShaderProgram &) = delete;

    [[nodiscard]] bool compile(const char *vertexSource, const char *fragmentSource) noexcept;
    void destroy() noexcept;

    void bind() const noexcept { glUseProgram(program_); }
    [[nodiscard]] u32 id() const noexcept { return program_; }

    [[nodiscard]] i32 uniformLocation(const char *name) const noexcept;

private:
    u32 program_ = 0;
};

} // namespace apex::renderer
