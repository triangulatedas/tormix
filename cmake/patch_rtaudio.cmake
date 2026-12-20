# Tormix's changes to RtAudio 6.0.1. Run in the downloaded source folder (FetchContent's
# PATCH_COMMAND); running it again changes nothing.
#
# 1. RtAudio closes a stream from Core Audio's own thread when its device goes away, while the
#    owner may be using the same RtAudio object on its thread. Tormix's Output notices the
#    device went (its own listener) and closes on the owner's thread, so the listener here
#    only marks it.
# 2. The same for ASIO: a driver that asks to be reset (its device switched off, its rate
#    changed) made RtAudio stop the stream from a thread of its own. Now it only counts the
#    reset in `tormix_asio_resets`, which Output watches, and Output closes on its own thread.
# 3. ASIO devices tell their current rate (RtAudio left it at 0), so Tormix opens them at the
#    rate they run at and doesn't switch the interface.
# 4. ASIO drivers Tormix doesn't want are never loaded: `tormix_asio_skip` names them (the
#    wrappers around the system's own devices, which Tormix reaches through WASAPI; loading
#    Steinberg's Generic Low Latency driver brought up a Windows Installer window).
# 5. RtAudio.h: each side's latency of an open stream (below).
include(${CMAKE_CURRENT_LIST_DIR}/PatchText.cmake)

tormix_patch_read(RtAudio.cpp)

tormix_patch("RtAudio's Core Audio disconnect listener"
  "      info->deviceDisconnected = true;\n      object->closeStream();\n"
  "      info->deviceDisconnected = true;\n      (void) object;  // Tormix: closed by its owner, on the owner's thread\n")

tormix_patch("RtAudio's ASIO stream flag"
  "static bool streamOpen = false; // Tracks whether any instance of RtAudio has a stream open\n"
  "static bool streamOpen = false; // Tracks whether any instance of RtAudio has a stream open\nextern \"C\" volatile long tormix_asio_resets = 0;  // Tormix: driver resets, closed by the stream's owner\n")

tormix_patch("RtAudio's ASIO skip hook"
  "extern \"C\" volatile long tormix_asio_resets = 0;  // Tormix: driver resets, closed by the stream's owner\n"
  "extern \"C\" volatile long tormix_asio_resets = 0;  // Tormix: driver resets, closed by the stream's owner\nextern \"C\" int (*tormix_asio_skip)( const char *name ) = 0;  // Tormix: drivers never loaded\n")

tormix_patch("RtAudio's ASIO driver loop"
  "      continue;\n    }\n    driverNames.push_back( tmp );\n"
  "      continue;\n    }\n    if ( tormix_asio_skip && tormix_asio_skip( tmp ) ) continue;  // Tormix: not loaded\n    driverNames.push_back( tmp );\n")

tormix_patch("RtAudio's ASIO reset handling"
  "    unsigned threadId;\n    asioCallbackInfo->thread = _beginthreadex( NULL, 0, &asioStopStream,\n                                               asioCallbackInfo, 0, &threadId );\n"
  "    InterlockedIncrement( &tormix_asio_resets );  // Tormix: closed by its owner, on the owner's thread\n"
  2)

tormix_patch("RtAudio's ASIO sample rates"
  "  // Determine supported data types ... just check first channel and assume rest are the same.\n"
  "  { ASIOSampleRate now = 0;  // Tormix: the rate it runs at\n    if ( ASIOGetSampleRate( &now ) == ASE_OK && now > 0 ) info.currentSampleRate = (unsigned int) now; }\n\n  // Determine supported data types ... just check first channel and assume rest are the same.\n")

tormix_patch_write(RtAudio.cpp)

# 5. Each side's latency of an open stream (RtAudio gives only their sum): on Windows, where
#    the system can't be asked without a stream, Tormix's latency figures come from these.
tormix_patch_read(RtAudio.h)
tormix_patch("RtApi's latency"
  "  const std::string getErrorText( void ) const { return errorText_; }\n  long getStreamLatency( void );\n"
  "  const std::string getErrorText( void ) const { return errorText_; }\n  long getStreamLatency( void );\n  long getStreamLatency( int side ) const { return stream_.latency[side]; }  // Tormix: 0 output, 1 input\n")
tormix_patch("RtAudio's latency"
  "  long getStreamLatency( void );\n\n  //! Returns actual sample rate in use by the (open) stream.\n"
  "  long getStreamLatency( void );\n  long getStreamLatency( int side );  // Tormix: 0 output, 1 input\n\n  //! Returns actual sample rate in use by the (open) stream.\n")
tormix_patch("RtAudio's latency, defined"
  "inline long RtAudio :: getStreamLatency( void ) { return rtapi_->getStreamLatency(); }\n"
  "inline long RtAudio :: getStreamLatency( void ) { return rtapi_->getStreamLatency(); }\ninline long RtAudio :: getStreamLatency( int side ) { return rtapi_->getStreamLatency( side ); }  // Tormix\n")
tormix_patch_write(RtAudio.h)
