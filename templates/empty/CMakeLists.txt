cmake_minimum_required(VERSION 3.20)
project({{PROJECT_NAME}} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Engine source root. apex build passes -DAPEX_ROOT=..., or set the APEX_ROOT
# environment variable when configuring by hand.
set(APEX_ROOT "" CACHE PATH "Renderbud source directory")
if(NOT APEX_ROOT AND DEFINED ENV{APEX_ROOT} AND NOT "$ENV{APEX_ROOT}" STREQUAL "")
  set(APEX_ROOT "$ENV{APEX_ROOT}")
endif()
if(NOT APEX_ROOT OR NOT EXISTS "${APEX_ROOT}/CMakeLists.txt")
  message(FATAL_ERROR "Renderbud introuvable: passez -DAPEX_ROOT=<chemin> ou definissez APEX_ROOT.")
endif()

add_subdirectory("${APEX_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/apex_engine" EXCLUDE_FROM_ALL)

add_executable({{PROJECT_NAME}} main.cpp)
target_link_libraries({{PROJECT_NAME}} PRIVATE renderbud)
set_target_properties({{PROJECT_NAME}} PROPERTIES
  CXX_STANDARD 20
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
)
if(WIN32)
  set_target_properties({{PROJECT_NAME}} PROPERTIES WIN32_EXECUTABLE TRUE)
endif()
target_compile_options({{PROJECT_NAME}} PRIVATE
  $<$<COMPILE_LANGUAGE:CXX>:-O3;-fno-exceptions;-fno-rtti;-Wall;-Wextra;-Werror>
)
