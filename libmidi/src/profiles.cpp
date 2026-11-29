#include "tormix/midi/profiles.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

#include <span>

namespace tormix::midi::detail {
// libmidi/profiles/*.json, embedded at build time (generated profile_table.cpp).
struct EmbeddedFile {
  const unsigned char* data;
  std::size_t size;
};
std::span<const EmbeddedFile> embeddedProfiles();
}  // namespace tormix::midi::detail

namespace tormix::midi {

namespace {

// General MIDI Level 1 sound set, programs 1..128, in families of 8.
constexpr std::array<std::string_view, 16> kFamilies{
    "Piano", "Chromatic Percussion", "Organ", "Guitar", "Bass", "Strings", "Ensemble", "Brass",
    "Reed", "Pipe", "Synth Lead", "Synth Pad", "Synth Effects", "Ethnic", "Percussive", "Sound Effects"};

constexpr std::array<std::string_view, 128> kGmPrograms{
    "Acoustic Grand Piano", "Bright Acoustic Piano", "Electric Grand Piano", "Honky-tonk Piano",
    "Electric Piano 1", "Electric Piano 2", "Harpsichord", "Clavi",
    "Celesta", "Glockenspiel", "Music Box", "Vibraphone", "Marimba", "Xylophone", "Tubular Bells", "Dulcimer",
    "Drawbar Organ", "Percussive Organ", "Rock Organ", "Church Organ", "Reed Organ", "Accordion", "Harmonica",
    "Tango Accordion",
    "Acoustic Guitar (nylon)", "Acoustic Guitar (steel)", "Electric Guitar (jazz)", "Electric Guitar (clean)",
    "Electric Guitar (muted)", "Overdriven Guitar", "Distortion Guitar", "Guitar Harmonics",
    "Acoustic Bass", "Electric Bass (finger)", "Electric Bass (pick)", "Fretless Bass", "Slap Bass 1",
    "Slap Bass 2", "Synth Bass 1", "Synth Bass 2",
    "Violin", "Viola", "Cello", "Contrabass", "Tremolo Strings", "Pizzicato Strings", "Orchestral Harp",
    "Timpani",
    "String Ensemble 1", "String Ensemble 2", "Synth Strings 1", "Synth Strings 2", "Choir Aahs", "Voice Oohs",
    "Synth Voice", "Orchestra Hit",
    "Trumpet", "Trombone", "Tuba", "Muted Trumpet", "French Horn", "Brass Section", "Synth Brass 1",
    "Synth Brass 2",
    "Soprano Sax", "Alto Sax", "Tenor Sax", "Baritone Sax", "Oboe", "English Horn", "Bassoon", "Clarinet",
    "Piccolo", "Flute", "Recorder", "Pan Flute", "Blown Bottle", "Shakuhachi", "Whistle", "Ocarina",
    "Lead 1 (square)", "Lead 2 (sawtooth)", "Lead 3 (calliope)", "Lead 4 (chiff)", "Lead 5 (charang)",
    "Lead 6 (voice)", "Lead 7 (fifths)", "Lead 8 (bass + lead)",
    "Pad 1 (new age)", "Pad 2 (warm)", "Pad 3 (polysynth)", "Pad 4 (choir)", "Pad 5 (bowed)",
    "Pad 6 (metallic)", "Pad 7 (halo)", "Pad 8 (sweep)",
    "FX 1 (rain)", "FX 2 (soundtrack)", "FX 3 (crystal)", "FX 4 (atmosphere)", "FX 5 (brightness)",
    "FX 6 (goblins)", "FX 7 (echoes)", "FX 8 (sci-fi)",
    "Sitar", "Banjo", "Shamisen", "Koto", "Kalimba", "Bag pipe", "Fiddle", "Shanai",
    "Tinkle Bell", "Agogo", "Steel Drums", "Woodblock", "Taiko Drum", "Melodic Tom", "Synth Drum",
    "Reverse Cymbal",
    "Guitar Fret Noise", "Breath Noise", "Seashore", "Bird Tweet", "Telephone Ring", "Helicopter", "Applause",
    "Gunshot"};

// GM percussion key map, notes 35..81 on channel 10.
constexpr std::array<std::string_view, 47> kGmDrums{
    "Acoustic Bass Drum", "Bass Drum 1", "Side Stick", "Acoustic Snare", "Hand Clap", "Electric Snare",
    "Low Floor Tom", "Closed Hi Hat", "High Floor Tom", "Pedal Hi-Hat", "Low Tom", "Open Hi-Hat",
    "Low-Mid Tom", "Hi-Mid Tom", "Crash Cymbal 1", "High Tom", "Ride Cymbal 1", "Chinese Cymbal",
    "Ride Bell", "Tambourine", "Splash Cymbal", "Cowbell", "Crash Cymbal 2", "Vibraslap",
    "Ride Cymbal 2", "Hi Bongo", "Low Bongo", "Mute Hi Conga", "Open Hi Conga", "Low Conga",
    "High Timbale", "Low Timbale", "High Agogo", "Low Agogo", "Cabasa", "Maracas",
    "Short Whistle", "Long Whistle", "Short Guiro", "Long Guiro", "Claves", "Hi Wood Block",
    "Low Wood Block", "Mute Cuica", "Open Cuica", "Mute Triangle", "Open Triangle"};

std::vector<Patch> gmPatches(int msb, int lsb) {
  std::vector<Patch> out;
  for (std::size_t i = 0; i < kGmPrograms.size(); ++i)
    out.push_back({msb, lsb, static_cast<int>(i), std::string(kGmPrograms[i]), std::string(kFamilies[i / 8]), {}, false});
  return out;
}

std::map<int, std::string> gmDrums() {
  std::map<int, std::string> out;
  for (std::size_t i = 0; i < kGmDrums.size(); ++i) out[35 + static_cast<int>(i)] = kGmDrums[i];
  return out;
}

std::vector<InstrumentProfile> makeBuiltins() {
  std::vector<InstrumentProfile> out;

  InstrumentProfile gm;
  gm.id = kProfileGm;
  gm.name = "General MIDI";
  gm.bank = InstrumentProfile::Bank::None;  // GM 1 has no bank select
  gm.patches = gmPatches(-1, -1);
  gm.drumNotes = gmDrums();
  out.push_back(gm);

  // Roland GS: CC0 picks the variation, CC32 the tone map (0 = the module's own).
  // Listed: the capital tones and the standard drum sets (programs on the drum part).
  InstrumentProfile gs;
  gs.id = kProfileGs;
  gs.name = "Roland GS";
  gs.bank = InstrumentProfile::Bank::MsbLsb;
  gs.patches = gmPatches(0, 0);
  for (auto [prog, name] : std::initializer_list<std::pair<int, std::string_view>>{
           {0, "Standard Set"}, {8, "Room Set"}, {16, "Power Set"}, {24, "Electronic Set"}, {25, "TR-808 Set"},
           {32, "Jazz Set"}, {40, "Brush Set"}, {48, "Orchestra Set"}, {56, "SFX Set"}})
    gs.patches.push_back({0, 0, prog, std::string(name), "Drum Set", {}, true});
  gs.drumNotes = gmDrums();
  out.push_back(gs);

  // Yamaha XG: CC0 = 0 for normal voices (CC32 picks the variation), 127 for drum kits.
  InstrumentProfile xg;
  xg.id = kProfileXg;
  xg.name = "Yamaha XG";
  xg.bank = InstrumentProfile::Bank::MsbLsb;
  xg.patches = gmPatches(0, 0);
  for (auto [prog, name] : std::initializer_list<std::pair<int, std::string_view>>{
           {0, "Standard Kit"}, {1, "Standard Kit 2"}, {8, "Room Kit"}, {16, "Rock Kit"}, {24, "Electro Kit"},
           {25, "Analog Kit"}, {32, "Jazz Kit"}, {40, "Brush Kit"}, {48, "Classic Kit"}})
    xg.patches.push_back({127, 0, prog, std::string(name), "Drum Kit", {}, true});
  xg.drumNotes = gmDrums();
  out.push_back(xg);

  // Most analog gear plays notes and nothing else.
  InstrumentProfile analog;
  analog.id = kProfileAnalog;
  analog.name = "Analog (notes only)";
  analog.volumeCc = analog.panCc = analog.programChange = false;
  analog.bank = InstrumentProfile::Bank::None;
  out.push_back(analog);

  for (const auto& f : detail::embeddedProfiles()) {
    const std::string_view text(reinterpret_cast<const char*>(f.data), f.size);
    if (auto p = profileFromJson(text)) out.push_back(std::move(*p));  // a test checks they all load
  }

  return out;
}

}  // namespace

const std::vector<InstrumentProfile>& builtinProfiles() {
  static const auto profiles = makeBuiltins();
  return profiles;
}

const InstrumentProfile* profileForPort(const std::vector<InstrumentProfile>& imported, std::string_view portName) {
  for (const auto* list : {&imported, &builtinProfiles()})
    for (const auto& p : *list)
      if (std::ranges::contains(p.ports, portName)) return &p;
  return nullptr;
}

}  // namespace tormix::midi
