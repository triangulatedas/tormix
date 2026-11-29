add_library(oqm_surface STATIC src/layout.cpp src/mackie.cpp src/xtouch.cpp)
target_include_directories(oqm_surface PUBLIC include)
target_link_libraries(oqm_surface PUBLIC oqm_mixer oqm_midi PRIVATE nlohmann_json::nlohmann_json oqm_warnings)
