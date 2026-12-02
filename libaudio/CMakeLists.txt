# Audio out for software instruments: the interface's output stream (RtAudio), VST3 hosting
# (Steinberg's SDK) and what plays into the stream (docs/VST3_PLAN.md).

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
else()
  target_sources(tormix_vst3sdk PRIVATE ${V}/public.sdk/source/vst/hosting/module_linux.cpp
                                        ${V}/public.sdk/source/common/threadchecker_linux.cpp)
  target_link_libraries(tormix_vst3sdk PUBLIC dl)
endif()
target_include_directories(tormix_vst3sdk SYSTEM PUBLIC "${V}")
target_compile_definitions(tormix_vst3sdk PUBLIC RELEASE=1)
target_compile_options(tormix_vst3sdk PRIVATE -w)

add_library(tormix_audio STATIC
  src/output.cpp
  src/tone.cpp
  src/plugins.cpp
  src/plugin_scan.cpp
  src/instrument.cpp
  src/rack.cpp
  src/audio_tape.cpp)
target_include_directories(tormix_audio PUBLIC include)
target_link_libraries(tormix_audio PRIVATE rtaudio tormix_vst3sdk nlohmann_json::nlohmann_json tormix_warnings)
