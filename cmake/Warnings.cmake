add_library(tormix_warnings INTERFACE)
if(MSVC)
  target_compile_options(tormix_warnings INTERFACE /W4 /permissive- /utf-8)
else()
  target_compile_options(tormix_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
  # GCC also warns about designated initializers that leave members out (`{.pid = 1}`), which
  # Tormix uses on purpose: the rest keep their defaults. Clang only warns without designators.
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(tormix_warnings INTERFACE -Wno-missing-field-initializers)
  endif()
endif()

# Warnings as errors (the Linux build in CI, and before a release): -DTORMIX_WERROR=ON.
option(TORMIX_WERROR "Treat compiler warnings in Tormix's own code as errors" OFF)
if(TORMIX_WERROR)
  if(MSVC)
    target_compile_options(tormix_warnings INTERFACE /WX)
  else()
    target_compile_options(tormix_warnings INTERFACE -Werror)
  endif()
endif()
