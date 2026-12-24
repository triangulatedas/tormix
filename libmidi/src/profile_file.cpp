// The instrument profile file format:
//
// {
//   "format": "tormix-instrument", "version": 1,
//   "id": "integra-7", "name": "Roland INTEGRA-7", "manufacturer": "Roland",
//   "ports": ["INTEGRA-7"],                       // default profile for these outputs
//   "volumeCc": true, "panCc": true, "programChange": true,
//   "channel": 10,                                 // optional: the channel the device listens on
//   "bank": "msb+lsb",                            // none | msb | lsb | msb+lsb
//   "groups": [
//     {"name": "SRX / SRX-07: Ultimate Keys", "drums": false,
//      "patches": [[93, 11, 0, "Patch name", "Category"], ...]}   // bank MSB, LSB, program 0..127
//   ],                                            // -1 for a bank byte that isn't sent
//   "drumNotes": {"36": "Kick"},  "ccNames": {"74": "Cutoff"}
// }

#include <algorithm>
#include <format>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "tormix/midi/profiles.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/json.hpp"

namespace tormix::midi {

namespace {

using json = nlohmann::ordered_json;
constexpr int kVersion = 1;

std::string_view bankName(InstrumentProfile::Bank b) {
  switch (b) {
    case InstrumentProfile::Bank::None: return "none";
    case InstrumentProfile::Bank::Msb: return "msb";
    case InstrumentProfile::Bank::Lsb: return "lsb";
    case InstrumentProfile::Bank::MsbLsb: break;
  }
  return "msb+lsb";
}

InstrumentProfile::Bank bankFrom(std::string_view s) {
  if (s == "none") return InstrumentProfile::Bank::None;
  if (s == "msb") return InstrumentProfile::Bank::Msb;
  if (s == "lsb") return InstrumentProfile::Bank::Lsb;
  return InstrumentProfile::Bank::MsbLsb;
}

int byte(const json& j, int lo) { return std::clamp(j.get<int>(), lo, 127); }

std::map<int, std::string> numberedNames(const json& root, const char* key) {
  std::map<int, std::string> out;
  if (auto it = root.find(key); it != root.end() && it->is_object())
    for (const auto& [k, v] : it->items())
      if (v.is_string()) out[std::clamp(std::atoi(k.c_str()), 0, 127)] = v.get<std::string>();
  return out;
}

}  // namespace

std::expected<InstrumentProfile, std::string> profileFromJson(std::string_view text) {
  const auto root = json::parse(text, nullptr, false);
  if (root.is_discarded() || !root.is_object()) return std::unexpected("instrument file is not valid JSON");
  try {
    // "oqm-instrument": files written before the rename to Tormix.
    if (const auto f = root.value("format", ""); f != "tormix-instrument" && f != "oqm-instrument")
      return std::unexpected("not an instrument file (\"format\")");
    if (const int v = root.value("version", 1); v > kVersion)
      return std::unexpected(std::format("instrument file is version {}; this build reads up to {}", v, kVersion));
    InstrumentProfile p;
    p.id = root.value("id", "");
    p.name = root.value("name", p.id);
    if (p.id.empty()) return std::unexpected("instrument file has no \"id\"");
    p.manufacturer = root.value("manufacturer", "");
    if (auto ports = root.find("ports"); ports != root.end() && ports->is_array())
      for (const auto& n : *ports)
        if (n.is_string()) p.ports.push_back(n.get<std::string>());
    p.volumeCc = root.value("volumeCc", true);
    p.channel = std::clamp(root.value("channel", 0), 0, 16);
    p.panCc = root.value("panCc", true);
    p.programChange = root.value("programChange", true);
    p.bank = bankFrom(root.value("bank", "msb+lsb"));
    if (auto groups = root.find("groups"); groups != root.end() && groups->is_array()) {
      for (const auto& g : *groups) {
        const std::string group = g.value("name", "");
        const bool drums = g.value("drums", false);
        const auto patches = g.find("patches");
        if (patches == g.end() || !patches->is_array()) continue;
        for (const auto& pj : *patches) {
          if (!pj.is_array() || pj.size() < 4) continue;
          Patch patch{byte(pj[0], -1), byte(pj[1], -1), byte(pj[2], 0), pj[3].get<std::string>(),
                      pj.size() > 4 ? pj[4].get<std::string>() : std::string{}, group, drums};
          p.patches.push_back(std::move(patch));
        }
      }
    }
    if (auto s = root.find("scenes"); s != root.end() && s->is_object()) {
      p.scenes.name = s->value("name", "Scene");
      p.scenes.channel = std::clamp(s->value("channel", 16), 1, 16);
      p.scenes.bankMsb = std::clamp(s->value("bankMsb", -1), -1, 127);
      p.scenes.bankLsb = std::clamp(s->value("bankLsb", -1), -1, 127);
      p.scenes.count = std::clamp(s->value("count", 0), 0, 128);
      if (auto n = s->find("names"); n != s->end() && n->is_array())
        for (const auto& name : *n)
          if (name.is_string()) p.scenes.names.push_back(name.get<std::string>());
    }
    p.drumNotes = numberedNames(root, "drumNotes");
    p.ccNames = numberedNames(root, "ccNames");
    return p;
  } catch (const json::exception& e) {
    return std::unexpected(std::format("instrument file: {}", e.what()));
  }
}

std::string profileToJson(const InstrumentProfile& p) {
  json root{{"format", "tormix-instrument"}, {"version", kVersion}, {"id", p.id}, {"name", p.name}};
  if (!p.manufacturer.empty()) root["manufacturer"] = p.manufacturer;
  root["ports"] = p.ports;
  if (p.channel > 0) root["channel"] = p.channel;
  root["volumeCc"] = p.volumeCc;
  root["panCc"] = p.panCc;
  root["programChange"] = p.programChange;
  root["bank"] = bankName(p.bank);
  if (p.scenes.count > 0) {
    root["scenes"] = {{"name", p.scenes.name},       {"channel", p.scenes.channel}, {"bankMsb", p.scenes.bankMsb},
                      {"bankLsb", p.scenes.bankLsb}, {"count", p.scenes.count}};
    if (!p.scenes.names.empty()) root["scenes"]["names"] = p.scenes.names;
  }
  json groups = json::array();
  for (const auto& patch : p.patches) {
    if (groups.empty() || groups.back()["name"] != patch.group || groups.back()["drums"] != patch.drums)
      groups.push_back({{"name", patch.group}, {"drums", patch.drums}, {"patches", json::array()}});
    groups.back()["patches"].push_back({patch.bankMsb, patch.bankLsb, patch.program, patch.name, patch.category});
  }
  root["groups"] = std::move(groups);
  auto names = [](const std::map<int, std::string>& m) {
    json o = json::object();
    for (const auto& [k, v] : m) o[std::to_string(k)] = v;
    return o;
  };
  if (!p.drumNotes.empty()) root["drumNotes"] = names(p.drumNotes);
  if (!p.ccNames.empty()) root["ccNames"] = names(p.ccNames);
  return platform::jsonText(root) + "\n";
}

std::expected<InstrumentProfile, std::string> loadProfile(const std::filesystem::path& file) {
  const auto text = platform::readFile(file);
  if (!text) return std::unexpected(text.error());
  auto p = profileFromJson(*text);
  if (!p) return std::unexpected(std::format("{}: {}", file.string(), p.error()));
  return p;
}

}  // namespace tormix::midi
