cmake_minimum_required(VERSION 3.20)
project(Renderbud LANGUAGES CXX)

enable_testing()

set(APEX_VERSION "1.2.0")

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
#   RenderbudPlatformer / RenderbudAimTrainer / RenderbudDrive   the three games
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
# Window layer: Win32 on Windows, Cocoa on macOS, Wayland with X11 fallback
# on Linux, and the offscreen buffer on other systems. The engine above it is
# the same code on every platform.
if(WIN32)
  set(APEX_PLATFORM_SOURCES src/platform/window_win32.cpp)
elseif(APPLE)
  # Cocoa window (NSWindow / NSView / CAMetalLayer) for the Metal backend.
  set(APEX_PLATFORM_SOURCES src/platform/window_cocoa.mm)
elseif(UNIX AND NOT APPLE)
  # Native Wayland window first (libwayland loaded at run time), then the X11
  # window, then the offscreen buffer when no display is available. The X11
  # state also feeds the Vulkan swap chain.
  set(APEX_PLATFORM_SOURCES
    src/platform/window_x11.cpp
    src/platform/window_wayland.cpp)
else()
  set(APEX_PLATFORM_SOURCES src/platform/window_offscreen.cpp)
endif()

# Audio device layer: WASAPI shared on Windows, ALSA/PipeWire on Linux,
# CoreAudio on macOS. The mixer and null fallback live in src/audio/audio.cpp.
if(WIN32)
  set(APEX_AUDIO_SOURCES src/platform/audio_win32.cpp)
elseif(APPLE)
  set(APEX_AUDIO_SOURCES src/platform/audio_macos.cpp)
elseif(UNIX AND NOT APPLE)
  set(APEX_AUDIO_SOURCES src/platform/audio_linux.cpp)
else()
  set(APEX_AUDIO_SOURCES)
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
  src/scene/prefab.cpp
  src/scene/command_buffer.cpp
  src/scene/scene_format.cpp
  src/scene/streaming.cpp
  src/assets/io.cpp
  src/assets/inflate.cpp
  src/assets/image.cpp
  src/assets/png.cpp
  src/assets/tga.cpp
  src/assets/qoi.cpp
  src/assets/wav.cpp
  src/assets/json.cpp
  src/assets/model.cpp
  src/assets/gltf.cpp
  src/assets/cooked.cpp
  src/assets/cooker.cpp
  src/assets/hot_reload.cpp
  src/assets/runtime.cpp
  src/renderer/mesh.cpp
  src/renderer/patch.cpp
  src/renderer/renderer.cpp
  src/terrain/terrain.cpp
  src/backend_cpu/cpu_raster.cpp
  src/backend_gpu/gpu_backend.cpp
  src/ui/ui.cpp
  src/animation/skeleton.cpp
  src/animation/ragdoll.cpp
  src/animation/clip.cpp
  src/animation/skin.cpp
  src/animation/blend.cpp
  src/animation/state_machine.cpp
  src/animation/gltf_anim.cpp
  src/animation/rig_asset.cpp
  src/animation/runtime_anim.cpp
  src/script/lexer.cpp
  src/script/compiler.cpp
  src/script/vm.cpp
  src/script/bindings.cpp
  src/script/hot_reload.cpp
  src/script/host.cpp
  src/physics/shape.cpp
  src/physics/gjk.cpp
  src/physics/broadphase.cpp
  src/physics/physics_world.cpp
  src/physics/deformation.cpp
  src/physics/scene_bridge.cpp
  src/physics/character.cpp
  src/nav/navigation.cpp
  src/net/transport.cpp
  src/net/packet.cpp
  src/net/snapshot.cpp
  src/net/connection.cpp
  src/net/server.cpp
  src/sim/simulation.cpp
  src/platform/gamepad.cpp
  src/platform/auto_update.cpp
  src/audio/audio.cpp
  ${APEX_PLATFORM_SOURCES}
  ${APEX_AUDIO_SOURCES}
)

# include/apex/Renderbud.h is the entry point. It pulls the small engine headers
# (math, world, camera, meshes) from src/, so both paths are public.
target_include_directories(renderbud
  PUBLIC
    include
    src
)

# Windows back buffer blit: GDI only, no GPU library, no OpenGL. ole32 is
# used by the WASAPI backend.
if(WIN32)
  target_link_libraries(renderbud PUBLIC gdi32 user32 ole32 ws2_32 winhttp)
endif()

# Linux window layer: libX11, libwayland-client, libxkbcommon and
# libwayland-cursor are loaded with dlopen at run time, only libdl needs to be
# linked (glibc merges it into libc on recent distributions).
if(UNIX AND NOT APPLE)
  target_link_libraries(renderbud PUBLIC ${CMAKE_DL_LIBS})
endif()

# macOS: system frameworks only (Cocoa window, Metal backend, QuartzCore and
# CoreGraphics for the CPU blit and the layer, AudioToolbox/CoreAudio for the
# CoreAudio backend).
if(APPLE)
  target_link_libraries(renderbud PUBLIC
    "-framework Cocoa"
    "-framework Metal"
    "-framework QuartzCore"
    "-framework CoreGraphics"
    "-framework AudioToolbox"
    "-framework CoreAudio"
    "-framework CoreFoundation"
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

# Editor: portable docked scene editor (hierarchy, inspector, gizmos, undo
# commands, play-in-editor and hot reload).
add_executable(ApexEditor
  src/editor/Editor.cpp
  src/editor/EditorLayout.cpp
  src/editor/EditorDocument.cpp
  src/editor/EditorCommands.cpp
  src/editor/EditorGizmo.cpp
  src/editor/EditorCore.cpp
  src/editor/EditorCode.cpp
  src/editor/SceneParser.cpp
  ${APEX_ICON_SOURCE}
)
set_target_properties(ApexEditor PROPERTIES OUTPUT_NAME RenderbudEditor)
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

# Command line tool: apex new/build/run/cook/check/bench/shot/package.
add_executable(apex
  src/tools/apex.cpp
  src/tools/cli.cpp
  src/tools/project.cpp
  src/tools/cook.cpp
  src/tools/new.cpp
  src/tools/build.cpp
  src/tools/check.cpp
  src/tools/bench.cpp
  src/tools/shot.cpp
  src/tools/package.cpp
)
target_link_libraries(apex PRIVATE renderbud)
target_compile_definitions(apex PRIVATE
  APEX_ENGINE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  APEX_VERSION="${APEX_VERSION}"
)
target_compile_options(apex PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless CLI check: argument parser, help, exit codes, --json, templates and
# the apex new/check workflow.
add_executable(ApexToolsCheck
  src/tools/ToolsCheck.cpp
  src/tools/cli.cpp
  src/tools/project.cpp
)
target_link_libraries(ApexToolsCheck PRIVATE renderbud)
target_compile_definitions(ApexToolsCheck PRIVATE
  APEX_TOOLS_BIN="$<TARGET_FILE:apex>"
)
target_compile_options(ApexToolsCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)
add_dependencies(ApexToolsCheck apex)

# Runtime asset check: cooked model/texture registry, stable handles,
# refcounts, hot reload, spawn/World reference, scene round-trip, missing and
# corrupt assets, and no per-frame allocation.
add_executable(ApexRuntimeAssetCheck
  src/assets/RuntimeAssetCheck.cpp
)
target_link_libraries(ApexRuntimeAssetCheck PRIVATE renderbud)
target_compile_options(ApexRuntimeAssetCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Terrain check: heightmap generation, node heights, normals, chunk LOD with
# hysteresis, heightfield raycast/contact, scene save/load and CPU capture.
add_executable(ApexTerrainCheck
  src/terrain/TerrainCheck.cpp
)
target_link_libraries(ApexTerrainCheck PRIVATE renderbud)
target_compile_options(ApexTerrainCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Material check: runtime texture pages, alpha mask/blend, double-sided,
# presets, scene/cooked material fields and CPU reference captures.
add_executable(ApexMaterialCheck
  src/renderer/MaterialCheck.cpp
)
target_link_libraries(ApexMaterialCheck PRIVATE renderbud)
target_compile_options(ApexMaterialCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless asset check: decoders, glTF animation, cooked formats, incremental
# cache and manifest, hot reload and corrupt files.
add_executable(ApexAssetCheck
  src/assets/AssetCheck.cpp
)
target_link_libraries(ApexAssetCheck PRIVATE renderbud)
target_compile_options(ApexAssetCheck PRIVATE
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

# Headless editor check: dock layouts saved/loaded, hierarchy/inspector/multi
# selection, gizmo translate/rotate/scale + snap, command undo/redo, scene
# save/load, play-in-editor return and script/scene hot reload.
add_executable(ApexEditorCheck
  src/editor/EditorCheck.cpp
  src/editor/EditorLayout.cpp
  src/editor/EditorDocument.cpp
  src/editor/EditorCommands.cpp
  src/editor/EditorGizmo.cpp
  src/editor/EditorCore.cpp
  src/editor/EditorCode.cpp
)
target_link_libraries(ApexEditorCheck PRIVATE renderbud)
target_compile_options(ApexEditorCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

set(APEX_GAMES
  Platformer   # 2D side-scrolling platformer, orthographic camera
  AimTrainer   # first-person aim trainer with a pistol, captured cursor
  Drive        # 3D driving simulator, kinematic bicycle physics
)

foreach(game ${APEX_GAMES})
  add_executable(Apex${game} src/games/${game}.cpp src/games/game_logic.cpp ${APEX_ICON_SOURCE})
  set_target_properties(Apex${game} PROPERTIES OUTPUT_NAME "Renderbud${game}")
  if(WIN32)
    set_target_properties(Apex${game} PROPERTIES WIN32_EXECUTABLE TRUE)
  endif()
  target_link_libraries(Apex${game} PRIVATE renderbud)
  target_compile_options(Apex${game} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
  )
endforeach()

# Personal aimbot test build: same Aim Trainer with a built-in aimbot (F1) to
# test that nothing blocks it. Not part of the installer, never built into the
# normal RenderbudAimTrainer.exe.
add_executable(ApexAimTrainerTest src/games/AimTrainer.cpp src/games/game_logic.cpp
               ${APEX_ICON_SOURCE})
set_target_properties(ApexAimTrainerTest PROPERTIES OUTPUT_NAME "RenderbudAimTrainerTest")
if(WIN32)
  set_target_properties(ApexAimTrainerTest PROPERTIES WIN32_EXECUTABLE TRUE)
endif()
target_link_libraries(ApexAimTrainerTest PRIVATE renderbud)
target_compile_definitions(ApexAimTrainerTest PRIVATE APEX_AIMBOT_BUILD=1)
target_compile_options(ApexAimTrainerTest PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless scene check: hierarchy, components, command buffer, prefabs, text and
# binary round-trip, and a 10 000 entity load/save test.
add_executable(ApexSceneV2Check src/scene/SceneV2Check.cpp)
target_link_libraries(ApexSceneV2Check PRIVATE renderbud)
target_compile_options(ApexSceneV2Check PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless streaming check: generated 100k+ entity world in cells, camera path,
# synchronous reference comparison, resident cap, asset refcounts/reload,
# memory peak, load time and zero-allocation steady frames.
add_executable(ApexStreamCheck src/scene/StreamingCheck.cpp)
target_link_libraries(ApexStreamCheck PRIVATE renderbud)
target_compile_options(ApexStreamCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless deterministic simulation check: order queue, spatial hash,
# collisions, machines, 50 000-unit battle, 1/4-thread bit-identical state,
# per-step times and memory.
add_executable(ApexSimCheck src/sim/SimCheck.cpp)
target_link_libraries(ApexSimCheck PRIVATE renderbud)
target_compile_options(ApexSimCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless UI check: full menu layout, keyboard/mouse/gamepad focus, persistent
# state, SDF text and optional BMP captures (APEX_UI_SHOT_DIR=dir).
add_executable(ApexUiCheck src/ui/UiCheck.cpp)
target_link_libraries(ApexUiCheck PRIVATE renderbud)
target_compile_options(ApexUiCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless runtime animation check: bind pose, looping clip, state machine
# transitions, root motion, events, 1/4-thread determinism, zero-allocation
# frame loop and skinning time.
add_executable(ApexRuntimeAnimCheck
  src/animation/RuntimeAnimCheck.cpp
)
target_link_libraries(ApexRuntimeAnimCheck PRIVATE renderbud)
target_compile_options(ApexRuntimeAnimCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless animation check: clips, skeleton, CPU SIMD skinning, layers/masks,
# state machine transitions, root motion, glTF import, capture and 50-character
# frame time.
add_executable(ApexAnimationCheck src/animation/AnimationCheck.cpp)
target_link_libraries(ApexAnimationCheck PRIVATE renderbud)
target_compile_options(ApexAnimationCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless scripting check: lexer/compiler, bytecode VM, tables, sandbox limits,
# localized errors, world/input/audio/UI bindings, hot reload and gameplay example.
add_executable(ApexScriptCheck src/script/ScriptCheck.cpp)
target_link_libraries(ApexScriptCheck PRIVATE renderbud)
target_compile_options(ApexScriptCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless engine services check: fixed-step order, scene/physics bridge,
# script host, trigger delivery, script/asset hot reload, clean shutdown,
# optional accessors and a zero-allocation fixed step.
add_executable(ApexServicesCheck src/core/ServicesCheck.cpp)
target_link_libraries(ApexServicesCheck PRIVATE renderbud)
target_compile_options(ApexServicesCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless physics check: reproducible scenarios, determinism at fixed thread
# counts, anti-tunneling, constraints, character controller, raycasts, triggers,
# static mesh and grid/BVH broadphase parity.
add_executable(ApexPhysicsCheck src/physics/PhysicsCheck.cpp)
target_link_libraries(ApexPhysicsCheck PRIVATE renderbud)
target_compile_options(ApexPhysicsCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless navigation check: grid from static colliders, navmesh components,
# deterministic A* + line-of-sight smoothing, agent requests/separation and a
# 256-agent crowd around an obstacle with zero allocations in the fixed step.
add_executable(ApexNavCheck src/nav/NavCheck.cpp)
target_link_libraries(ApexNavCheck PRIVATE renderbud)
target_compile_options(ApexNavCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# Headless network check: bounded packet codec, memory transport loss/reorder,
# handshake/heartbeat/timeout, reliable ordered channel, snapshots/interpolation,
# minimal prediction, UDP loopback and corrupted packet rejection.
add_executable(ApexNetCheck src/net/NetCheck.cpp)
target_link_libraries(ApexNetCheck PRIVATE renderbud)
target_compile_options(ApexNetCheck PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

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

# ApexStress: 50k-triangle stress scene with cooked model LODs, box culling,
# instancing, 32 lights and a moving camera. Bench target for CPU and GPU.
add_executable(ApexStress
  src/tools/StressScene.cpp
  ${APEX_ICON_SOURCE}
)
if(WIN32)
  set_target_properties(ApexStress PROPERTIES WIN32_EXECUTABLE TRUE)
endif()
target_link_libraries(ApexStress PRIVATE renderbud)
target_compile_options(ApexStress PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# ApexShowcase: playable vertical slice. Streamed cells, cooked glTF character
# with skeleton/clips/state machine, colliders + ragdoll physics, procedural
# music and 3D effects, navigation agents and a loopback network demo.
add_executable(ApexShowcase
  src/showcase/ShowcaseMain.cpp
  src/showcase/ShowcaseContent.cpp
  ${APEX_ICON_SOURCE}
)
set_target_properties(ApexShowcase PROPERTIES OUTPUT_NAME RenderbudShow)
if(WIN32)
  set_target_properties(ApexShowcase PROPERTIES WIN32_EXECUTABLE TRUE)
endif()
target_link_libraries(ApexShowcase PRIVATE renderbud)
target_compile_options(ApexShowcase PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)

# ---------------------------------------------------------------------------
# CTest: one test per headless checker plus the ApexShowcase smoke run.
# Every test runs from the repository root so assets/ and scenes/ resolve.
# ---------------------------------------------------------------------------
set(APEX_CHECK_TESTS
  ApexToolsCheck
  ApexAssetCheck
  ApexAnimationCheck
  ApexPhysicsCheck
  ApexScriptCheck
  ApexUiCheck
  ApexGameCheck
  ApexSceneV2Check
  ApexEditorCheck
  ApexRuntimeAssetCheck
  ApexRuntimeAnimCheck
  ApexServicesCheck
  ApexStreamCheck
  ApexSimCheck
  ApexNavCheck
  ApexNetCheck
  ApexMaterialCheck
  ApexTerrainCheck
)
foreach(check ${APEX_CHECK_TESTS})
  add_test(NAME ${check} COMMAND ${check})
  set_tests_properties(${check} PROPERTIES
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    TIMEOUT 180
  )
endforeach()
add_test(NAME ApexSceneCheck COMMAND ApexSceneCheck scenes/courtyard.apex)
set_tests_properties(ApexSceneCheck PROPERTIES
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  TIMEOUT 60
)
add_test(NAME RenderbudShowSmoke COMMAND ApexShowcase)
set_tests_properties(RenderbudShowSmoke PROPERTIES
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  TIMEOUT 120
  ENVIRONMENT "APEX_OFFSCREEN=1;APEX_BENCH=180;APEX_SHOWCASE_SMOKE=1;APEX_AUDIO=0;APEX_GPU=0"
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
                ApexPbr ApexSceneCheck apex ApexToolsCheck
        RUNTIME DESTINATION bin
        BUNDLE DESTINATION .)
install(FILES README.md README.fr.md DESTINATION share/Renderbud)
install(DIRECTORY scenes templates DESTINATION share/Renderbud)

set(CPACK_PACKAGE_NAME "Renderbud")
set(CPACK_PACKAGE_VENDOR "Renderbud")
set(CPACK_PACKAGE_VERSION "${APEX_VERSION}")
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
