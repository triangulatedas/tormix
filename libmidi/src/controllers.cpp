#include "tormix/midi/controllers.hpp"

#include <algorithm>
#include <map>
#include <charconv>
#include <format>
#include <fstream>
#include <iterator>
#include <span>

#include <nlohmann/json.hpp>

namespace tormix::midi {

namespace detail {
struct EmbeddedController {
  const unsigned char* data;
  std::size_t size;
};
std::span<const EmbeddedController> embeddedControllers();  // generated (libmidi/CMakeLists.txt)
}  // namespace detail

using nlohmann::json;

namespace {

constexpr std::array<std::pair<ControllerControl::Kind, std::string_view>, 6> kKinds{{
    {ControllerControl::Kind::Button, "button"},
    {ControllerControl::Kind::Pad, "pad"},
    {ControllerControl::Kind::Knob, "knob"},
    {ControllerControl::Kind::Encoder, "encoder"},
    {ControllerControl::Kind::Fader, "fader"},
    {ControllerControl::Kind::Strip, "strip"},
}};

MidiTrigger::Kind messageKind(std::string_view s) {
  return s == "cc" ? MidiTrigger::Kind::Control : s == "program" ? MidiTrigger::Kind::Program : MidiTrigger::Kind::Note;
}
std::string_view messageName(MidiTrigger::Kind k) {
  return k == MidiTrigger::Kind::Control ? "cc" : k == MidiTrigger::Kind::Program ? "program" : "note";
}

}  // namespace

std::string controllerToJson(const ControllerProfile& p) {
  json controls = json::array();
  for (const auto& c : p.controls) {
    json j{{"name", c.name}, {"group", c.group}, {"message", messageName(c.message)}, {"channel", c.channel}, {"number", c.number}};
    for (const auto& [k, n] : kKinds)
      if (k == c.kind) j["kind"] = n;
    if (!c.light.empty()) {
      j["light"] = {{"type", c.light}};
      if (c.light == "rgb") j["light"]["pad"] = c.lightIndex;
    }
    controls.push_back(std::move(j));
  }
  json j{{"id", p.id},         {"name", p.name},        {"short", p.shortName}, {"maker", p.maker},
         {"ports", p.ports},   {"source", p.source},    {"verified", p.verified},
         {"controls", std::move(controls)}};
  if (!p.screen.empty()) j["screen"] = p.screen;
  return j.dump(1);
}

std::expected<ControllerProfile, std::string> controllerFromJson(std::string_view text) {
  const auto j = json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return std::unexpected("not a controller profile");
  ControllerProfile p;
  p.id = j.value("id", "");
  p.name = j.value("name", p.id);
  p.shortName = j.value("short", p.name);
  p.maker = j.value("maker", "");
  if (auto ports = j.find("ports"); ports != j.end() && ports->is_array())
    for (const auto& x : *ports)
      if (x.is_string()) p.ports.push_back(x.get<std::string>());
  p.source = j.value("source", "");
  p.verified = j.value("verified", false);
  p.screen = j.value("screen", "");
  for (const auto& c : j.value("controls", json::array())) {
    if (!c.is_object()) continue;
    ControllerControl cc;
    cc.name = c.value("name", "");
    cc.group = c.value("group", "");
    const auto kind = c.value("kind", "button");
    for (const auto& [k, n] : kKinds)
      if (n == kind) cc.kind = k;
    cc.message = messageKind(c.value("message", "note"));
    cc.channel = std::clamp(c.value("channel", 1), 1, 16);
    cc.number = std::clamp(c.value("number", 0), 0, 127);
    if (auto l = c.find("light"); l != c.end() && l->is_object()) {
      cc.light = l->value("type", "");
      cc.lightIndex = l->value("pad", 0);
    }
    if (!cc.name.empty()) p.controls.push_back(std::move(cc));
  }
  if (auto l = j.find("lights"); l != j.end() && l->is_object()) {
    if (auto cc = l->find("cc"); cc != l->end() && cc->is_object()) {
      p.ccOff = cc->value("off", 0);
      p.ccDim = cc->value("dim", 1);
      p.ccOn = cc->value("on", 2);
    }
    if (auto rgb = l->find("rgb"); rgb != l->end() && rgb->is_object()) p.rgbSysex = rgb->value("sysex", "");
  }
  for (const auto& s : j.value("suggest", json::array()))
    if (s.is_object() && s.contains("control") && s.contains("command")) p.suggest.emplace_back(s.value("control", ""), s.value("command", ""));
  if (p.id.empty()) return std::unexpected("controller profile without an id");
  return p;
}

std::vector<ControllerProfile> builtinControllers() {
  std::vector<ControllerProfile> out;
  for (const auto& f : detail::embeddedControllers())
    if (auto p = controllerFromJson({reinterpret_cast<const char*>(f.data), f.size})) {
      p->builtIn = true;
      out.push_back(std::move(*p));
    }
  return out;
}

std::vector<ControllerProfile> loadControllers(const std::filesystem::path& dir) {
  std::vector<ControllerProfile> out;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
    if (e.path().extension() != ".json") continue;
    std::ifstream in(e.path());
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (auto p = controllerFromJson(text)) out.push_back(std::move(*p));
  }
  std::ranges::sort(out, {}, &ControllerProfile::name);
  return out;
}

std::expected<void, std::string> saveController(const std::filesystem::path& dir, const ControllerProfile& p) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  std::ofstream out(dir / (p.id + ".json"), std::ios::trunc);
  if (!out) return std::unexpected(std::format("can't write {}", (dir / (p.id + ".json")).string()));
  out << controllerToJson(p);
  return {};
}

std::optional<Message> lightMessage(const ControllerProfile& p, const ControllerControl& c, Light level, std::uint32_t rgb) {
  if (c.light == "cc") {
    const int v = level == Light::Off ? p.ccOff : level == Light::Dim ? p.ccDim : p.ccOn;
    return Message::cc(c.channel, c.number, std::clamp(v, 0, 127));
  }
  if (c.light != "rgb" || p.rgbSysex.empty()) return std::nullopt;
  // 0..255 per colour to 0..127; dim = a third, off = black.
  const int scale = level == Light::Off ? 0 : level == Light::Dim ? 1 : 3;
  auto part = [&](int shift) { return static_cast<int>((rgb >> shift) & 0xFF) * scale / 6; };
  const std::map<std::string, int, std::less<>> values{{"pad", c.lightIndex}, {"r", part(16)}, {"g", part(8)}, {"b", part(0)}};
  Message m;
  std::string_view rest = p.rgbSysex;
  while (!rest.empty()) {
    while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
    if (rest.empty()) break;
    const auto end = rest.find(' ');
    const auto token = rest.substr(0, end);
    rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end);
    if (token.starts_with('{') && token.ends_with('}')) {
      const auto it = values.find(token.substr(1, token.size() - 2));
      if (it == values.end()) return std::nullopt;
      m.bytes.push_back(static_cast<std::uint8_t>(std::clamp(it->second, 0, 127)));
    } else {
      unsigned v = 0;
      if (std::from_chars(token.data(), token.data() + token.size(), v, 16).ec != std::errc{} || v > 0xFF) return std::nullopt;
      m.bytes.push_back(static_cast<std::uint8_t>(v));
    }
  }
  return m.bytes.empty() ? std::nullopt : std::optional<Message>(std::move(m));
}

const ControllerProfile* controllerFor(const std::vector<ControllerProfile>& profiles, std::string_view portName) {
  // The user's own (not built in) before the built-in ones.
  for (const bool own : {true, false})
    for (const auto& p : profiles)
      if (p.builtIn != own && std::ranges::contains(p.ports, portName)) return &p;
  return nullptr;
}

const ControllerControl* controlFor(const std::vector<ControllerProfile>& profiles, const MidiTrigger& t) {
  // Every profile for the port, the user's first: a name the user gave wins, a built-in one fills in.
  for (const bool own : {true, false})
    for (const auto& p : profiles) {
      if (p.builtIn == own || !std::ranges::contains(p.ports, t.port.name)) continue;
      for (const auto& c : p.controls)
        if (c.message == t.kind && c.channel == t.channel && c.number == t.number) return &c;
    }
  return nullptr;
}

std::string controlText(const std::vector<ControllerProfile>& profiles, const MidiTrigger& t) {
  const auto* c = controlFor(profiles, t);
  if (!c) return {};
  const auto* p = controllerFor(profiles, t.port.name);
  return p ? std::format("{}: {}", p->shortName, c->name) : c->name;
}

}  // namespace tormix::midi
