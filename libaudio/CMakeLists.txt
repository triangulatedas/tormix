# Audio out for software instruments: the interface's output stream (RtAudio) and what
# plays into it. Plug-in hosting (VST3) comes next (docs/VST3_PLAN.md).
add_library(tormix_audio STATIC
  src/output.cpp
  src/tone.cpp)
target_include_directories(tormix_audio PUBLIC include)
target_link_libraries(tormix_audio PRIVATE rtaudio tormix_warnings)
