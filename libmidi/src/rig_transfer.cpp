#include "tormix/midi/rig_transfer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <format>
#include <set>
#include <sstream>

#include <nlohmann/json.hpp>

#include "tormix/midi/rig_file.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/json.hpp"

namespace tormix::midi {

namespace {

using json = nlohmann::ordered_json;  // the file keeps its fields in order

constexpr std::string_view kBase64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64(std::string_view in) {
  std::string out;
  out.reserve((in.size() + 2) / 3 * 4);
  for (std::size_t i = 0; i < in.size(); i += 3) {
    const auto b = [&](std::size_t k) { return k < in.size() ? static_cast<unsigned char>(in[k]) : 0u; };
    const unsigned v = b(i) << 16 | b(i + 1) << 8 | b(i + 2);
    out += kBase64[v >> 18 & 63];
    out += kBase64[v >> 12 & 63];
    out += i + 1 < in.size() ? kBase64[v >> 6 & 63] : '=';
    out += i + 2 < in.size() ? kBase64[v & 63] : '=';
  }
  return out;
}

std::optional<std::string> unbase64(std::string_view in) {
  std::string out;
  unsigned v = 0;
  int bits = 0;
  for (char c : in) {
    if (c == '=') break;
    const auto at = kBase64.find(c);
    if (at == std::string_view::npos) {
      if (std::isspace(static_cast<unsigned char>(c))) continue;
      return std::nullopt;
    }
    v = v << 6 | static_cast<unsigned>(at);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out += static_cast<char>(v >> bits & 0xFF);
    }
  }
  return out;
}

const char* directionText(Direction d) { return d == Direction::In ? "in" : "out"; }

// A name as words to compare: lower case, '_' as a space, without the words systems add or
// leave out ("Port 3" / "MIDI 3").
std::vector<std::string> words(std::string_view name) {
  std::vector<std::string> out;
  std::string w;
  auto flush = [&] {
    if (!w.empty() && w != "port" && w != "midi") out.push_back(w);
    w.clear();
  };
  for (char c : name) {
    if (c == ' ' || c == '_') flush();
    else w += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  flush();
  return out;
}

// A port's place among its device's ports of one direction (in the system's order): -1 when
// its device isn't known.
int position(const std::vector<PortInfo>& ports, const PortInfo& p) {
  if (p.device.empty()) return -1;
  int n = 0;
  for (const auto& q : ports) {
    if (q.direction != p.direction || q.device != p.device) continue;
    if (q.ref == p.ref) return n;
    ++n;
  }
  return -1;
}

}  // namespace

std::string_view systemName() {
#if defined(__APPLE__)
  return "macOS";
#elif defined(_WIN32)
  return "Windows";
#else
  return "Linux";
#endif
}

RigTransfer makeRigTransfer(Rig rig, const std::filesystem::path& rigFolder, std::vector<PortInfo> inputs,
                            const std::vector<PortInfo>& outputs) {
  RigTransfer t;
  t.exported = std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
  t.system = systemName();
  t.files = rigFiles(rig, rigFolder);
  t.rig = std::move(rig);
  t.ports = std::move(inputs);
  t.ports.insert(t.ports.end(), outputs.begin(), outputs.end());
  return t;
}

std::string rigTransferJson(const RigTransfer& t) {
  json j;
  j["format"] = kRigTransferFormat;
  j["version"] = kRigTransferVersion;
  if (!t.exported.empty()) j["exported"] = t.exported;
  if (!t.system.empty()) j["system"] = t.system;
  j["rig"] = json::parse(rigToJson(t.rig));
  json ports = json::array();
  for (const auto& p : t.ports) {
    json o{{"direction", directionText(p.direction)}, {"name", p.ref.name}};
    if (p.ref.index != 0) o["index"] = p.ref.index;
    if (!p.device.empty()) o["device"] = p.device;
    if (!p.manufacturer.empty()) o["manufacturer"] = p.manufacturer;
    ports.push_back(std::move(o));
  }
  j["ports"] = std::move(ports);
  json files = json::object();
  for (const auto& [path, bytes] : t.files) files[path] = base64(bytes);
  j["files"] = std::move(files);
  json devices = json::array();
  for (const auto& d : t.devices) {
    auto parsed = json::parse(d, nullptr, false);
    if (!parsed.is_discarded()) devices.push_back(std::move(parsed));
  }
  j["devices"] = std::move(devices);
  return platform::jsonText(j) + "\n";
}

std::expected<RigTransfer, std::string> parseRigTransfer(std::string_view text) {
  const auto j = json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return std::unexpected("not a Tormix rig (not JSON)");
  RigTransfer t;
  if (platform::jsonValue(j, "format", std::string{}) != kRigTransferFormat) {
    // A rig.json as it is in the settings folder.
    if (!j.contains("tracks") && !j.contains("groups")) return std::unexpected("not a Tormix rig");
    auto rig = rigFromJson(text);
    if (!rig) return std::unexpected(rig.error());
    t.rig = std::move(*rig);
    t.bare = true;
    return t;
  }
  if (platform::jsonValue(j, "version", 0) > kRigTransferVersion)
    return std::unexpected("made by a newer Tormix: update Tormix to import it");
  const auto rig = j.find("rig");
  if (rig == j.end() || !rig->is_object()) return std::unexpected("the file has no rig");
  auto parsed = rigFromJson(platform::jsonText(*rig));
  if (!parsed) return std::unexpected(parsed.error());
  t.rig = std::move(*parsed);
  t.exported = platform::jsonValue(j, "exported", std::string{});
  t.system = platform::jsonValue(j, "system", std::string{});
  if (const auto ports = j.find("ports"); ports != j.end() && ports->is_array())
    for (const auto& o : *ports) {
      if (!o.is_object()) continue;
      PortInfo p;
      p.direction = platform::jsonValue(o, "direction", std::string{}) == "out" ? Direction::Out : Direction::In;
      p.ref.name = platform::jsonValue(o, "name", std::string{});
      p.ref.index = std::max(0, platform::jsonValue(o, "index", 0));
      p.device = platform::jsonValue(o, "device", std::string{});
      p.manufacturer = platform::jsonValue(o, "manufacturer", std::string{});
      if (!p.ref.name.empty()) t.ports.push_back(std::move(p));
    }
  if (const auto files = j.find("files"); files != j.end() && files->is_object())
    for (const auto& [path, v] : files->items()) {
      if (!v.is_string()) continue;
      auto bytes = unbase64(v.get<std::string>());
      if (!bytes) return std::unexpected(std::format("the file's copy of {} is damaged", path));
      t.files.emplace(path, std::move(*bytes));
    }
  if (const auto devices = j.find("devices"); devices != j.end() && devices->is_array())
    for (const auto& d : *devices)
      if (d.is_object()) t.devices.push_back(platform::jsonText(d));
  return t;
}

std::map<std::string, std::string> rigFiles(const Rig& rig, const std::filesystem::path& rigFolder) {
  std::set<std::string> paths = rig.slotStates();
  for (const auto& si : rig.instruments)
    if (!si.state.empty()) paths.insert(si.state);
  std::error_code ec;
  for (auto it = std::filesystem::directory_iterator(rigFolder / "Instruments", ec);
       !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
    if (it->is_regular_file()) paths.insert("Instruments/" + it->path().filename().string());
  std::map<std::string, std::string> out;
  for (const auto& p : paths)
    if (auto bytes = platform::readFile(rigFolder / p)) out.emplace(p, std::move(*bytes));
  return out;
}

std::expected<void, std::string> writeRigFiles(const std::map<std::string, std::string>& files,
                                               const std::filesystem::path& rigFolder) {
  for (const auto& [rel, bytes] : files) {
    const std::filesystem::path p(rel);
    // Any root, not only is_absolute(): on Windows "/x" isn't absolute, and yet leaves the folder.
    const bool leaves = p.empty() || p.has_root_path() ||
                        std::ranges::any_of(p, [](const std::filesystem::path& part) { return part == ".."; });
    if (leaves) return std::unexpected(std::format("refused \"{}\": outside the settings folder", rel));
  }
  for (const auto& [rel, bytes] : files) {
    const auto file = rigFolder / rel;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    if (auto w = platform::writeFileAtomic(file, bytes); !w) return std::unexpected(w.error());
  }
  return {};
}

void forEachPort(Rig& rig, const std::function<void(Direction, PortRef&)>& f) {
  for (auto& g : rig.groups) {
    std::set<PortRef> members;
    for (auto m : g.members) {
      f(Direction::In, m);
      members.insert(std::move(m));
    }
    g.members = std::move(members);
  }
  auto track = [&](Track& t) {
    if (t.in.kind == Source::Kind::Port) f(Direction::In, t.in.port);
    if (t.out.isPort() && !t.out.port.name.empty()) f(Direction::Out, t.out.port);
  };
  for (auto& t : rig.tracks) track(t);
  for (auto& p : rig.performances)
    for (auto& t : p.tracks) track(t);
  for (auto& n : rig.portNames) f(n.direction, n.port);
  for (auto& pi : rig.portInstruments) f(Direction::Out, pi.port);
  for (auto& pc : rig.portChannels) f(Direction::Out, pc.port);
  for (auto& p : rig.clockOutputs) f(Direction::Out, p);
  if (rig.performanceSwitch.source.kind == Source::Kind::Port) f(Direction::In, rig.performanceSwitch.source.port);
  for (auto& t : rig.triggers) f(Direction::In, t.port);
}

std::vector<PortMatch> matchPorts(const RigTransfer& t, const std::vector<PortInfo>& inputs,
                                  const std::vector<PortInfo>& outputs) {
  // The ports the rig refers to, once each.
  std::set<std::pair<Direction, PortRef>> used;
  Rig rig = t.rig;
  forEachPort(rig, [&](Direction d, PortRef& p) {
    if (!p.name.empty()) used.emplace(d, PortRef{p.name, p.index, 0, 0});
  });
  std::vector<PortMatch> out;
  for (const auto& [d, p] : used) {
    PortMatch m{d, p, {}, std::nullopt, PortMatch::How::None};
    for (const auto& info : t.ports)
      if (info.direction == d && info.ref.name == p.name && info.ref.index == p.index) m.device = info.device;
    out.push_back(std::move(m));
  }

  for (Direction d : {Direction::In, Direction::Out}) {
    const auto& live = d == Direction::In ? inputs : outputs;
    std::vector<bool> taken(live.size(), false);
    auto give = [&](PortMatch& m, std::size_t i, PortMatch::How how) {
      m.to = live[i].ref;
      m.how = how;
      taken[i] = true;
    };
    // By name: the same, then the same words.
    for (auto& m : out) {
      if (m.direction != d) continue;
      for (std::size_t i = 0; i < live.size(); ++i)
        if (!taken[i] && live[i].ref.name == m.from.name && live[i].ref.index == m.from.index) {
          give(m, i, PortMatch::How::Same);
          break;
        }
    }
    for (auto& m : out) {
      if (m.direction != d || m.to) continue;
      const auto w = words(m.from.name);
      for (std::size_t i = 0; i < live.size(); ++i)
        if (!taken[i] && live[i].ref.index == m.from.index && words(live[i].ref.name) == w) {
          give(m, i, PortMatch::How::Similar);
          break;
        }
    }
    // By device: the same place on a device of the same name (the file knows the device).
    for (auto& m : out) {
      if (m.direction != d || m.to || m.device.empty()) continue;
      const auto it = std::ranges::find_if(t.ports, [&](const PortInfo& p) {
        return p.direction == d && p.ref.name == m.from.name && p.ref.index == m.from.index;
      });
      const int at = it == t.ports.end() ? -1 : position(t.ports, *it);
      if (at < 0) continue;
      const auto dw = words(m.device);
      for (std::size_t i = 0; i < live.size(); ++i)
        if (!taken[i] && words(live[i].device) == dw && position(live, live[i]) == at) {
          give(m, i, PortMatch::How::Similar);
          break;
        }
    }
  }
  return out;
}

void applyPortMatches(Rig& rig, const std::vector<PortMatch>& matches) {
  auto find = [&](Direction d, const PortRef& p) -> const PortMatch* {
    for (const auto& m : matches)
      if (m.direction == d && m.from.name == p.name && m.from.index == p.index) return &m;
    return nullptr;
  };
  forEachPort(rig, [&](Direction d, PortRef& p) {
    if (const auto* m = find(d, p); m && m->to) p = *m->to;
  });
  for (auto& r : rig.deviceReturns)
    for (const auto& m : matches)
      if (m.direction == Direction::Out && m.to && (r.port == m.from.label() || r.port == m.from.name)) {
        r.port = m.to->label();
        break;
      }
}

}  // namespace tormix::midi
