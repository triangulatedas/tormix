# Audio out for software instruments: the interface's output stream (RtAudio), VST3 hosting
# (Steinberg's SDK) and what plays into the stream (docs/PLUGINS.md).

# The VST3 SDK's hosting parts, built as they are (their warnings are not ours).
set(V "${TORMIX_VST3_DIR}")
add_library(tormix_vst3sdk STATIC
  ${V}/pluginterfaces/base/conststringtable.cpp
  ${V}/pluginterfaces/base/coreiids.cpp
  ${V}/pluginterfaces/base/funknown.cpp
  ${V}/pluginterfaces/base/ustring.cpp
  ${V}/base/source/baseiids.cpp
  ${V}/base/source/fbuffer.cpp
  ${V}/base/source/fdebug.cpp
  ${V}/base/source/fobject.cpp
  ${V}/base/source/fstreamer.cpp
  ${V}/base/source/fstring.cpp
  ${V}/base/source/updatehandler.cpp
  ${V}/base/thread/source/flock.cpp
  ${V}/base/thread/source/fcondition.cpp
  ${V}/public.sdk/source/common/commoniids.cpp
  ${V}/public.sdk/source/common/commonstringconvert.cpp
  ${V}/public.sdk/source/common/memorystream.cpp
  ${V}/public.sdk/source/vst/hosting/connectionproxy.cpp
  ${V}/public.sdk/source/vst/hosting/eventlist.cpp
  ${V}/public.sdk/source/vst/hosting/hostclasses.cpp
  ${V}/public.sdk/source/vst/hosting/module.cpp
  ${V}/public.sdk/source/vst/hosting/parameterchanges.cpp
  ${V}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp
  ${V}/public.sdk/source/vst/hosting/plugprovider.cpp
  ${V}/public.sdk/source/vst/hosting/processdata.cpp
  ${V}/public.sdk/source/vst/utility/stringconvert.cpp
  ${V}/public.sdk/source/vst/vstinitiids.cpp
  ${V}/public.sdk/source/vst/vstpresetfile.cpp)
if(APPLE)
  target_sources(tormix_vst3sdk PRIVATE ${V}/public.sdk/source/vst/hosting/module_mac.mm
                                        ${V}/public.sdk/source/common/threadchecker_mac.mm)
  set_source_files_properties(${V}/public.sdk/source/vst/hosting/module_mac.mm ${V}/public.sdk/source/common/threadchecker_mac.mm
                              PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(tormix_vst3sdk PUBLIC "-framework Cocoa")
elseif(WIN32)
  target_sources(tormix_vst3sdk PRIVATE ${V}/public.sdk/source/vst/hosting/module_win32.cpp
                                        ${V}/public.sdk/source/common/threadchecker_win32.cpp)
  # module_win32.cpp passes path::u8string() as a std::string, which C++20's char8_t breaks.
  if(MSVC)
    set_source_files_properties(${V}/public.sdk/source/vst/hosting/module_win32.cpp
                                PROPERTIES COMPILE_OPTIONS "/Zc:char8_t-")
  endif()
else()
  target_sources(tormix_vst3sdk PRIVATE ${V}/public.sdk/source/vst/hosting/module_linux.cpp
                                        ${V}/public.sdk/source/common/threadchecker_linux.cpp)
  target_link_libraries(tormix_vst3sdk PUBLIC dl)
endif()
target_include_directories(tormix_vst3sdk SYSTEM PUBLIC "${V}")
target_compile_definitions(tormix_vst3sdk PUBLIC RELEASE=1)
target_compile_options(tormix_vst3sdk PRIVATE -w)

# Vorbis's encoder (libvorbis + vorbisenc), from its sources.
set(VB "${vorbis_SOURCE_DIR}/lib")
add_library(tormix_vorbis STATIC
  ${VB}/analysis.c ${VB}/bitrate.c ${VB}/block.c ${VB}/codebook.c ${VB}/envelope.c ${VB}/floor0.c
  ${VB}/floor1.c ${VB}/info.c ${VB}/lookup.c ${VB}/lpc.c ${VB}/lsp.c ${VB}/mapping0.c ${VB}/mdct.c
  ${VB}/psy.c ${VB}/registry.c ${VB}/res0.c ${VB}/sharedbook.c ${VB}/smallft.c ${VB}/synthesis.c
  ${VB}/vorbisenc.c ${VB}/window.c)
target_include_directories(tormix_vorbis SYSTEM PUBLIC "${vorbis_SOURCE_DIR}/include" PRIVATE "${VB}")
target_link_libraries(tormix_vorbis PUBLIC ogg)
target_compile_options(tormix_vorbis PRIVATE -w)

# LAME's encoder (no CMake of its own): libmp3lame with a small config.h, no SSE code (it is
# optional, and absent on ARM), no decoder.
set(LM "${lame_SOURCE_DIR}/libmp3lame")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/lame/config.h"
  "#define STDC_HEADERS 1\n#define HAVE_ERRNO_H 1\n#define HAVE_FCNTL_H 1\n#define HAVE_LIMITS_H 1\n"
  "#define HAVE_STDINT_H 1\n#define HAVE_INTTYPES_H 1\n#define HAVE_STRCHR 1\n#define HAVE_MEMCPY 1\n"
  "#define PACKAGE \"lame\"\n#define PROTOTYPES 1\n#define USE_FAST_LOG 1\n"
  "typedef float ieee754_float32_t;\n")
add_library(tormix_lame STATIC
  ${LM}/bitstream.c ${LM}/encoder.c ${LM}/fft.c ${LM}/gain_analysis.c ${LM}/id3tag.c ${LM}/lame.c
  ${LM}/mpglib_interface.c ${LM}/newmdct.c ${LM}/presets.c ${LM}/psymodel.c ${LM}/quantize.c
  ${LM}/quantize_pvt.c ${LM}/reservoir.c ${LM}/set_get.c ${LM}/tables.c ${LM}/takehiro.c ${LM}/util.c
  ${LM}/vbrquantize.c ${LM}/VbrTag.c ${LM}/version.c)
target_include_directories(tormix_lame SYSTEM PUBLIC "${lame_SOURCE_DIR}/include"
                           PRIVATE "${LM}" "${CMAKE_CURRENT_BINARY_DIR}/lame")
target_compile_definitions(tormix_lame PRIVATE HAVE_CONFIG_H)
target_compile_options(tormix_lame PRIVATE -w)

add_library(tormix_audio STATIC
  src/output.cpp
  src/devices.cpp
  src/rt_devices.cpp
  src/soft_mixer.cpp
  src/tone.cpp
  src/plugins.cpp
  src/plugin_scan.cpp
  src/instrument.cpp
  src/rack.cpp
  src/audio_tape.cpp
  src/encode.cpp
  src/loudness.cpp
  src/find_notes.cpp
  src/offline.cpp
  src/preset_info.cpp
  src/playing_meter.cpp
  src/computer_sound.cpp)
# Finding notes is long sums over spectra: let them be vectorised (sums in any order).
if(NOT MSVC)
  set_source_files_properties(src/find_notes.cpp PROPERTIES COMPILE_OPTIONS
    "-O3;-fno-math-errno;-fno-trapping-math;-fno-signed-zeros;-fassociative-math")
endif()
target_include_directories(tormix_audio PUBLIC include)
target_link_libraries(tormix_audio PUBLIC tormix_platform)
if(APPLE)
  target_link_libraries(tormix_audio PRIVATE "-framework IOKit" "-framework CoreFoundation")
elseif(WIN32)
  target_link_libraries(tormix_audio PRIVATE ole32 setupapi cfgmgr32 winusb)  # the audio endpoints; USB vendor requests (WinUSB)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Devices through PipeWire's JACK side, grouped by what PipeWire tells of them.
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(PIPEWIRE REQUIRED libpipewire-0.3)
  pkg_check_modules(JACK REQUIRED jack)
  target_sources(tormix_audio PRIVATE src/pipewire_graph.cpp src/jack_stream.cpp)
  target_include_directories(tormix_audio SYSTEM PRIVATE ${PIPEWIRE_INCLUDE_DIRS} ${JACK_INCLUDE_DIRS})
  target_link_libraries(tormix_audio PRIVATE ${PIPEWIRE_LINK_LIBRARIES} ${JACK_LINK_LIBRARIES})
endif()
target_link_libraries(tormix_audio PRIVATE ZLIB::ZLIB rtaudio tormix_vst3sdk nlohmann_json::nlohmann_json tormix_warnings
                                           FLAC tormix_vorbis tormix_lame)
