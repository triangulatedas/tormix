add_executable(tormix-cli main.cpp audio.cpp interfaces.cpp midi.cpp mixer.cpp)
# Everything they include, named: the registry's backends don't hand the CLI their headers
# (scarlett2/client.hpp, quantum/usb.hpp, mixer/taper.hpp) as a promise.
target_link_libraries(tormix-cli PRIVATE tormix_backends tormix_backend_quantum tormix_backend_scarlett2 tormix_mixer tormix_midi tormix_audio
                                         tormix_platform tormix_version tormix_warnings)
# Linux: in the package, next to the app (installer/linux/PKGBUILD).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  include(GNUInstallDirs)
  install(TARGETS tormix-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT tormix)
endif()
