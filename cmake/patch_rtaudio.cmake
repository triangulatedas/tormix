# RtAudio 6.0.1 closes a stream from Core Audio's own thread when its device goes away, while
# the owner may be using the same RtAudio object on its thread. Tormix's Output notices the
# device went (its own listener) and closes on the owner's thread, so the listener here only
# marks it. Run in the downloaded source folder (FetchContent's PATCH_COMMAND).
file(READ RtAudio.cpp src)
set(from "      info->deviceDisconnected = true;\n      object->closeStream();\n")
set(to "      info->deviceDisconnected = true;\n      (void) object;  // Tormix: closed by its owner, on the owner's thread\n")
string(FIND "${src}" "${from}" at)
if(at EQUAL -1)
  string(FIND "${src}" "${to}" done)
  if(done EQUAL -1)
    message(FATAL_ERROR "patch_rtaudio.cmake: RtAudio's disconnect listener isn't as expected; check the patch")
  endif()
  return()  # already patched
endif()
string(REPLACE "${from}" "${to}" src "${src}")
file(WRITE RtAudio.cpp "${src}")
