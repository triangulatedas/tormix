#pragma once
// Small ASCII text helpers (names, ids, matching).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tormix::platform {

// ASCII lower case; other bytes (UTF-8) are kept.
[[nodiscard]] std::string lower(std::string_view s);

// Without leading and trailing whitespace (space, tab, CR, LF, FF, VT).
[[nodiscard]] std::string_view trim(std::string_view s);

// Runs of spaces as one, none at either end: devices pad their names ("ADAT  13").
[[nodiscard]] std::string collapseSpaces(std::string_view s);

// The first number in a label ("USB 3/4" -> 3); 0 when there is none.
[[nodiscard]] int firstNumber(std::string_view label);

// The number an id ends with ("route.adat.10" -> 10), for ordering; 0 when there is none.
[[nodiscard]] int trailingNumber(std::string_view id);

// Whether `text` contains `part`, ignoring ASCII case. An empty `part` is contained.
[[nodiscard]] bool containsNoCase(std::string_view text, std::string_view part);

// All of `text` as a number in `base` (2..36): digits only, no sign, prefix or spaces;
// nullopt otherwise ("" and "12x" included) and when it doesn't fit.
[[nodiscard]] std::optional<unsigned long> parseUnsigned(std::string_view text, int base = 10);

// Whether `a` and `b` are equal, ignoring ASCII case.
[[nodiscard]] bool equalsNoCase(std::string_view a, std::string_view b);

// An id made from a name: ASCII letters and digits lower-cased, every other byte '-'
// ("MIDI Port 1" -> "midi-port-1").
[[nodiscard]] std::string slug(std::string_view name);

// `name` usable as a file name on every system: / \ : * ? " < > | become '-', trailing
// spaces and dots go (Windows drops them); `fallback` when nothing is left.
[[nodiscard]] std::string safeFileName(std::string name, std::string_view fallback = "Track");

// Appends the character `codePoint` as UTF-8. False, and nothing appended, for one that isn't a
// character (0, a surrogate, past U+10FFFF).
bool appendUtf8(std::string& out, std::uint32_t codePoint);

// XML text with its entities (&amp; &lt; &gt; &quot; &apos; and numeric references) as the
// characters they stand for; anything else after an '&' is left as it is.
[[nodiscard]] std::string decodeXml(std::string_view s);

// The local time now, as strftime() writes it with `format` ("%Y-%m-%d %H:%M").
[[nodiscard]] std::string localTime(const char* format);

}  // namespace tormix::platform
