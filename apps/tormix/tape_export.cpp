#include "tape_export.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <iterator>
#include <memory>
#include <thread>

#include "tormix/audio/audio_tape.hpp"
#include "tormix/audio/loudness.hpp"
#include "tormix/audio/rack.hpp"
#include "tormix/platform/files.hpp"
#include "tormix/platform/levels.hpp"
#include "tormix/platform/text.hpp"

namespace tormix::desktop::tape_export {
namespace {

// The export's loudness (docs/EXPORT_PLAN.md, step 3): brings a mix to the target, or only
// measures it ("as mixed"); what the status line says about it.
std::string applyLoudness(audio::Sound& s, std::optional<double> target, bool integer) {
  if (target) {
    const auto r = audio::toLoudness(s, *target);
    if (!r.after) return ", silent: no loudness to set";
    return std::format(", {:.1f} LUFS, peaks {:.1f} dBTP, {:+.1f} dB{}", *r.after, r.peakDb, r.gainDb, r.limited ? " (limited)" : "");
  }
  const auto m = audio::measureLoudness(s);
  float peak = 0;
  for (const float v : s.samples) peak = std::max(peak, std::fabs(v));
  const double db = platform::gainToDb(static_cast<double>(peak));
  const auto lufs = m.after ? std::format(", {:.1f} LUFS", *m.after) : std::string();
  if (integer && peak > 1.0f) return std::format("{}, CLIPPED: peaks {:+.1f} dBFS, turn it down {:.1f} dB", lufs, db, db);
  return std::format("{}, peaks {:.1f} dBTP", lufs, m.peakDb);
}

// The loudest sample (1 = full scale; over it is clipped in every format but float).
float peakOf(const audio::Sound& s) {
  float p = 0;
  for (const float v : s.samples) p = std::max(p, std::fabs(v));
  return p;
}

}  // namespace

std::string extension(Kind kind, const audio::Encoding& encoding) {
  switch (kind) {
    case Kind::Midi: return "mid";
    case Kind::Mix:
    case Kind::Master: return audio::extension(encoding.format);
    case Kind::Project: return "dawproject";
    case Kind::Stems: break;
  }
  return "";
}

std::filesystem::path numberedTarget(const std::filesystem::path& dir, const std::string& reel, Kind kind,
                                     const audio::Encoding& encoding) {
  const auto e = extension(kind, encoding);
  const std::string ext = e.empty() ? "" : "." + e;
  const std::string base = reel + (kind == Kind::Mix      ? " mix"
                                   : kind == Kind::Master ? " master"
                                   : kind == Kind::Stems  ? " stems"
                                                          : "");
  std::error_code ec;
  auto p = dir / (base + ext);
  for (int i = 2; std::filesystem::exists(p, ec); ++i) p = dir / std::format("{} {}{}", base, i, ext);
  return p;
}

std::string tempoText(const midi::TapeTempo& t) {
  auto s = std::format("{:g} BPM {}/{}", t.bpm, t.beats, t.unit);
  if (!t.changes.empty()) s += std::format(", {} tempo marker{}", t.changes.size(), t.changes.size() == 1 ? "" : "s");
  return s;
}

// ---------- MIDI ----------

std::vector<midi::SmfTrack> midiTracks(std::span<const midi::TapeTrack> tape, const NameOf& nameOf) {
  std::vector<midi::SmfTrack> tracks;
  for (const auto& tt : tape)
    if (!tt.audio && !tt.mute && !tt.events.empty()) tracks.push_back({nameOf(tt.id), tt.events});
  return tracks;
}

Result writeMidi(const std::vector<midi::SmfTrack>& tracks, const midi::TapeTempo& tempo, const std::filesystem::path& file) {
  const auto bytes = midi::writeSmf(tracks, tempo);
  if (!platform::writeFileAtomic(file, platform::asText(bytes))) return {std::format("Cannot write {}", file.string()), {}};
  return {std::format("Exported {} MIDI track{} ({}) to {}", tracks.size(), tracks.size() == 1 ? "" : "s", tempoText(tempo),
                      file.filename().string()),
          file};
}

// ---------- mix and stems ----------

MixJob mixJob(std::span<const midi::TapeTrack> tape, double masterDb, bool stems) {
  MixJob job;
  job.masterDb = masterDb;
  job.stems = stems;
  for (const auto& tt : tape) {
    if (!tt.audio) {
      if (!tt.mute && !tt.events.empty()) job.midi = true;
      continue;
    }
    AudioTrackJob j{tt.name.empty() ? tt.id : tt.name, tt.volumeDb, tt.pan, tt.mute, midi::audioPieces(tt)};
    for (const auto& p : j.pieces) job.end = std::max(job.end, p.to);
    if (!j.pieces.empty()) job.tracks.push_back(std::move(j));
  }
  if (!stems) std::erase_if(job.tracks, [](const AudioTrackJob& j) { return j.mute; });
  return job;
}

Result renderMix(const MixJob& job) {
  const auto how = audio::formatName(job.encoding);
  const bool integer = job.encoding.format != audio::Format::WavFloat;
  std::map<std::string, std::shared_ptr<const audio::Sound>> sounds;
  unsigned rate = 0;
  for (const auto& j : job.tracks)
    for (const auto& p : j.pieces)
      if (!sounds.contains(p.file)) {
        sounds[p.file] = audio::loadWav(job.folder / p.file);
        if (!sounds[p.file]) return {std::format("Export: cannot read {}", p.file), {}};
        if (rate == 0) rate = sounds[p.file]->rate;
      }
  auto clipsOf = [&](const AudioTrackJob& j, bool asRecorded) {
    std::vector<audio::AudioTape::Clip> clips;
    for (const auto& p : j.pieces) {
      const auto& snd = sounds[p.file];
      const auto [l, r] = asRecorded ? std::pair{1.0f, 1.0f} : audio::trackGains(j.volumeDb, j.pan, snd->channels, job.masterDb);
      clips.push_back({snd, p.fileStart, p.from, p.to, l, r});
    }
    return clips;
  };
  const char* note = job.midi ? " (without the MIDI tracks: Master has them)" : "";
  const double end = job.end;
  if (!job.stems) {
    std::vector<audio::AudioTape::Clip> all;
    for (const auto& j : job.tracks) std::ranges::move(clipsOf(j, false), std::back_inserter(all));
    const auto& file = job.target;
    auto sound = audio::render(all, rate, 0, end);
    const auto level = applyLoudness(sound, job.lufs, integer);
    if (auto e = audio::encode(file, sound, job.encoding); !e.empty()) return {std::format("Export: {}", e), {}};
    return {std::format("Exported the mix ({}, {}:{:04.1f}) to {}{}{}", how, static_cast<int>(end) / 60, std::fmod(end, 60.0),
                        file.filename().string(), level, note),
            file};
  }
  const auto& sub = job.target;
  std::error_code ec;
  std::filesystem::create_directories(sub, ec);
  if (!std::filesystem::is_directory(sub, ec)) return {std::format("Export: cannot make the folder {}", sub.string()), {}};
  std::set<std::string> used;
  std::vector<std::string> clipped;
  for (const auto& j : job.tracks) {
    int channels = 1;
    for (const auto& p : j.pieces) channels = std::max(channels, sounds[p.file]->channels);
    std::string name = platform::safeFileName(j.name);
    for (int i = 2; used.contains(name); ++i) name = std::format("{} {}", platform::safeFileName(j.name), i);
    used.insert(name);
    const auto file = sub / (name + "." + audio::extension(job.encoding.format));
    const auto sound = audio::render(clipsOf(j, true), rate, 0, end, channels);
    if (auto e = audio::encode(file, sound, job.encoding); !e.empty()) return {std::format("Export: {}", e), {}};
    if (integer && peakOf(sound) > 1.0f) clipped.push_back(j.name);
  }
  return {std::format("Exported {} stem{} ({}) to {}{}{}", job.tracks.size(), job.tracks.size() == 1 ? "" : "s", how,
                      sub.filename().string(),
                      clipped.empty() ? std::string{} : std::format(", CLIPPED: {} (as recorded; float keeps it)", clipped.front()), note),
          sub};
}

// ---------- the master ----------

std::map<std::string, std::string> replayedChannels(std::span<const midi::TapeTrack> tape, const std::set<std::string>& out,
                                                    const std::function<TrackSound(const std::string& track)>& sound,
                                                    const std::function<DeviceReturn(const std::string& port)>& where) {
  std::map<std::string, std::string> channels;
  if (!sound || !where) return channels;
  for (const auto& tt : tape) {
    if (tt.audio || tt.mute || out.contains(tt.id) || tt.events.empty()) continue;
    const auto snd = sound(tt.id);
    if (!snd.instrument.empty() || snd.device.empty()) continue;
    if (const auto r = where(snd.device); !r.channel.empty())
      channels.try_emplace(r.channel, snd.deviceName.empty() ? snd.device : snd.deviceName);
  }
  return channels;
}

MasterPlan planMaster(std::span<const midi::TapeTrack> tape, double masterDb, const std::set<std::string>& out,
                      const std::function<TrackSound(const std::string& track)>& sound,
                      const std::function<DeviceReturn(const std::string& port)>& where) {
  MasterPlan plan;
  const auto replayed = replayedChannels(tape, out, sound, where);
  auto& job = plan.job;
  auto shortOf = [](const midi::Message& m) -> std::optional<audio::ShortMessage> {
    if (m.bytes.empty() || m.status() < 0x80 || m.status() >= 0xF0) return std::nullopt;
    return audio::ShortMessage{m.status(), m.data1(), m.data2()};
  };
  for (const auto& tt : tape) {
    if (tt.mute || out.contains(tt.id)) continue;
    if (tt.audio) {
      if (replayed.contains(tt.id)) continue;  // its device plays it again
      for (const auto& p : midi::audioPieces(tt)) {
        job.clips.push_back({p.file, p.fileStart, p.from, p.to, tt.volumeDb, tt.pan, masterDb, false});
        job.end = std::max(job.end, p.to);
      }
      continue;
    }
    if (tt.events.empty()) continue;
    const auto snd = sound(tt.id);
    if (snd.instrument.empty()) {
      if (!snd.device.empty()) {
        plan.hardwareEnd = std::max(plan.hardwareEnd, tt.events.back().time);
        if (std::ranges::none_of(plan.hardware, [&](const auto& d) { return d.port == snd.device; }))
          plan.hardware.push_back({snd.device, snd.deviceName.empty() ? snd.device : snd.deviceName});
      }
      continue;
    }
    auto& list = plan.parts[snd.instrument];
    auto put = [&](double t, midi::Message m) {
      if (snd.channel > 0) m.setChannel(snd.channel);
      if (const auto sm = shortOf(m)) list.push_back({t, *sm});
    };
    for (const auto& m : snd.setup) put(0, m);  // its sound first, as when the rig loads
    for (const auto& e : tt.events) put(e.time, e.msg);
    job.end = std::max(job.end, tt.events.back().time);
  }
  for (auto& [id, list] : plan.parts) std::ranges::stable_sort(list, {}, &audio::TimedMessage::time);
  return plan;
}

std::expected<LiveInputs, std::string> liveInputs(const std::vector<MasterPlan::Hardware>& hardware,
                                                  const std::function<DeviceReturn(const std::string& port)>& where) {
  LiveInputs in;
  for (const auto& d : hardware) {
    const auto r = where(d.port);
    if (r.channel.empty()) return std::unexpected(std::format("Export: choose where {} comes back into the interface", d.name));
    if (std::ranges::any_of(in.devices, [&](const auto& x) { return x.channel == r.channel; })) continue;
    const auto id = std::format("export:{}", in.devices.size() + 1);
    in.devices.push_back({id, r.channel, d.name});
    in.capture.push_back({id, std::format("Export {}", d.name), r.input});
  }
  return in;
}

Result renderMaster(MasterJob job) {
  // Delete the captures however this ends.
  struct Cleanup {
    const MasterJob& job;
    ~Cleanup() {
      std::error_code ec;
      for (const auto& c : job.clips)
        if (c.remove) std::filesystem::remove(job.folder / c.file, ec);
    }
  } cleanup{job};
  // Plug-ins that load their sounds in the background get a moment first.
  if (!job.players.empty()) std::this_thread::sleep_for(std::chrono::seconds(1));
  std::map<std::string, std::shared_ptr<const audio::Sound>> sounds;
  std::vector<audio::AudioTape::Clip> tapeClips;
  for (const auto& c : job.clips) {
    auto& snd = sounds[c.file];
    if (!snd) snd = audio::loadWav(job.folder / c.file);
    if (!snd) return {std::format("Export: cannot read {}", c.file), {}};
    // Another rate than the export's: read between its samples, as playback does.
    const auto [l, r] = audio::trackGains(c.volumeDb, c.pan, snd->channels, c.masterDb);
    tapeClips.push_back({snd, c.fileStart, c.from, c.to, l, r});
  }
  // What came back from the hardware: its level as recorded, and its fader (a silent one is
  // a cable, a channel or a device not sending).
  for (const auto& c : job.clips) {
    if (!c.remove) continue;
    const float peak = peakOf(*sounds[c.file]);
    if (peak < 1e-4f) job.note += std::format("; {} came back SILENT: check its cable and mixer channel", c.name);
    else job.note += std::format("; {} recorded at {:.0f} dB, fader {:+.1f} dB", c.name, platform::gainToDb(static_cast<double>(peak)), c.volumeDb);
  }
  audio::Sound mix = audio::render(tapeClips, job.rate, 0, job.end);
  for (auto& [inst, events] : job.players) {
    auto played = audio::renderOffline(*inst, events, job.rate, job.end);
    if (const float g = audio::Rack::gainOf(job.instrumentsDb); g != 1.0f)  // as they play live
      for (auto& v : played.samples) v *= g;
    audio::mixInto(mix, played);
  }
  const auto level = applyLoudness(mix, job.lufs, job.encoding.format != audio::Format::WavFloat);
  if (auto e = audio::encode(job.target, mix, job.encoding); !e.empty()) return {std::format("Export: {}", e), {}};
  const double secs = static_cast<double>(mix.frames()) / job.rate;
  return {std::format("Exported the master ({}, {}:{:04.1f}) to {}{}{}", audio::formatName(job.encoding), static_cast<int>(secs) / 60,
                      std::fmod(secs, 60.0), job.target.filename().string(), level, job.note),
          job.target};
}

// ---------- the real-time pass ----------

void LivePass::begin(MasterJob job, std::vector<LiveDevice> devices, double end, double now) {
  *this = LivePass{};
  phase_ = Phase::Waiting;
  job_ = std::move(job);
  devices_ = std::move(devices);
  end_ = end;
  since_ = now;
}

void LivePass::restore(midi::Tape& tape) const {
  tape.setLoop(loop_);
  tape.setStopAtEnd(true);
  if (click_) {
    auto t = tape.tempo();
    t.click = true;
    tape.setTempo(t);
  }
}

LivePass::Outcome LivePass::cancel(const Rig& rig, const std::string& why) {
  if (phase_ == Phase::None) return {};
  cancelled_ = true;
  why_ = why;
  if (phase_ == Phase::Waiting) {
    rig.side.setCapture({});
    *this = LivePass{};
    return {.status = why, .ended = true};
  }
  if (phase_ == Phase::Running) {
    rig.edit([&](midi::Tape& tape, double now, std::vector<midi::TapeOut>& out) {
      if (tape.playing()) tape.pause(now, out);
      written_ = rig.side.stopCapture();
      restore(tape);
    });
    phase_ = Phase::Closing;
  }
  return {};
}

LivePass::Outcome LivePass::update(const Rig& rig, double now) {
  const auto& side = rig.side;
  if (phase_ == Phase::None) return {};
  if (phase_ == Phase::Waiting) {
    if (!side.captureReady || !side.captureReady()) {
      if (now - since_ < 8) return {};  // the stream may have to open first
      std::string why = "the inputs aren't ready";
      for (const auto& d : devices_)
        if (const auto p = side.problem ? side.problem(d.id) : std::string{}; !p.empty()) why = std::format("{}: {}", d.name, p);
      return cancel(rig, std::format("Export: {}", why));
    }
    // From 0:00, without the loop and the click (a MIDI click could be on a recorded module).
    rig.edit([&](midi::Tape& tape, double at, std::vector<midi::TapeOut>& out) {
      loop_ = tape.markers().loop;
      click_ = tape.tempo().click;
      tape.setLoop(false);
      tape.setStopAtEnd(false);  // on past the end, through the hardware's tail
      if (click_) {
        auto t = tape.tempo();
        t.click = false;
        tape.setTempo(t);
      }
      tape.locate(0, at, out);
      tape.play(at);
      side.startCapture(0);
    });
    phase_ = Phase::Running;
    rig.sync();
    return {};
  }
  if (phase_ == Phase::Running) {
    const auto t = rig.sync();
    const double pos = t.position;
    // Stopped before the end: cancelled. At or past it: done (as if the tail ended).
    if (t.recording || (!t.playing && pos < end_)) return cancel(rig, "Export cancelled: the tape was stopped before the end");
    const double dt = std::max(0.0, pos - lastPos_);
    lastPos_ = pos;
    if (pos < end_) return {.progress = std::pair{pos, end_}};
    // Past the end: on until every input has been quiet (-60 dB) for half a second, 10 s at most.
    float level = 0;
    for (const auto& d : devices_) level = std::max(level, side.level ? side.level(d.id) : 0.0f);
    quietFor_ = level < 0.001f ? quietFor_ + dt : 0.0;
    if (t.playing && quietFor_ < 0.5 && pos < end_ + 10) return {.progress = std::pair{end_, end_}};
    rig.edit([&](midi::Tape& tape, double at, std::vector<midi::TapeOut>& out) {
      stoppedAt_ = tape.position(at);
      if (tape.playing()) tape.pause(at, out);
      written_ = side.stopCapture();
      // An input that recorded nothing at all: say so rather than export silence.
      for (const auto& d : devices_)
        if (std::ranges::none_of(written_, [&](const auto& w) { return w.id == d.id; })) {
          cancelled_ = true;
          why_ = std::format("Export: nothing was recorded from {} ({}): try again", d.name, d.channel);
        }
      restore(tape);
      tape.locate(0, at, out);
    });
    phase_ = Phase::Closing;
    rig.sync();
    return {.status = "Mixing the master..."};
  }
  // Closing: once the files are written, mix (or, cancelled, delete them).
  if (side.captureWriting && side.captureWriting()) return {};
  side.setCapture({});
  auto job = std::move(job_);
  if (cancelled_) {
    std::error_code ec;
    for (const auto& w : written_) std::filesystem::remove(job.folder / w.file, ec);
    Outcome o{.status = why_, .ended = true};
    *this = LivePass{};
    return o;
  }
  std::vector<std::string> muted;
  for (const auto& w : written_) {
    const auto it = std::ranges::find(devices_, w.id, &LiveDevice::id);
    const auto mix = it != devices_.end() && side.channelMix ? side.channelMix(it->channel) : std::nullopt;
    // As heard: its mixer channel's fader and pan (unity in the middle when not known).
    const auto m = mix.value_or(CaptureSide::ChannelMix{});
    if (m.mute) {
      if (it != devices_.end()) muted.push_back(it->name);
      std::error_code ec;
      std::filesystem::remove(job.folder / w.file, ec);
      continue;
    }
    job.clips.push_back({w.file, w.fileStart, 0, stoppedAt_, m.db, m.pan, 0, true, it != devices_.end() ? it->name : w.id});
  }
  job.end = std::max(job.end, stoppedAt_);
  if (!muted.empty()) {
    std::string names;
    for (const auto& n : muted) names += (names.empty() ? "" : ", ") + n;
    job.note += std::format(" ({} muted on the mixer: left out)", names);
  }
  *this = LivePass{};
  return {.render = std::move(job)};
}

// ---------- the project ----------

midi::DawExport projectExport(std::vector<midi::TapeTrack> tracks, double masterDb, const midi::TapeTempo& tempo, std::string title,
                              std::string version, const NameOf& nameOf,
                              const std::function<std::uint32_t(const std::string& id)>& colorOf, std::filesystem::path folder) {
  midi::DawExport e{.title = std::move(title), .application = "Tormix", .version = std::move(version)};
  e.tracks = std::move(tracks);
  e.masterDb = masterDb;
  e.tempo = tempo;
  // Names and colours now (the recorder's), the files' formats on the export's thread.
  std::map<std::string, std::pair<std::string, std::uint32_t>> names;
  for (const auto& t : e.tracks) names[t.id] = {nameOf(t.id), colorOf(t.id)};
  e.nameOf = [names](const std::string& id) { return names.at(id).first; };
  e.colorOf = [names](const std::string& id) { return names.at(id).second; };
  e.folder = std::move(folder);
  e.audioFile = [folder = e.folder](const std::string& f) -> std::optional<midi::DawAudioFile> {
    const auto w = audio::wavInfo(folder / f);
    if (!w) return std::nullopt;
    return midi::DawAudioFile{w->channels, w->rate, w->seconds()};
  };
  return e;
}

Result writeProject(const midi::DawExport& e, const std::filesystem::path& file) {
  if (auto r = midi::writeDawProject(file, e); !r) return {std::format("Export: {}", r.error()), {}};
  return {std::format("Exported the project ({}) to {}. In Cubase 14: File > Import > DAWproject", tempoText(e.tempo),
                      file.filename().string()),
          file};
}

}  // namespace tormix::desktop::tape_export
