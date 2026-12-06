#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "tape_export.hpp"
#include "temp_dir.hpp"
#include "tormix/audio/audio_tape.hpp"

namespace {

namespace tx = tormix::desktop::tape_export;
using tormix::audio::Encoding;
using tormix::audio::Format;
using tormix::audio::Sound;
using tormix::midi::Message;
using tormix::midi::TapeTrack;

std::filesystem::path freshDir(const char* name) {
  const auto dir = tormix::test::tempPath(name);
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  return dir;
}

// A WAV file of `seconds` at one level, mono or stereo, 48 kHz.
void writeLevel(const std::filesystem::path& file, float level, double seconds, int channels = 1) {
  Sound s;
  s.channels = channels;
  s.rate = 48000;
  s.samples.assign(static_cast<std::size_t>(seconds * 48000) * static_cast<std::size_t>(channels), level);
  REQUIRE(tormix::audio::saveWav(file, s));
}

TapeTrack midiTrack(std::string id, bool mute = false, bool empty = false) {
  TapeTrack t;
  t.id = std::move(id);
  t.mute = mute;
  if (!empty) t.events = {{0.0, Message{0x90, 60, 100}}, {0.5, Message{0x80, 60, 0}}};
  return t;
}

// An audio track with one take: `file` from tape time 0 to `seconds`.
TapeTrack audioTrack(std::string id, std::string name, std::string file, double seconds, bool mute = false) {
  TapeTrack t;
  t.id = std::move(id);
  t.audio = true;
  t.name = std::move(name);
  t.mute = mute;
  tormix::midi::TapeTake take;
  take.id = 1;
  take.begin = take.pre = 0;
  take.end = seconds;
  take.file = std::move(file);
  t.takes.push_back(take);
  return t;
}

std::string nameOf(const std::string& id) { return "Track " + id; }

}  // namespace

TEST_CASE("tape export: a kind's extension and its file, numbered past what is there") {
  const Encoding flac{.format = Format::Flac24};
  CHECK(tx::extension(tx::Kind::Midi, flac) == "mid");
  CHECK(tx::extension(tx::Kind::Mix, flac) == "flac");
  CHECK(tx::extension(tx::Kind::Master, flac) == "flac");
  CHECK(tx::extension(tx::Kind::Project, flac) == "dawproject");
  CHECK(tx::extension(tx::Kind::Stems, flac).empty());

  const auto dir = freshDir("tormix-test-export-names");
  const Encoding wav{};
  CHECK(tx::numberedTarget(dir, "Song", tx::Kind::Midi, wav) == dir / "Song.mid");
  CHECK(tx::numberedTarget(dir, "Song", tx::Kind::Project, wav) == dir / "Song.dawproject");
  CHECK(tx::numberedTarget(dir, "Song", tx::Kind::Stems, wav) == dir / "Song stems");
  CHECK(tx::numberedTarget(dir, "Song", tx::Kind::Master, wav) == dir / "Song master.wav");
  CHECK(tx::numberedTarget(dir, "Song", tx::Kind::Mix, wav) == dir / "Song mix.wav");
  std::ofstream(dir / "Song mix.wav") << "x";
  CHECK(tx::numberedTarget(dir, "Song", tx::Kind::Mix, wav) == dir / "Song mix 2.wav");
  std::ofstream(dir / "Song mix 2.wav") << "x";
  CHECK(tx::numberedTarget(dir, "Song", tx::Kind::Mix, wav) == dir / "Song mix 3.wav");
  // Another format is another name.
  CHECK(tx::numberedTarget(dir, "Song", tx::Kind::Mix, flac) == dir / "Song mix.flac");
  std::filesystem::remove_all(dir);
}

TEST_CASE("tape export: the MIDI file holds the MIDI tracks that play, by name") {
  const std::vector<TapeTrack> tape{midiTrack("a"), midiTrack("b", true), midiTrack("c", false, true), audioTrack("in:1", "Vox", "v.wav", 1),
                                    midiTrack("d")};
  const auto tracks = tx::midiTracks(tape, nameOf);
  REQUIRE(tracks.size() == 2);
  CHECK(tracks[0].name == "Track a");
  CHECK(tracks[1].name == "Track d");
  CHECK(tracks[0].events.size() == 2);

  const auto dir = freshDir("tormix-test-export-midi");
  tormix::midi::TapeTempo tempo;
  tempo.bpm = 96;
  const auto r = tx::writeMidi(tracks, tempo, dir / "Song.mid");
  CHECK(r.written == dir / "Song.mid");
  CHECK(r.status == "Exported 2 MIDI tracks (96 BPM 4/4) to Song.mid");
  std::ifstream f(dir / "Song.mid", std::ios::binary);
  const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(f), {}};
  f.close();  // Windows can't remove a folder with an open file in it
  const auto back = tormix::midi::readSmf(bytes);
  REQUIRE(back);
  CHECK(back->size() == 4);  // both tracks' notes

  // Nowhere to write (its folder is a file): no file, says why.
  std::ofstream(dir / "a file") << "x";
  const auto bad = tx::writeMidi(tracks, tempo, dir / "a file" / "x.mid");
  CHECK(bad.written.empty());
  CHECK(bad.status.starts_with("Cannot write"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("tape export: a mix leaves muted tracks out, stems keep them - the end counts them all") {
  const std::vector<TapeTrack> tape{audioTrack("in:1", "Vox", "v.wav", 2), audioTrack("in:2", "Gtr", "g.wav", 3, true),
                                    audioTrack("in:3", "", "e.wav", 0), midiTrack("m")};
  auto mix = tx::mixJob(tape, -3, false);
  REQUIRE(mix.tracks.size() == 1);
  CHECK(mix.tracks[0].name == "Vox");
  CHECK(mix.end == doctest::Approx(3));
  CHECK(mix.masterDb == -3);
  CHECK(mix.midi);
  CHECK_FALSE(mix.stems);

  auto stems = tx::mixJob(tape, 0, true);
  REQUIRE(stems.tracks.size() == 2);
  CHECK(stems.tracks[1].name == "Gtr");
  CHECK(stems.tracks[1].mute);
  CHECK(stems.tracks[1].pieces.size() == 1);

  // A track without a name goes by its id; with no MIDI playing, nothing is noted.
  const std::vector<TapeTrack> unnamed{audioTrack("in:9", "", "u.wav", 1), midiTrack("m", true)};
  const auto u = tx::mixJob(unnamed, 0, false);
  REQUIRE(u.tracks.size() == 1);
  CHECK(u.tracks[0].name == "in:9");
  CHECK_FALSE(u.midi);
}

TEST_CASE("tape export: two WAVs mixed to one stereo file, sample for sample") {
  const auto dir = freshDir("tormix-test-export-mix");
  writeLevel(dir / "a.wav", 0.25f, 0.2);
  writeLevel(dir / "b.wav", 0.5f, 0.2);
  const std::vector<TapeTrack> tape{audioTrack("in:1", "A", "a.wav", 0.2), audioTrack("in:2", "B", "b.wav", 0.2)};
  auto job = tx::mixJob(tape, 0, false);
  job.folder = dir;
  job.target = dir / "out" / "Song mix.wav";
  std::filesystem::create_directories(job.target.parent_path());
  job.encoding = {.format = Format::WavFloat};
  const auto r = tx::renderMix(job);
  CHECK(r.written == job.target);
  CHECK(r.status.starts_with("Exported the mix (WAV 32-bit float, 0:00.2) to Song mix.wav"));
  const auto out = tormix::audio::loadWav(job.target);
  REQUIRE(out);
  CHECK(out->channels == 2);
  CHECK(out->frames() == 9600);
  // Mono takes in the middle at 0 dB play as recorded on both sides: 0.25 + 0.5.
  const std::size_t mid = 4800 * 2;
  CHECK(out->samples[mid] == doctest::Approx(0.75f));
  CHECK(out->samples[mid + 1] == doctest::Approx(0.75f));
  // Each piece fades in at its start.
  CHECK(std::abs(out->samples[0]) < 0.01f);

  // A take file that isn't there: says which.
  job.tracks[1].pieces[0].file = "gone.wav";
  const auto missing = tx::renderMix(job);
  CHECK(missing.written.empty());
  CHECK(missing.status == "Export: cannot read gone.wav");
  std::filesystem::remove_all(dir);
}

TEST_CASE("tape export: stems are one file per track, as recorded, of one length - names kept apart") {
  const auto dir = freshDir("tormix-test-export-stems");
  writeLevel(dir / "a.wav", 0.25f, 0.1);
  writeLevel(dir / "b.wav", 0.5f, 0.2, 2);
  std::vector<TapeTrack> tape{audioTrack("in:1", "Gtr", "a.wav", 0.1), audioTrack("in:2", "Gtr", "b.wav", 0.2, true)};
  tape[0].volumeDb = -12;  // stems leave the fader out
  auto job = tx::mixJob(tape, -6, true);
  job.folder = dir;
  job.target = dir / "Song stems";
  job.encoding = {.format = Format::WavFloat};
  const auto r = tx::renderMix(job);
  CHECK(r.written == job.target);
  CHECK(r.status == "Exported 2 stems (WAV 32-bit float) to Song stems");
  const auto first = tormix::audio::loadWav(job.target / "Gtr.wav");
  const auto second = tormix::audio::loadWav(job.target / "Gtr 2.wav");
  REQUIRE(first);
  REQUIRE(second);
  CHECK(first->channels == 1);  // mono stays mono
  CHECK(second->channels == 2);
  CHECK(first->frames() == second->frames());  // to the same end
  CHECK(first->samples[2400] == doctest::Approx(0.25f));
  CHECK(std::distance(std::filesystem::directory_iterator(job.target), {}) == 2);
  std::filesystem::remove_all(dir);
}

TEST_CASE("tape export: the master's plan - software instruments' parts, hardware once, tracks left out") {
  std::vector<TapeTrack> tape{audioTrack("in:1", "Vox", "v.wav", 4), midiTrack("piano"), midiTrack("strings"), midiTrack("synth"),
                              midiTrack("synth2"), midiTrack("off"), midiTrack("muted", true), midiTrack("nowhere")};
  tape[2].events = {{2.0, Message{0x90, 64, 90}}, {6.0, Message{0x80, 64, 0}}};
  tape[4].events.back().time = 9;
  auto sound = [](const std::string& id) {
    tx::TrackSound s;
    if (id == "piano" || id == "strings") s.instrument = "Synth";
    if (id == "piano") s.setup = {Message{0xC0, 5}, Message{0xF0, 1, 0xF7}};
    if (id == "strings") s.channel = 2;
    if (id == "synth" || id == "synth2" || id == "off" || id == "muted") s.device = "JV-1080", s.deviceName = "JV";
    return s;
  };
  const auto plan = tx::planMaster(tape, -2, {"off"}, sound);
  REQUIRE(plan.job.clips.size() == 1);
  CHECK(plan.job.clips[0].file == "v.wav");
  CHECK(plan.job.clips[0].masterDb == -2);
  CHECK(plan.job.end == doctest::Approx(6));  // the audio and the instruments' last events
  REQUIRE(plan.parts.size() == 1);
  const auto& part = plan.parts.at("Synth");
  // The set-up first (channel messages only), then both tracks by time; strings on channel 2.
  REQUIRE(part.size() == 5);
  CHECK(part[0].time == 0);
  CHECK(part[0].msg.status == 0xC0);
  CHECK(part[1].msg.status == 0x90);
  CHECK(part[2].time == doctest::Approx(0.5));
  CHECK(part[3].time == doctest::Approx(2));
  CHECK(part[3].msg.status == 0x91);
  REQUIRE(plan.hardware.size() == 1);
  CHECK(plan.hardware[0].port == "JV-1080");
  CHECK(plan.hardware[0].name == "JV");
  CHECK(plan.hardwareEnd == doctest::Approx(9));
}

TEST_CASE("tape export: the master leaves out an audio track a replayed device comes back on") {
  // INTEGRA-7 recorded as audio on "ch:9" and played by a MIDI track: replayed, so the recording
  // would sound twice. A guitar on another channel stays.
  std::vector<TapeTrack> tape{audioTrack("ch:9", "Integra7", "i.wav", 4), audioTrack("ch:4", "Gtr", "g.wav", 4), midiTrack("t2")};
  auto sound = [](const std::string& id) {
    tx::TrackSound s;
    if (id == "t2") s.device = "INTEGRA-7";
    return s;
  };
  auto where = [](const std::string& port) { return port == "INTEGRA-7" ? tx::DeviceReturn{"ch:9", "S/PDIF 1/2"} : tx::DeviceReturn{}; };
  CHECK(tx::replayedChannels(tape, {}, sound, where) == std::map<std::string, std::string>{{"ch:9", "INTEGRA-7"}});
  auto plan = tx::planMaster(tape, 0, {}, sound, where);
  REQUIRE(plan.job.clips.size() == 1);
  CHECK(plan.job.clips[0].file == "g.wav");
  REQUIRE(plan.hardware.size() == 1);
  // Its MIDI track off (or muted): the recording is used.
  CHECK(tx::replayedChannels(tape, {"t2"}, sound, where).empty());
  plan = tx::planMaster(tape, 0, {"t2"}, sound, where);
  CHECK(plan.job.clips.size() == 2);
  CHECK(plan.hardware.empty());
  tape[2].mute = true;
  CHECK(tx::planMaster(tape, 0, {}, sound, where).job.clips.size() == 2);
  // No return known: nothing is replaced (and the export asks where it comes back).
  tape[2].mute = false;
  CHECK(tx::planMaster(tape, 0, {}, sound).job.clips.size() == 2);
}

TEST_CASE("tape export: hardware comes back on a channel each - one channel recorded once") {
  const std::vector<tx::MasterPlan::Hardware> hw{{"JV-1080", "JV"}, {"MidiVerb", "Verb"}, {"D-50", "D-50"}};
  auto where = [](const std::string& port) {
    return port == "D-50" ? tx::DeviceReturn{"ch:3", "In 3/4"} : tx::DeviceReturn{"ch:1", "In 1/2"};
  };
  const auto in = tx::liveInputs(hw, where);
  REQUIRE(in);
  REQUIRE(in->devices.size() == 2);
  CHECK(in->devices[0].id == "export:1");
  CHECK(in->devices[0].channel == "ch:1");
  CHECK(in->devices[1].id == "export:2");
  CHECK(in->devices[1].name == "D-50");
  REQUIRE(in->capture.size() == 2);
  CHECK(in->capture[1].name == "Export D-50");
  CHECK(in->capture[1].input == "In 3/4");

  const auto none = tx::liveInputs(hw, [](const std::string&) { return tx::DeviceReturn{}; });
  REQUIRE_FALSE(none);
  CHECK(none.error() == "Export: choose where JV comes back into the interface");
}

namespace {

// The rig the real-time pass works with: a tape of its own, a transport the test moves, and an
// audio side that records into files the test writes.
struct FakeRig {
  tormix::midi::Tape tape;
  double clock = 100;  // the tape's clock
  tx::LivePass::Transport transport;
  int syncs = 0;
  bool ready = false, writing = false;
  float level = 0;
  std::vector<std::vector<tx::CaptureSide::Capture>> captures;
  std::vector<double> started;
  std::vector<tx::CaptureSide::Written> written;
  std::optional<tx::CaptureSide::ChannelMix> mix;
  tx::CaptureSide side;
  FakeRig() {
    side.setCapture = [this](std::vector<tx::CaptureSide::Capture> c) { captures.push_back(std::move(c)); };
    side.captureReady = [this] { return ready; };
    side.startCapture = [this](double at) { started.push_back(at); };
    side.stopCapture = [this] { return written; };
    side.captureWriting = [this] { return writing; };
    side.level = [this](const std::string&) { return level; };
    side.problem = [](const std::string&) { return std::string("no input In 9"); };
    side.channelMix = [this](const std::string&) { return mix; };
  }
  tx::LivePass::Rig rig() {
    return {.edit =
                [this](const tx::LivePass::TapeEdit& f) {
                  std::vector<tormix::midi::TapeOut> out;
                  f(tape, clock, out);
                },
            .sync =
                [this] {
                  ++syncs;
                  return transport;
                },
            .side = side};
  }
};

}  // namespace

TEST_CASE("tape export: the real-time pass plays from 0:00, records past the end until quiet, then renders") {
  const auto dir = freshDir("tormix-test-export-live");
  FakeRig f;
  f.tape.setMarkers({.left = 0, .right = 4, .loop = true});
  auto tempo = f.tape.tempo();
  tempo.click = true;
  f.tape.setTempo(tempo);

  tx::LivePass pass;
  tx::MasterJob job;
  job.folder = dir;
  job.end = 2;
  pass.begin(std::move(job), {{"export:1", "ch:1", "JV"}}, 2, 0);
  CHECK(pass.phase() == tx::LivePass::Phase::Waiting);

  // Not ready yet: waits.
  auto o = pass.update(f.rig(), 1);
  CHECK(pass.phase() == tx::LivePass::Phase::Waiting);
  CHECK(f.started.empty());
  // Ready: the tape plays from 0:00 without the loop and the click, the capture starts.
  f.ready = true;
  o = pass.update(f.rig(), 2);
  CHECK(pass.phase() == tx::LivePass::Phase::Running);
  CHECK(f.tape.playing());
  CHECK_FALSE(f.tape.markers().loop);
  CHECK_FALSE(f.tape.tempo().click);
  CHECK(f.started == std::vector<double>{0});

  // Before the end: progress.
  f.transport = {.position = 1, .playing = true};
  o = pass.update(f.rig(), 3);
  REQUIRE(o.progress);
  CHECK(o.progress->first == 1);
  CHECK(o.progress->second == 2);
  // Past the end and still sounding: on.
  f.level = 0.5f;
  f.transport.position = 2.5;
  o = pass.update(f.rig(), 4);
  CHECK(pass.phase() == tx::LivePass::Phase::Running);
  // Quiet for half a second: stops, the loop and click back.
  f.level = 0;
  f.transport.position = 2.8;
  o = pass.update(f.rig(), 5);
  CHECK(pass.phase() == tx::LivePass::Phase::Running);
  writeLevel(dir / "cap.wav", 0.5f, 0.1);
  f.written = {{"export:1", "cap.wav", 0}};
  f.mix = tx::CaptureSide::ChannelMix{.db = -6, .pan = 0.5};
  f.transport.position = 3.2;
  f.clock += 3.2;  // where the tape stops
  o = pass.update(f.rig(), 6);
  CHECK(o.status == "Mixing the master...");
  CHECK(pass.phase() == tx::LivePass::Phase::Closing);
  CHECK_FALSE(f.tape.playing());
  CHECK(f.tape.markers().loop);
  CHECK(f.tape.tempo().click);

  // The files still being written: waits; then the master to render, with the capture as heard.
  f.writing = true;
  o = pass.update(f.rig(), 7);
  CHECK_FALSE(o.render);
  f.writing = false;
  o = pass.update(f.rig(), 8);
  CHECK_FALSE(pass.active());
  CHECK(f.captures.back().empty());  // the inputs let go
  REQUIRE(o.render);
  REQUIRE(o.render->clips.size() == 1);
  const auto& clip = o.render->clips[0];
  CHECK(clip.file == "cap.wav");
  CHECK(clip.remove);
  CHECK(clip.name == "JV");
  CHECK(clip.volumeDb == -6);
  CHECK(clip.pan == 0.5);
  CHECK(clip.to == doctest::Approx(3.2));
  CHECK(o.render->end == doctest::Approx(3.2));

  // Rendered: the capture is read, deleted, and its level noted.
  auto master = std::move(*o.render);
  master.target = dir / "Song master.wav";
  master.encoding = {.format = Format::WavFloat};
  const auto r = tx::renderMaster(std::move(master));
  CHECK(r.written == dir / "Song master.wav");
  CHECK(r.status.find("JV recorded at -6 dB, fader -6.0 dB") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(dir / "cap.wav"));
  CHECK(tormix::audio::loadWav(dir / "Song master.wav"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("tape export: the real-time pass cancelled - waiting, stopped early, muted on the mixer, nothing recorded") {
  const auto dir = freshDir("tormix-test-export-live-cancel");
  auto start = [&](tx::LivePass& pass) {
    tx::MasterJob job;
    job.folder = dir;
    pass.begin(std::move(job), {{"export:1", "ch:1", "JV"}}, 2, 0);
  };
  SUBCASE("inputs never ready: after 8 s, says why") {
    FakeRig f;
    tx::LivePass pass;
    start(pass);
    CHECK_FALSE(pass.update(f.rig(), 7).ended);
    const auto o = pass.update(f.rig(), 9);
    CHECK(o.ended);
    CHECK(o.status == "Export: JV: no input In 9");
    CHECK_FALSE(pass.active());
  }
  SUBCASE("cancelled while waiting") {
    FakeRig f;
    tx::LivePass pass;
    start(pass);
    const auto o = pass.cancel(f.rig(), "Export cancelled");
    CHECK(o.ended);
    CHECK(o.status == "Export cancelled");
    CHECK(f.captures.size() == 1);
    CHECK_FALSE(pass.active());
  }
  SUBCASE("the tape stopped before the end: what was recorded is deleted") {
    FakeRig f;
    f.ready = true;
    tx::LivePass pass;
    start(pass);
    (void)pass.update(f.rig(), 1);  // running; nothing to show
    writeLevel(dir / "cap.wav", 0.5f, 0.1);
    f.written = {{"export:1", "cap.wav", 0}};
    f.transport = {.position = 1, .playing = false};
    auto o = pass.update(f.rig(), 2);
    CHECK_FALSE(o.ended);
    CHECK(pass.phase() == tx::LivePass::Phase::Closing);
    o = pass.update(f.rig(), 3);
    CHECK(o.ended);
    CHECK(o.status == "Export cancelled: the tape was stopped before the end");
    CHECK_FALSE(o.render);
    CHECK_FALSE(std::filesystem::exists(dir / "cap.wav"));
  }
  SUBCASE("muted on the mixer: left out, its file deleted") {
    FakeRig f;
    f.ready = true;
    tx::LivePass pass;
    start(pass);
    (void)pass.update(f.rig(), 1);
    writeLevel(dir / "cap.wav", 0.5f, 0.1);
    f.written = {{"export:1", "cap.wav", 0}};
    f.mix = tx::CaptureSide::ChannelMix{.mute = true};
    f.transport = {.position = 3, .playing = false};
    (void)pass.update(f.rig(), 2);
    const auto o = pass.update(f.rig(), 3);
    REQUIRE(o.render);
    CHECK(o.render->clips.empty());
    CHECK(o.render->note == " (JV muted on the mixer: left out)");
    CHECK_FALSE(std::filesystem::exists(dir / "cap.wav"));
  }
  SUBCASE("an input that recorded nothing") {
    FakeRig f;
    f.ready = true;
    tx::LivePass pass;
    start(pass);
    (void)pass.update(f.rig(), 1);
    f.transport = {.position = 3, .playing = false};
    (void)pass.update(f.rig(), 2);
    const auto o = pass.update(f.rig(), 3);
    CHECK(o.ended);
    CHECK(o.status == "Export: nothing was recorded from JV (ch:1): try again");
  }
  std::filesystem::remove_all(dir);
}

TEST_CASE("tape export: the project names and colours its tracks as the recorder shows them") {
  std::vector<TapeTrack> tape{midiTrack("a"), audioTrack("in:1", "Vox", "v.wav", 1)};
  tormix::midi::TapeTempo tempo;
  tempo.bpm = 100;
  const auto e = tx::projectExport(tape, -1, tempo, "Song", "1.2.3", nameOf,
                                   [](const std::string& id) { return id == "a" ? 0xFF0000u : 0u; }, "/reels/Song");
  CHECK(e.title == "Song");
  CHECK(e.application == "Tormix");
  CHECK(e.version == "1.2.3");
  CHECK(e.masterDb == -1);
  CHECK(e.tempo.bpm == 100);
  REQUIRE(e.tracks.size() == 2);
  CHECK(e.nameOf("a") == "Track a");
  CHECK(e.colorOf("a") == 0xFF0000u);
  CHECK(e.colorOf("in:1") == 0u);
  CHECK(e.folder == "/reels/Song");
  CHECK_FALSE(e.audioFile("v.wav"));  // not there
}
