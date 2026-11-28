add_executable(oqm_tests
  main.cpp
  test_ucnet.cpp
  test_quantum_model.cpp
  test_platform.cpp)
target_link_libraries(oqm_tests PRIVATE oqm_backends ZLIB::ZLIB doctest::doctest oqm_warnings)
add_test(NAME oqm_tests COMMAND oqm_tests)
