cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(SongSync VERSION 0.3.0)

# ON builds the self-test: opens a main level by itself, respawns many times, then quits.
# Only for the separate test copy of the game.
option(SONGSYNC_AUTOTEST "Build the unattended self-test" OFF)

# ON fixes only every other attempt and logs the timing of both kinds, to check that the fix works.
option(SONGSYNC_COMPARE "Fix every other attempt and log" OFF)

add_library(${PROJECT_NAME} SHARED src/main.cpp)
if (SONGSYNC_COMPARE)
    target_compile_definitions(${PROJECT_NAME} PRIVATE SONGSYNC_COMPARE)
endif()
if (SONGSYNC_AUTOTEST)
    target_sources(${PROJECT_NAME} PRIVATE src/autotest.cpp)
    target_compile_definitions(${PROJECT_NAME} PRIVATE SONGSYNC_AUTOTEST)
endif()

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Unable to find Geode SDK! Please define GEODE_SDK environment variable to point to Geode")
endif()
add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})
