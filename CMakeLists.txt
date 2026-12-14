cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 23)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

project(
  neoagent
  VERSION 0.1.0
  DESCRIPTION "Cross-platform statically linked C++23 AI Coding Agent"
  LANGUAGES CXX C)

include(cmake/PreventInSourceBuilds.cmake)

option(NEOAGENT_STATIC_LINK "Enable static linking of runtime and third-party libraries" ON)
option(NEOAGENT_FULL_STATIC "Pass -static on Linux (for musl toolchains)" OFF)
option(NEOAGENT_BUILD_TESTS "Build Catch2 unit and integration tests" ON)

if(NEOAGENT_STATIC_LINK)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  endif()
endif()

set(BUILD_TESTING ${NEOAGENT_BUILD_TESTS})
include(Dependencies.cmake)
neoagent_setup_dependencies()

set(GIT_SHA "Unknown" CACHE STRING "Git commit SHA")
string(SUBSTRING "${GIT_SHA}" 0 8 GIT_SHORT_SHA)

add_subdirectory(configured_files)
add_subdirectory(src)

if(NEOAGENT_BUILD_TESTS)
  enable_testing()
  include(CTest)
  add_subdirectory(test)
endif()
