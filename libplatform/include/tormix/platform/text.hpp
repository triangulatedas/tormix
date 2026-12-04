#pragma once
// Small ASCII text helpers (names, ids, matching).

#include <string>
#include <string_view>

namespace tormix::platform {

// ASCII lower case; other bytes (UTF-8) are kept.
[[nodiscard]] std::string lower(std::string_view s);

// Without leading and trailing whitespace (space, tab, CR, LF, FF, VT).
[[nodiscard]] std::string_view trim(std::string_view s);

// Whether `text` contains `part`, ignoring ASCII case. An empty `part` is contained.
[[nodiscard]] bool containsNoCase(std::string_view text, std::string_view part);

// Whether `a` and `b` are equal, ignoring ASCII case.
[[nodiscard]] bool equalsNoCase(std::string_view a, std::string_view b);

// An id made from a name: ASCII letters and digits lower-cased, every other byte '-'
// ("MIDI Port 1" -> "midi-port-1").
[[nodiscard]] std::string slug(std::string_view name);

// `name` usable as a file name on every system: / \ : * ? " < > | become '-', trailing
// spaces and dots go (Windows drops them); `fallback` when nothing is left.
[[nodiscard]] std::string safeFileName(std::string name, std::string_view fallback = "Track");

// The local time now, as strftime() writes it with `format` ("%Y-%m-%d %H:%M").
[[nodiscard]] std::string localTime(const char* format);

}  // namespace tormix::platform
