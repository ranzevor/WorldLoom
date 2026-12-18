cmake_minimum_required(VERSION 3.21)
project(WorldLoomHost LANGUAGES CXX)

option(WORLDLOOM_USE_INSTALLED "Use an installed WorldLoom CMake package" OFF)

if(WORLDLOOM_USE_INSTALLED)
    find_package(WorldLoom CONFIG REQUIRED)
else()
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../.." worldloom_engine EXCLUDE_FROM_ALL)
endif()

set(_worldloom_engine worldloom::engine)
include(../Targets.cmake)
