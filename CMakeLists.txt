cmake_minimum_required(VERSION 3.28)
# The oldest macOS Tormix runs on: std::format with decimals needs 13.3. Before project().
if(CMAKE_HOST_APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
  set(CMAKE_OSX_DEPLOYMENT_TARGET 13.3 CACHE STRING "Oldest macOS to run on" FORCE)
endif()
project(tormix VERSION 0.7.2 LANGUAGES C CXX)  # version: the git tag vX.Y.Z wins (libversion)
if(APPLE)
  enable_language(OBJCXX)  # the Scarlett's USB transport uses Apple's IOUSBHost framework
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# A static library two targets both need (tormix_audio: the app's own and the system backend's)
# is linked once, not once per path to it (Apple's ld warns "ignoring duplicate libraries").
# CMake 3.31+; older ones keep the default order and the warning.
set(CMAKE_LINK_LIBRARIES_STRATEGY REORDER_FREELY)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(TORMIX_BUILD_TESTS "Build unit tests" ON)
option(TORMIX_BUILD_DESKTOP "Build the ImGui desktop app" ON)

include(cmake/Warnings.cmake)
include(cmake/Dependencies.cmake)

add_subdirectory(libversion)
add_subdirectory(libplatform)
add_subdirectory(libmixer)
add_subdirectory(libsurface)
add_subdirectory(libmidi)
add_subdirectory(libaudio)
add_subdirectory(backends)
add_subdirectory(apps/tormix-cli)
if(TORMIX_BUILD_DESKTOP)
  add_subdirectory(apps/tormix)
endif()

if(TORMIX_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
