add_library(tormix_mixer STATIC
  src/types.cpp
  src/taper.cpp
  src/session.cpp
  src/processes.cpp
  src/net.cpp
  src/paths.cpp)
target_include_directories(tormix_mixer PUBLIC include)
target_link_libraries(tormix_mixer PRIVATE tormix_warnings)
if(WIN32)
  target_link_libraries(tormix_mixer PUBLIC ws2_32)
endif()
