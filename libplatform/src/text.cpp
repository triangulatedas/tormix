#include "tormix/platform/text.hpp"

#include <algorithm>
#include <charconv>
#include <ctime>

namespace tormix::platform {

namespace {
char lowerChar(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }
}  // namespace

std::string lower(std::string_view s) {
  std::string out(s);
  std::ranges::transform(out, out.begin(), lowerChar);
  return out;
}

std::string_view trim(std::string_view s) {
  while (!s.empty() && space(s.front())) s.remove_prefix(1);
  while (!s.empty() && space(s.back())) s.remove_suffix(1);
  return s;
}

std::string collapseSpaces(std::string_view s) {
  std::string out;
  for (const char c : s) {
    if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
    out.push_back(c);
  }
  if (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

int firstNumber(std::string_view label) {
  int n = 0;
  if (const auto at = label.find_first_of("0123456789"); at != std::string_view::npos)
    std::from_chars(label.data() + at, label.data() + label.size(), n);
  return n;
}

int trailingNumber(std::string_view id) {
  int n = 0;
  if (const auto dot = id.find_last_of('.'); dot != std::string_view::npos)
    std::from_chars(id.data() + dot + 1, id.data() + id.size(), n);
  return n;
}

bool containsNoCase(std::string_view text, std::string_view part) {
  if (part.empty()) return true;
  return !std::ranges::search(text, part, [](char a, char b) { return lowerChar(a) == lowerChar(b); }).empty();
}

std::optional<unsigned long> parseUnsigned(std::string_view text, int base) {
  unsigned long value = 0;
  const auto* end = text.data() + text.size();
  const auto [at, ec] = std::from_chars(text.data(), end, value, base);
  if (text.empty() || ec != std::errc{} || at != end) return std::nullopt;
  return value;
}

bool equalsNoCase(std::string_view a, std::string_view b) {
  return std::ranges::equal(a, b, [](char x, char y) { return lowerChar(x) == lowerChar(y); });
}

std::string slug(std::string_view name) {
  std::string out;
  out.reserve(name.size());
  for (const char c : name) {
    const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    out += alnum ? lowerChar(c) : '-';
  }
  return out;
}

std::string safeFileName(std::string name, std::string_view fallback) {
  for (auto& c : name)
    if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c = '-';
  while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
  return name.empty() ? std::string(fallback) : name;
}

bool appendUtf8(std::string& out, std::uint32_t codePoint) {
  if (codePoint == 0 || (codePoint >= 0xD800 && codePoint <= 0xDFFF) || codePoint > 0x10FFFF) return false;
  const auto tail = [&](int shift) { out += static_cast<char>(0x80 | ((codePoint >> shift) & 0x3F)); };
  if (codePoint < 0x80) {
    out += static_cast<char>(codePoint);
  } else if (codePoint < 0x800) {
    out += static_cast<char>(0xC0 | (codePoint >> 6));
    tail(0);
  } else if (codePoint < 0x10000) {
    out += static_cast<char>(0xE0 | (codePoint >> 12));
    tail(6);
    tail(0);
  } else {
    out += static_cast<char>(0xF0 | (codePoint >> 18));
    tail(12);
    tail(6);
    tail(0);
  }
  return true;
}

std::string decodeXml(std::string_view s) {
  // The character of an entity's name ("amp", "#228", "#xE4"); 0 when it isn't one.
  const auto character = [](std::string_view name) -> std::uint32_t {
    if (name == "amp") return '&';
    if (name == "lt") return '<';
    if (name == "gt") return '>';
    if (name == "quot") return '"';
    if (name == "apos") return '\'';
    if (!name.starts_with('#')) return 0;
    const bool hex = name.starts_with("#x") || name.starts_with("#X");
    const auto code = parseUnsigned(name.substr(hex ? 2 : 1), hex ? 16 : 10);
    return code && *code <= 0x10FFFF ? static_cast<std::uint32_t>(*code) : 0;
  };
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const auto end = s[i] == '&' ? s.find(';', i) : std::string_view::npos;
    if (end != std::string_view::npos && appendUtf8(out, character(s.substr(i + 1, end - i - 1)))) i = end;
    else out += s[i];
  }
  return out;
}

std::string localTime(const char* format) {
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &now);
#else
  localtime_r(&now, &tm);
#endif
  char buf[64];
  return std::strftime(buf, sizeof buf, format, &tm) ? std::string(buf) : std::string();
}

}  // namespace tormix::platform
