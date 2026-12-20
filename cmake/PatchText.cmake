# Text patches for downloaded sources, for the patch_*.cmake scripts (run with cmake -P in the
# downloaded source folder, as FetchContent's PATCH_COMMAND, and again on later configures):
#
#   tormix_patch_read(file)                 # the file's text into `src`
#   tormix_patch(what from to [count])      # `from` (count times, else once) becomes `to` in `src`
#   tormix_patch_write(file)                # `src` back, only when a patch changed it
#
# A patch already made is left as it is; one whose `from` isn't there (`count` times) stops the
# build: the source changed, and the patch needs looking at.

macro(tormix_patch_read file)
  file(READ ${file} src)
  set(tormix_patch_before "${src}")
endmacro()

function(tormix_patch what from to)
  set(count 1)
  if(ARGC GREATER 3)
    set(count ${ARGV3})
  endif()
  string(FIND "${src}" "${to}" done)
  if(NOT done EQUAL -1)
    return()  # already patched
  endif()
  string(REPLACE "${from}" "" rest "${src}")
  string(LENGTH "${src}" all)
  string(LENGTH "${rest}" left)
  string(LENGTH "${from}" one)
  math(EXPR found "(${all} - ${left}) / ${one}")
  if(NOT found EQUAL count)
    cmake_path(GET CMAKE_SCRIPT_MODE_FILE FILENAME script)
    message(FATAL_ERROR "${script}: ${what} isn't as expected (${found} places, not ${count}); check the patch")
  endif()
  string(REPLACE "${from}" "${to}" src "${src}")
  set(src "${src}" PARENT_SCOPE)
endfunction()

# Unchanged files keep their time, so a configure that finds them patched rebuilds nothing.
macro(tormix_patch_write file)
  if(NOT src STREQUAL tormix_patch_before)
    file(WRITE ${file} "${src}")
  endif()
endmacro()
