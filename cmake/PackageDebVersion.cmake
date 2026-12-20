# CPack reads this (configured into the build folder as CPackProjectConfig.cmake by
# cmake/PackageDeb.cmake) each time cpack runs: the .deb's version, from git as it is now.
# Version and build number as the app has them (cmake/GitVersion.cmake): "0.7.2 (build 327)" is
# 0.7.2-327.
if(NOT CPACK_GENERATOR STREQUAL "DEB")
  return()
endif()
# The app knows where it is installed (TORMIX_INSTALLED_EXE: the login entry, one Tormix at a
# time), from CMAKE_INSTALL_PREFIX. A package installs into /usr, so the build must too.
if(NOT CPACK_PACKAGING_INSTALL_PREFIX STREQUAL "/usr")
  message(FATAL_ERROR "Tormix's .deb needs a build configured with -DCMAKE_INSTALL_PREFIX=/usr "
                      "(this one has ${CPACK_PACKAGING_INSTALL_PREFIX})")
endif()

set(GIT_VERSION_SOURCE "@TORMIX_SOURCE_DIR@")
set(GIT_VERSION_FALLBACK "@TORMIX_VERSION_FALLBACK@")
include("@TORMIX_SOURCE_DIR@/cmake/GitVersion.cmake")
set(CPACK_PACKAGE_VERSION "${GIT_VERSION}")
set(CPACK_DEBIAN_PACKAGE_VERSION "${GIT_VERSION}")
set(CPACK_DEBIAN_PACKAGE_RELEASE "${GIT_BUILD}")
message(STATUS "Tormix ${GIT_VERSION} (build ${GIT_BUILD}): tormix ${GIT_VERSION}-${GIT_BUILD}")
