include(FetchContent)
set(FETCHCONTENT_QUIET ON)
# Some dependencies still declare cmake_minimum_required < 3.5, which CMake 4 rejects.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

# --- nlohmann/json (header only) ---
FetchContent_Declare(nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(JSON_Install OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(nlohmann_json)

# --- libremidi: MIDI I/O (CoreMIDI on macOS, ALSA on Linux, WinMM/WinMIDI on Windows) ---
FetchContent_Declare(libremidi
  URL https://github.com/celtera/libremidi/archive/refs/tags/v5.4.3.tar.gz
  URL_HASH SHA256=a1c369c6aab01c80f1506345d1c099a167b330d1d59159aa7583f7b0b9f966b9
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SYSTEM)  # its headers are not held to our warning flags
set(LIBREMIDI_EXAMPLES OFF CACHE INTERNAL "")
set(LIBREMIDI_TESTS OFF CACHE INTERNAL "")
set(LIBREMIDI_NO_BOOST ON CACHE INTERNAL "")
set(LIBREMIDI_NO_JACK ON CACHE INTERNAL "")
set(LIBREMIDI_NO_PIPEWIRE ON CACHE INTERNAL "")
set(LIBREMIDI_NO_NETWORK ON CACHE INTERNAL "")
set(LIBREMIDI_NO_KEYBOARD ON CACHE INTERNAL "")
set(LIBREMIDI_NO_WARNINGS ON CACHE INTERNAL "")
if(APPLE)
  # libremidi has sources that are empty on macOS (other platforms' back ends), and ar/ranlib warn about
  # each one. Let ar skip the symbol table (S) and have ranlib build it without the warning.
  set(CMAKE_CXX_ARCHIVE_CREATE "<CMAKE_AR> qcS <TARGET> <LINK_FLAGS> <OBJECTS>")
  set(CMAKE_CXX_ARCHIVE_FINISH "<CMAKE_RANLIB> -no_warning_for_no_symbols -c <TARGET>")
endif()
FetchContent_MakeAvailable(libremidi)

# --- RtAudio: audio out for software instruments (CoreAudio on macOS; WASAPI/ASIO, ALSA/JACK later) ---
FetchContent_Declare(rtaudio
  URL https://github.com/thestk/rtaudio/archive/refs/tags/6.0.1.tar.gz
  URL_HASH SHA256=7206c8b6cee43b474f43d64988fefaadfdcfc4264ed38d8de5f5d0e6ddb0a123
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SYSTEM)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(RTAUDIO_BUILD_TESTING OFF CACHE INTERNAL "")
set(RTAUDIO_API_JACK OFF CACHE INTERNAL "")
set(RTAUDIO_API_PULSE OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(rtaudio)
target_compile_options(rtaudio PRIVATE -w)  # its own warnings are not ours to fix

# --- zlib: system copy where available (macOS SDK, Linux), otherwise built from source ---
find_package(ZLIB QUIET)
if(NOT ZLIB_FOUND)
  FetchContent_Declare(zlib
    URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(ZLIB_BUILD_EXAMPLES OFF CACHE INTERNAL "")
  FetchContent_MakeAvailable(zlib)
  add_library(ZLIB::ZLIB ALIAS zlibstatic)
  target_include_directories(zlibstatic INTERFACE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
endif()

# --- doctest (tests only) ---
if(TORMIX_BUILD_TESTS)
  FetchContent_Declare(doctest
    URL https://github.com/doctest/doctest/archive/refs/tags/v2.4.11.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(DOCTEST_NO_INSTALL ON CACHE INTERNAL "")
  FetchContent_MakeAvailable(doctest)
endif()

# --- Desktop UI: SDL3 + Dear ImGui (OpenGL3 renderer), statically linked ---
if(TORMIX_BUILD_DESKTOP)
  FetchContent_Declare(SDL3
    URL https://github.com/libsdl-org/SDL/releases/download/release-3.2.8/SDL3-3.2.8.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(SDL3)

  FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.8.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(imgui)
  find_package(OpenGL REQUIRED)
  add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
  target_include_directories(imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
  target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS GL_SILENCE_DEPRECATION)
  target_link_libraries(imgui PUBLIC SDL3::SDL3-static OpenGL::GL)
endif()
