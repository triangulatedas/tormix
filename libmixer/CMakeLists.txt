add_library(tormix_mixer STATIC
  src/types.cpp
  src/taper.cpp
  src/session.cpp
  src/net.cpp
  src/soft_model.cpp
  src/device_settings.cpp)
target_include_directories(tormix_mixer PUBLIC include)
target_link_libraries(tormix_mixer PUBLIC tormix_platform PRIVATE nlohmann_json::nlohmann_json tormix_warnings)
if(WIN32)
  target_link_libraries(tormix_mixer PUBLIC ws2_32)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Sound cards' ALSA controls and their USB devices (alsa_card.hpp), for the backends.
  find_package(ALSA REQUIRED)
  target_sources(tormix_mixer PRIVATE src/alsa_card_linux.cpp)
  target_link_libraries(tormix_mixer PRIVATE ALSA::ALSA)
endif()
