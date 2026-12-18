# tormix_platform: what every library and app may use (paths, files, text, processes; on
# Linux the freedesktop rules: file URIs, the Trash).
add_library(tormix_platform STATIC
  src/paths.cpp
  src/files.cpp
  src/text.cpp
  src/processes.cpp
  src/freedesktop.cpp)
target_include_directories(tormix_platform PUBLIC include)
target_link_libraries(tormix_platform PRIVATE tormix_warnings)
