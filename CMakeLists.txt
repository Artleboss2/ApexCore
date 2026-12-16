cmake_minimum_required(VERSION 3.20)
project(Renderbud LANGUAGES CXX)

if(APPLE)
  enable_language(OBJCXX)
endif()

# ---------------------------------------------------------------------------
# Renderbud: game engine and renderer written from scratch.
#
# No third-party dependency at all: no OpenGL, no GLFW, no GLM, no stb.
# The renderer is a software rasterizer (tiled, 16-bit depth, 28.4 fixed point)
# that writes straight into the window back buffer.
#
# Targets:
#   renderbud      static library: engine + renderer + Win32 window
#   Renderbud      demo scene
#   ApexPlatformer / ApexAimTrainer / ApexDrive   the three games
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

# Windows programs carry the Renderbud icon and are window programs: double-click
# opens the window with no console behind it. windres needs the folder of the
# .ico on its search path.
if(WIN32)
  # The quotes matter: the path has spaces, and windres splits on them.
  set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} -I\"${CMAKE_CURRENT_SOURCE_DIR}/src/platform\"")
  set(APEX_ICON_SOURCE src/platform/apex_icon.rc)
endif()

# ---------------------------------------------------------------------------
# Engine library
# ---------------------------------------------------------------------------
# Window layer: Win32 on Windows, Cocoa on macOS, X11 on Linux and the
# offscreen buffer on other systems. The engine above it is the same code on
# every platform.
if(WIN32)
  set(APEX_PLATFORM_SOURCES src/platform/window_win32.cpp)
elseif(APPLE)
  # Cocoa window (NSWindow / NSView / CAMetalLayer) for the Metal backend.
  set(APEX_PLATFORM_SOURCES src/platform/window_cocoa.mm)
elseif(UNIX AND NOT APPLE)
  # Native X11 window (loaded at run time), with an offscreen fallback when no
  # display is available. The same state feeds the Vulkan swap chain.
  set(APEX_PLATFORM_SOURCES src/platform/window_x11.cpp)
else()
  set(APEX_PLATFORM_SOURCES src/platform/window_offscreen.cpp)
endif()

# macOS: gpu_backend.cpp holds the Metal code next to the D3D11 and Vulkan
# backends, so it is compiled as Objective-C++ on Apple only.
if(APPLE)
  set_source_files_properties(src/backend_gpu/gpu_backend.cpp PROPERTIES
    LANGUAGE OBJCXX
    COMPILE_OPTIONS "-x;objective-c++"
  )
endif()

add_library(renderbud STATIC
  src/core/engine.cpp
  src/core/fixed_timestep.cpp
  src/core/frame_stats.cpp
  src/core/math.cpp
  src/core/arena.cpp
  src/core/camera.cpp
  src/core/world.cpp
  src/renderer/mesh.cpp
  src/renderer/patch.cpp
  src/renderer/renderer.cpp
  src/backend_cpu/cpu_raster.cpp
  src/backend_gpu/gpu_backend.cpp
  ${APEX_PLATFORM_SOURCES}
)

# include/apex/Renderbud.h is the entry point. It pulls the small engine headers
# (math, world, camera, meshes) from src/, so both paths are public.
target_include_directories(renderbud
  PUBLIC
    include
    src
)

# Windows back buffer blit: GDI only, no GPU library, no OpenGL.
if(WIN32)
  target_link_libraries(renderbud PUBLIC gdi32 user32)
endif()

# Linux X11 window: libX11 is loaded with dlopen at run time, only libdl needs
# to be linked (glibc merges it into libc on recent distributions).
if(UNIX AND NOT APPLE)
  target_link_libraries(renderbud PUBLIC ${CMAKE_DL_LIBS})
endif()

# macOS: system frameworks only (Cocoa window, Metal backend, QuartzCore and
# CoreGraphics for the CPU blit and the layer).
if(APPLE)
  target_link_libraries(renderbud PUBLIC
    "-framework Cocoa"
    "-framework Metal"
    "-framework QuartzCore"
    "-framework CoreGraphics"
    "-lobjc"
  )
endif()

# MinGW: link the C++ runtime into the executable. A release zip then needs no
# libstdc++/libgcc/winpthread DLL next to the binaries.
if(WIN32 AND MINGW)
  target_link_options(renderbud INTERFACE -static -static-libgcc -static-libstdc++)
endif()

# Low-level engine flags:
#   -O3                 throughput for the rasterizer and the simulation
#   -fno-exceptions     no unwinding tables, no throw paths, smaller binary
#   -fno-rtti           no type_info objects
#   -Wall -Wextra       all useful warnings
#   -Werror             a warning is a build failure, so the tree stays clean
target_compile_options(renderbud PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
  $<$<COMPILE_LANGUAGE:OBJCXX>:-O3;-fno-exceptions;-fno-rtti;-fobjc-arc;-Wall;-Wextra;-Werror>
)

# ---------------------------------------------------------------------------
# Executables
# ---------------------------------------------------------------------------
add_executable(Renderbud
  src/main.cpp
  src/demo/DemoGame.cpp
  ${APEX_ICON_SOURCE}
)
if(WIN32)
  set_target_properties(Renderbud PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

target_link_libraries(Renderbud PRIVATE renderbud)
target_compile_options(Renderbud PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Editor: scene text on the right, live 3D viewport on the left, F5 to reload.
add_executable(ApexEditor
  src/editor/Editor.cpp
  src/editor/SceneParser.cpp
  ${APEX_ICON_SOURCE}
)
if(WIN32)
  set_target_properties(ApexEditor PROPERTIES WIN32_EXECUTABLE TRUE)
endif()
# comdlg32: Ctrl+O opens any file of the project (scene or C++ source).
if(WIN32)
  target_link_libraries(ApexEditor PRIVATE renderbud comdlg32)
else()
  target_link_libraries(ApexEditor PRIVATE renderbud)
endif()
target_compile_options(ApexEditor PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless check of the scene language: parses scene files, prints the entities.
# It needs no window, so it proves the parser without typing anything.
add_executable(ApexSceneCheck
  src/editor/SceneCheck.cpp
  src/editor/SceneParser.cpp
)
target_link_libraries(ApexSceneCheck PRIVATE renderbud)
target_compile_options(ApexSceneCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

set(APEX_GAMES
  Platformer   # 2D side-scrolling platformer, orthographic camera
  AimTrainer   # first-person aim trainer with a pistol, captured cursor
  Drive        # 3D driving simulator, kinematic bicycle physics
)

foreach(game ${APEX_GAMES})
  add_executable(Apex${game} src/games/${game}.cpp src/games/game_logic.cpp ${APEX_ICON_SOURCE})
  if(WIN32)
    set_target_properties(Apex${game} PROPERTIES WIN32_EXECUTABLE TRUE)
  endif()
  target_link_libraries(Apex${game} PRIVATE renderbud)
  target_compile_options(Apex${game} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
  )
endforeach()

# Headless check of the game rules: jump aids, aim stats and lap counter, run
# with scripted input. No window, no graphics, exit code 1 when a rule breaks.
add_executable(ApexGameCheck
  src/games/LogicCheck.cpp
  src/games/game_logic.cpp
)
target_link_libraries(ApexGameCheck PRIVATE renderbud)
target_compile_options(ApexGameCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# PBR reference scene: roughness sweep, metal and dielectric, three light types.
add_executable(ApexPbr
  src/pbr/PbrReference.cpp
  ${APEX_ICON_SOURCE}
)
if(WIN32)
  set_target_properties(ApexPbr PROPERTIES WIN32_EXECUTABLE TRUE)
endif()
target_link_libraries(ApexPbr PRIVATE renderbud)
target_compile_options(ApexPbr PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Shadow reference scene: car on track and hill on grass.
add_executable(ApexShadow
  src/shadow/ShadowScene.cpp
  ${APEX_ICON_SOURCE}
)
if(WIN32)
  set_target_properties(ApexShadow PROPERTIES WIN32_EXECUTABLE TRUE)
endif()
target_link_libraries(ApexShadow PRIVATE renderbud)
target_compile_options(ApexShadow PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# ---------------------------------------------------------------------------
# Install and packages
#
# Renderbud ships as plain program folders plus one installer per platform:
#   Windows   ZIP + the self-extracting installer built by packaging/windows
#   macOS     DragNDrop (.dmg) + ZIP
#   Linux     DEB + TGZ
# The GitHub workflow runs the same cpack command on macOS and Linux.
# ---------------------------------------------------------------------------
install(TARGETS Renderbud ApexEditor ApexPlatformer ApexAimTrainer ApexDrive
                ApexPbr ApexSceneCheck
        RUNTIME DESTINATION bin
        BUNDLE DESTINATION .)
install(FILES README.md DESTINATION share/Renderbud)
install(DIRECTORY scenes DESTINATION share/Renderbud)

set(CPACK_PACKAGE_NAME "Renderbud")
set(CPACK_PACKAGE_VENDOR "Renderbud")
set(CPACK_PACKAGE_VERSION "1.1.0")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Game engine, renderer, three games and an editor, no third-party dependency")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Renderbud")
set(CPACK_RESOURCE_FILE_README "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
set(CPACK_PACKAGE_FILE_NAME "renderbud-${CPACK_PACKAGE_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")

if(WIN32)
  set(CPACK_GENERATOR "ZIP")
elseif(APPLE)
  # The DMG is made with hdiutil in .github/workflows/installers.yml: it does not
  # need an app bundle, which this project has none of yet.
  set(CPACK_GENERATOR "ZIP")
else()
  set(CPACK_GENERATOR "DEB;TGZ")
  set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Renderbud")
  set(CPACK_DEBIAN_PACKAGE_SECTION "games")
  set(CPACK_DEBIAN_PACKAGE_DEPENDS "libc6, libstdc++6, libx11-6")
endif()
include(CPack)
