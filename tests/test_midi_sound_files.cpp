#include <doctest/doctest.h>

#include "tormix/midi/sound_files.hpp"

using namespace tormix::midi;

TEST_CASE("sound files: a Cubase patch name script") {
  // As Cubase's own scripts write them: tabs, spaces inside commands, capital makers.
  const char* script = "[cubase parse file]\r\n[parser version 0001]\r\n"
                       "[device manufacturer]ROLAND\r\n[device name]JV-1080\r\n[script name]Roland JV-1080\r\n"
                       "[define patchnames]\r\n"
                       "[mode]\tPatches\r\n[g1]\t\tGroup 1\r\n"
                       "[p2, 0, 80, 0]\tSymphonique\r\n[p 2, 1, 80, 0]\tAlternative\r\n"
                       "[mode]\tDrums\r\n[g1]\tRhythm\r\n[p2, 0, 10240]\tPower Kit\r\n[k 36]\t\tKick\r\n[k38]\tSnare\r\n"
                       "[end]\r\n";
  auto p = soundfiles::readCubaseScript(script);
  REQUIRE(p);
  CHECK(p->name == "Roland JV-1080");
  CHECK(p->manufacturer == "Roland");
  CHECK(p->id == "roland-jv-1080");
  CHECK(p->bank == InstrumentProfile::Bank::MsbLsb);
  REQUIRE(p->patches.size() == 3);
  CHECK(p->patches[0].name == "Symphonique");
  CHECK(p->patches[0].bankMsb == 80);
  CHECK(p->patches[0].group == "Patches / Group 1");  // two modes: the mode leads the group
  CHECK(p->patches[1].program == 1);
  // 14-bit bank: 10240 = MSB 80, LSB 0; key names make it a drum kit.
  CHECK(p->patches[2].bankMsb == 80);
  CHECK(p->patches[2].bankLsb == 0);
  CHECK(p->patches[2].drums);
  CHECK(p->patches[2].group == "Drums / Rhythm");
  CHECK(p->drumNotes.at(36) == "Kick");
  CHECK(p->drumNotes.at(38) == "Snare");

  // Roland-style swapped bytes; one mode: groups without it.
  const char* swapped = "[cubase parse file]\n[device manufacturer]Yamaha\n[device name]Yamaha XG\n"
                        "[bank: do swap value bytes]\n[define patchnames]\n[mode]Voices\n[g1]Piano\n"
                        "[p2, 0, 0, 112]Grand Piano\n[end]\n";
  auto q = soundfiles::readCubaseScript(swapped);
  REQUIRE(q);
  CHECK(q->name == "Yamaha XG");  // the maker isn't doubled
  CHECK(q->patches[0].bankMsb == 112);
  CHECK(q->patches[0].bankLsb == 0);
  CHECK(q->patches[0].group == "Piano");

  CHECK_FALSE(soundfiles::readCubaseScript("program,name\n1,Piano\n"));
  CHECK_FALSE(soundfiles::readCubaseScript("[cubase parse file]\n[define patchnames]\n[end]\n"));
}

TEST_CASE("sound files: CSV with a header line") {
  // Numbered 1-128, as in manuals; semicolons; quoted names; columns in any order.
  const char* csv = "Name;Program;Bank MSB;Bank LSB;Category\n"
                    "\"Piano; Bright\";1;0;0;Keys\n"
                    "Strings;2;0;0;Ensemble\n"
                    "E.Piano;3;0;0;Keys\n";
  auto p = soundfiles::readCsv(csv, "My Synth");
  REQUIRE(p);
  CHECK(p->name == "My Synth");
  CHECK(p->id == "my-synth");
  CHECK(p->bank == InstrumentProfile::Bank::MsbLsb);
  REQUIRE(p->patches.size() == 3);
  CHECK(p->patches[0].name == "Piano; Bright");
  CHECK(p->patches[0].program == 0);  // 1 -> 0
  CHECK(p->patches[1].name == "E.Piano");  // grouped: Keys together, then Ensemble
  CHECK(p->patches[2].group == "Ensemble");

  // 0-127 when program 0 is listed; no bank columns: program change only.
  auto q = soundfiles::readCsv("program,name\n0,Init\n127,Last\n", "Box");
  REQUIRE(q);
  CHECK(q->patches[0].program == 0);
  CHECK(q->patches[1].program == 127);
  CHECK(q->bank == InstrumentProfile::Bank::None);

  auto bad = soundfiles::readCsv("a,b\n1,2\n", "X");
  REQUIRE_FALSE(bad);
  CHECK(bad.error().starts_with("the first line must name the columns"));
  CHECK_FALSE(soundfiles::readCsv("program,name\n200,Too high\n", "X"));
}
