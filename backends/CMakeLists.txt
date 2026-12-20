add_library(tormix_backend_mock STATIC mock/src/mock_backend.cpp)
target_include_directories(tormix_backend_mock PUBLIC mock/include)
target_link_libraries(tormix_backend_mock PUBLIC tormix_mixer PRIVATE tormix_warnings)

# Quantum: UCNET to Universal Control's service (macOS, Windows); its own USB protocol, driven
# directly, where there is no such service (Linux).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(TORMIX_QUANTUM_USB quantum/src/usb_linux.cpp)
else()
  set(TORMIX_QUANTUM_USB quantum/src/usb_none.cpp)
endif()
add_library(tormix_backend_quantum STATIC
  quantum/src/ucnet.cpp
  quantum/src/model.cpp
  quantum/src/quantum_backend.cpp
  quantum/src/usb_protocol.cpp
  quantum/src/usb_client.cpp
  quantum/src/usb_clock.cpp
  quantum/src/usb_backend.cpp
  quantum/src/pipewire_pairs.cpp
  ${TORMIX_QUANTUM_USB})
target_include_directories(tormix_backend_quantum PUBLIC quantum/include)
target_link_libraries(tormix_backend_quantum
  PUBLIC tormix_mixer nlohmann_json::nlohmann_json
  PRIVATE ZLIB::ZLIB tormix_audio tormix_warnings)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # udev's properties of the Quantum's sound card (sd-device), which PipeWire names its nodes after.
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(TORMIX_QUANTUM_SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)
  target_link_libraries(tormix_backend_quantum PRIVATE PkgConfig::TORMIX_QUANTUM_SYSTEMD)
endif()

# Focusrite Scarlett 2nd gen (and later Scarlett 2 protocol devices): direct USB control on
# macOS and Windows, the kernel driver's ALSA controls on Linux.
if(APPLE)
  set(TORMIX_SCARLETT2_USB scarlett2/src/usb_mac.mm)
elseif(WIN32)
  set(TORMIX_SCARLETT2_USB scarlett2/src/usb_win.cpp)
else()
  set(TORMIX_SCARLETT2_USB scarlett2/src/usb_none.cpp)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  list(APPEND TORMIX_SCARLETT2_USB scarlett2/src/alsa_linux.cpp)
endif()
add_library(tormix_backend_scarlett2 STATIC
  scarlett2/src/protocol.cpp
  scarlett2/src/client.cpp
  scarlett2/src/connection.cpp
  scarlett2/src/alsa_connection.cpp
  scarlett2/src/device_model.cpp
  scarlett2/src/scarlett2_backend.cpp
  ${TORMIX_SCARLETT2_USB})
target_include_directories(tormix_backend_scarlett2 PUBLIC scarlett2/include)
target_link_libraries(tormix_backend_scarlett2 PUBLIC tormix_mixer PRIVATE tormix_warnings)
if(APPLE)
  set_source_files_properties(scarlett2/src/usb_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(tormix_backend_scarlett2 PRIVATE
    "-framework Foundation" "-framework IOKit" "-framework IOUSBHost")
elseif(WIN32)
  target_link_libraries(tormix_backend_scarlett2 PRIVATE cfgmgr32)
endif()

# Behringer FLOW 8: its USB MIDI port (it takes MIDI, sends none back).
add_library(tormix_backend_flow8 STATIC flow8/src/flow8_backend.cpp)
target_include_directories(tormix_backend_flow8 PUBLIC flow8/include)
target_link_libraries(tormix_backend_flow8 PUBLIC tormix_mixer PRIVATE tormix_midi nlohmann_json::nlohmann_json tormix_warnings)

# Any audio interface through the system's audio (Core Audio), with Tormix's software mixer.
add_library(tormix_backend_system STATIC system/src/system_backend.cpp)
target_include_directories(tormix_backend_system PUBLIC system/include)
target_link_libraries(tormix_backend_system PUBLIC tormix_mixer PRIVATE tormix_audio nlohmann_json::nlohmann_json tormix_warnings)

add_library(tormix_backends STATIC registry/src/registry.cpp)
target_include_directories(tormix_backends PUBLIC registry/include)
target_link_libraries(tormix_backends PUBLIC tormix_backend_mock tormix_backend_quantum tormix_backend_scarlett2 tormix_backend_flow8 tormix_backend_system PRIVATE tormix_warnings)
