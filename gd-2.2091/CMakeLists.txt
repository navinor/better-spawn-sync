cmake_minimum_required(VERSION 3.21)
# Song Sync for GD 2.2091 (Geode 6). Same source as the 2.2081 build, one folder up; only mod.json differs.
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(SongSync VERSION 0.3.0)

# ON fixes only every other attempt and logs the timing of both kinds, to check that the fix works.
option(SONGSYNC_COMPARE "Fix every other attempt and log" OFF)

add_library(${PROJECT_NAME} SHARED ../src/main.cpp)
if (SONGSYNC_COMPARE)
    target_compile_definitions(${PROJECT_NAME} PRIVATE SONGSYNC_COMPARE)
endif()

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Unable to find Geode SDK! Please define GEODE_SDK environment variable to point to Geode 6")
endif()
# fmt's C++ modules build doesn't work with clang-cl here, and isn't needed
set(FMT_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})
