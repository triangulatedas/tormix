#include "tormix/audio/preset_info.hpp"

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <array>
#include <optional>
#include <ranges>
#include <vector>

#include <zlib.h>
#include <string_view>

#include "tormix/platform/files.hpp"

namespace tormix::audio {

namespace {

std::int64_t le64(std::span<const std::uint8_t> b, std::size_t at) {
  std::uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | b[at + static_cast<std::size_t>(i)];
  return static_cast<std::int64_t>(v);
}

std::int32_t le32(std::span<const std::uint8_t> b, std::size_t at) {
  std::uint32_t v = 0;
  for (int i = 3; i >= 0; --i) v = (v << 8) | b[at + static_cast<std::size_t>(i)];
  return static_cast<std::int32_t>(v);
}

std::string_view text(std::span<const std::uint8_t> b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }

// A chunk of a .vstpreset ("Comp", "Cont", "Info"): header "VST3", version, class ID (32),
// the chunk list's offset; the list: "List", count, then id (4), offset (8), size (8) each.
std::optional<std::span<const std::uint8_t>> chunk(std::span<const std::uint8_t> f, std::string_view id) {
  if (f.size() < 48 || text(f.first(4)) != "VST3") return std::nullopt;
  const auto list = le64(f, 40);
  if (list < 48 || static_cast<std::uint64_t>(list) + 8 > f.size()) return std::nullopt;
  const auto at = static_cast<std::size_t>(list);
  if (text(f.subspan(at, 4)) != "List") return std::nullopt;
  const auto count = le32(f, at + 4);
  for (std::int32_t i = 0; i < count && i < 64; ++i) {
    const std::size_t e = at + 8 + static_cast<std::size_t>(i) * 20;
    if (e + 20 > f.size()) break;
    if (text(f.subspan(e, 4)) != id) continue;
    const auto off = le64(f, e + 4), size = le64(f, e + 12);
    if (off < 0 || size < 0 || static_cast<std::uint64_t>(off) + static_cast<std::uint64_t>(size) > f.size()) return std::nullopt;
    return f.subspan(static_cast<std::size_t>(off), static_cast<std::size_t>(size));
  }
  return std::nullopt;
}

// &amp; &lt; &gt; &quot; &apos; and numeric references (to UTF-8).
std::string unescape(std::string_view s) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '&') {
      out += s[i];
      continue;
    }
    const auto semi = s.find(';', i);
    if (semi == std::string_view::npos || semi - i > 10) {
      out += s[i];
      continue;
    }
    const auto ent = s.substr(i + 1, semi - i - 1);
    std::uint32_t cp = 0;
    if (ent == "amp") cp = '&';
    else if (ent == "lt") cp = '<';
    else if (ent == "gt") cp = '>';
    else if (ent == "quot") cp = '"';
    else if (ent == "apos") cp = '\'';
    else if (!ent.empty() && ent[0] == '#') {
      const bool hex = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X');
      for (const char c : ent.substr(hex ? 2 : 1)) {
        const int d = c >= '0' && c <= '9' ? c - '0' : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10 : hex && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) {
          cp = 0;
          break;
        }
        cp = cp * (hex ? 16 : 10) + static_cast<std::uint32_t>(d);
        if (cp > 0x10FFFF) break;
      }
    }
    if (cp == 0 || cp > 0x10FFFF) {
      out += s[i];
      continue;
    }
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) out += static_cast<char>(0xC0 | (cp >> 6)), out += static_cast<char>(0x80 | (cp & 0x3F));
    else if (cp < 0x10000)
      out += static_cast<char>(0xE0 | (cp >> 12)), out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)), out += static_cast<char>(0x80 | (cp & 0x3F));
    else
      out += static_cast<char>(0xF0 | (cp >> 18)), out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)),
          out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)), out += static_cast<char>(0x80 | (cp & 0x3F));
    i = semi;
  }
  return out;
}

// The value of `attr="..."` in the tag starting at `from`.
std::string attribute(std::string_view xml, std::size_t from, std::string_view attr) {
  const auto end = xml.find('>', from);
  const auto tag = xml.substr(from, end == std::string_view::npos ? std::string_view::npos : end - from);
  const std::string key = std::string(" ") + std::string(attr) + "=\"";
  const auto at = tag.find(key);
  if (at == std::string_view::npos) return {};
  const auto v0 = at + key.size();
  const auto v1 = tag.find('"', v0);
  return v1 == std::string_view::npos ? std::string{} : unescape(tag.substr(v0, v1 - v0));
}

}  // namespace

PresetInfo presetInfo(std::span<const std::uint8_t> file) {
  PresetInfo out;
  const auto info = chunk(file, "Info");
  if (!info) return out;
  const auto xml = text(*info);
  for (std::size_t at = xml.find("<Attribute"); at != std::string_view::npos; at = xml.find("<Attribute", at + 1)) {
    const auto id = attribute(xml, at, "id");
    auto value = attribute(xml, at, "value");
    if (id == "MusicalCategory") out.category = value;
    else if (id == "MusicalInstrument") out.instrument = value.substr(value.find('|') == std::string::npos ? 0 : value.find('|') + 1);
    else if (id == "MusicalCharacter" || id == "MusicalStyle") {
      std::string joined;  // several: "Acoustic|Bright" -> "Acoustic, Bright"
      for (const char c : value) joined += c == '|' ? std::string(", ") : std::string(1, c);
      (id == "MusicalCharacter" ? out.character : out.style) = joined;
    }
  }
  return out;
}

PresetInfo presetInfo(const std::filesystem::path& file) {
  const auto bytes = platform::readFile(file);
  return bytes ? presetInfo(platform::asBytes(*bytes)) : PresetInfo{};
}

std::string stateSoundName(std::span<const std::uint8_t> file) {
  // D16 Group's plug-ins keep their state as XML in the component chunk:
  // <PluginState application="..."><...><ParametersState><Preset name="*Funky Riff 1" ...>
  const auto comp = chunk(file, "Comp");
  const auto xml = text(comp ? *comp : file);
  const auto state = xml.find("<PluginState");
  if (state == std::string_view::npos) return {};
  const auto params = xml.find("<ParametersState>", state);
  if (params == std::string_view::npos) return {};
  const auto preset = xml.find("<Preset", params);
  if (preset == std::string_view::npos || preset > params + 64) return {};
  std::string name = attribute(xml, preset, "name");
  const bool edited = !name.empty() && name.front() == '*';
  if (edited) name.erase(name.begin());
  while (!name.empty() && name.back() == ' ') name.pop_back();
  if (name.empty() || name == "- Init -" || name == "Default") return {};
  return edited ? name + " *" : name;
}

std::string stateSoundName(const std::filesystem::path& file) {
  const auto bytes = platform::readFile(file);
  return bytes ? stateSoundName(platform::asBytes(*bytes)) : std::string{};
}

namespace {

// A zlib stream starting near the front of a chunk (after the plug-in's own small header),
// unpacked; empty when there is none. At most 64 MB.
std::vector<std::uint8_t> unpackZlib(std::span<const std::uint8_t> b) {
  for (std::size_t at = 0; at + 2 < b.size() && at < 64; ++at) {
    if (b[at] != 0x78 || ((b[at] << 8) | b[at + 1]) % 31 != 0) continue;
    z_stream z{};
    if (inflateInit(&z) != Z_OK) return {};
    z.next_in = const_cast<Bytef*>(b.data() + at);
    z.avail_in = static_cast<uInt>(b.size() - at);
    std::vector<std::uint8_t> out;
    std::array<std::uint8_t, 1 << 16> buf{};
    int r = Z_OK;
    while (r == Z_OK && out.size() < (64u << 20)) {
      z.next_out = buf.data();
      z.avail_out = static_cast<uInt>(buf.size());
      r = inflate(&z, Z_NO_FLUSH);
      out.insert(out.end(), buf.data(), buf.data() + (buf.size() - z.avail_out));
    }
    inflateEnd(&z);
    if (r == Z_STREAM_END) return out;
  }
  return {};
}

// A string field of HALion's state: the key ("name\0"), a type (2 bytes), a length (4), then
// the text, its 0 and (after most texts) a UTF-8 byte order mark, all counted in the length.
// Its text, or nullopt when `at` isn't one.
std::optional<std::string_view> field(std::string_view s, std::size_t at, std::string_view key) {
  if (s.compare(at, key.size(), key) != 0 || at + key.size() + 1 + 6 > s.size() || s[at + key.size()] != '\0') return {};
  const std::size_t len_at = at + key.size() + 1 + 2;
  std::uint32_t n = 0;
  for (int i = 3; i >= 0; --i) n = (n << 8) | static_cast<std::uint8_t>(s[len_at + static_cast<std::size_t>(i)]);
  if (n == 0 || n > 4096 || len_at + 4 + n > s.size()) return {};
  auto v = s.substr(len_at + 4, n);  // its 0, then sometimes a UTF-8 byte order mark: counted too
  return v.substr(0, v.find('\0'));
}

// HALion Sonic: its slots ("slots": 16 entries, each named "Slot N", with the program file it
// loaded as "FilePath": "vstsound://.../Program/Big Beast.vstpreset").
std::vector<std::string> halionSlots(std::span<const std::uint8_t> comp) {
  const auto bytes = unpackZlib(comp);
  const std::string_view s = text(bytes);
  const auto list = s.find(std::string_view("\0slots\0", 7));
  if (list == std::string_view::npos) return {};
  std::vector<std::string> slots;
  // Each slot's name field, in order; its FilePath before the next slot's.
  std::vector<std::pair<int, std::size_t>> at;
  for (auto p = s.find("name", list); p != std::string_view::npos; p = s.find("name", p + 4)) {
    const auto v = field(s, p, "name");
    if (!v || !v->starts_with("Slot ")) continue;
    int n = 0;
    for (char c : v->substr(5)) n = (c >= '0' && c <= '9') ? n * 10 + (c - '0') : -1000;
    if (n < 1 || n > 16) continue;
    at.emplace_back(n, p);
    if (n == 16) break;
  }
  if (at.empty()) return {};
  slots.resize(16);
  for (std::size_t i = 0; i < at.size(); ++i) {
    const auto end = i + 1 < at.size() ? at[i + 1].second : std::min(s.size(), at[i].second + 1'000'000);
    for (auto p = s.find("FilePath", at[i].second); p != std::string_view::npos && p < end; p = s.find("FilePath", p + 8)) {
      const auto v = field(s, p, "FilePath");
      if (!v || v->empty()) continue;
      std::string_view name = *v;
      if (const auto slash = name.find_last_of("/\\"); slash != std::string_view::npos) name.remove_prefix(slash + 1);
      if (name.ends_with(".vstpreset")) name.remove_suffix(10);
      slots[static_cast<std::size_t>(at[i].first - 1)] = std::string(name);
      break;
    }
  }
  return slots;
}

}  // namespace

bool StateSounds::empty() const {
  return whole.empty() && std::ranges::all_of(slots, [](const std::string& n) { return n.empty(); });
}

StateSounds stateSounds(std::span<const std::uint8_t> file) {
  StateSounds out;
  out.whole = stateSoundName(file);
  if (!out.whole.empty()) return out;
  if (const auto comp = chunk(file, "Comp")) out.slots = halionSlots(*comp);
  return out;
}

StateSounds stateSounds(const std::filesystem::path& file) {
  const auto bytes = platform::readFile(file);
  return bytes ? stateSounds(platform::asBytes(*bytes)) : StateSounds{};
}

}  // namespace tormix::audio
