include(FetchContent)
set(FETCHCONTENT_QUIET ON)
# Some dependencies still declare cmake_minimum_required < 3.5, which CMake 4 rejects.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
# None of the dependencies' own tests: libogg's include(CTest) would otherwise build test_bitwise and
# test_framing and register them with our ctest. Tormix's tests are TORMIX_BUILD_TESTS, not this.
set(BUILD_TESTING OFF CACHE INTERNAL "")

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
  PATCH_COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_LIST_DIR}/patch_libremidi.cmake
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
  # libremidi (C++) and FLAC (C) have sources that are empty on macOS (other platforms' back ends,
  # x86 intrinsics on arm64), and ar/ranlib warn about each one. Let ar skip the symbol table (S)
  # and have ranlib build it without the warning.
  foreach(lang C CXX)
    set(CMAKE_${lang}_ARCHIVE_CREATE "<CMAKE_AR> qcS <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_${lang}_ARCHIVE_FINISH "<CMAKE_RANLIB> -no_warning_for_no_symbols -c <TARGET>")
  endforeach()
endif()
FetchContent_MakeAvailable(libremidi)
# The patch again on every configure (it skips what is done): PATCH_COMMAND runs only when the
# source is downloaded, so a build folder from before a new part of the patch would miss it.
execute_process(COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_LIST_DIR}/patch_libremidi.cmake
                WORKING_DIRECTORY ${libremidi_SOURCE_DIR} RESULT_VARIABLE patch_result)
if(NOT patch_result EQUAL 0)
  message(FATAL_ERROR "cmake/patch_libremidi.cmake failed on ${libremidi_SOURCE_DIR}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/patch_libremidi.cmake
                                                            ${CMAKE_CURRENT_LIST_DIR}/PatchText.cmake)

# --- RtAudio: audio out for software instruments (CoreAudio on macOS; WASAPI/ASIO, ALSA/JACK later) ---
FetchContent_Declare(rtaudio
  URL https://github.com/thestk/rtaudio/archive/refs/tags/6.0.1.tar.gz
  URL_HASH SHA256=7206c8b6cee43b474f43d64988fefaadfdcfc4264ed38d8de5f5d0e6ddb0a123
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  PATCH_COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_LIST_DIR}/patch_rtaudio.cmake
  SYSTEM)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(RTAUDIO_BUILD_TESTING OFF CACHE INTERNAL "")
# Linux: through PipeWire's JACK side Tormix has a stream of its own (libaudio's
# jack_stream.cpp: RtAudio's stops at the first change of block size); ALSA through RtAudio
# when no PipeWire runs.
set(RTAUDIO_API_JACK OFF CACHE INTERNAL "")
set(RTAUDIO_API_PULSE OFF CACHE INTERNAL "")
if(WIN32)
  # ASIO for interfaces (all their channels as one device, low latency; the SDK's files come
  # with RtAudio, and Steinberg licenses the ASIO SDK under GPLv3 too), WASAPI for the rest.
  set(RTAUDIO_API_ASIO ON CACHE INTERNAL "")
  set(RTAUDIO_API_WASAPI ON CACHE INTERNAL "")
  set(RTAUDIO_API_DS OFF CACHE INTERNAL "")
endif()
FetchContent_MakeAvailable(rtaudio)
target_compile_options(rtaudio PRIVATE -w)  # its own warnings are not ours to fix

# --- Steinberg VST3 SDK 3.8 (MIT): hosting VST3 instruments. Its three parts, side by side as the
# SDK's includes expect them (base/, pluginterfaces/, public.sdk/); built by libaudio (only the
# hosting sources), not with the SDK's own CMake (SOURCE_SUBDIR keeps that out). ---
set(TORMIX_VST3_TAG v3.8.1_build_84)
set(vst3_dir "${FETCHCONTENT_BASE_DIR}/vst3sdk")
FetchContent_Declare(vst3_base
  URL https://github.com/steinbergmedia/vst3_base/archive/refs/tags/${TORMIX_VST3_TAG}.tar.gz
  URL_HASH SHA256=3ac62b2e271b87863ce50399b40549c204fc21065134247f87d8b84381692ced
  SOURCE_DIR "${vst3_dir}/base" SOURCE_SUBDIR none DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(vst3_pluginterfaces
  URL https://github.com/steinbergmedia/vst3_pluginterfaces/archive/refs/tags/${TORMIX_VST3_TAG}.tar.gz
  URL_HASH SHA256=19e88e225b6ecb4a3c429d3ff2fd511be9c6c8b8b1c7e86b05949b45c0553e2d
  SOURCE_DIR "${vst3_dir}/pluginterfaces" SOURCE_SUBDIR none DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(vst3_public_sdk
  URL https://github.com/steinbergmedia/vst3_public_sdk/archive/refs/tags/${TORMIX_VST3_TAG}.tar.gz
  URL_HASH SHA256=f683db0c831dd6603a1bb8c7747a6e1dd223ac3423e288b08c5706cf30b76ae8
  SOURCE_DIR "${vst3_dir}/public.sdk" SOURCE_SUBDIR none DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(vst3_base vst3_pluginterfaces vst3_public_sdk)
# The SDK's root, from where its sources are (FETCHCONTENT_BASE_DIR, or a local checkout given
# with FETCHCONTENT_SOURCE_DIR_VST3_BASE: the other two parts must sit next to it).
cmake_path(GET vst3_base_SOURCE_DIR PARENT_PATH TORMIX_VST3_DIR)

# --- zlib: system copy where available (macOS SDK, Linux), otherwise built from source ---
find_package(ZLIB QUIET)
if(NOT ZLIB_FOUND)
  FetchContent_Declare(zlib
    URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
    URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(ZLIB_BUILD_EXAMPLES OFF CACHE INTERNAL "")
  FetchContent_MakeAvailable(zlib)
  add_library(ZLIB::ZLIB ALIAS zlibstatic)
  target_include_directories(zlibstatic INTERFACE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
endif()

# --- Audio export formats (docs/EXPORT.md, "Formats"): FLAC, OGG Vorbis (BSD) and MP3 (LAME, LGPL),
# all built statically from source; their warnings are not ours. ---
FetchContent_Declare(ogg
  URL https://github.com/xiph/ogg/releases/download/v1.3.5/libogg-1.3.5.tar.gz
  URL_HASH SHA256=0eb4b4b9420a0f51db142ba3f9c64b333f826532dc0f48c6410ae51f4799b664
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE SYSTEM)
set(INSTALL_DOCS OFF CACHE INTERNAL "")
set(INSTALL_PKG_CONFIG_MODULE OFF CACHE INTERNAL "")
set(INSTALL_CMAKE_PACKAGE_MODULE OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(ogg)
target_compile_options(ogg PRIVATE -w)

FetchContent_Declare(flac
  URL https://github.com/xiph/flac/releases/download/1.4.3/flac-1.4.3.tar.xz
  URL_HASH SHA256=6c58e69cd22348f441b861092b825e591d0b822e106de6eb0ee4d05d27205b70
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE SYSTEM)
set(BUILD_CXXLIBS OFF CACHE INTERNAL "")
set(BUILD_PROGRAMS OFF CACHE INTERNAL "")
set(BUILD_EXAMPLES OFF CACHE INTERNAL "")
set(BUILD_DOCS OFF CACHE INTERNAL "")
set(INSTALL_MANPAGES OFF CACHE INTERNAL "")
set(INSTALL_PKGCONFIG_MODULES OFF CACHE INTERNAL "")
set(INSTALL_CMAKE_CONFIG_MODULE OFF CACHE INTERNAL "")
set(WITH_OGG OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(flac)
target_compile_options(FLAC PRIVATE -w)

# Vorbis and LAME: their sources only (SOURCE_SUBDIR none), built by libaudio.
FetchContent_Declare(vorbis
  URL https://github.com/xiph/vorbis/releases/download/v1.3.7/libvorbis-1.3.7.tar.gz
  URL_HASH SHA256=0e982409a9c3fc82ee06e08205b1355e5c6aa4c36bca58146ef399621b0ce5ab
  SOURCE_SUBDIR none DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(lame
  URL https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz
  URL_HASH SHA256=ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e
  SOURCE_SUBDIR none DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(vorbis lame)

# --- doctest (tests only) ---
if(TORMIX_BUILD_TESTS)
  FetchContent_Declare(doctest
    URL https://github.com/doctest/doctest/archive/refs/tags/v2.4.11.tar.gz
    URL_HASH SHA256=632ed2c05a7f53fa961381497bf8069093f0d6628c5f26286161fbd32a560186
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(DOCTEST_NO_INSTALL ON CACHE INTERNAL "")
  FetchContent_MakeAvailable(doctest)
endif()

# --- Desktop UI: SDL3 + Dear ImGui (OpenGL3 renderer), statically linked ---
if(TORMIX_BUILD_DESKTOP)
  FetchContent_Declare(SDL3
    URL https://github.com/libsdl-org/SDL/releases/download/release-3.2.8/SDL3-3.2.8.tar.gz
    URL_HASH SHA256=13388fabb361de768ecdf2b65e52bb27d1054cae6ccb6942ba926e378e00db03
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(SDL3)

  FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.8.tar.gz
    URL_HASH SHA256=db3a2e02bfd6c269adf0968950573053d002f40bdfb9ef2e4a90bce804b0f286
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    PATCH_COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_LIST_DIR}/patch_imgui.cmake)  # tooltips clear of their control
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
