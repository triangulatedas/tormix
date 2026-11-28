add_executable(oqm-desktop
  main.cpp
  app.cpp
  widgets.cpp
  screenshot.cpp)
target_link_libraries(oqm-desktop PRIVATE oqm_backends oqm_surface imgui ZLIB::ZLIB oqm_warnings)
