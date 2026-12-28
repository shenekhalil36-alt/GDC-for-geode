cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if ("${CMAKE_SYSTEM_NAME}" STREQUAL "iOS" OR IOS)
    set(CMAKE_OSX_ARCHITECTURES "arm64")
else()
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")
endif()
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(GDCodePlus VERSION 1.3.0)

# Mod sources. level_pack.cpp stays in the repo for the compiler tests, but the
# mod itself never packs or unpacks a raw GD level string.
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS src/*.cpp)
list(FILTER SOURCES EXCLUDE REGEX "level_pack\\.cpp$")

add_library(${PROJECT_NAME} SHARED ${SOURCES})

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Unable to find Geode SDK! Please define the GEODE_SDK environment variable to point to Geode")
else()
    message(STATUS "Found Geode: $ENV{GEODE_SDK}")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)

# Dependencies, resources and Geode linkage; produces shene.gd-code-plus.geode
setup_geode_mod(${PROJECT_NAME})

# Keep unwind tables enabled on Android32 / Android64 NDK builds.
# Compile errors and fn returns no longer throw; outer catch handlers remain.
if (NOT GEODE_DISABLE_EXCEPTION_HANDLING)
    target_compile_options(${PROJECT_NAME} PRIVATE -fexceptions)
endif()
