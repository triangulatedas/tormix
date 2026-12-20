#include <doctest/doctest.h>

#include "daw_watch.hpp"

using tormix::desktop::isDawName;
using tormix::desktop::linuxDawName;

TEST_CASE("DAW watch on Linux: program files and process names to the DAW's name") {
  CHECK(linuxDawName("ardour-8.12.0") == "Ardour 8");
  CHECK(linuxDawName("ardour8") == "Ardour 8");
  CHECK(linuxDawName("Mixbus10") == "Mixbus 10");
  CHECK(linuxDawName("BitwigStudio") == "Bitwig Studio");
  CHECK(linuxDawName("bitwig-studio") == "Bitwig Studio");
  CHECK(linuxDawName("reaper") == "REAPER");
  CHECK(linuxDawName("qtractor") == "Qtractor");
  CHECK(linuxDawName("Waveform13") == "Waveform 13");
  CHECK(linuxDawName("muse4") == "MusE");
  CHECK(linuxDawName("muse") == "MusE");
}

TEST_CASE("DAW watch on Linux: programs that only look like one aren't") {
  CHECK(linuxDawName("musescore4") == "");  // notation, not a DAW
  CHECK(linuxDawName("tormix") == "");
  CHECK(linuxDawName("") == "");
  CHECK(linuxDawName("pipewire") == "");
}

TEST_CASE("DAW watch: the names macOS and Windows show stay DAWs") {
  CHECK(isDawName("Cubase 15"));
  CHECK(isDawName("REAPER"));
  CHECK_FALSE(isDawName("ReasonLabs"));
}
