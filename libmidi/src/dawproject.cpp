#include "tormix/midi/dawproject.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <format>
#include <fstream>
#include <map>
#include <set>

#include <zlib.h>

namespace tormix::midi {

namespace fs = std::filesystem;

namespace {

constexpr double kFade = 0.005;  // seconds, as playback
thread_local const TapeTempo* gTempo = nullptr;  // the export's tempo map (beats are quarter notes on it)

std::string esc(const std::string& s) {
  std::string o;
  o.reserve(s.size());
  for (const char c : s) {
    switch (c) {
      case '&': o += "&amp;"; break;
      case '<': o += "&lt;"; break;
      case '>': o += "&gt;"; break;
      case '"': o += "&quot;"; break;
      default:
        if (static_cast<unsigned char>(c) >= 0x20 || c == '\t') o += c;
    }
  }
  return o;
}

std::string num(double v) { return std::format("{:.6f}", v); }
double at(double tapeTime) { return gTempo ? gTempo->quarterAt(tapeTime) : tapeTime * 2.0; }  // a place on the tape, in beats
double span(double from, double to) { return at(to) - at(from); }                                // from..to, in beats

class Ids {
 public:
  std::string next() { return std::format("id{}", n_++); }

 private:
  int n_ = 0;
};

// A MIDI track's events as notes and points, relative to `start` (seconds).
void writeMidiContent(std::string& x, Ids& ids, const std::vector<TapeEvent>& events, double start, double end) {
  struct Open {
    double time;
    int vel;
  };
  std::map<std::pair<int, int>, std::deque<Open>> open;  // channel, key
  std::string notes;
  auto note = [&](int ch, int key, double from, double to, int vel, int rel) {
    notes += std::format("        <Note time=\"{}\" duration=\"{}\" channel=\"{}\" key=\"{}\" vel=\"{}\" rel=\"{}\"/>\n",
                         num(span(start, from)), num(std::max(span(from, to), 0.001)), ch, key, num(vel / 127.0),
                         num(rel / 127.0));
  };
  // Points by what they move: (kind, channel, controller).
  std::map<std::tuple<int, int, int>, std::vector<std::pair<double, double>>> points;
  for (const auto& e : events) {
    const auto& m = e.msg;
    if (!m.isChannel()) continue;
    const int ch = m.channel() - 1;
    switch (m.type()) {
      case Type::NoteOn: open[{ch, m.note()}].push_back({e.time, m.velocity()}); break;
      case Type::NoteOff: {
        auto& q = open[{ch, m.note()}];
        if (q.empty()) break;
        note(ch, m.note(), q.front().time, e.time, q.front().vel, m.velocity());
        q.pop_front();
        break;
      }
      case Type::ControlChange: points[{0, ch, m.data1()}].emplace_back(e.time, m.value() / 127.0); break;
      case Type::PitchBend: points[{1, ch, 0}].emplace_back(e.time, ((m.data2() << 7) | m.data1()) / 16383.0); break;
      case Type::ChannelAftertouch: points[{2, ch, 0}].emplace_back(e.time, m.data1() / 127.0); break;
      default: break;
    }
  }
  for (auto& [k, q] : open)  // still held at the end
    for (const auto& o : q) note(k.first, k.second, o.time, end, o.vel, 64);
  x += std::format("      <Lanes id=\"{}\">\n", ids.next());
  x += std::format("       <Notes id=\"{}\">\n", ids.next());
  x += notes;
  x += "       </Notes>\n";
  for (const auto& [k, list] : points) {
    const auto& [kind, ch, cc] = k;
    x += std::format("       <Points unit=\"normalized\" id=\"{}\">\n", ids.next());
    if (kind == 0) x += std::format("        <Target expression=\"channelController\" channel=\"{}\" controller=\"{}\"/>\n", ch, cc);
    else if (kind == 1) x += std::format("        <Target expression=\"pitchBend\" channel=\"{}\"/>\n", ch);
    else x += std::format("        <Target expression=\"channelPressure\" channel=\"{}\"/>\n", ch);
    for (const auto& [t, v] : list)
      x += std::format("        <RealPoint time=\"{}\" value=\"{}\" interpolation=\"hold\"/>\n", num(span(start, t)), num(v));
    x += "       </Points>\n";
  }
  x += "      </Lanes>\n";
}

std::string channelXml(Ids& ids, const std::string& role, const std::string& dest, double volumeDb, double pan, bool mute,
                       std::string& channelId) {
  channelId = ids.next();
  const double gain = volumeDb <= -60.0 ? 0.0 : std::pow(10.0, volumeDb / 20.0);
  std::string x = std::format("   <Channel audioChannels=\"2\" role=\"{}\"{} solo=\"false\" id=\"{}\">\n", role,
                              dest.empty() ? "" : std::format(" destination=\"{}\"", dest), channelId);
  x += std::format("    <Mute value=\"{}\" id=\"{}\" name=\"Mute\"/>\n", mute ? "true" : "false", ids.next());
  x += std::format("    <Pan max=\"1.000000\" min=\"0.000000\" unit=\"normalized\" value=\"{}\" id=\"{}\" name=\"Pan\"/>\n",
                   num((std::clamp(pan, -1.0, 1.0) + 1.0) / 2.0), ids.next());
  x += std::format("    <Volume max=\"2.000000\" min=\"0.000000\" unit=\"linear\" value=\"{}\" id=\"{}\" name=\"Volume\"/>\n",
                   num(std::min(gain, 2.0)), ids.next());
  x += "   </Channel>\n";
  return x;
}

std::string color(std::uint32_t c) { return c ? std::format(" color=\"#{:06x}\"", c & 0xFFFFFF) : std::string{}; }

// ---- zip (stored: WAV hardly compresses, and every DAW reads it) ----

void put16(std::string& s, unsigned v) {
  s += static_cast<char>(v & 0xFF);
  s += static_cast<char>((v >> 8) & 0xFF);
}
void put32(std::string& s, std::uint32_t v) {
  put16(s, v & 0xFFFF);
  put16(s, v >> 16);
}

class Zip {
 public:
  explicit Zip(const fs::path& p) : f_(p, std::ios::binary | std::ios::trunc) {}
  bool ok() const { return static_cast<bool>(f_); }
  // An entry from memory.
  bool add(const std::string& name, const std::string& data) {
    const auto crc = static_cast<std::uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size())));
    header(name, crc, data.size());
    f_.write(data.data(), static_cast<std::streamsize>(data.size()));
    return ok();
  }
  // An entry from a file (read twice: its checksum first, then its bytes).
  std::expected<void, std::string> addFile(const std::string& name, const fs::path& src) {
    std::ifstream in(src, std::ios::binary);
    if (!in) return std::unexpected(std::format("cannot read {}", src.string()));
    std::vector<char> buf(1 << 20);
    uLong crc = crc32(0, nullptr, 0);
    std::uint64_t size = 0;
    while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0) {
      crc = crc32(crc, reinterpret_cast<const Bytef*>(buf.data()), static_cast<uInt>(in.gcount()));
      size += static_cast<std::uint64_t>(in.gcount());
    }
    if (size >= 0xFFFFFFFFull || offset_ + size >= 0xFFFFFFFFull) return std::unexpected("the project is over 4 GB");
    header(name, static_cast<std::uint32_t>(crc), size);
    in.clear();
    in.seekg(0);
    while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0) f_.write(buf.data(), in.gcount());
    if (!ok()) return std::unexpected("cannot write the project");
    return {};
  }
  bool finish() {
    const auto start = offset_;
    f_.write(central_.data(), static_cast<std::streamsize>(central_.size()));
    std::string end;
    put32(end, 0x06054b50);
    put16(end, 0);
    put16(end, 0);
    put16(end, count_);
    put16(end, count_);
    put32(end, static_cast<std::uint32_t>(central_.size()));
    put32(end, static_cast<std::uint32_t>(start));
    put16(end, 0);
    f_.write(end.data(), static_cast<std::streamsize>(end.size()));
    f_.close();
    return !f_.fail();
  }

 private:
  void header(const std::string& name, std::uint32_t crc, std::uint64_t size) {
    // Local header, and its entry in the central directory. Bit 11: the name is UTF-8.
    std::string h;
    put32(h, 0x04034b50);
    put16(h, 20);
    put16(h, 0x0800);
    put16(h, 0);  // stored
    put16(h, 0);
    put16(h, 0x21);  // 1980-01-01
    put32(h, crc);
    put32(h, static_cast<std::uint32_t>(size));
    put32(h, static_cast<std::uint32_t>(size));
    put16(h, static_cast<unsigned>(name.size()));
    put16(h, 0);
    h += name;
    put32(central_, 0x02014b50);
    put16(central_, 20);
    put16(central_, 20);
    put16(central_, 0x0800);
    put16(central_, 0);
    put16(central_, 0);
    put16(central_, 0x21);
    put32(central_, crc);
    put32(central_, static_cast<std::uint32_t>(size));
    put32(central_, static_cast<std::uint32_t>(size));
    put16(central_, static_cast<unsigned>(name.size()));
    put16(central_, 0);
    put16(central_, 0);
    put16(central_, 0);
    put16(central_, 0);
    put32(central_, 0);
    put32(central_, static_cast<std::uint32_t>(offset_));
    central_ += name;
    f_.write(h.data(), static_cast<std::streamsize>(h.size()));
    offset_ += h.size() + size;
    ++count_;
  }
  std::ofstream f_;
  std::string central_;
  std::uint64_t offset_ = 0;
  unsigned count_ = 0;
};

}  // namespace

std::expected<DawProjectXml, std::string> dawProjectXml(const DawExport& e) {
  gTempo = &e.tempo;
  struct Reset {
    ~Reset() { gTempo = nullptr; }
  } reset;
  Ids ids;
  DawProjectXml out;
  std::string structure, lanes;
  std::string masterChannel;
  const std::string masterTrack = ids.next();
  std::string masterXml = channelXml(ids, "master", "", e.masterDb, 0, false, masterChannel);
  std::set<std::string> files;
  for (const auto& t : e.tracks) {
    const bool hasAudio = t.audio && !t.takes.empty();
    const bool hasMidi = !t.audio && !t.events.empty();
    if (!hasAudio && !hasMidi) continue;
    const std::string name = t.audio ? (t.name.empty() ? t.id : t.name) : (e.nameOf ? e.nameOf(t.id) : t.id);
    const std::string trackId = ids.next();
    std::string channelId;
    structure += std::format("  <Track contentType=\"{}\" loaded=\"true\" id=\"{}\" name=\"{}\"{}>\n", t.audio ? "audio" : "notes",
                             trackId, esc(name), color(e.colorOf ? e.colorOf(t.id) : 0));
    structure += channelXml(ids, "regular", masterChannel, t.audio ? t.volumeDb : 0.0, t.audio ? t.pan : 0.0, t.mute, channelId);
    structure += "  </Track>\n";

    lanes += std::format("   <Lanes track=\"{}\" id=\"{}\">\n    <Clips id=\"{}\">\n", trackId, ids.next(), ids.next());
    if (hasMidi) {
      const double from = t.events.front().time, to = t.events.back().time;
      lanes += std::format("     <Clip time=\"{}\" duration=\"{}\" playStart=\"0.000000\" name=\"{}\">\n", num(at(from)),
                           num(std::max(span(from, to), 0.001)), esc(name));
      writeMidiContent(lanes, ids, t.events, from, to);
      lanes += "     </Clip>\n";
    } else {
      for (const auto& p : audioPieces(t)) {
        if (p.to - p.from <= 0) continue;
        auto info = e.audioFile ? e.audioFile(p.file) : std::nullopt;
        if (!info) return std::unexpected(std::format("cannot read {}", p.file));
        files.insert(p.file);
        // The file's own time (seconds) warped 1:1 onto beats; the clip shows from..to of it.
        const double fade = std::min(kFade, (p.to - p.from) / 4);
        lanes += std::format(
            "     <Clip time=\"{}\" duration=\"{}\" playStart=\"{}\" fadeTimeUnit=\"seconds\" fadeInTime=\"{}\" fadeOutTime=\"{}\" "
            "name=\"{}\">\n",
            num(at(p.from)), num(span(p.from, p.to)), num(span(p.fileStart, p.from)), num(fade), num(fade), esc(name));
        lanes += std::format("      <Warps contentTimeUnit=\"seconds\" id=\"{}\">\n", ids.next());
        lanes += std::format("       <Audio channels=\"{}\" sampleRate=\"{}\" duration=\"{}\" id=\"{}\">\n", info->channels,
                             info->sampleRate, num(info->seconds), ids.next());
        lanes += std::format("        <File path=\"audio/{}\"/>\n       </Audio>\n", esc(p.file));
        // A warp at the file's start and end, and at every tempo change between: the file
        // plays at its own speed whatever the tempo.
        std::vector<double> warps{0.0};
        for (const auto& sec : e.tempo.sections())
          if (sec.start > p.fileStart && sec.start < p.fileStart + info->seconds) warps.push_back(sec.start - p.fileStart);
        warps.push_back(info->seconds);
        for (const double w : warps)
          lanes += std::format("       <Warp time=\"{}\" contentTime=\"{}\"/>\n", num(span(p.fileStart, p.fileStart + w)), num(w));
        lanes += "      </Warps>\n     </Clip>\n";
      }
    }
    lanes += "    </Clips>\n   </Lanes>\n";
  }
  if (structure.empty()) return std::unexpected("nothing on the tape to export");

  auto& x = out.xml;
  x = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<Project version=\"1.0\">\n";
  x += std::format(" <Application name=\"{}\" version=\"{}\"/>\n", esc(e.application), esc(e.version));
  x += " <Transport>\n";
  const std::string tempoId = ids.next(), sigId = ids.next();
  x += std::format("  <Tempo max=\"666.000000\" min=\"20.000000\" unit=\"bpm\" value=\"{}\" id=\"{}\" name=\"Tempo\"/>\n",
                   num(std::clamp(e.tempo.bpm, 20.0, 300.0)), tempoId);
  x += std::format("  <TimeSignature denominator=\"{}\" numerator=\"{}\" id=\"{}\"/>\n", e.tempo.unit, e.tempo.beats, sigId);
  x += " </Transport>\n <Structure>\n";
  x += structure;
  x += std::format("  <Track contentType=\"audio notes\" loaded=\"true\" id=\"{}\" name=\"Master\">\n", masterTrack);
  x += masterXml;
  x += "  </Track>\n </Structure>\n";
  x += std::format(" <Arrangement id=\"{}\">\n  <Lanes timeUnit=\"beats\" id=\"{}\">\n", ids.next(), ids.next());
  x += lanes;
  x += "  </Lanes>\n";
  if (!e.tempo.changes.empty()) {  // the tempo map: a point at every section's start
    const auto secs = e.tempo.sections();
    x += std::format("  <TempoAutomation unit=\"bpm\" timeUnit=\"beats\" id=\"{}\">\n   <Target parameter=\"{}\"/>\n", ids.next(), tempoId);
    for (const auto& sec : secs)
      x += std::format("   <RealPoint time=\"{}\" value=\"{}\" interpolation=\"hold\"/>\n", num(sec.firstQuarter), num(sec.mark.bpm));
    x += "  </TempoAutomation>\n";
    x += std::format("  <TimeSignatureAutomation timeUnit=\"beats\" id=\"{}\">\n   <Target parameter=\"{}\"/>\n", ids.next(), sigId);
    for (const auto& sec : secs)
      x += std::format("   <TimeSignaturePoint time=\"{}\" numerator=\"{}\" denominator=\"{}\"/>\n", num(sec.firstQuarter), sec.mark.beats,
                       sec.mark.unit);
    x += "  </TimeSignatureAutomation>\n";
  }
  x += " </Arrangement>\n</Project>\n";
  out.audioFiles.assign(files.begin(), files.end());
  return out;
}

std::expected<void, std::string> writeDawProject(const fs::path& file, const DawExport& e) {
  auto project = dawProjectXml(e);
  if (!project) return std::unexpected(project.error());
  const std::string meta = std::format(
      "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<MetaData>\n <Title>{}</Title>\n <Comment>Exported from {} {}</Comment>\n</MetaData>\n",
      esc(e.title), esc(e.application), esc(e.version));
  const auto tmp = fs::path(file).concat(".tmp");
  {
    Zip zip(tmp);
    if (!zip.ok()) return std::unexpected(std::format("cannot write {}", file.string()));
    zip.add("metadata.xml", meta);
    zip.add("project.xml", project->xml);
    for (const auto& f : project->audioFiles)
      if (auto r = zip.addFile("audio/" + f, e.folder / f); !r) {
        std::error_code ec;
        fs::remove(tmp, ec);
        return std::unexpected(r.error());
      }
    if (!zip.finish()) return std::unexpected(std::format("cannot write {}", file.string()));
  }
  std::error_code ec;
  fs::rename(tmp, file, ec);
  if (ec) return std::unexpected(std::format("{}: {}", file.string(), ec.message()));
  return {};
}

}  // namespace tormix::midi
