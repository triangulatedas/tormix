#pragma once
// The computer's sound for the block this thread is processing (inside libaudio only):
// interleaved stereo from Tormix's output in PipeWire (computer_sound.hpp), set by the stream
// that reads it around its callback; SoftMixer::process adds it to Play 1/2.

namespace tormix::audio::detail {

struct ComputerBlock {
  const float* data = nullptr;  // nullptr: none this block
  unsigned frames = 0;
};
extern thread_local ComputerBlock computerBlock;

}  // namespace tormix::audio::detail
