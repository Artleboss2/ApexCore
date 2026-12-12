cmake_minimum_required(VERSION 3.20)
project(ApexCore LANGUAGES C CXX)

# ---------------------------------------------------------------------------
# ApexCore: minimal, deterministic, low-memory 3D engine core.
# Third-party code is vendored in third_party/ so the build needs no network.
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

# GLFW: library only. Examples, tests, docs and install rules would only add
# build time and binary size.
# GLFW 3.4 stops configuration when the Wayland tooling (wayland-scanner) is
# missing. ApexCore needs a single backend, so X11 (or XWayland) is the default.
# Pass -DGLFW_BUILD_WAYLAND=ON on a Wayland-only system.
if(NOT DEFINED GLFW_BUILD_WAYLAND)
  set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "Build GLFW with Wayland support")
endif()

# GLFW 3.4 still declares cmake_minimum_required(VERSION 3.4) and CMake 4
# refuses a policy floor below 3.5. Raise it for the vendored subproject only.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/glfw EXCLUDE_FROM_ALL)

add_executable(ApexCore
  src/main.cpp
  src/core/Window.cpp
  src/core/FixedTimestep.cpp
  src/core/FrameStats.cpp
  src/core/World.cpp
  src/memory/ArenaAllocator.cpp
  src/math/Camera.cpp
  src/renderer/Mesh.cpp
  src/renderer/ShaderProgram.cpp
  src/renderer/Renderer.cpp
  src/renderer/TextureLoader.cpp
  src/renderer/stb_image_impl.cpp
  third_party/glad/src/gl.c
)

target_include_directories(ApexCore PRIVATE
  src
  third_party/glad/include
  third_party/glfw/include
  third_party/glm
  third_party/cgltf
  third_party/stb
)

target_link_libraries(ApexCore PRIVATE glfw)

# Low-level engine flags:
#   -O3                 throughput for the simulation and render code
#   -fno-exceptions     no unwinding tables, no throw paths, smaller binary
#   -fno-rtti           no type_info objects, no vtable-based dispatch
#   -Wall -Wextra       all useful warnings
#   -Werror             a warning is a build failure, so the tree stays clean
target_compile_options(ApexCore PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Shader sources are read from disk once at start-up, then released.
target_compile_definitions(ApexCore PRIVATE
  APEX_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
)

# Vendored generated/third-party translation units: silence their warnings,
# the warnings of our own code stay enabled.
set_source_files_properties(
  third_party/glad/src/gl.c
  src/renderer/stb_image_impl.cpp
  PROPERTIES COMPILE_OPTIONS "-w"
)
