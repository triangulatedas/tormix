add_library(oqm_backend_mock STATIC mock/src/mock_backend.cpp)
target_include_directories(oqm_backend_mock PUBLIC mock/include)
target_link_libraries(oqm_backend_mock PUBLIC oqm_mixer PRIVATE oqm_warnings)

add_library(oqm_backend_quantum STATIC
  quantum/src/ucnet.cpp
  quantum/src/model.cpp
  quantum/src/quantum_backend.cpp)
target_include_directories(oqm_backend_quantum PUBLIC quantum/include)
target_link_libraries(oqm_backend_quantum
  PUBLIC oqm_mixer nlohmann_json::nlohmann_json
  PRIVATE ZLIB::ZLIB oqm_warnings)

add_library(oqm_backends STATIC registry/src/registry.cpp)
target_include_directories(oqm_backends PUBLIC registry/include)
target_link_libraries(oqm_backends PUBLIC oqm_backend_mock oqm_backend_quantum PRIVATE oqm_warnings)
