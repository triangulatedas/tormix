#include "tormix/midi/cubase.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>

namespace tormix::midi {

namespace {

std::string decodeEntities(std::string s) {
  static const std::pair<std::string_view, std::string_view> kEntities[] = {
      {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"}};
  for (auto [from, to] : kEntities)
    for (auto pos = s.find(from); pos != std::string::npos; pos = s.find(from, pos + to.size()))
      s.replace(pos, from.size(), to);
  return s;
}

std::string encodeEntities(std::string_view s) {
  std::string out;
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out += c;
    }
  }
  return out;
}

std::string trim(std::string s) {
  const auto a = s.find_first_not_of(" \t");
  if (a == std::string::npos) return {};
  return s.substr(a, s.find_last_not_of(" \t") - a + 1);
}

// "Cubase 15" -> 15, for sorting newest first.
int versionOf(const std::string& app) {
  int v = 0;
  const auto space = app.find_last_of(' ');
  if (space != std::string::npos) std::from_chars(app.data() + space + 1, app.data() + app.size(), v);
  return v;
}

}  // namespace

std::vector<CubaseSetup> findCubaseSetups() {
  std::vector<std::filesystem::path> roots;
#if defined(_WIN32)
  if (const char* appData = std::getenv("APPDATA")) roots.push_back(std::filesystem::path(appData) / "Steinberg");
#elif defined(__APPLE__)
  if (const char* home = std::getenv("HOME")) roots.push_back(std::filesystem::path(home) / "Library" / "Preferences");
#endif
  std::vector<CubaseSetup> out;
  std::error_code ec;
  for (const auto& root : roots) {
    for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
      std::string name = entry.path().filename().string();
      if (!name.starts_with("Cubase ") && !name.starts_with("Nuendo ")) continue;
      const auto file = entry.path() / "Port Setup.xml";
      if (!std::filesystem::exists(file, ec)) continue;
      if (name.ends_with("_64")) name.resize(name.size() - 3);  // Windows: "Cubase 13_64"
      out.push_back({name, file});
    }
  }
  std::ranges::sort(out, [](const CubaseSetup& a, const CubaseSetup& b) {
    return versionOf(a.app) != versionOf(b.app) ? versionOf(a.app) > versionOf(b.app) : a.app < b.app;
  });
  return out;
}

std::vector<CubasePortName> parseCubasePortSetup(std::string_view xml) {
  // A tiny reader for this one file: <item> blocks of <string|int name="..." value="..."/>.
  std::vector<CubasePortName> out;
  static const std::regex kField(R"re(<(?:string|int)\s+name="([^"]*)"\s+value="([^"]*)")re");
  std::size_t pos = 0;
  while ((pos = xml.find("<item>", pos)) != std::string_view::npos) {
    const auto end = xml.find("</item>", pos);
    if (end == std::string_view::npos) break;
    const std::string block(xml.substr(pos, end - pos));
    pos = end;
    std::map<std::string, std::string> f;
    for (std::sregex_iterator it(block.begin(), block.end(), kField), last; it != last; ++it)
      f[(*it)[1].str()] = decodeEntities((*it)[2].str());
    // ID: "I|MIDI System|837604492" (in) or "O|MIDI System|-1932135858" (out). Cubase 14
    // writes some MIDI ports with only ID and UserName (no Type or SysName).
    const auto& id = f["ID"];
    if (f["Type"] != "midi" && id.find("|MIDI System|") == std::string::npos) continue;
    const auto bar = id.find_last_of('|');
    if (id.size() < 3 || (id[0] != 'I' && id[0] != 'O') || bar == std::string::npos) continue;
    CubasePortName n;
    n.direction = id[0] == 'I' ? Direction::In : Direction::Out;
    if (std::from_chars(id.data() + bar + 1, id.data() + id.size(), n.uniqueId).ec != std::errc{}) continue;
    n.systemName = trim(f["SysName"]);
    n.userName = trim(f["UserName"]);
    n.hidden = f["Hidden"] == "1";
    out.push_back(std::move(n));
  }
  return out;
}

std::expected<std::vector<CubasePortName>, std::string> loadCubasePortSetup(const std::filesystem::path& file) {
  std::ifstream in(file);
  if (!in) return std::unexpected(std::format("cannot read {}", file.string()));
  std::stringstream ss;
  ss << in.rdbuf();
  return parseCubasePortSetup(ss.str());
}

CubaseExport exportCubaseNames(std::string_view xml, const Rig& rig, const std::vector<PortInfo>& inputs,
                               const std::vector<PortInfo>& outputs) {
  CubaseExport ex;
  ex.xml.reserve(xml.size() + 256);
  std::set<std::pair<Direction, std::int64_t>> listed;  // MIDI ports Cubase knows
  static const std::regex kId(R"re(<string\s+name="ID"\s+value="([IO])\|MIDI System\|(-?\d+)")re");
  static const std::regex kUser(R"re(<string\s+name="UserName"\s+value="[^"]*")re");
  static const std::regex kSys(R"re(<string\s+name="SysName"[^>]*/>)re");
  std::size_t pos = 0;
  while (true) {
    const auto start = xml.find("<item>", pos);
    const auto end = start == std::string_view::npos ? start : xml.find("</item>", start);
    if (end == std::string_view::npos) {
      ex.xml.append(xml.substr(pos));
      break;
    }
    ex.xml.append(xml.substr(pos, start - pos));
    std::string block(xml.substr(start, end - start));
    pos = end;
    std::smatch id;
    if (std::regex_search(block, id, kId)) {
      const auto dir = id[1].str() == "I" ? Direction::In : Direction::Out;
      std::int64_t uid = 0;
      const auto num = id[2].str();
      std::from_chars(num.data(), num.data() + num.size(), uid);
      listed.insert({dir, uid});
      const auto& list = dir == Direction::In ? inputs : outputs;
      const auto it = std::ranges::find(list, uid, &PortInfo::uniqueId);
      const auto name = it == list.end() ? std::string{} : rig.portName(dir, it->ref);
      if (!name.empty()) {
        const std::string attr = std::format(R"(<string name="UserName" value="{}")", encodeEntities(name));
        std::smatch user;
        if (std::regex_search(block, user, kUser)) {
          if (user.str() != attr) {
            block.replace(static_cast<std::size_t>(user.position()), static_cast<std::size_t>(user.length()), attr);
            ++ex.changed;
          }
        } else if (std::smatch sys; std::regex_search(block, sys, kSys)) {
          block.insert(static_cast<std::size_t>(sys.position() + sys.length()), attr + R"( wide="true"/>)");
          ++ex.changed;
        }
      }
    }
    ex.xml += block;
  }
  // Named ports that Cubase hasn't seen yet.
  for (auto [dir, list] : {std::pair{Direction::In, &inputs}, std::pair{Direction::Out, &outputs}})
    for (const auto& p : *list) {
      const auto name = rig.portName(dir, p.ref);
      if (!name.empty() && p.uniqueId != 0 && !listed.contains({dir, p.uniqueId}))
        ex.unknown.push_back(std::format("{} ({}, {})", name, p.ref.name, dir == Direction::In ? "in" : "out"));
    }
  return ex;
}

std::expected<void, std::string> writeCubasePortSetup(const std::filesystem::path& file, std::string_view xml) {
  std::error_code ec;
  auto backup = file;
  backup += ".tormix-backup";
  std::filesystem::copy_file(file, backup, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) return std::unexpected(std::format("cannot back up {}: {}", file.string(), ec.message()));
  auto temp = file;
  temp += ".tormix-new";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) return std::unexpected(std::format("cannot write {}", temp.string()));
    out.write(xml.data(), static_cast<std::streamsize>(xml.size()));
    if (!out) return std::unexpected(std::format("cannot write {}", temp.string()));
  }
  std::filesystem::rename(temp, file, ec);
  if (ec) return std::unexpected(std::format("cannot replace {}: {}", file.string(), ec.message()));
  return {};
}

int importCubaseNames(Rig& rig, const std::vector<CubasePortName>& names, const std::vector<PortInfo>& inputs,
                      const std::vector<PortInfo>& outputs, bool replace) {
  auto namedInCubase = [&](Direction d, std::int64_t id) {
    return std::ranges::any_of(names, [&](const CubasePortName& n) {
      return n.direction == d && n.uniqueId == id && !n.userName.empty();
    });
  };
  auto find = [&](const CubasePortName& n) -> const PortInfo* {
    const auto& list = n.direction == Direction::In ? inputs : outputs;
    if (auto it = std::ranges::find(list, n.uniqueId, &PortInfo::uniqueId); it != list.end()) return &*it;
    // Fallback by system name: one port only (never guess between twins), unnamed in Cubase.
    const PortInfo* only = nullptr;
    for (const auto& p : list)
      if (p.ref.name == n.systemName) {
        if (only) return nullptr;
        only = &p;
      }
    if (!only || namedInCubase(n.direction, only->uniqueId)) return nullptr;
    return only;
  };
  int count = 0;
  for (const auto& n : names) {
    if (n.userName.empty() || n.uniqueId == 0) continue;
    const auto* port = find(n);
    if (!port) continue;  // not connected now
    if (n.userName == port->ref.name) continue;  // Cubase shows the system name; nothing to add
    const auto current = rig.portName(n.direction, port->ref);
    if (current == n.userName || (!current.empty() && !replace)) continue;
    rig.setPortName(n.direction, port->ref, n.userName);
    ++count;
  }
  return count;
}

}  // namespace tormix::midi
