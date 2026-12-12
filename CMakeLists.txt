cmake_minimum_required(VERSION 3.20)
project(ApexCore LANGUAGES C CXX)

# ---------------------------------------------------------------------------
# ApexCore: minimal, deterministic, low-memory 3D engine core.
# Third-party code is vendored in third_party/ so the build needs no network.
#
# Two targets:
#   apexcore  static library: the engine, used by game code
#   ApexCore  executable:    the demo game (src/main.cpp + src/demo)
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

# ---------------------------------------------------------------------------
# Engine library
# ---------------------------------------------------------------------------
add_library(apexcore STATIC
  src/core/Engine.cpp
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

# include/ is the only include path a game needs; the rest is engine-side.
target_include_directories(apexcore
  PUBLIC
    include
    src
    third_party/glm
  PRIVATE
    third_party/glad/include
    third_party/glfw/include
    third_party/cgltf
    third_party/stb
)

target_link_libraries(apexcore PUBLIC glfw)

# MinGW: link the C++ runtime into the executable. A release zip then needs no
# libstdc++/libgcc/winpthread DLL next to the binaries.
if(WIN32 AND MINGW)
  target_link_options(apexcore INTERFACE -static -static-libgcc -static-libstdc++)
endif()

# Low-level engine flags:
#   -O3                 throughput for the simulation and render code
#   -fno-exceptions     no unwinding tables, no throw paths, smaller binary
#   -fno-rtti           no type_info objects, no vtable-based dispatch
#   -Wall -Wextra       all useful warnings
#   -Werror             a warning is a build failure, so the tree stays clean
target_compile_options(apexcore PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Shader sources are read from disk once at start-up, then released.
target_compile_definitions(apexcore PRIVATE
  APEX_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
)

# ---------------------------------------------------------------------------
# Demo executable
# ---------------------------------------------------------------------------
add_executable(ApexCore
  src/main.cpp
  src/demo/DemoGame.cpp
)

target_link_libraries(ApexCore PRIVATE apexcore)
target_compile_options(ApexCore PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# ---------------------------------------------------------------------------
# Example games: one executable each, all built only on the public API
# ---------------------------------------------------------------------------
set(APEX_GAMES
  Platformer   # 2D side-scrolling platformer, orthographic camera
  AimTrainer   # first-person aim trainer, captured cursor
  Drive        # 3D driving simulator, kinematic bicycle physics
)

foreach(game ${APEX_GAMES})
  add_executable(Apex${game} src/games/${game}.cpp)
  target_link_libraries(Apex${game} PRIVATE apexcore)
  target_compile_options(Apex${game} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
  )
endforeach()

# Vendored generated/third-party translation units: silence their warnings,
# the warnings of our own code stay enabled.
set_source_files_properties(
  third_party/glad/src/gl.c
  src/renderer/stb_image_impl.cpp
  PROPERTIES COMPILE_OPTIONS "-w"
)
