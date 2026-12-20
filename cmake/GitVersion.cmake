# Tormix's version from git, for the app (Version.cmake) and the .deb (PackageDebVersion.cmake).
# Include it with GIT_VERSION_SOURCE (the repository) and GIT_VERSION_FALLBACK (x.y.z) set; it
# sets GIT_VERSION (the latest tag vX.Y.Z, else the fallback) and GIT_BUILD (the number of
# commits, which only goes up; 0 without git). "0.7.2 (build 327)".
execute_process(COMMAND git describe --tags --abbrev=0 --match "v[0-9]*" WORKING_DIRECTORY "${GIT_VERSION_SOURCE}"
                OUTPUT_VARIABLE _git_tag OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _git_tag_rc)
execute_process(COMMAND git rev-list --count HEAD WORKING_DIRECTORY "${GIT_VERSION_SOURCE}"
                OUTPUT_VARIABLE GIT_BUILD OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _git_build_rc)
if(_git_tag_rc EQUAL 0 AND _git_tag MATCHES "^v([0-9]+\\.[0-9]+\\.[0-9]+)$")
  set(GIT_VERSION "${CMAKE_MATCH_1}")
else()
  set(GIT_VERSION "${GIT_VERSION_FALLBACK}")
endif()
if(NOT _git_build_rc EQUAL 0 OR NOT GIT_BUILD MATCHES "^[0-9]+$")
  set(GIT_BUILD 0)
endif()
