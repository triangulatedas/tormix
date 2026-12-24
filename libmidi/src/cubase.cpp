#include "tormix/midi/cubase.hpp"
#include "xml.hpp"
#include "tormix/platform/paths.hpp"
#include "tormix/platform/text.hpp"
#include "tormix/platform/files.hpp"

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

std::string trim(std::string_view s) { return std::string(platform::trim(s)); }  // owned: callers keep it

// Cubase on Windows: "I|Windows MIDI|<system name>".
constexpr std::string_view kWindowsMidi = "|Windows MIDI|";

// The name Cubase knows a port by: on Windows WinMM's, which Tormix may show differently.
const std::string& systemName(const PortInfo& p) { return p.systemName.empty() ? p.ref.name : p.systemName; }

// The one port in `list` called `name`; null when none or twins.
const PortInfo* onlyNamed(const std::vector<PortInfo>& list, std::string_view name, bool bySystemName = false) {
  const PortInfo* only = nullptr;
  for (const auto& p : list)
    if ((bySystemName ? systemName(p) : p.ref.name) == name) {
      if (only) return nullptr;
      only = &p;
    }
  return only;
}

}  // namespace

int cubaseVersion(std::string_view app) {
  int v = 0;
  const auto space = app.find_last_of(' ');
  if (space != std::string_view::npos) std::from_chars(app.data() + space + 1, app.data() + app.size(), v);  // stops at the '.'
  return v;
}

std::vector<CubaseSetup> cubasePrefFolders() {
  std::filesystem::path root;
#if defined(_WIN32)
  if (const auto appData = platform::appDataDir(); !appData.empty()) root = appData / "Steinberg";
#elif defined(__APPLE__)
  if (const auto home = platform::homeDir(); !home.empty()) root = home / "Library" / "Preferences";
#endif
  std::vector<CubaseSetup> out;
  std::error_code ec;
  if (root.empty()) return out;
  for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
    std::string name = entry.path().filename().string();
    if (!name.starts_with("Cubase ") && !name.starts_with("Nuendo ")) continue;
    if (name.ends_with("_64")) name.resize(name.size() - 3);  // Windows: "Cubase 13_64"
    out.push_back({name, entry.path()});
  }
  return out;
}

std::vector<CubaseSetup> findCubaseSetups() {
  std::vector<CubaseSetup> out;
  std::error_code ec;
  for (auto& [app, folder] : cubasePrefFolders())
    if (auto file = folder / "Port Setup.xml"; std::filesystem::exists(file, ec)) out.push_back({app, std::move(file)});
  std::ranges::sort(out, [](const CubaseSetup& a, const CubaseSetup& b) {
    return cubaseVersion(a.app) != cubaseVersion(b.app) ? cubaseVersion(a.app) > cubaseVersion(b.app) : a.app < b.app;
  });
  return out;
}

namespace {
// Every <item> under `n`, depth first.
void items(const xml::Node& n, std::vector<const xml::Node*>& out) {
  for (const auto& k : n.kids) {
    if (k.name == "item") out.push_back(&k);
    else items(k, out);
  }
}
// Its <string|int name=".." value=".."/> fields, at any depth (the first of each name wins).
void fields(const xml::Node& n, std::map<std::string, std::string>& f) {
  for (const auto& k : n.kids) {
    if (k.name == "string" || k.name == "int") f.try_emplace(k.get("name"), k.get("value"));
    fields(k, f);
  }
}
}  // namespace

std::vector<CubasePortName> parseCubasePortSetup(std::string_view text) {
  // <item> blocks of <string|int name="..." value="..."/>.
  std::vector<CubasePortName> out;
  const auto doc = xml::parse(text);
  if (!doc) return out;
  std::vector<const xml::Node*> found;
  items(*doc, found);
  for (const auto* item : found) {
    std::map<std::string, std::string> f;
    fields(*item, f);
    // ID: "I|MIDI System|837604492" (in) or "O|MIDI System|-1932135858" (out). Cubase 14
    // writes some MIDI ports with only ID and UserName (no Type or SysName). Windows:
    // "I|Windows MIDI|INTEGRA-7", the port's system name, often with nothing else.
    const auto& id = f["ID"];
    const bool win = id.find(kWindowsMidi) == 1;
    if (f["Type"] != "midi" && id.find("|MIDI System|") == std::string::npos && !win) continue;
    const auto bar = id.find_last_of('|');
    if (id.size() < 3 || (id[0] != 'I' && id[0] != 'O') || bar == std::string::npos) continue;
    CubasePortName n;
    n.direction = id[0] == 'I' ? Direction::In : Direction::Out;
    n.systemName = trim(f["SysName"]);
    if (win) {
      n.byName = true;
      n.systemName = trim(std::string_view(id).substr(1 + kWindowsMidi.size()));
      if (n.systemName.empty()) continue;
    } else if (std::from_chars(id.data() + bar + 1, id.data() + id.size(), n.uniqueId).ec != std::errc{}) {
      continue;
    }
    n.userName = trim(f["UserName"]);
    n.hidden = f["Hidden"] == "1";
    out.push_back(std::move(n));
  }
  return out;
}

std::expected<std::vector<CubasePortName>, std::string> loadCubasePortSetup(const std::filesystem::path& file) {
  const auto text = platform::readFile(file);
  if (!text) return std::unexpected(text.error());
  return parseCubasePortSetup(*text);
}

CubaseExport exportCubaseNames(std::string_view xml, const Rig& rig, const std::vector<PortInfo>& inputs,
                               const std::vector<PortInfo>& outputs) {
  CubaseExport ex;
  ex.xml.reserve(xml.size() + 256);
  std::set<std::pair<Direction, std::int64_t>> listed;   // MIDI ports Cubase knows
  std::set<std::pair<Direction, std::string>> listedWin;  // the same, Windows (by name)
  static const std::regex kId(R"re(<string\s+name="ID"\s+value="([IO])\|MIDI System\|(-?\d+)")re");
  static const std::regex kWinId(R"re(<string\s+name="ID"\s+value="([IO])\|Windows MIDI\|([^"]*)"\s*/>)re");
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
    const bool mac = std::regex_search(block, id, kId);
    if (mac || std::regex_search(block, id, kWinId)) {
      const auto dir = id[1].str() == "I" ? Direction::In : Direction::Out;
      const auto& list = dir == Direction::In ? inputs : outputs;
      const PortInfo* port = nullptr;
      if (mac) {
        std::int64_t uid = 0;
        const auto num = id[2].str();
        std::from_chars(num.data(), num.data() + num.size(), uid);
        listed.insert({dir, uid});
        const auto it = std::ranges::find(list, uid, &PortInfo::uniqueId);
        port = it == list.end() ? nullptr : &*it;
      } else {
        auto sys = trim(platform::decodeXml(id[2].str()));
        port = onlyNamed(list, sys, true);
        listedWin.insert({dir, std::move(sys)});
      }
      const auto name = port ? rig.portName(dir, port->ref) : std::string{};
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
        } else if (!mac) {  // Windows: often only the ID
          block.insert(static_cast<std::size_t>(id.position() + id.length()), attr + R"( wide="true"/>)");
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
      // Without an id, only a Windows file (one with Windows ports) can say Cubase hasn't seen it.
      const bool unseen = p.uniqueId != 0 ? !listed.contains({dir, p.uniqueId})
                                          : !listedWin.empty() && !listedWin.contains({dir, systemName(p)});
      if (!name.empty() && unseen)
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
  return platform::writeFileAtomic(file, xml);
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
    if (n.byName) return onlyNamed(list, n.systemName, true);  // Windows: never guess between twins
    if (auto it = std::ranges::find(list, n.uniqueId, &PortInfo::uniqueId); it != list.end()) return &*it;
    // Fallback by system name: one port only (never guess between twins), unnamed in Cubase.
    const PortInfo* only = onlyNamed(list, n.systemName);
    if (!only || namedInCubase(n.direction, only->uniqueId)) return nullptr;
    return only;
  };
  int count = 0;
  for (const auto& n : names) {
    if (n.userName.empty() || (n.uniqueId == 0 && !n.byName)) continue;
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
