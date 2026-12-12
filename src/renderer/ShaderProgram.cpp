#include "renderer/ShaderProgram.h"

#include <cstdio>

namespace apex::renderer {

namespace {

// Error logs go through a stack buffer: no std::string in a low-level path.
void printShaderLog(GLuint shader) noexcept
{
    GLchar log[2048];
    GLsizei length = 0;
    glGetShaderInfoLog(shader, static_cast<GLsizei>(sizeof(log)), &length, log);
    std::fprintf(stderr, "[ApexCore] shader compilation failed:\n%.*s\n",
                 static_cast<int>(length), log);
}

void printProgramLog(GLuint program) noexcept
{
    GLchar log[2048];
    GLsizei length = 0;
    glGetProgramInfoLog(program, static_cast<GLsizei>(sizeof(log)), &length, log);
    std::fprintf(stderr, "[ApexCore] program link failed:\n%.*s\n",
                 static_cast<int>(length), log);
}

GLuint compileStage(GLenum type, const char *source) noexcept
{
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);

    GLint status = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (status != GL_TRUE) {
        printShaderLog(shader);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

} // namespace

ShaderProgram::~ShaderProgram()
{
    destroy();
}

bool ShaderProgram::compile(const char *vertexSource, const char *fragmentSource) noexcept
{
    if (vertexSource == nullptr || fragmentSource == nullptr) {
        return false;
    }
    destroy();

    const GLuint vertex = compileStage(GL_VERTEX_SHADER, vertexSource);
    if (vertex == 0) {
        return false;
    }
    const GLuint fragment = compileStage(GL_FRAGMENT_SHADER, fragmentSource);
    if (fragment == 0) {
        glDeleteShader(vertex);
        return false;
    }

    program_ = glCreateProgram();
    glAttachShader(program_, vertex);
    glAttachShader(program_, fragment);
    glLinkProgram(program_);

    // The shader objects are no longer needed once the program is linked: their
    // sources and the compiler intermediates are released with these calls.
    glDetachShader(program_, vertex);
    glDetachShader(program_, fragment);
    glDeleteShader(vertex);
    glDeleteShader(fragment);

    GLint status = GL_FALSE;
    glGetProgramiv(program_, GL_LINK_STATUS, &status);
    if (status != GL_TRUE) {
        printProgramLog(program_);
        destroy();
        return false;
    }
    return true;
}

void ShaderProgram::destroy() noexcept
{
    if (program_ != 0) {
        glDeleteProgram(program_);
        program_ = 0;
    }
}

i32 ShaderProgram::uniformLocation(const char *name) const noexcept
{
    return glGetUniformLocation(program_, name);
}

} // namespace apex::renderer
