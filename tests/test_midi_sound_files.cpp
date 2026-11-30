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

TEST_CASE("sound files: Cakewalk instrument definitions (.ins)") {
  const char* ins = "; a comment\n"
                    ".Patch Names\n"
                    "[GM Base]\n0=Piano\n1=Bright Piano\n10=Music Box\n2=E.Grand\n"
                    "[My Bank]\nBasedOn=GM Base\n1=Better Piano ; renamed\n"
                    "[Kits]\n0=Standard\n"
                    ".Note Names\n[Std Drums]\n36=Kick\n38=Snare\n"
                    ".Controller Names\n[Std]\n7=Volume\n"
                    ".Instrument Definitions\n"
                    "[Synth One]\nControl=Std\nPatch[10368]=My Bank\nPatch[10496]=Kits\n"
                    "Key[10496,*]=Std Drums\nDrum[10496,*]=1\n"
                    "[Box Two]\nBankSelMethod=3\nPatch[*]=GM Base\n";
  auto all = soundfiles::readIns(ins);
  REQUIRE(all);
  REQUIRE(all->size() == 2);
  const auto& one = (*all)[0];
  CHECK(one.name == "Synth One");
  CHECK(one.bank == InstrumentProfile::Bank::MsbLsb);
  REQUIRE(one.patches.size() == 5);  // 4 from the base list (one renamed) + 1 kit
  CHECK(one.patches[0].name == "Piano");
  CHECK(one.patches[0].bankMsb == 81);  // 10368 = 81 * 128 + 0
  CHECK(one.patches[0].bankLsb == 0);
  CHECK(one.patches[1].name == "Better Piano");  // BasedOn, then overridden
  CHECK(one.patches[2].program == 2);           // number order, not text order ("10" last)
  CHECK(one.patches[3].program == 10);
  CHECK(one.patches[0].group == "My Bank");
  CHECK(one.patches[4].name == "Standard");
  CHECK(one.patches[4].bankMsb == 82);
  CHECK(one.patches[4].drums);
  CHECK(one.drumNotes.at(36) == "Kick");
  const auto& two = (*all)[1];
  CHECK(two.bank == InstrumentProfile::Bank::None);  // patch select: program change only
  CHECK(two.patches[0].bankMsb == -1);
  CHECK_FALSE(soundfiles::readIns(".Patch Names\n[X]\n0=A\n"));
}

TEST_CASE("sound files: MIDNAM") {
  const char* xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE MIDINameDocument PUBLIC "-//MIDI Manufacturers Association//DTD MIDINameDocument 1.0//EN" "x.dtd">
<MIDINameDocument>
  <Author>Someone</Author>
  <MasterDeviceNames>
    <Manufacturer>ROLAND</Manufacturer>
    <Model>JV-1080</Model>
    <!-- a comment with <tags> -->
    <ChannelNameSet Name="Name Set 1">
      <PatchBank Name="Preset A">
        <MIDICommands><ControlChange Control="0" Value="81"/><ControlChange Control="32" Value="0"/></MIDICommands>
        <PatchNameList>
          <Patch Number="A-11" Name="Symphonique" ProgramChange="0"/>
          <Patch Number="A-12" Name="Sfz &amp; Roll" ProgramChange="1"/>
        </PatchNameList>
      </PatchBank>
      <PatchBank Name="Shared">
        <MIDICommands><ControlChange Control="0" Value="87"/></MIDICommands>
        <UsesPatchNameList Name="User List"/>
      </PatchBank>
      <PatchBank Name="Kits">
        <PatchNameList>
          <Patch Number="1" Name="Power Kit">
            <PatchMIDICommands><ControlChange Control="0" Value="86"/><ControlChange Control="32" Value="1"/><ProgramChange Number="5"/></PatchMIDICommands>
            <UsesNoteNameList Name="Drums"/>
          </Patch>
        </PatchNameList>
      </PatchBank>
    </ChannelNameSet>
    <PatchNameList Name="User List"><Patch Number="1" Name="Mine" ProgramChange="3"/></PatchNameList>
    <NoteNameList Name="Drums"><NoteGroup Name="Kick"><Note Number="36" Name="Kick 1"/></NoteGroup><Note Number="38" Name="Snare"/></NoteNameList>
  </MasterDeviceNames>
</MIDINameDocument>)";
  auto all = soundfiles::readMidnam(xml, "file");
  REQUIRE(all);
  REQUIRE(all->size() == 1);
  const auto& p = (*all)[0];
  CHECK(p.name == "Roland JV-1080");
  CHECK(p.id == "roland-jv-1080");
  CHECK(p.bank == InstrumentProfile::Bank::MsbLsb);
  REQUIRE(p.patches.size() == 4);
  CHECK(p.patches[0].bankMsb == 81);
  CHECK(p.patches[1].name == "Sfz & Roll");
  CHECK(p.patches[2].name == "Mine");          // a shared list, used by name
  CHECK(p.patches[2].bankMsb == 87);
  CHECK(p.patches[2].bankLsb == -1);
  CHECK(p.patches[2].program == 3);
  CHECK(p.patches[3].bankMsb == 86);           // the patch's own commands win
  CHECK(p.patches[3].bankLsb == 1);
  CHECK(p.patches[3].program == 5);
  CHECK(p.patches[3].drums);
  CHECK(p.drumNotes.at(36) == "Kick 1");       // inside a NoteGroup
  CHECK(p.drumNotes.at(38) == "Snare");

  // An expansion: lists only, named after the file, no bank select.
  auto ext = soundfiles::readMidnam(R"(<MIDINameDocument><ExtendingDeviceNames><Manufacturer>Alesis</Manufacturer>
    <Model>QS7</Model><PatchNameList Name="Card 1"><Patch Number="0" Name="Welcome!" ProgramChange="0"/></PatchNameList>
    </ExtendingDeviceNames></MIDINameDocument>)", "Alesis Q Cards");
  REQUIRE(ext);
  CHECK((*ext)[0].name == "Alesis Q Cards");
  CHECK((*ext)[0].bank == InstrumentProfile::Bank::None);
  CHECK((*ext)[0].patches[0].group == "Card 1");

  CHECK_FALSE(soundfiles::readMidnam("<html></html>", "x"));
}
