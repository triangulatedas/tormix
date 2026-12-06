# libremidi 5.4.3's system_error2.hpp gives two function templates a noexcept(...) that depends on
# their template parameter T. MSVC 14.5x (Visual Studio 2026) fails on it when it takes their
# address in a constant expression ("'T': undeclared identifier"), in every file that includes
# libremidi. The function pointer types they are stored in are not noexcept, so dropping the
# specifications changes nothing. Run in the downloaded source folder (FetchContent's PATCH_COMMAND).
set(file include/libremidi/system_error2.hpp)
file(READ ${file} src)
set(note "  // Tormix: no noexcept(...) here, MSVC 14.5x can't evaluate it (cmake/patch_libremidi.cmake)\n")
set(copy_from "  static error_value<> copy_constructor(const error& e) noexcept(\n      std::is_nothrow_copy_constructible<T>::value\n      && std::is_nothrow_move_constructible<T>::value\n      )\n")
set(copy_to "${note}  static error_value<> copy_constructor(const error& e)\n")
set(move_from "  static error_value<> move_constructor(error&& e) noexcept(\n      std::is_nothrow_move_constructible<T>::value\n      )\n")
set(move_to "${note}  static error_value<> move_constructor(error&& e)\n")
foreach(part copy move)
  string(FIND "${src}" "${${part}_from}" at)
  if(at EQUAL -1)
    string(FIND "${src}" "${${part}_to}" done)
    if(done EQUAL -1)
      message(FATAL_ERROR "patch_libremidi.cmake: system_error2.hpp's ${part}_constructor isn't as expected; check the patch")
    endif()
  else()
    string(REPLACE "${${part}_from}" "${${part}_to}" src "${src}")
  endif()
endforeach()
file(WRITE ${file} "${src}")
