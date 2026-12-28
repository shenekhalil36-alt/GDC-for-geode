cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if ("${CMAKE_SYSTEM_NAME}" STREQUAL "iOS" OR IOS)
    set(CMAKE_OSX_ARCHITECTURES "arm64")
else()
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")
endif()
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(GDCodePlus VERSION 1.1.0)

# All mod sources, including the standalone GDC+ compiler (src/gdc_compiler.cpp)
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS src/*.cpp)

add_library(${PROJECT_NAME} SHARED ${SOURCES})

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Unable to find Geode SDK! Please define the GEODE_SDK environment variable to point to Geode")
else()
    message(STATUS "Found Geode: $ENV{GEODE_SDK}")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)

# Dependencies, resources and Geode linkage; produces shene.gd-code-plus.geode
setup_geode_mod(${PROJECT_NAME})

# gzip fallback used when packing local level strings
find_library(ZLIB_LIB z)
if (ZLIB_LIB)
    target_link_libraries(${PROJECT_NAME} ${ZLIB_LIB})
else()
    target_link_libraries(${PROJECT_NAME} z)
endif()

# GDC+ uses C++ exceptions for compile errors and function returns.
# Keep unwind tables enabled on Android32 / Android64 NDK builds.
if (NOT GEODE_DISABLE_EXCEPTION_HANDLING)
    target_compile_options(${PROJECT_NAME} PRIVATE -fexceptions)
endif()
