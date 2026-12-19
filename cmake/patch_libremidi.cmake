# libremidi 5.4.3's system_error2.hpp gives two function templates a noexcept(...) that depends on
# their template parameter T. MSVC 14.5x (Visual Studio 2026) fails on it when it takes their
# address in a constant expression ("'T': undeclared identifier"), in every file that includes
# libremidi. The function pointer types they are stored in are not noexcept, so dropping the
# specifications changes nothing. Run in the downloaded source folder (FetchContent's PATCH_COMMAND).
set(file include/libremidi/system_error2.hpp)
file(READ ${file} src)
set(before "${src}")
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
if(NOT src STREQUAL before)  # untouched when done: it runs on every configure
  file(WRITE ${file} "${src}")
endif()

# libremidi 5.4.3's threaded ALSA input marks its client open even when the sequencer couldn't be
# opened (the kernel's client slots full, no /dev/snd/seq), and open_port() then crashes on the
# missing client. A failed client stays closed: open_port() says "not connected" instead.
set(file include/libremidi/backends/alsa_seq/midi_in.hpp)
file(READ ${file} src)
set(from "      this->libremidi_handle_error(this->configuration, \"error creating eventfd.\");\n      return;\n    }\n\n    this->client_open_ = stdx::error{};\n")
set(to "      this->libremidi_handle_error(this->configuration, \"error creating eventfd.\");\n      return;\n    }\n\n    // Tormix: not without a sequencer client (cmake/patch_libremidi.cmake)\n    if (!this->seq)\n      return;\n    this->client_open_ = stdx::error{};\n")
string(FIND "${src}" "${from}" at)
if(at EQUAL -1)
  string(FIND "${src}" "${to}" done)
  if(done EQUAL -1)
    message(FATAL_ERROR "patch_libremidi.cmake: alsa_seq/midi_in.hpp's constructor isn't as expected; check the patch")
  endif()
else()
  string(REPLACE "${from}" "${to}" src "${src}")
  file(WRITE ${file} "${src}")
endif()

# libremidi 5.4.3's ALSA observer deletes its port only when the port's number isn't 0. In a
# client of its own its port is the only one, closed with the client; in Tormix's shared client
# (libmidi/src/ports.cpp) it is often port 0 and would stay behind when the observer goes.
set(file include/libremidi/backends/alsa_seq/observer.hpp)
file(READ ${file} src)
set(from "      if (vport)\n        snd.seq.delete_port(seq, vport);\n")
set(to "      if (vport >= 0) // Tormix: port 0 too (cmake/patch_libremidi.cmake)\n        snd.seq.delete_port(seq, vport);\n")
string(FIND "${src}" "${from}" at)
if(at EQUAL -1)
  string(FIND "${src}" "${to}" done)
  if(done EQUAL -1)
    message(FATAL_ERROR "patch_libremidi.cmake: alsa_seq/observer.hpp's destructor isn't as expected; check the patch")
  endif()
else()
  string(REPLACE "${from}" "${to}" src "${src}")
  file(WRITE ${file} "${src}")
endif()

# libremidi 5.4.3's ALSA input on an outside client (`context` + `manual_poll`) never marks its
# client open, so open_port() always says "not connected". Open when it has the client, as the
# threaded input is (Tormix's shared client, libmidi/src/ports.cpp).
set(file include/libremidi/backends/alsa_seq/midi_in.hpp)
file(READ ${file} src)
set(from "    assert(this->configuration.manual_poll);\n    assert(this->configuration.stop_poll);\n  }\n")
set(to "    assert(this->configuration.manual_poll);\n    assert(this->configuration.stop_poll);\n    // Tormix: open with the outside client (cmake/patch_libremidi.cmake)\n    if (this->seq)\n      this->client_open_ = stdx::error{};\n  }\n")
string(FIND "${src}" "${from}" at)
if(at EQUAL -1)
  string(FIND "${src}" "${to}" done)
  if(done EQUAL -1)
    message(FATAL_ERROR "patch_libremidi.cmake: alsa_seq/midi_in.hpp's manual input isn't as expected; check the patch")
  endif()
else()
  string(REPLACE "${from}" "${to}" src "${src}")
  file(WRITE ${file} "${src}")
endif()

# libremidi 5.4.3's ALSA observer listens on a port named "libremidi-observe" that anyone may
# connect to, so other programs (DAWs, aconnect) list it as a MIDI port of Tormix's. Only the
# owner needs it (to hear the system's announcements): writable for its owner, offered to no one,
# named for what it is.
set(file include/libremidi/backends/alsa_seq/observer.hpp)
file(READ ${file} src)
set(from "      constexpr int caps = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_WRITE\n                           | SND_SEQ_PORT_CAP_SUBS_READ | SND_SEQ_PORT_CAP_SUBS_WRITE | midi2_cap;\n      int err = alsa_data::create_port(\n          *this, \"libremidi-observe\", caps, SND_SEQ_PORT_TYPE_APPLICATION, false);\n")
set(to "      // Tormix: private, named for what it does (cmake/patch_libremidi.cmake)\n      constexpr int caps = SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_NO_EXPORT | midi2_cap;\n      int err = alsa_data::create_port(\n          *this, \"port watch\", caps, SND_SEQ_PORT_TYPE_APPLICATION, false);\n")
string(FIND "${src}" "${from}" at)
if(at EQUAL -1)
  string(FIND "${src}" "${to}" done)
  if(done EQUAL -1)
    message(FATAL_ERROR "patch_libremidi.cmake: alsa_seq/observer.hpp's port isn't as expected; check the patch")
  endif()
else()
  string(REPLACE "${from}" "${to}" src "${src}")
  file(WRITE ${file} "${src}")
endif()
