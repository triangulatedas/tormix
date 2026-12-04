#pragma once
// Pieces the MIDI view's drawing shares (the MIDI page, the track panel, Settings > MIDI):
// its colours, the settings panel's cards and rows, the channel picker, and how a track's
// input, patch, transpose and velocity curve read as text.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "tormix/midi/engine.hpp"
#include "tormix/midi/rig.hpp"
#include "ui_common.hpp"
#include "widgets.hpp"

namespace tormix::desktop::midiui {

inline constexpr ImU32 kTrackFallback = theme::kTrackDefault;
inline constexpr ImU32 kLightOn = theme::kLightOn;
inline constexpr ImU32 kLightOff = theme::kLightOff;
inline constexpr float kCardPad = theme::kSpaceCard;

// A small round activity light at the cursor, `size` px wide.
void light(bool on, float size, const char* tip);

// Channel picker: `zero` is the label for 0 ("Any" for in, "Same" for out).
bool channelCombo(const char* id, int* ch, float width, const char* zero, const char* zeroTip);

[[nodiscard]] bool connected(const midi::PortRef& p, const std::vector<midi::PortInfo>& list);
[[nodiscard]] std::string sourceLabel(const midi::Rig& rig, const midi::Source& s);
// "Roland INTEGRA-7" -> "INTEGRA-7" where space is short (the maker is in the tooltip).
[[nodiscard]] std::string shortName(const midi::InstrumentProfile& p);
// The track's patch in its instrument's list (nullptr: none chosen, or not in the list).
[[nodiscard]] const midi::Patch* currentPatch(const midi::InstrumentProfile* profile, const midi::Track& t);
[[nodiscard]] std::string patchText(const midi::InstrumentProfile* profile, const midi::Track& t);
[[nodiscard]] std::string transposeText(int st);
// A velocity curve (-100 hard .. +100 soft) as text; `gap` between the word and the amount.
[[nodiscard]] std::string curveText(int c, std::string_view gap = " ");
// A track's MIDI pan (0..127, centre 64; < 0 = not sent) as a knob shows it.
[[nodiscard]] std::string midiPanText(int pan);

// A section of the settings panel: a rounded card whose header (title on the left, a
// one-line summary on the right) folds it, so a folded card still says what is set.
class Card {
 public:
  // width: fixed by the caller, so a scrollbar appearing doesn't reflow the panel.
  // icon: drawn in the logo's colours before the title; warn: the summary says something is
  // wrong (shown in the warning colour).
  Card(const char* id, const char* title, const std::string& summary, float width, bool defaultOpen = true,
       std::optional<ui::Icon> icon = std::nullopt, bool warn = false);
  ~Card();
  Card(const Card&) = delete;
  Card& operator=(const Card&) = delete;
  [[nodiscard]] bool open() const { return open_; }
  [[nodiscard]] float width() const { return w_ - 2 * kCardPad; }

 private:
  ImDrawList* dl_;
  ImVec2 start_;
  float w_;
  bool open_ = true, hot_ = false;
  float headerH_ = 0.0f;
};

// A row: a dim label on the left, then the control fills the rest. Returns its width.
float row(const char* label, float w);

}  // namespace tormix::desktop::midiui
