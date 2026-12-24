add_executable(tormix_tests
  main.cpp
  test_ucnet.cpp
  test_quantum_model.cpp
  test_platform.cpp
  test_layout.cpp
  test_calibration.cpp
  test_taper.cpp
  test_midi_message.cpp
  test_midi_sysex.cpp
  test_midi_screen.cpp
  test_midi_tape.cpp
  test_midi_sound_files.cpp
  test_midi_backups.cpp
  test_audio.cpp
  test_find_notes.cpp
  test_midi_router.cpp
  test_midi_rig.cpp
  test_rig_transfer.cpp
  test_midi_ports.cpp
  test_xtouch.cpp
  test_scarlett2.cpp
  test_scarlett2_backend.cpp
  test_scarlett2_alsa.cpp
  test_flow8.cpp
  test_system_backend.cpp
  test_quantum_backend.cpp
  test_quantum_usb.cpp
  test_device_settings.cpp
  test_engine.cpp
  test_malformed_files.cpp
  test_vst3.cpp
  test_tape_export.cpp
  test_daw_watch.cpp
  test_freedesktop.cpp
  ${PROJECT_SOURCE_DIR}/apps/tormix/tape_export.cpp
  ${PROJECT_SOURCE_DIR}/apps/tormix/note_events.cpp
  ${PROJECT_SOURCE_DIR}/apps/tormix/daw_watch.cpp)
# The recorder's export and the DAW watch (apps/tormix/*): app code without UI, compiled in here.
target_include_directories(tormix_tests PRIVATE ${PROJECT_SOURCE_DIR}/apps/tormix)
target_link_libraries(tormix_tests PRIVATE tormix_backends tormix_surface tormix_midi tormix_audio ZLIB::ZLIB doctest::doctest tormix_warnings)
# doctest 2.4 declares std::basic_ostream and std::tuple itself instead of including them, which
# MSVC's own headers then trip over. Have it include the real ones.
target_compile_definitions(tormix_tests PRIVATE DOCTEST_CONFIG_USE_STD_HEADERS)
# Scoring the note finder against recordings with known notes (tools/score_notes.py).
add_executable(find_notes ${PROJECT_SOURCE_DIR}/tools/find_notes.cpp)
target_link_libraries(find_notes PRIVATE tormix_audio tormix_warnings)
# Each test case is a ctest test of its own (ctest -R, -j). doctest's script lists them after
# every build; a name may hold commas (escaped for doctest's filter) but no semicolons (CMake
# would split it).
include(${doctest_SOURCE_DIR}/scripts/cmake/doctest.cmake)
doctest_discover_tests(tormix_tests)

# The desktop app's colours come from design/tokens.json only (theme.hpp): fails on a literal.
add_test(NAME theme_tokens_only
         COMMAND ${CMAKE_COMMAND} -DDIR=${PROJECT_SOURCE_DIR}/apps/tormix -P ${PROJECT_SOURCE_DIR}/cmake/CheckThemeOnly.cmake)

# Names doctest_discover_tests can't register (a ';' splits them): fails instead of running nothing.
add_test(NAME test_names
         COMMAND ${CMAKE_COMMAND} -DTESTS=$<TARGET_FILE:tormix_tests> -P ${PROJECT_SOURCE_DIR}/cmake/CheckTestNames.cmake)
