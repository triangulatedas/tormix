add_library(tormix_surface STATIC src/layout.cpp src/mackie.cpp src/xtouch.cpp src/help.cpp src/calibration.cpp)
target_include_directories(tormix_surface PUBLIC include)
target_link_libraries(tormix_surface PUBLIC tormix_mixer tormix_midi PRIVATE nlohmann_json::nlohmann_json tormix_warnings)
