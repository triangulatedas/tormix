// Prints the notes audio::findNotes finds in a WAV file, one a line: start, end (seconds), key,
// velocity. For tools/score_notes.py; built with the tests, not installed.
//
//   find_notes one|many recording.wav

#include <print>
#include <string_view>

#include "tormix/audio/find_notes.hpp"

int main(int argc, char** argv) {
  using namespace tormix::audio;
  const std::string_view voices = argc == 3 ? argv[1] : "";
  if (voices != "one" && voices != "many") {
    std::println(stderr, "usage: find_notes one|many recording.wav");
    return 2;
  }
  const auto sound = loadWav(argv[2]);
  if (!sound) {
    std::println(stderr, "can't read {}", argv[2]);
    return 1;
  }
  const double length = static_cast<double>(sound->frames()) / sound->rate;
  for (const auto& n : findNotes(*sound, voices == "one" ? Voices::One : Voices::Many, 0, length))
    std::println("{:.3f} {:.3f} {} {}", n.start, n.end, n.key, n.velocity);
}
