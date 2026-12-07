#pragma once
// What a .vstpreset says about itself, read from the file alone (no plug-in loaded):
//  - its tags (the "Info" chunk, as Cubase's MediaBay writes them: category, instrument,
//    character, style), for searching and filtering presets;
//  - the names of the sounds in a plug-in's saved state, for plug-ins that keep them there in
//    a form we know: D16 Group's (one sound: "<ParametersState><Preset name=...>"), HALion
//    Sonic's (a program per slot: its zlib-packed state lists each slot's program file).
// A host can't otherwise know a sound picked in a plug-in's own window (Cubase can't either).

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace tormix::audio {

struct PresetInfo {
  std::string category;   // "Piano" (MusicalCategory); "" = none
  std::string instrument; // "A. Piano" (the part after "|" of MusicalInstrument, else all of it)
  std::string character;  // "Acoustic" (MusicalCharacter; several joined by ", ")
  std::string style;      // "Pop" (MusicalStyle)
  [[nodiscard]] bool empty() const { return category.empty() && instrument.empty() && character.empty() && style.empty(); }
};

// The tags in a .vstpreset's bytes; empty when it has none (or isn't one).
PresetInfo presetInfo(std::span<const std::uint8_t> file);
PresetInfo presetInfo(const std::filesystem::path& file);

// The name of the sound a plug-in's saved state (a .vstpreset's bytes) holds, when the
// plug-in writes it in a form we know; "" otherwise. A trailing " *" marks a sound edited
// since it was loaded (D16 writes it as a leading "*").
std::string stateSoundName(std::span<const std::uint8_t> file);
std::string stateSoundName(const std::filesystem::path& file);

// The sounds a plug-in's saved state holds: one for the whole plug-in (D16), or one per slot
// (HALion Sonic: slots 1-16, "" = empty or not from a program file).
struct StateSounds {
  std::string whole;
  std::vector<std::string> slots;
  // The sound a MIDI channel (1-16) plays: the whole plug-in's, else its slot's (HALion's
  // slot N listens on channel N unless changed in HALion).
  [[nodiscard]] std::string forChannel(int channel) const {
    if (!whole.empty()) return whole;
    const auto i = static_cast<std::size_t>(channel - 1);
    return channel >= 1 && i < slots.size() ? slots[i] : std::string{};
  }
  [[nodiscard]] bool empty() const;
};
StateSounds stateSounds(std::span<const std::uint8_t> file);
StateSounds stateSounds(const std::filesystem::path& file);

}  // namespace tormix::audio
