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
  test_midi_router.cpp
  test_midi_rig.cpp
  test_xtouch.cpp
  test_scarlett2.cpp
  test_scarlett2_backend.cpp
  test_system_backend.cpp)
target_link_libraries(tormix_tests PRIVATE tormix_backends tormix_surface tormix_midi tormix_audio ZLIB::ZLIB doctest::doctest tormix_warnings)
# Each test case is a ctest test of its own (ctest -R, -j). doctest's script lists them after
# every build; a name may hold commas (escaped for doctest's filter) but no semicolons (CMake
# would split it).
include(${doctest_SOURCE_DIR}/scripts/cmake/doctest.cmake)
doctest_discover_tests(tormix_tests)

# The desktop app's colours come from design/tokens.json only (theme.hpp): fails on a literal.
add_test(NAME theme_tokens_only
         COMMAND ${CMAKE_COMMAND} -DDIR=${PROJECT_SOURCE_DIR}/apps/tormix -P ${PROJECT_SOURCE_DIR}/cmake/CheckThemeOnly.cmake)
