include(${PROJECT_SOURCE_DIR}/cmake/EmbedFile.cmake)
include(${PROJECT_SOURCE_DIR}/cmake/GenTheme.cmake)

# Colours and sizes from the design tokens (design/tokens.json, also the Tormix design system).
set(TORMIX_TOKENS "${PROJECT_SOURCE_DIR}/design/tokens.json")
tormix_generate_theme("${TORMIX_TOKENS}" "${CMAKE_CURRENT_BINARY_DIR}/generated/theme.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TORMIX_TOKENS}" "${PROJECT_SOURCE_DIR}/cmake/GenTheme.cmake")

# UI font: Roboto Medium (Apache-2.0), shipped with Dear ImGui, embedded in the binary.
set(TORMIX_UI_FONT "${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf")
tormix_embed_file("${TORMIX_UI_FONT}" tormix_font_ui "${CMAKE_CURRENT_BINARY_DIR}/font_ui.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TORMIX_UI_FONT}")

# About Tormix: the Triangulated logo and the licenses of what ships inside the app.
set(TORMIX_EMBEDS
  "${PROJECT_SOURCE_DIR}/design/brand/triangulated-logo.png|tormix_triangulated_logo"
  "${imgui_SOURCE_DIR}/LICENSE.txt|tormix_license_imgui"
  "${sdl3_SOURCE_DIR}/LICENSE.txt|tormix_license_sdl"
  "${libremidi_SOURCE_DIR}/LICENSE.md|tormix_license_libremidi"
  "${nlohmann_json_SOURCE_DIR}/LICENSE.MIT|tormix_license_json"
  "${rtaudio_SOURCE_DIR}/LICENSE|tormix_license_rtaudio"
  "${TORMIX_VST3_DIR}/public.sdk/LICENSE.txt|tormix_license_vst3"
  "${PROJECT_SOURCE_DIR}/third_party/licenses/Roboto-Apache-2.0.txt|tormix_license_roboto"
  "${PROJECT_SOURCE_DIR}/third_party/licenses/zlib.txt|tormix_license_zlib"
  "${ogg_SOURCE_DIR}/COPYING|tormix_license_ogg"
  "${vorbis_SOURCE_DIR}/COPYING|tormix_license_vorbis"
  "${flac_SOURCE_DIR}/COPYING.Xiph|tormix_license_flac"
  "${lame_SOURCE_DIR}/COPYING|tormix_license_lame")
# Windows: the ASIO SDK's license (inside RtAudio, used under GPLv3, Tormix's own), and the icon
# notifications show (written next to the settings when Tormix registers for them).
if(WIN32)
  list(APPEND TORMIX_EMBEDS "${PROJECT_SOURCE_DIR}/LICENSE|tormix_license_asio"
                            "${PROJECT_SOURCE_DIR}/design/logo/tormix-icon-1024.png|tormix_app_icon_png")
endif()
set(TORMIX_EMBED_SOURCES "")
foreach(entry IN LISTS TORMIX_EMBEDS)
  string(REPLACE "|" ";" parts "${entry}")
  list(GET parts 0 file)
  list(GET parts 1 symbol)
  tormix_embed_file("${file}" ${symbol} "${CMAKE_CURRENT_BINARY_DIR}/${symbol}.cpp")
  list(APPEND TORMIX_EMBED_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/${symbol}.cpp")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${file}")
endforeach()

add_executable(tormix MACOSX_BUNDLE
  main.cpp
  main_window.cpp
  app.cpp
  app_commands.cpp
  app_devices_page.cpp
  app_cabling.cpp
  app_rig_transfer.cpp
  app_mixer_page.cpp
  app_recorder.cpp
  app_settings.cpp
  app_surface.cpp
  app_toolbar.cpp
  widgets.cpp
  ui_common.cpp
  file_dialog.cpp
  midi_view.cpp
  midi_view_ui.cpp
  midi_page.cpp
  midi_track_panel.cpp
  midi_settings.cpp
  integra_link.cpp
  controller_feedback.cpp
  cubase_names.cpp
  xtouch_link.cpp
  controller_screen.cpp
  recorder_view.cpp
  note_events.cpp
  recorder_lanes.cpp
  recorder_mixer.cpp
  recorder_toolbar.cpp
  recorder_export_window.cpp
  daw_watch.cpp
  screenshot.cpp
  logo.cpp
  about.cpp
  sysex_tool.cpp
  add_device.cpp
  soft_synths.cpp
  recorder_audio.cpp
  tape_export.cpp
  calibration_page.cpp
  device_set.cpp
  key_bindings.cpp
  controller_help.cpp
  reel_links.cpp
  surface_bridge.cpp
  meter_smoothing.cpp
  loopback_sends.cpp
  ${TORMIX_EMBED_SOURCES}
  ${CMAKE_CURRENT_BINARY_DIR}/font_ui.cpp)
target_include_directories(tormix PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(tormix PRIVATE tormix_backends tormix_surface tormix_midi tormix_audio tormix_version imgui ZLIB::ZLIB tormix_warnings)

# macOS: Tormix.app (name, icon, version from git, signed after every build). The plain
# `tormix` next to it is a link to the app's executable, for the terminal.
if(APPLE)
  set(TORMIX_MIN_MACOS "${CMAKE_OSX_DEPLOYMENT_TARGET}")
  if(NOT TORMIX_MIN_MACOS)
    set(TORMIX_MIN_MACOS "13.3")
  endif()
  set(TORMIX_ICNS "${PROJECT_SOURCE_DIR}/design/logo/Tormix.icns")
  target_sources(tormix PRIVATE "${TORMIX_ICNS}" mac_app.mm tray_sdl.cpp)
  set_source_files_properties(mac_app.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(tormix PRIVATE "-framework AppKit" "-framework ServiceManagement" "-framework ScreenCaptureKit" "-framework UniformTypeIdentifiers" "-framework UserNotifications")
  set_source_files_properties("${TORMIX_ICNS}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  configure_file(Info.plist.in "${CMAKE_CURRENT_BINARY_DIR}/Info.plist" @ONLY)
  # The signature. "-" (ad hoc) is new with every build, so macOS asks again for what the
  # user allowed (microphone, local network); a certificate keeps one identity across builds:
  # cmake -DTORMIX_SIGN_IDENTITY="Apple Development: ..." (security find-identity -p codesigning).
  set(TORMIX_SIGN_IDENTITY "-" CACHE STRING "codesign identity for Tormix.app (- = ad hoc)")
  set_target_properties(tormix PROPERTIES
    OUTPUT_NAME Tormix
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist")
  add_custom_command(TARGET tormix POST_BUILD
    COMMAND ${CMAKE_COMMAND} -DSRC=${PROJECT_SOURCE_DIR} -DFALLBACK=${PROJECT_VERSION}
            "-DPLIST=$<TARGET_BUNDLE_CONTENT_DIR:tormix>/Info.plist" -P ${PROJECT_SOURCE_DIR}/cmake/Version.cmake
    COMMAND codesign --force --sign "${TORMIX_SIGN_IDENTITY}" "$<TARGET_BUNDLE_DIR:tormix>"
    COMMAND ${CMAKE_COMMAND} -E create_symlink "Tormix.app/Contents/MacOS/Tormix" "${CMAKE_CURRENT_BINARY_DIR}/tormix"
    COMMENT "Tormix.app: version, signature"
    VERBATIM)
  install(TARGETS tormix BUNDLE DESTINATION .)
  # Optional: a copy of every successful build in a folder, e.g.
  #   cmake -B build -DTORMIX_INSTALL_APP_DIR=$HOME/Applications
  set(TORMIX_INSTALL_APP_DIR "" CACHE PATH "Copy Tormix.app here after every build (empty: don't)")
  if(TORMIX_INSTALL_APP_DIR)
    add_custom_command(TARGET tormix POST_BUILD
      COMMAND ${CMAKE_COMMAND} "-DAPP=$<TARGET_BUNDLE_DIR:tormix>" "-DDEST=${TORMIX_INSTALL_APP_DIR}"
              -P ${PROJECT_SOURCE_DIR}/cmake/InstallApp.cmake
      COMMENT "Tormix.app -> ${TORMIX_INSTALL_APP_DIR}"
      VERBATIM)
  endif()
endif()

# Linux: the shell (platform_shell.hpp), over the session's D-Bus through sd-bus (libsystemd).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)
  target_sources(tormix PRIVATE shell_linux.cpp bus_service_linux.cpp tray_linux.cpp portal_dialog_linux.cpp
                                window_place_linux.cpp plugin_window_linux.cpp)
  find_package(X11 REQUIRED)  # plug-in windows (VST3 on Linux draws with X11)
  target_link_libraries(tormix PRIVATE PkgConfig::SYSTEMD X11::X11)
  # The window brought forward on Wayland (activation_linux.cpp): xdg-activation, the protocol's
  # client code made by wayland-scanner. Linked before SDL (static), whose own copy then stays out.
  pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
  pkg_check_modules(WAYLAND_PROTOCOLS REQUIRED wayland-protocols)  # its XML; said here, not by ninja
  pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
  find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
  set(activation_xml "${WAYLAND_PROTOCOLS_DIR}/staging/xdg-activation/xdg-activation-v1.xml")
  set(activation_out "${CMAKE_CURRENT_BINARY_DIR}/generated/xdg-activation-v1")
  add_custom_command(
    OUTPUT "${activation_out}-client-protocol.h" "${activation_out}-protocol.c"
    COMMAND ${WAYLAND_SCANNER} client-header "${activation_xml}" "${activation_out}-client-protocol.h"
    COMMAND ${WAYLAND_SCANNER} private-code "${activation_xml}" "${activation_out}-protocol.c"
    DEPENDS "${activation_xml}"
    VERBATIM)
  target_sources(tormix PRIVATE activation_linux.cpp "${activation_out}-client-protocol.h" "${activation_out}-protocol.c")
  set_source_files_properties("${activation_out}-protocol.c" PROPERTIES COMPILE_OPTIONS "-w")  # generated
  target_link_libraries(tormix PRIVATE PkgConfig::WAYLAND_CLIENT)
  # The package (installer/linux/PKGBUILD): cmake --install <build> --component tormix. The
  # dependencies' own install rules (headers, static libraries) are left out that way.
  include(GNUInstallDirs)
  set_property(SOURCE shell_linux.cpp APPEND PROPERTY COMPILE_DEFINITIONS
               "TORMIX_INSTALLED_EXE=\"${CMAKE_INSTALL_FULL_BINDIR}/tormix\"")
  install(TARGETS tormix RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT tormix)
  install(FILES "${PROJECT_SOURCE_DIR}/installer/linux/io.github.triangulatedas.Tormix.desktop"
          DESTINATION ${CMAKE_INSTALL_DATADIR}/applications COMPONENT tormix)
  # USB access to the interfaces' control interfaces (the Quantum's), for the logged-in user.
  install(FILES "${PROJECT_SOURCE_DIR}/installer/linux/70-tormix.rules"
          DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/udev/rules.d COMPONENT tormix)
  # The Quantum in PipeWire: its Pro Audio profile by default (WirePlumber), and its channels as
  # stereo pairs while it is plugged in (a user service the udev rule starts).
  install(FILES "${PROJECT_SOURCE_DIR}/installer/linux/70-tormix-quantum.conf"
                "${PROJECT_SOURCE_DIR}/installer/linux/70-tormix-scarlett.conf"
          DESTINATION ${CMAKE_INSTALL_DATADIR}/wireplumber/wireplumber.conf.d COMPONENT tormix)
  configure_file("${PROJECT_SOURCE_DIR}/installer/linux/tormix-quantum-pairs@.service.in"
                 "${CMAKE_CURRENT_BINARY_DIR}/tormix-quantum-pairs@.service" @ONLY)
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/tormix-quantum-pairs@.service"
          DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/systemd/user COMPONENT tormix)
  install(FILES "${PROJECT_SOURCE_DIR}/design/logo/tormix-icon.svg"
          DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
          RENAME io.github.triangulatedas.Tormix.svg COMPONENT tormix)
  install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/tormix COMPONENT tormix)
  install(FILES "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md" DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/tormix
          COMPONENT tormix)
endif()

# Windows: the icon in the .exe (Explorer, taskbar), and the shell (platform_shell.hpp).
if(WIN32)
  set(TORMIX_ICO "${PROJECT_SOURCE_DIR}/design/logo/Tormix.ico")
  configure_file(tormix.rc.in "${CMAKE_CURRENT_BINARY_DIR}/tormix.rc" @ONLY)
  target_sources(tormix PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/tormix.rc" shell_win.cpp tray_sdl.cpp plugin_window_win.cpp)
  target_link_libraries(tormix PRIVATE ole32 shell32 uuid advapi32 dwmapi comctl32 runtimeobject)  # runtimeobject: toasts (C++/WinRT)
  # The toasts' C++/WinRT headers: the ones libremidi generates (a newer C++/WinRT than the
  # SDK's), as one program can't mix the two versions.
  if(EXISTS "${CMAKE_BINARY_DIR}/cppwinrt/winrt/base.h")
    target_include_directories(tormix BEFORE PRIVATE "${CMAKE_BINARY_DIR}/cppwinrt")
  endif()
  # A windowed program: no console window opens with it. main() stays the entry point (no
  # WinMain); attachParentConsole() still prints to the terminal it was started from.
  set_target_properties(tormix PROPERTIES WIN32_EXECUTABLE TRUE)
  if(MSVC)
    target_link_options(tormix PRIVATE /ENTRY:mainCRTStartup)
  endif()
  # What the installer carries (installer/tormix.iss): tormix.exe, the C++ runtime beside it
  # (app-local, so no separate redistributable), the licences.
  install(TARGETS tormix RUNTIME DESTINATION . COMPONENT tormix)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION .)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_COMPONENT tormix)
  set(CMAKE_INSTALL_UCRT_LIBRARIES FALSE)  # Windows 10 and 11 have the UCRT
  include(InstallRequiredSystemLibraries)
  install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" DESTINATION . RENAME LICENSE.txt COMPONENT tormix)
  install(FILES "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md" DESTINATION . COMPONENT tormix)
  # cmake --build build-win --target installer: build/Tormix-<version>-Setup.exe (Inno Setup 6).
  add_custom_target(installer
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${CMAKE_BINARY_DIR}/installer-stage"
    COMMAND ${CMAKE_COMMAND} --install "${CMAKE_BINARY_DIR}" --prefix "${CMAKE_BINARY_DIR}/installer-stage" --component tormix
    COMMAND ${CMAKE_COMMAND} "-DEXE=$<TARGET_FILE:tormix>" "-DSRC=${PROJECT_SOURCE_DIR}"
            "-DSTAGE=${CMAKE_BINARY_DIR}/installer-stage" "-DOUT=${CMAKE_BINARY_DIR}"
            -P "${PROJECT_SOURCE_DIR}/cmake/WindowsInstaller.cmake"
    DEPENDS tormix
    COMMENT "Tormix installer"
    VERBATIM)
endif()
