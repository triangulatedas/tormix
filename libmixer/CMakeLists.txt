add_library(tormix_mixer STATIC
  src/types.cpp
  src/taper.cpp
  src/session.cpp
  src/net.cpp
  src/soft_model.cpp)
target_include_directories(tormix_mixer PUBLIC include)
target_link_libraries(tormix_mixer PUBLIC tormix_platform PRIVATE tormix_warnings)
if(WIN32)
  target_link_libraries(tormix_mixer PUBLIC ws2_32)
endif()
