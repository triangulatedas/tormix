include(${PROJECT_SOURCE_DIR}/cmake/EmbedFile.cmake)

# UI font: Roboto Medium (Apache-2.0), shipped with Dear ImGui, embedded in the binary.
set(OQM_UI_FONT "${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf")
oqm_embed_file("${OQM_UI_FONT}" oqm_font_ui "${CMAKE_CURRENT_BINARY_DIR}/font_ui.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${OQM_UI_FONT}")

add_executable(oqm-desktop
  main.cpp
  app.cpp
  widgets.cpp
  ui_common.cpp
  midi_view.cpp
  xtouch_link.cpp
  daw_watch.cpp
  screenshot.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/font_ui.cpp)
target_link_libraries(oqm-desktop PRIVATE oqm_backends oqm_surface oqm_midi imgui ZLIB::ZLIB oqm_warnings)
