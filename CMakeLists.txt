cmake_minimum_required(VERSION 3.20)
project(ApexCore LANGUAGES CXX)

# ---------------------------------------------------------------------------
# ApexCore: game engine and renderer written from scratch.
#
# No third-party dependency at all: no OpenGL, no GLFW, no GLM, no stb.
# The renderer is a software rasterizer (tiled, 16-bit depth, 28.4 fixed point)
# that writes straight into the window back buffer.
#
# Targets:
#   apexcore      static library: engine + renderer + Win32 window
#   ApexCore      demo scene
#   ApexPlatformer / ApexAimTrainer / ApexDrive   the three games
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# Engine library
# ---------------------------------------------------------------------------
add_library(apexcore STATIC
  src/core/engine.cpp
  src/core/fixed_timestep.cpp
  src/core/frame_stats.cpp
  src/core/math.cpp
  src/core/arena.cpp
  src/core/camera.cpp
  src/core/world.cpp
  src/renderer/mesh.cpp
  src/renderer/renderer.cpp
  src/backend_cpu/cpu_raster.cpp
  src/backend_gpu/gpu_backend.cpp
  src/platform/window_win32.cpp
)

# include/apex/ApexCore.h is the entry point. It pulls the small engine headers
# (math, world, camera, meshes) from src/, so both paths are public.
target_include_directories(apexcore
  PUBLIC
    include
    src
)

# Windows back buffer blit: GDI only, no GPU library, no OpenGL.
if(WIN32)
  target_link_libraries(apexcore PUBLIC gdi32 user32)
endif()

# MinGW: link the C++ runtime into the executable. A release zip then needs no
# libstdc++/libgcc/winpthread DLL next to the binaries.
if(WIN32 AND MINGW)
  target_link_options(apexcore INTERFACE -static -static-libgcc -static-libstdc++)
endif()

# Low-level engine flags:
#   -O3                 throughput for the rasterizer and the simulation
#   -fno-exceptions     no unwinding tables, no throw paths, smaller binary
#   -fno-rtti           no type_info objects
#   -Wall -Wextra       all useful warnings
#   -Werror             a warning is a build failure, so the tree stays clean
target_compile_options(apexcore PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# ---------------------------------------------------------------------------
# Executables
# ---------------------------------------------------------------------------
add_executable(ApexCore
  src/main.cpp
  src/demo/DemoGame.cpp
)

target_link_libraries(ApexCore PRIVATE apexcore)
target_compile_options(ApexCore PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Editor: scene text on the right, live 3D viewport on the left, F5 to reload.
add_executable(ApexEditor
  src/editor/Editor.cpp
  src/editor/SceneParser.cpp
)
# comdlg32: Ctrl+O opens any file of the project (scene or C++ source).
target_link_libraries(ApexEditor PRIVATE apexcore comdlg32)
target_compile_options(ApexEditor PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless check of the scene language: parses scene files, prints the entities.
# It needs no window, so it proves the parser without typing anything.
add_executable(ApexSceneCheck
  src/editor/SceneCheck.cpp
  src/editor/SceneParser.cpp
)
target_link_libraries(ApexSceneCheck PRIVATE apexcore)
target_compile_options(ApexSceneCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

set(APEX_GAMES
  Platformer   # 2D side-scrolling platformer, orthographic camera
  AimTrainer   # first-person aim trainer with a pistol, captured cursor
  Drive        # 3D driving simulator, kinematic bicycle physics
)

foreach(game ${APEX_GAMES})
  add_executable(Apex${game} src/games/${game}.cpp)
  target_link_libraries(Apex${game} PRIVATE apexcore)
  target_compile_options(Apex${game} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
  )
endforeach()
