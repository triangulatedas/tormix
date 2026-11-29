cmake_minimum_required(VERSION 3.28)
project(open_quantum_mixer VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(OQM_BUILD_TESTS "Build unit tests" ON)
option(OQM_BUILD_DESKTOP "Build the ImGui desktop app" ON)

include(cmake/Warnings.cmake)
include(cmake/Dependencies.cmake)

add_subdirectory(libmixer)
add_subdirectory(libsurface)
add_subdirectory(libmidi)
add_subdirectory(backends)
add_subdirectory(apps/oqm-cli)
if(OQM_BUILD_DESKTOP)
  add_subdirectory(apps/oqm-desktop)
endif()

if(OQM_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
