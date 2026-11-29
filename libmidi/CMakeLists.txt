add_library(oqm_midi STATIC src/message.cpp src/ports.cpp)
target_include_directories(oqm_midi PUBLIC include)
target_link_libraries(oqm_midi PRIVATE libremidi::libremidi oqm_warnings)
