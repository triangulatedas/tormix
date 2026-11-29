# Copies a built .app into a folder (e.g. ~/Applications) so Finder, Launchpad and
# Spotlight see a real app, replacing the old copy in one step (a running copy keeps its
# files until it quits, never half-overwritten):
#   cmake -DAPP=<build/.../Tormix.app> -DDEST=<folder> -P InstallApp.cmake
get_filename_component(name "${APP}" NAME)
set(target "${DEST}/${name}")
set(staging "${DEST}/.${name}.new")
set(old "${DEST}/.${name}.old")
file(REMOVE_RECURSE "${staging}" "${old}")
file(MAKE_DIRECTORY "${DEST}")
execute_process(COMMAND ditto "${APP}" "${staging}" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "cannot copy ${APP} to ${staging}")
endif()
if(IS_SYMLINK "${target}")
  file(REMOVE "${target}")
elseif(EXISTS "${target}")
  file(RENAME "${target}" "${old}")
endif()
file(RENAME "${staging}" "${target}")
file(REMOVE_RECURSE "${old}")
# Tell Launch Services (Launchpad, Spotlight, Finder) about the new version.
execute_process(COMMAND /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "${target}"
                RESULT_VARIABLE ignored)
message(STATUS "installed ${target}")
