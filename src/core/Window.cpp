#include "core/Window.h"

#include <cstdio>

#include "renderer/GL.h"

// GLAD owns the OpenGL headers (GL 4.5 core); GLFW must not include them again.
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

namespace apex::core {

namespace {

// One process-wide GLFW lifetime: the engine runs a single window.
bool g_glfwInitialised = false;

void glfwErrorCallback(int code, const char *description)
{
    std::fprintf(stderr, "[ApexCore] GLFW error %d: %s\n", code, description);
}

} // namespace

Window::~Window()
{
    destroy();
}

bool Window::create(u32 width, u32 height, const char *title) noexcept
{
    if (handle_ != nullptr) {
        return true;
    }

    if (!g_glfwInitialised) {
        glfwSetErrorCallback(glfwErrorCallback);
        if (glfwInit() == GLFW_FALSE) {
            return false;
        }
        g_glfwInitialised = true;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 5);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    // No MSAA: a 4x depth+colour multisample buffer at 1280x720 costs several
    // MB of VRAM for no information the grid and cubes need.
    glfwWindowHint(GLFW_SAMPLES, 0);
    glfwWindowHint(GLFW_DEPTH_BITS, 24);
    glfwWindowHint(GLFW_STENCIL_BITS, 0);

    handle_ = glfwCreateWindow(static_cast<int>(width), static_cast<int>(height),
                               title, nullptr, nullptr);
    if (handle_ == nullptr) {
        std::fprintf(stderr, "[ApexCore] failed to create an OpenGL 4.5 core window\n");
        return false;
    }

    glfwMakeContextCurrent(handle_);

    // GLAD resolves every GL 4.5 entry point through GLFW's loader, so the
    // engine never links against libGL directly. Must run with a current
    // context: all gl* calls below would be null pointers otherwise.
    const int glVersion = gladLoadGL(reinterpret_cast<GLADloadfunc>(glfwGetProcAddress));
    if (glVersion == 0 || GLAD_GL_VERSION_4_5 == 0) {
        std::fprintf(stderr, "[ApexCore] OpenGL 4.5 core is not available\n");
        glfwDestroyWindow(handle_);
        handle_ = nullptr;
        return false;
    }

    glfwSetWindowUserPointer(handle_, this);
    glfwSetFramebufferSizeCallback(handle_, &Window::onFramebufferResize);

    // Uncapped rendering: the simulation still runs at a fixed 60 Hz, the extra
    // frames only interpolate between simulation states.
    glfwSwapInterval(0);

    int fbWidth = 0;
    int fbHeight = 0;
    glfwGetFramebufferSize(handle_, &fbWidth, &fbHeight);
    width_ = static_cast<u32>(fbWidth > 0 ? fbWidth : 1);
    height_ = static_cast<u32>(fbHeight > 0 ? fbHeight : 1);
    return true;
}

void Window::destroy() noexcept
{
    if (handle_ != nullptr) {
        glfwDestroyWindow(handle_);
        handle_ = nullptr;
    }
    if (g_glfwInitialised) {
        glfwTerminate();
        g_glfwInitialised = false;
    }
}

bool Window::shouldClose() const noexcept
{
    return handle_ == nullptr || glfwWindowShouldClose(handle_) == GLFW_TRUE;
}

void Window::requestClose() noexcept
{
    if (handle_ != nullptr) {
        glfwSetWindowShouldClose(handle_, GLFW_TRUE);
    }
}

void Window::pollEvents() noexcept
{
    glfwPollEvents();
}

void Window::swapBuffers() noexcept
{
    if (handle_ != nullptr) {
        glfwSwapBuffers(handle_);
    }
}

void Window::setTitle(const char *title) noexcept
{
    if (handle_ != nullptr) {
        glfwSetWindowTitle(handle_, title);
    }
}

bool Window::isKeyPressed(int key) const noexcept
{
    return handle_ != nullptr && glfwGetKey(handle_, key) == GLFW_PRESS;
}

void Window::onFramebufferResize(GLFWwindow *window, int width, int height) noexcept
{
    auto *self = static_cast<Window *>(glfwGetWindowUserPointer(window));
    if (self == nullptr) {
        return;
    }
    self->width_ = static_cast<u32>(width > 0 ? width : 1);
    self->height_ = static_cast<u32>(height > 0 ? height : 1);
}

} // namespace apex::core
