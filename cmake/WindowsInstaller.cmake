# Builds Tormix's Windows installer with Inno Setup 6 (installer/tormix.iss). Run by the
# `installer` target after `cmake --install` filled STAGE. EXE: the tormix.exe built (for its
# version), SRC: the repository, OUT: where the setup goes.

execute_process(COMMAND "${EXE}" --version OUTPUT_VARIABLE said RESULT_VARIABLE failed)
if(failed OR NOT said MATCHES "Tormix ([0-9]+\\.[0-9]+\\.[0-9]+) \\(build ([0-9]+)\\)")
  message(FATAL_ERROR "tormix --version said \"${said}\": no version for the installer")
endif()
set(version "${CMAKE_MATCH_1}")
set(build "${CMAKE_MATCH_2}")

find_program(ISCC ISCC
  PATHS "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6" "C:/Program Files (x86)/Inno Setup 6" "C:/Program Files/Inno Setup 6"
  NO_CACHE)
if(NOT ISCC)
  message(FATAL_ERROR "Inno Setup 6 isn't installed (winget install JRSoftware.InnoSetup)")
endif()

execute_process(
  COMMAND "${ISCC}" /Q "/DVersion=${version}" "/DBuild=${build}" "/DStage=${STAGE}" "/DSource=${SRC}" "/DOut=${OUT}"
          "${SRC}/installer/tormix.iss"
  RESULT_VARIABLE failed)
if(failed)
  message(FATAL_ERROR "Inno Setup failed")
endif()
message(STATUS "Installer: ${OUT}/Tormix-${version}-Setup.exe")
