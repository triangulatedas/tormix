add_executable(tormix-cli main.cpp)
target_link_libraries(tormix-cli PRIVATE tormix_backends tormix_midi tormix_version tormix_warnings)
