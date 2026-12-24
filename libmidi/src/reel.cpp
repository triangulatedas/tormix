#include "tormix/midi/reel.hpp"
#include "tormix/platform/json.hpp"
#include "tormix/platform/text.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <set>

#include <nlohmann/json.hpp>

#include "tormix/platform/files.hpp"

namespace tormix::midi {

namespace fs = std::filesystem;
using json = nlohmann::ordered_json;  // the file keeps its fields in order

namespace {

void put32(std::vector<std::uint8_t>& v, std::uint32_t n) {
  for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<std::uint8_t>(n >> s));
}

void putVar(std::vector<std::uint8_t>& v, std::uint32_t n) {
  std::uint8_t buf[5];
  int i = 0;
  buf[i++] = n & 0x7F;
  while ((n >>= 7) != 0) buf[i++] = static_cast<std::uint8_t>((n & 0x7F) | 0x80);
  while (i > 0) v.push_back(buf[--i]);
}

using platform::safeFileName;

// Seconds on the reel's MIDI files' grid (a tick is a millisecond), where their events land.
double onGrid(double seconds) { return static_cast<double>(std::llround(seconds * 1000.0)) / 1000.0; }

std::expected<Reel, std::string> readReel(const fs::path& dir);

}  // namespace

namespace {

void putTempo(std::vector<std::uint8_t>& trk) {
  trk.insert(trk.end(), {0x00, 0xFF, 0x51, 0x03, static_cast<std::uint8_t>(kSmfTempo >> 16),
                         static_cast<std::uint8_t>(kSmfTempo >> 8), static_cast<std::uint8_t>(kSmfTempo)});
}

void putName(std::vector<std::uint8_t>& trk, const std::string& name) {
  if (name.empty()) return;
  trk.insert(trk.end(), {0x00, 0xFF, 0x03});
  putVar(trk, static_cast<std::uint32_t>(name.size()));
  trk.insert(trk.end(), name.begin(), name.end());
}

// The channel messages (`ticksPerSecond`: 1000 at the reel's own 120 BPM), then the end.
// `ticks`: seconds to ticks (default: the reel's own files, 1 ms a tick).
void putEvents(std::vector<std::uint8_t>& trk, const std::vector<TapeEvent>& events,
               const std::function<double(double)>& ticks = [](double t) { return t * 1000.0; }) {
  std::uint32_t last = 0;
  for (const auto& e : events) {
    if (e.msg.bytes.empty() || !e.msg.isChannel()) continue;
    const auto tick = static_cast<std::uint32_t>(std::lround(std::max(0.0, ticks(std::max(0.0, e.time)))));
    putVar(trk, tick - std::min(tick, last));
    last = std::max(last, tick);
    trk.insert(trk.end(), e.msg.bytes.begin(), e.msg.bytes.end());
  }
  trk.insert(trk.end(), {0x00, 0xFF, 0x2F, 0x00});
}

std::vector<std::uint8_t> smfFile(int format, const std::vector<std::vector<std::uint8_t>>& tracks) {
  std::vector<std::uint8_t> out{'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, static_cast<std::uint8_t>(format)};
  out.push_back(static_cast<std::uint8_t>(tracks.size() >> 8));
  out.push_back(static_cast<std::uint8_t>(tracks.size() & 0xFF));
  out.push_back(static_cast<std::uint8_t>(kSmfTicksPerBeat >> 8));
  out.push_back(static_cast<std::uint8_t>(kSmfTicksPerBeat & 0xFF));
  for (const auto& trk : tracks) {
    out.insert(out.end(), {'M', 'T', 'r', 'k'});
    put32(out, static_cast<std::uint32_t>(trk.size()));
    out.insert(out.end(), trk.begin(), trk.end());
  }
  return out;
}

}  // namespace

std::vector<std::uint8_t> writeSmf(const std::vector<TapeEvent>& events, const std::string& trackName) {
  std::vector<std::uint8_t> trk;
  putTempo(trk);
  putName(trk, trackName);
  putEvents(trk, events);
  return smfFile(0, {trk});
}

std::vector<std::uint8_t> writeSmf(const std::vector<SmfTrack>& tracks, const TapeTempo& tempo) {
  // The tempo track: every section's tempo (microseconds a quarter note) and time signature,
  // at its bar; ticks are quarter notes on the map.
  std::vector<std::vector<std::uint8_t>> chunks(1);
  auto& t0 = chunks[0];
  std::uint32_t last = 0;
  std::optional<std::pair<int, int>> sig;
  for (const auto& sec : tempo.sections()) {
    const auto tick = static_cast<std::uint32_t>(std::lround(sec.firstQuarter * kSmfTicksPerBeat));
    putVar(t0, tick - std::min(tick, last));
    last = std::max(last, tick);
    const auto us = static_cast<std::uint32_t>(std::lround(60.0 / sec.mark.bpm * 1e6));
    t0.insert(t0.end(), {0xFF, 0x51, 0x03, static_cast<std::uint8_t>(us >> 16), static_cast<std::uint8_t>(us >> 8), static_cast<std::uint8_t>(us)});
    if (sig != std::pair{sec.mark.beats, sec.mark.unit}) {
      int pow2 = 0;
      for (int u = sec.mark.unit; u > 1; u /= 2) ++pow2;
      t0.insert(t0.end(), {0x00, 0xFF, 0x58, 0x04, static_cast<std::uint8_t>(sec.mark.beats), static_cast<std::uint8_t>(pow2), 24, 8});
      sig = std::pair{sec.mark.beats, sec.mark.unit};
    }
  }
  t0.insert(t0.end(), {0x00, 0xFF, 0x2F, 0x00});
  const auto ticks = [&](double t) { return tempo.quarterAt(t) * kSmfTicksPerBeat; };
  for (const auto& t : tracks) {
    auto& trk = chunks.emplace_back();
    putName(trk, t.name);
    putEvents(trk, t.events, ticks);
  }
  return smfFile(1, chunks);
}

std::expected<std::vector<TapeEvent>, std::string> readSmf(std::span<const std::uint8_t> b) {
  auto u32 = [&](std::size_t at) {
    return (std::uint32_t{b[at]} << 24) | (std::uint32_t{b[at + 1]} << 16) | (std::uint32_t{b[at + 2]} << 8) | b[at + 3];
  };
  if (b.size() < 14 || std::string(b.begin(), b.begin() + 4) != "MThd") return std::unexpected("not a MIDI file");
  const std::size_t hlen = u32(4);
  const int tracks = (b[10] << 8) | b[11];
  const int division = (b[12] << 8) | b[13];
  if (division & 0x8000) return std::unexpected("SMPTE time in a MIDI file is not supported");
  if (division == 0) return std::unexpected("a MIDI file with no ticks per beat");
  // Every track's events by tick; tempo changes from any track (format 1 keeps them in the first).
  struct Raw {
    std::uint64_t tick;
    std::size_t order;
    Message msg;
  };
  std::vector<Raw> raw;
  std::map<std::uint64_t, std::uint32_t> tempo{{0, 500000}};
  std::size_t at = 8 + hlen, order = 0;
  for (int t = 0; t < tracks && at + 8 <= b.size(); ++t) {
    if (std::string(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(at) + 4) != "MTrk") {
      at += 8 + u32(at + 4);  // an unknown chunk: skip it
      --t;
      continue;
    }
    // A track longer than what is left: the file was cut short (written when the computer
    // went down). Its takes are a problem to report, not events to guess at.
    if (u32(at + 4) > b.size() - at - 8) return std::unexpected("a MIDI file cut short");
    const std::size_t end = at + 8 + u32(at + 4);
    std::size_t p = at + 8;
    std::uint64_t tick = 0;
    std::uint8_t running = 0;
    auto var = [&]() {
      std::uint32_t v = 0;
      for (int i = 0; i < 4 && p < end; ++i) {
        const std::uint8_t c = b[p++];
        v = (v << 7) | (c & 0x7F);
        if (!(c & 0x80)) break;
      }
      return v;
    };
    while (p < end) {
      tick += var();
      if (p >= end) break;
      std::uint8_t status = b[p];
      if (status == 0xFF) {  // meta
        if (p + 1 >= end) break;  // no room for its type: the track ends here (nothing read past it)
        const std::uint8_t type = b[p + 1];
        p += 2;
        const auto len = var();
        if (type == 0x51 && len == 3 && p + 3 <= end) tempo[tick] = (std::uint32_t{b[p]} << 16) | (std::uint32_t{b[p + 1]} << 8) | b[p + 2];
        p += len;
        if (type == 0x2F) break;
        continue;
      }
      if (status == 0xF0 || status == 0xF7) {  // sysex: skipped
        ++p;
        p += var();
        continue;
      }
      if (status & 0x80) {
        running = status;
        ++p;
      } else {
        status = running;  // running status
      }
      if (!(status & 0x80) || status >= 0xF0) return std::unexpected("a broken MIDI file");
      const int kind = status & 0xF0;
      const int n = kind == 0xC0 || kind == 0xD0 ? 1 : 2;
      if (p + static_cast<std::size_t>(n) > end) break;
      Message m;
      m.bytes.push_back(status);
      for (int i = 0; i < n; ++i) {
        if (b[p] & 0x80) return std::unexpected("a broken MIDI file");  // no data byte
        m.bytes.push_back(b[p++]);
      }
      raw.push_back({tick, order++, std::move(m)});
    }
    at = end;
  }
  std::ranges::stable_sort(raw, [](const Raw& x, const Raw& y) { return x.tick < y.tick; });
  // Ticks to seconds through the tempo map.
  std::vector<TapeEvent> out;
  out.reserve(raw.size());
  for (const auto& r : raw) {
    double sec = 0;
    std::uint64_t from = 0;
    std::uint32_t us = 500000;
    for (const auto& [t, v] : tempo) {
      if (t >= r.tick) break;
      sec += static_cast<double>(t - from) * us / 1e6 / division;
      from = t;
      us = v;
    }
    sec += static_cast<double>(r.tick - from) * us / 1e6 / division;
    out.push_back({sec, r.msg});
  }
  return out;
}

std::expected<void, std::string> saveReel(const fs::path& dir, const std::vector<TapeTrack>& tracks,
                                          const std::function<std::string(const std::string&)>& nameOf, const TapeMarkers& markers,
                                          double masterDb, const TapeTempo& tempo) {
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec) return std::unexpected(std::format("{}: {}", dir.string(), ec.message()));
  json list = json::array();
  std::set<std::string> used;
  std::set<std::string> written;
  for (const auto& t : tracks) {
    json j{{"id", t.id}, {"record", t.record}, {"mute", t.mute}, {"hidden", t.hidden}};
    if (t.controlLane) j["controlLane"] = true;
    if (t.controlShow != ControlKind{}) {
      static constexpr std::array kTypes{"cc", "bend", "pressure", "program"};
      j["controlShow"] = {{"type", kTypes[static_cast<std::size_t>(t.controlShow.type)]}, {"number", t.controlShow.number}};
    }
    if (t.audio) {
      j["audio"] = true;
      j["name"] = t.name;
      j["source"] = t.source;
      j["volume"] = t.volumeDb;
      j["pan"] = t.pan;
      // Its takes: the sound files are the recorder's, already in the folder.
      json takes = json::array();
      for (const auto& k : t.takes)
        if (!k.file.empty())
          takes.push_back({{"id", k.id}, {"begin", onGrid(k.begin)}, {"end", onGrid(k.end)}, {"pre", onGrid(k.pre)}, {"audio", k.file}, {"fileStart", k.fileStart},
                           {"clip", k.clip}, {"lane", k.lane}, {"overdub", k.overdub}});
      if (!takes.empty()) j["takes"] = std::move(takes);
    } else if (!t.events.empty() || !t.takes.empty()) {
      const std::string name = nameOf ? nameOf(t.id) : t.id;
      j["name"] = name;  // the reel says what its tracks are, also when the rig no longer has them
      const std::string base = safeFileName(name);
      auto write = [&](const std::string& stem, const std::vector<TapeEvent>& events) -> std::expected<std::string, std::string> {
        std::string file = stem + ".mid";
        for (int i = 2; used.contains(file); ++i) file = std::format("{} {}.mid", stem, i);
        used.insert(file);
        const auto bytes = writeSmf(events, name);
        if (auto r = platform::writeFileAtomic(dir / file, {reinterpret_cast<const char*>(bytes.data()), bytes.size()}); !r)
          return std::unexpected(r.error());
        written.insert(file);
        return file;
      };
      // What plays, for Cubase; then each take on its own.
      auto file = write(base, t.events);
      if (!file) return std::unexpected(file.error());
      j["file"] = *file;
      json takes = json::array();
      for (const auto& k : t.takes) {
        // Notes trimming hides can be before 0:00 (the take was moved): a MIDI file has no such
        // times, so the file starts there.
        double starts = 0;
        for (const auto& e : k.events) starts = std::min(starts, std::floor(e.time * 1000.0) / 1000.0);
        auto events = k.events;
        for (auto& e : events) e.time -= starts;
        auto kf = write(std::format("{} take {}", base, k.id), events);
        if (!kf) return std::unexpected(kf.error());
        takes.push_back({{"id", k.id}, {"begin", onGrid(k.begin)}, {"end", onGrid(k.end)}, {"pre", onGrid(k.pre)}, {"file", *kf},
                         {"clip", k.clip}, {"lane", k.lane}, {"overdub", k.overdub}});
        if (starts < 0) takes.back()["fileStart"] = starts;
      }
      if (!takes.empty()) j["takes"] = std::move(takes);
    }
    list.push_back(std::move(j));
  }
  json root{{"version", 1}, {"tracks", std::move(list)}};
  if (masterDb != 0) root["master"] = masterDb;
  if (tempo != TapeTempo{}) {
    json changes = json::array();
    for (const auto& c : tempo.changes) changes.push_back({{"bar", c.bar}, {"bpm", c.bpm}, {"beats", c.beats}, {"unit", c.unit}});
    root["tempo"] = {{"bpm", tempo.bpm}, {"beats", tempo.beats}, {"unit", tempo.unit}, {"changes", std::move(changes)},
                     {"bars", tempo.bars}, {"click", tempo.click}, {"clickDb", tempo.clickDb}, {"clickTrack", tempo.clickTrack},
                     {"clickSounds", {tempo.clickSound1, tempo.clickSound2}}, {"clickNotes", {tempo.clickNote1, tempo.clickNote2}},
                     {"clickVelocity", tempo.clickVelocity}};
  }
  if (markers != TapeMarkers{}) root["markers"] = {{"left", markers.left}, {"right", markers.right}, {"loop", markers.loop}};
  if (auto r = platform::writeFileAtomic(dir / "reel.json", platform::jsonText(root) + '\n'); !r) return r;
  // MIDI files of tracks that no longer hold anything (or were renamed) go, once the reel
  // that no longer names them is safely written.
  for (const auto& e : fs::directory_iterator(dir, ec))
    if (e.path().extension() == ".mid" && !written.contains(e.path().filename().string())) fs::remove(e.path(), ec);
  return {};
}

std::expected<Reel, std::string> loadReel(const fs::path& dir) {
  try {
    return readReel(dir);
  } catch (const json::exception& e) {
    return std::unexpected(std::format("{}: reel.json is broken ({})", dir.string(), e.what()));
  }
}

namespace {

std::expected<Reel, std::string> readReel(const fs::path& dir) {
  std::ifstream f(dir / "reel.json");
  if (!f) return std::unexpected(std::format("{}: no reel.json", dir.string()));
  const auto root = json::parse(f, nullptr, false);
  if (root.is_discarded() || !root.is_object()) return std::unexpected(std::format("{}: reel.json is broken", dir.string()));
  Reel reel;
  reel.name = dir.filename().string();
  if (const auto m = root.find("markers"); m != root.end() && m->is_object())
    reel.markers = {m->value("left", 0.0), m->value("right", 0.0), m->value("loop", false)};
  reel.masterDb = root.value("master", 0.0);
  if (const auto t = root.find("tempo"); t != root.end() && t->is_object()) {
    reel.tempo.bpm = std::clamp(t->value("bpm", 120.0), 20.0, 300.0);
    reel.tempo.beats = std::clamp(t->value("beats", 4), 1, 16);
    reel.tempo.unit = t->value("unit", 4);
    if (const auto cs = t->find("changes"); cs != t->end() && cs->is_array())
      for (const auto& c : *cs)
        if (c.is_object())
          reel.tempo.changes.push_back({c.value("bar", 2), c.value("bpm", 120.0), c.value("beats", 4), c.value("unit", 4)});
    reel.tempo.bars = t->value("bars", false);
    reel.tempo.click = t->value("click", false);
    reel.tempo.clickDb = t->value("clickDb", -6.0);
    reel.tempo.clickTrack = t->value("clickTrack", std::string());
    if (const auto s = t->find("clickSounds"); s != t->end() && s->is_array() && s->size() == 2 && (*s)[0].is_number_integer() &&
                                               (*s)[1].is_number_integer())
      reel.tempo.clickSound1 = (*s)[0].get<int>(), reel.tempo.clickSound2 = (*s)[1].get<int>();
    if (const auto n = t->find("clickNotes"); n != t->end() && n->is_array() && n->size() == 2 && (*n)[0].is_number_integer() &&
                                              (*n)[1].is_number_integer())
      reel.tempo.clickNote1 = std::clamp((*n)[0].get<int>(), 0, 127), reel.tempo.clickNote2 = std::clamp((*n)[1].get<int>(), 0, 127);
    reel.tempo.clickVelocity = std::clamp(t->value("clickVelocity", 100), 1, 127);
  }
  for (const auto& j : root.value("tracks", json::array())) {
    if (!j.is_object()) continue;
    TapeTrack t;
    t.id = j.value("id", "");
    if (t.id.empty()) continue;
    t.audio = j.value("audio", false);
    t.name = j.value("name", "");
    t.source = j.value("source", "");
    t.record = j.value("record", false);
    t.mute = j.value("mute", false);
    t.hidden = j.value("hidden", false);
    t.controlLane = j.value("controlLane", false);
    if (auto cs = j.find("controlShow"); cs != j.end() && cs->is_object()) {
      const auto type = cs->value("type", "cc");
      t.controlShow.type = type == "bend" ? ControlKind::Type::PitchBend : type == "pressure" ? ControlKind::Type::Pressure
                         : type == "program" ? ControlKind::Type::Program : ControlKind::Type::Controller;
      t.controlShow.number = std::clamp(cs->value("number", 1), 0, 127);
    }
    t.volumeDb = j.value("volume", 0.0);
    t.pan = j.value("pan", 0.0);
    auto read = [&](const std::string& file) -> std::expected<std::vector<TapeEvent>, std::string> {
      const auto bytes = platform::readFile(dir / file);
      if (!bytes) return std::unexpected(std::format("{}: missing", file));
      auto events = readSmf(platform::asBytes(*bytes));
      if (!events) return std::unexpected(std::format("{}: {}", file, events.error()));
      return events;
    };
    for (const auto& k : j.value("takes", json::array())) {
      if (!k.is_object()) continue;
      // On the MIDI files' grid, as saved since (older reels: exact), so a take's first note,
      // at its very start, isn't cut by a fraction of a millisecond.
      TapeTake take{k.value("id", 0), onGrid(k.value("begin", 0.0)), onGrid(k.value("end", 0.0)), onGrid(k.value("pre", 0.0)), {}};
      take.file = k.value("audio", std::string{});
      take.fileStart = k.value("fileStart", 0.0);
      take.clip = k.value("clip", 0);  // 0: from before clips (Tape::setTracks groups them)
      take.lane = std::max(1, k.value("lane", 1));
      take.overdub = k.value("overdub", false);
      if (const auto file = k.value("file", ""); !file.empty()) {
        auto events = read(file);
        if (!events) {
          reel.problems.push_back(events.error());  // that take is lost, not the reel
          continue;
        }
        take.events = std::move(*events);
        // Where the file starts on the tape: before 0:00 for a take with notes hidden there.
        for (auto& e : take.events) e.time += take.fileStart;
        take.fileStart = 0;
      }
      t.takes.push_back(std::move(take));
    }
    // What plays: from the takes (when the file has them), else as saved.
    if (t.takes.empty())
      if (const auto file = j.value("file", ""); !file.empty()) {
        if (auto events = read(file)) t.events = std::move(*events);
        else reel.problems.push_back(events.error());
      }
    // A MIDI track saved before reels kept its name: the name its file was given.
    if (!t.audio && t.name.empty())
      if (const auto file = j.value("file", ""); !file.empty()) t.name = fs::path(file).stem().string();
    flatten(t);
    reel.tracks.push_back(std::move(t));
  }
  reel.tempo = Tape::tidy(reel.tempo);
  return reel;
}

}  // namespace

std::vector<fs::path> listReels(const fs::path& folder) {
  std::vector<std::pair<fs::file_time_type, fs::path>> found;
  // A folder it may not look into is skipped (a reel can't be in it), never an exception.
  std::error_code ec;
  for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
    std::error_code look;
    if (!it->is_directory(look) || !fs::exists(it->path() / "reel.json", look)) continue;
    found.emplace_back(fs::last_write_time(it->path() / "reel.json", look), it->path());
  }
  std::ranges::sort(found, std::greater{}, &decltype(found)::value_type::first);
  std::vector<fs::path> out;
  for (auto& [t, p] : found) out.push_back(std::move(p));
  return out;
}

}  // namespace tormix::midi
