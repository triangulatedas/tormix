add_executable(oqm_tests
  main.cpp
  test_ucnet.cpp
  test_quantum_model.cpp
  test_platform.cpp
  test_layout.cpp
  test_taper.cpp
  test_midi_message.cpp
  test_midi_router.cpp
  test_midi_rig.cpp
  test_xtouch.cpp)
target_link_libraries(oqm_tests PRIVATE oqm_backends oqm_surface oqm_midi ZLIB::ZLIB doctest::doctest oqm_warnings)
add_test(NAME oqm_tests COMMAND oqm_tests)

# The desktop app's colours come from design/tokens.json only (theme.hpp): fails on a literal.
add_test(NAME theme_tokens_only
         COMMAND ${CMAKE_COMMAND} -DDIR=${PROJECT_SOURCE_DIR}/apps/oqm-desktop -P ${PROJECT_SOURCE_DIR}/cmake/CheckThemeOnly.cmake)
