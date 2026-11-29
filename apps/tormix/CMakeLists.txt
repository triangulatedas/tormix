include(${PROJECT_SOURCE_DIR}/cmake/EmbedFile.cmake)
include(${PROJECT_SOURCE_DIR}/cmake/GenTheme.cmake)

# Colours and sizes from the design tokens (design/tokens.json, also the Tormix design system).
set(TORMIX_TOKENS "${PROJECT_SOURCE_DIR}/design/tokens.json")
tormix_generate_theme("${TORMIX_TOKENS}" "${CMAKE_CURRENT_BINARY_DIR}/generated/theme.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TORMIX_TOKENS}" "${PROJECT_SOURCE_DIR}/cmake/GenTheme.cmake")

# UI font: Roboto Medium (Apache-2.0), shipped with Dear ImGui, embedded in the binary.
set(TORMIX_UI_FONT "${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf")
tormix_embed_file("${TORMIX_UI_FONT}" tormix_font_ui "${CMAKE_CURRENT_BINARY_DIR}/font_ui.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TORMIX_UI_FONT}")

add_executable(tormix
  main.cpp
  app.cpp
  widgets.cpp
  ui_common.cpp
  midi_view.cpp
  xtouch_link.cpp
  scarlett_link.cpp
  daw_watch.cpp
  screenshot.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/font_ui.cpp)
target_include_directories(tormix PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(tormix PRIVATE tormix_backends tormix_surface tormix_midi imgui ZLIB::ZLIB tormix_warnings)
