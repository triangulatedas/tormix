# CPack reads this (configured into the build folder as CPackProjectConfig.cmake by
# cmake/PackageDeb.cmake) each time cpack runs: the .deb's version, from git as it is now.
# Version and build number as cmake/Version.cmake gives them to the app: the latest tag vX.Y.Z
# and the number of commits. "0.7.2 (build 327)" is 0.7.2-327.
if(NOT CPACK_GENERATOR STREQUAL "DEB")
  return()
endif()
# The app knows where it is installed (TORMIX_INSTALLED_EXE: the login entry, one Tormix at a
# time), from CMAKE_INSTALL_PREFIX. A package installs into /usr, so the build must too.
if(NOT CPACK_PACKAGING_INSTALL_PREFIX STREQUAL "/usr")
  message(FATAL_ERROR "Tormix's .deb needs a build configured with -DCMAKE_INSTALL_PREFIX=/usr "
                      "(this one has ${CPACK_PACKAGING_INSTALL_PREFIX})")
endif()

set(_src "@TORMIX_SOURCE_DIR@")
execute_process(COMMAND git describe --tags --abbrev=0 --match "v[0-9]*" WORKING_DIRECTORY "${_src}"
                OUTPUT_VARIABLE _tag OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _tag_rc)
execute_process(COMMAND git rev-list --count HEAD WORKING_DIRECTORY "${_src}"
                OUTPUT_VARIABLE _build OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _build_rc)
if(_tag_rc EQUAL 0 AND _tag MATCHES "^v([0-9]+\\.[0-9]+\\.[0-9]+)$")
  set(_version "${CMAKE_MATCH_1}")
else()
  set(_version "@TORMIX_VERSION_FALLBACK@")
endif()
if(NOT _build_rc EQUAL 0 OR NOT _build MATCHES "^[0-9]+$")
  set(_build 0)
endif()
set(CPACK_PACKAGE_VERSION "${_version}")
set(CPACK_DEBIAN_PACKAGE_VERSION "${_version}")
set(CPACK_DEBIAN_PACKAGE_RELEASE "${_build}")
message(STATUS "Tormix ${_version} (build ${_build}): tormix ${_version}-${_build}")
