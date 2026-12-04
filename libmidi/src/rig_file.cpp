#include "tormix/midi/rig_file.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace tormix::midi {

namespace {

using json = nlohmann::ordered_json;  // keep the field order readable in the file

json portToJson(const PortRef& p) {
  json j{{"name", p.name}};
  if (p.index != 0) j["index"] = p.index;
  if (p.location != 0) j["usbLocation"] = p.location;
  return j;
}

PortRef portFromJson(const json& j) {
  PortRef p;
  p.name = j.value("name", "");
  p.index = std::max(0, j.value("index", 0));
  p.location = j.value("usbLocation", std::uint64_t{0});
  return p;
}

int clamped(const json& j, const char* key, int def, int lo, int hi) {
  const int v = j.value(key, def);
  // -1 ("don't send") passes for the fields that allow it.
  if (v == -1 && lo == -1) return v;
  return std::clamp(v, lo == -1 ? 0 : lo, hi);
}

json sourceToJson(const Source& s) {
  if (s.kind == Source::Kind::None) return {{"none", true}};
  if (s.kind == Source::Kind::Group) return {{"group", s.groupId}};
  return {{"port", portToJson(s.port)}};
}

Source sourceFromJson(const json& j) {
  if (j.value("none", false)) return {Source::Kind::None, {}, {}};
  if (auto p = j.find("port"); p != j.end()) return {Source::Kind::Port, portFromJson(*p), {}};
  return {Source::Kind::Group, {}, j.value("group", std::string(kAllInputs))};
}

json trackToJson(const Track& t) {
  json j;
  j["id"] = t.id;
  j["name"] = t.name;
  if (!t.color.empty()) j["color"] = t.color;
  j["in"] = sourceToJson(t.in);
  j["inChannel"] = t.inChannel;
  j["out"] = t.out.isPort() ? json{{"port", portToJson(t.out.port)}} : json{{"instrument", t.out.instrument}};
  j["outChannel"] = t.outChannel;
  if (!t.profile.empty()) j["profile"] = t.profile;
  j["volume"] = t.volume;
  j["pan"] = t.pan;
  j["program"] = t.program;
  j["bankMsb"] = t.bankMsb;
  j["bankLsb"] = t.bankLsb;
  if (t.scene >= 0) j["scene"] = t.scene;
  j["transpose"] = t.transpose;
  j["velocityCurve"] = t.velCurve;
  j["velocityMin"] = t.velMin;
  j["velocityMax"] = t.velMax;
  j["lowNote"] = t.lowNote;
  j["highNote"] = t.highNote;
  j["pass"] = {{"notes", t.pass.notes},           {"cc", t.pass.cc},
               {"pitchBend", t.pass.pitchBend},   {"aftertouch", t.pass.aftertouch},
               {"program", t.pass.program},       {"sysex", t.pass.sysex},
               {"realtime", t.pass.realtime}};
  j["enabled"] = t.enabled;
  j["mute"] = t.mute;
  j["solo"] = t.solo;
  if (t.pinned) j["pinned"] = true;
  json slots = json::array();
  for (std::size_t i = 0; i < t.slots.size(); ++i) {
    const auto& s = t.slots[i];
    if (!s.stored) continue;
    json e{{"slot", i + 1}, {"bankMsb", s.bankMsb}, {"bankLsb", s.bankLsb}, {"program", s.program}, {"scene", s.scene}};
    if (!s.state.empty()) e["state"] = s.state;
    slots.push_back(std::move(e));
  }
  if (!slots.empty()) j["slots"] = std::move(slots);
  return j;
}

Track trackFromJson(const json& j) {
  Track t;
  t.id = j.value("id", "");
  t.name = j.value("name", "");
  t.color = j.value("color", "");
  if (auto in = j.find("in"); in != j.end() && in->is_object()) {
    t.in = sourceFromJson(*in);
  }
  t.inChannel = clamped(j, "inChannel", 0, 0, 16);
  if (auto out = j.find("out"); out != j.end() && out->is_object()) {
    if (out->contains("instrument")) t.out = Sink::toInstrument(out->value("instrument", ""));
    else if (out->contains("port")) t.out.port = portFromJson(out->at("port"));
  }
  t.outChannel = clamped(j, "outChannel", 0, 0, 16);
  t.profile = j.value("profile", "");
  t.volume = clamped(j, "volume", 100, -1, 127);
  t.pan = clamped(j, "pan", 64, -1, 127);
  t.program = clamped(j, "program", -1, -1, 127);
  t.bankMsb = clamped(j, "bankMsb", -1, -1, 127);
  t.bankLsb = clamped(j, "bankLsb", -1, -1, 127);
  t.scene = clamped(j, "scene", -1, -1, 127);
  t.transpose = clamped(j, "transpose", 0, -48, 48);
  if (j.contains("velocityMin") || !(j.contains("velocityScale") || j.contains("velocityOffset"))) {
    t.velCurve = clamped(j, "velocityCurve", 0, -100, 100);
    t.velMin = clamped(j, "velocityMin", 1, 1, 127);
    t.velMax = clamped(j, "velocityMax", 127, t.velMin, 127);
  } else {
    // Rigs from before the curve: velocity * scale% + offset becomes the straight line
    // through the same lowest and highest result.
    const int scale = clamped(j, "velocityScale", 100, 0, 400);
    const int offset = clamped(j, "velocityOffset", 0, -127, 127);
    auto map = [&](int v) { return std::clamp(static_cast<int>(std::lround(v * scale / 100.0)) + offset, 1, 127); };
    t.velMin = map(1);
    t.velMax = map(127);
  }
  t.lowNote = clamped(j, "lowNote", 0, 0, 127);
  t.highNote = clamped(j, "highNote", 127, 0, 127);
  for (const auto& s : j.value("slots", json::array())) {
    const int slot = s.is_object() ? s.value("slot", 0) : 0;
    if (slot >= 1 && slot <= static_cast<int>(t.slots.size()))
      t.slots[static_cast<std::size_t>(slot - 1)] = {true, clamped(s, "bankMsb", -1, -1, 127), clamped(s, "bankLsb", -1, -1, 127),
                                                     clamped(s, "program", -1, -1, 127), clamped(s, "scene", -1, -1, 127),
                                                     s.value("state", std::string{})};
  }
  if (auto p = j.find("pass"); p != j.end() && p->is_object()) {
    t.pass.notes = p->value("notes", t.pass.notes);
    t.pass.cc = p->value("cc", t.pass.cc);
    t.pass.pitchBend = p->value("pitchBend", t.pass.pitchBend);
    t.pass.aftertouch = p->value("aftertouch", t.pass.aftertouch);
    t.pass.program = p->value("program", t.pass.program);
    t.pass.sysex = p->value("sysex", t.pass.sysex);
    t.pass.realtime = p->value("realtime", t.pass.realtime);
  }
  t.enabled = j.value("enabled", true);
  t.mute = j.value("mute", false);
  t.solo = j.value("solo", false);
  t.pinned = j.value("pinned", false);
  return t;
}

}  // namespace

std::string rigToJson(const Rig& rig) {
  json root{{"version", kRigFileVersion}, {"groups", json::array()}, {"tracks", json::array()}};
  for (const auto& g : rig.groups) {
    json members = json::array();
    for (const auto& m : g.members) members.push_back(portToJson(m));
    root["groups"].push_back({{"id", g.id}, {"name", g.name}, {"members", members}});
  }
  for (const auto& t : rig.tracks) root["tracks"].push_back(trackToJson(t));
  root["playMode"] = rig.playMode == Rig::PlayMode::Selected ? "selected" : "all";
  root["selected"] = rig.selected;
  json perfs = json::array();
  for (const auto& pf : rig.performances) {
    json tracks = json::array();
    for (const auto& t : pf.tracks) tracks.push_back(trackToJson(t));
    perfs.push_back({{"name", pf.name},
                     {"tracks", tracks},
                     {"playMode", pf.playMode == static_cast<int>(Rig::PlayMode::Selected) ? "selected" : "all"},
                     {"selected", pf.selected}});
    if (!pf.scene.empty()) perfs.back()["scene"] = pf.scene;
  }
  root["performances"] = std::move(perfs);
  root["currentPerformance"] = rig.currentPerformance;
  root["performanceSwitch"] = {{"enabled", rig.performanceSwitch.enabled},
                               {"from", sourceToJson(rig.performanceSwitch.source)},
                               {"channel", rig.performanceSwitch.channel}};
  if (!rig.clockOutputs.empty()) {
    json list = json::array();
    for (const auto& p : rig.clockOutputs) list.push_back(portToJson(p));
    root["clockOutputs"] = std::move(list);
  }
  if (!rig.portNames.empty()) {
    json names = json::array();
    for (const auto& n : rig.portNames)
      names.push_back({{"direction", n.direction == Direction::In ? "in" : "out"}, {"port", portToJson(n.port)}, {"name", n.name}});
    root["portNames"] = std::move(names);
  }
  if (!rig.portInstruments.empty()) {
    json list = json::array();
    for (const auto& pi : rig.portInstruments) list.push_back({{"port", portToJson(pi.port)}, {"instruments", pi.profiles}});
    root["portInstruments"] = std::move(list);
  }
  if (!rig.deviceReturns.empty()) {
    auto list = json::array();
    for (const auto& d : rig.deviceReturns) list.push_back({{"port", d.port}, {"channel", d.channel}, {"input", d.input}});
    root["deviceReturns"] = std::move(list);
  }
  if (!rig.portChannels.empty()) {
    json list = json::array();
    for (const auto& pc : rig.portChannels) list.push_back({{"port", portToJson(pc.port)}, {"channel", pc.channel}});
    root["portChannels"] = std::move(list);
  }
  if (!rig.triggers.empty()) {
    json list = json::array();
    const auto kindName = [](MidiTrigger::Kind k) { return k == MidiTrigger::Kind::Note ? "note" : k == MidiTrigger::Kind::Control ? "cc" : "program"; };
    for (const auto& t : rig.triggers) {
      json e{{"command", t.command}, {"port", portToJson(t.port)}, {"kind", kindName(t.kind)}, {"channel", t.channel}, {"number", t.number}};
      if (t.with) e["with"] = {{"kind", kindName(t.with->kind)}, {"channel", t.with->channel}, {"number", t.with->number}};
      list.push_back(std::move(e));
    }
    root["triggers"] = std::move(list);
  }
  if (!rig.instruments.empty()) {
    json list = json::array();
    for (const auto& i : rig.instruments) {
      json e{{"id", i.id},           {"name", i.name},     {"plugin", i.pluginId}, {"pluginName", i.pluginName},
             {"vendor", i.vendor},   {"file", i.file},     {"outputPair", i.outputPair + 1}};
      if (!i.state.empty()) e["state"] = i.state;
      if (!i.preset.empty()) e["preset"] = i.preset;
      list.push_back(std::move(e));
    }
    root["instruments"] = std::move(list);
  }
  if (rig.audio != AudioSettings{}) {
    json a = json::object();
    if (!rig.audio.device.empty()) a["device"] = rig.audio.device;
    a["buffer"] = rig.audio.bufferFrames;
    if (rig.audio.levelDb != 0.0) a["level"] = rig.audio.levelDb;
    if (rig.audio.latencyLimitMs != AudioSettings{}.latencyLimitMs) a["latencyLimit"] = rig.audio.latencyLimitMs;
    if (!rig.audio.playAnyway.empty()) a["playAnyway"] = rig.audio.playAnyway;
    root["audio"] = std::move(a);
  }
  return root.dump(2) + "\n";
}

std::expected<Rig, std::string> rigFromJson(std::string_view text) {
  const auto root = json::parse(text, nullptr, false);
  if (root.is_discarded() || !root.is_object()) return std::unexpected("rig file is not valid JSON");
  try {
    if (const int v = root.value("version", 1); v > kRigFileVersion)
      return std::unexpected(std::format("rig file is version {}; this build reads up to {}", v, kRigFileVersion));
    Rig rig;
    if (auto gs = root.find("groups"); gs != root.end() && gs->is_array()) {
      for (const auto& g : *gs) {
        InputGroup group{g.value("id", ""), g.value("name", ""), {}};
        if (auto ms = g.find("members"); ms != g.end() && ms->is_array())
          for (const auto& m : *ms) group.members.insert(portFromJson(m));
        if (!group.id.empty()) rig.groups.push_back(std::move(group));
      }
    }
    if (auto ns = root.find("portNames"); ns != root.end() && ns->is_array()) {
      for (const auto& n : *ns) {
        if (!n.is_object() || !n.contains("port")) continue;
        const auto dir = n.value("direction", "out") == "in" ? Direction::In : Direction::Out;
        rig.setPortName(dir, portFromJson(n.at("port")), n.value("name", ""));
      }
    }
    if (auto pis = root.find("portInstruments"); pis != root.end() && pis->is_array()) {
      for (const auto& pi : *pis) {
        if (!pi.is_object() || !pi.contains("port")) continue;
        std::vector<std::string> ids;
        if (auto is = pi.find("instruments"); is != pi.end() && is->is_array())
          for (const auto& id : *is)
            if (id.is_string()) ids.push_back(id.get<std::string>());
        rig.setInstruments(portFromJson(pi.at("port")), std::move(ids));
      }
    }
    if (auto drs = root.find("deviceReturns"); drs != root.end() && drs->is_array())
      for (const auto& d : *drs)
        if (d.is_object())
          rig.setDeviceReturn({d.value("port", std::string{}), d.value("channel", std::string{}), d.value("input", std::string{})});
    if (auto pcs = root.find("portChannels"); pcs != root.end() && pcs->is_array())
      for (const auto& pc : *pcs)
        if (pc.is_object() && pc.contains("port")) rig.setPortChannel(portFromJson(pc.at("port")), pc.value("channel", 0));
    if (auto ts = root.find("triggers"); ts != root.end() && ts->is_array())
      for (const auto& e : *ts) {
        if (!e.is_object() || !e.contains("port")) continue;
        MidiTrigger t;
        t.command = e.value("command", "");
        t.port = portFromJson(e.at("port"));
        const auto kindOf = [](const json& o) {
          const auto kind = o.value("kind", "note");
          return kind == "cc" ? MidiTrigger::Kind::Control : kind == "program" ? MidiTrigger::Kind::Program : MidiTrigger::Kind::Note;
        };
        t.kind = kindOf(e);
        t.channel = clamped(e, "channel", 1, 1, 16);
        t.number = clamped(e, "number", 0, 0, 127);
        if (auto w = e.find("with"); w != e.end() && w->is_object())
          t.with = MidiTrigger::Held{kindOf(*w), clamped(*w, "channel", 1, 1, 16), clamped(*w, "number", 0, 0, 127)};
        if (!t.command.empty()) rig.triggers.push_back(std::move(t));
      }
    if (auto is = root.find("instruments"); is != root.end() && is->is_array())
      for (const auto& e : *is) {
        if (!e.is_object()) continue;
        SoftInstrument i;
        i.id = e.value("id", "");
        i.name = e.value("name", "");
        i.pluginId = e.value("plugin", "");
        i.pluginName = e.value("pluginName", "");
        i.vendor = e.value("vendor", "");
        i.file = e.value("file", "");
        i.outputPair = std::max(1, e.value("outputPair", 3)) - 1;  // saved 1-based: "3" = 3/4
        i.state = e.value("state", "");
        i.preset = e.value("preset", "");
        if (i.id.empty() || rig.instrument(i.id)) i.id = instrumentId(i.name.empty() ? i.pluginName : i.name, rig.instruments);
        rig.instruments.push_back(std::move(i));
      }
    if (auto a = root.find("audio"); a != root.end() && a->is_object()) {
      rig.audio.device = a->value("device", "");
      rig.audio.bufferFrames = std::clamp(a->value("buffer", 128), 16, 4096);
      rig.audio.levelDb = std::clamp(a->value("level", 0.0), -24.0, 0.0);
      rig.audio.latencyLimitMs = std::clamp(a->value("latencyLimit", AudioSettings{}.latencyLimitMs), 0.0, 200.0);
      if (auto pa = a->find("playAnyway"); pa != a->end() && pa->is_array())
        for (const auto& d : *pa)
          if (d.is_string()) rig.audio.playAnyway.push_back(d.get<std::string>());
    }
    if (auto ts = root.find("tracks"); ts != root.end() && ts->is_array()) {
      for (const auto& tj : *ts) {
        auto t = trackFromJson(tj);
        if (t.id.empty() || rig.track(t.id)) t.id = std::format("track{}", rig.tracks.size() + 1);
        rig.tracks.push_back(std::move(t));
      }
    }
    rig.playMode = root.value("playMode", "all") == "selected" ? Rig::PlayMode::Selected : Rig::PlayMode::All;
    if (auto ps = root.find("performances"); ps != root.end() && ps->is_array()) {
      for (const auto& pj : *ps) {
        if (!pj.is_object()) continue;
        Performance pf;
        pf.name = pj.value("name", std::format("Performance {}", rig.performances.size() + 1));
        pf.scene = pj.value("scene", std::string{});
        if (auto ts = pj.find("tracks"); ts != pj.end() && ts->is_array())
          for (const auto& tj : *ts) pf.tracks.push_back(trackFromJson(tj));
        pf.playMode = static_cast<int>(pj.value("playMode", "all") == "selected" ? Rig::PlayMode::Selected : Rig::PlayMode::All);
        if (auto sel = pj.find("selected"); sel != pj.end() && sel->is_array())
          for (const auto& id : *sel)
            if (id.is_string()) pf.selected.push_back(id.get<std::string>());
        rig.performances.push_back(std::move(pf));
      }
    }
    // Older rigs: one set of 8 slots for the whole rig, each holding tracks' sounds. Each
    // track (in the rig and in every performance) gets its own sounds from them.
    if (auto ss = root.find("soundSlots"); ss != root.end() && ss->is_array())
      for (const auto& e : *ss) {
        if (!e.is_object()) continue;
        const int slot = e.value("slot", 0);
        if (slot < 1 || slot > 8) continue;
        for (const auto& s : e.value("sounds", json::array())) {
          if (!s.is_object()) continue;
          const SoundSlot sound{true, clamped(s, "bankMsb", -1, -1, 127), clamped(s, "bankLsb", -1, -1, 127),
                                clamped(s, "program", -1, -1, 127), clamped(s, "scene", -1, -1, 127), {}};
          const auto id = s.value("track", "");
          auto give = [&](std::vector<Track>& tracks) {
            for (auto& t : tracks)
              if (t.id == id && !t.slots[static_cast<std::size_t>(slot - 1)].stored) t.slots[static_cast<std::size_t>(slot - 1)] = sound;
          };
          give(rig.tracks);
          for (auto& pf : rig.performances) give(pf.tracks);
        }
      }
    rig.currentPerformance = std::clamp(root.value("currentPerformance", -1), -1, static_cast<int>(rig.performances.size()) - 1);
    if (auto sw = root.find("performanceSwitch"); sw != root.end() && sw->is_object()) {
      rig.performanceSwitch.enabled = sw->value("enabled", false);
      if (auto f = sw->find("from"); f != sw->end() && f->is_object()) rig.performanceSwitch.source = sourceFromJson(*f);
      rig.performanceSwitch.channel = std::clamp(sw->value("channel", 0), 0, 16);
    }
    if (auto co = root.find("clockOutputs"); co != root.end() && co->is_array())
      for (const auto& pj : *co)
        if (pj.is_object()) rig.clockOutputs.push_back(portFromJson(pj));
    if (auto sel = root.find("selected"); sel != root.end() && sel->is_array())
      for (const auto& id : *sel)
        if (id.is_string() && rig.track(id.get<std::string>())) rig.selected.push_back(id.get<std::string>());
    return rig;
  } catch (const json::exception& e) {
    return std::unexpected(std::format("rig file: {}", e.what()));
  }
}

std::expected<void, std::string> saveRig(const Rig& rig, const std::filesystem::path& file) {
  std::error_code ec;
  if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
  const auto tmp = std::filesystem::path(file).concat(".tmp");
  {
    std::ofstream out(tmp, std::ios::trunc);
    if (!out) return std::unexpected(std::format("cannot write {}", tmp.string()));
    out << rigToJson(rig);
    if (!out.flush()) return std::unexpected(std::format("cannot write {}", tmp.string()));
  }
  std::filesystem::rename(tmp, file, ec);  // atomic replace
  if (ec) return std::unexpected(std::format("cannot replace {}: {}", file.string(), ec.message()));
  return {};
}

std::expected<Rig, std::string> loadRig(const std::filesystem::path& file) {
  std::ifstream in(file);
  if (!in) return std::unexpected(std::format("cannot read {}", file.string()));
  std::stringstream ss;
  ss << in.rdbuf();
  auto rig = rigFromJson(ss.str());
  if (!rig) return std::unexpected(std::format("{}: {}", file.string(), rig.error()));
  return rig;
}

std::expected<void, std::string> saveRecordedWith(const RecordedWith& r, const std::filesystem::path& reelDir) {
  json root{{"version", 1}, {"performance", r.performance}, {"scene", r.scene}, {"tracks", json::array()},
            {"mixDevice", r.mixDevice}, {"mix", r.mix}, {"sounds", r.sounds}};
  for (const auto& t : r.tracks) root["tracks"].push_back(trackToJson(t));
  std::error_code ec;
  std::filesystem::create_directories(reelDir, ec);
  const auto file = reelDir / kRecordedFile;
  const auto tmp = std::filesystem::path(file).concat(".tmp");
  {
    std::ofstream f(tmp, std::ios::trunc);
    f << root.dump(1) << '\n';
    if (!f) return std::unexpected(std::format("cannot write {}", tmp.string()));
  }
  std::filesystem::rename(tmp, file, ec);
  if (ec) return std::unexpected(std::format("{}: {}", file.string(), ec.message()));
  return {};
}

std::optional<RecordedWith> loadRecordedWith(const std::filesystem::path& reelDir) {
  std::ifstream f(reelDir / kRecordedFile);
  if (!f) return std::nullopt;
  const auto root = json::parse(f, nullptr, false);
  if (root.is_discarded() || !root.is_object()) return std::nullopt;
  RecordedWith r;
  try {
    r.performance = root.value("performance", std::string{});
    r.scene = root.value("scene", std::string{});
    for (const auto& tj : root.value("tracks", json::array()))
      if (tj.is_object()) r.tracks.push_back(trackFromJson(tj));
    r.mixDevice = root.value("mixDevice", std::string{});
    r.mix = root.value("mix", std::map<std::string, float>{});
    r.sounds = root.value("sounds", std::map<std::string, std::string>{});
  } catch (const std::exception&) {
    return std::nullopt;
  }
  return r;
}

}  // namespace tormix::midi
