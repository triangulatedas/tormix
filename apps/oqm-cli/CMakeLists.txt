add_executable(oqm-cli main.cpp)
target_link_libraries(oqm-cli PRIVATE oqm_backends oqm_warnings)
