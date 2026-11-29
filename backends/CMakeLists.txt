add_library(tormix_backend_mock STATIC mock/src/mock_backend.cpp)
target_include_directories(tormix_backend_mock PUBLIC mock/include)
target_link_libraries(tormix_backend_mock PUBLIC tormix_mixer PRIVATE tormix_warnings)

add_library(tormix_backend_quantum STATIC
  quantum/src/ucnet.cpp
  quantum/src/model.cpp
  quantum/src/quantum_backend.cpp)
target_include_directories(tormix_backend_quantum PUBLIC quantum/include)
target_link_libraries(tormix_backend_quantum
  PUBLIC tormix_mixer nlohmann_json::nlohmann_json
  PRIVATE ZLIB::ZLIB tormix_warnings)

add_library(tormix_backends STATIC registry/src/registry.cpp)
target_include_directories(tormix_backends PUBLIC registry/include)
target_link_libraries(tormix_backends PUBLIC tormix_backend_mock tormix_backend_quantum PRIVATE tormix_warnings)
