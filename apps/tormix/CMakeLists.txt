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

# About Tormix: the Triangulated logo and the licenses of what ships inside the app.
set(TORMIX_EMBEDS
  "${PROJECT_SOURCE_DIR}/design/brand/triangulated-logo.png|tormix_triangulated_logo"
  "${imgui_SOURCE_DIR}/LICENSE.txt|tormix_license_imgui"
  "${sdl3_SOURCE_DIR}/LICENSE.txt|tormix_license_sdl"
  "${libremidi_SOURCE_DIR}/LICENSE.md|tormix_license_libremidi"
  "${nlohmann_json_SOURCE_DIR}/LICENSE.MIT|tormix_license_json"
  "${PROJECT_SOURCE_DIR}/third_party/licenses/Roboto-Apache-2.0.txt|tormix_license_roboto"
  "${PROJECT_SOURCE_DIR}/third_party/licenses/zlib.txt|tormix_license_zlib")
set(TORMIX_EMBED_SOURCES "")
foreach(entry IN LISTS TORMIX_EMBEDS)
  string(REPLACE "|" ";" parts "${entry}")
  list(GET parts 0 file)
  list(GET parts 1 symbol)
  tormix_embed_file("${file}" ${symbol} "${CMAKE_CURRENT_BINARY_DIR}/${symbol}.cpp")
  list(APPEND TORMIX_EMBED_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/${symbol}.cpp")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")
endforeach()

add_executable(tormix
  main.cpp
  app.cpp
  widgets.cpp
  ui_common.cpp
  midi_view.cpp
  xtouch_link.cpp
  daw_watch.cpp
  screenshot.cpp
  logo.cpp
  about.cpp
  ${TORMIX_EMBED_SOURCES}
  ${CMAKE_CURRENT_BINARY_DIR}/font_ui.cpp)
target_include_directories(tormix PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(tormix PRIVATE tormix_backends tormix_surface tormix_midi tormix_version imgui ZLIB::ZLIB tormix_warnings)
