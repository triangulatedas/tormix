# tormix_version: version() / build() (see include/tormix/version.hpp).
set(TORMIX_VERSION_CPP "${CMAKE_CURRENT_BINARY_DIR}/version.cpp")
add_custom_target(tormix_version_gen
  COMMAND ${CMAKE_COMMAND} -DSRC=${PROJECT_SOURCE_DIR} -DOUT=${TORMIX_VERSION_CPP}
          -DFALLBACK=${PROJECT_VERSION} -P ${PROJECT_SOURCE_DIR}/cmake/Version.cmake
  BYPRODUCTS ${TORMIX_VERSION_CPP}
  COMMENT "Version"
  VERBATIM)
add_library(tormix_version STATIC ${TORMIX_VERSION_CPP})
add_dependencies(tormix_version tormix_version_gen)
target_include_directories(tormix_version PUBLIC include)
target_link_libraries(tormix_version PRIVATE tormix_warnings)
