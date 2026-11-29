# Fails when the desktop app's sources use a colour literal instead of a design token
# (theme::k..., generated from design/tokens.json). Run by ctest as "theme_tokens_only".
#   cmake -DDIR=<apps/oqm-desktop> -P CheckThemeOnly.cmake
file(GLOB sources "${DIR}/*.cpp" "${DIR}/*.hpp")
set(bad "")
foreach(f IN LISTS sources)
  file(STRINGS "${f}" lines REGEX "IM_COL32\\( *[0-9]|ImVec4\\( *[01]\\.[0-9]*f? *, *[0-9.]+f? *, *[0-9.]+f? *, *[0-9.]+f? *\\)")
  foreach(l IN LISTS lines)
    get_filename_component(name "${f}" NAME)
    string(STRIP "${l}" l)
    string(APPEND bad "  ${name}: ${l}\n")
  endforeach()
endforeach()
if(bad)
  message(FATAL_ERROR "Colour literals found; add a token to design/tokens.json and use theme::k...:\n${bad}")
endif()
message(STATUS "theme: no colour literals in ${DIR}")
