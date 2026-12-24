#include "loopback_sends.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>

#include "tormix/mixer/taper.hpp"
#include "tormix/platform/text.hpp"
#include "device_set.hpp"

namespace tormix::desktop {

std::map<std::string, RecorderAudio::Stream::Loopback> LoopbackSends::connect(const std::vector<RecorderView::SurfaceTrack>& tracks,
                                                                              int instrumentsPair, DeviceSet& devices,
                                                                              const SetParam& setParam) {
  auto firstNumber = [](const std::string& t) {
    int n = 0;
    bool in = false;
    for (const char c : t) {
      if (std::isdigit(static_cast<unsigned char>(c))) n = n * 10 + (c - '0'), in = true;
      else if (in) break;
    }
    return n;
  };
  std::map<std::string, RecorderAudio::Stream::Loopback> result;
  std::set<std::pair<std::string, std::string>> keep, ours;  // the sends in use, and those of them Tormix turned on
  for (const auto& t : tracks) {
    if (!t.audio || !platform::lower(t.source).starts_with("usb") || firstNumber(t.source) - 1 == instrumentsPair) continue;
    auto& out = result[t.id];
    // The track's channel: its id is "in:<device id>:<channel>" (recordId).
    const auto colon = t.id.rfind(':');
    int n = 0;
    if (!t.id.starts_with("in:") || colon <= 3 ||
        std::from_chars(t.id.data() + colon + 1, t.id.data() + t.id.size(), n).ec != std::errc{}) {
      out.why = std::format("{}: add it again from the mixer to record it", t.source);
      continue;
    }
    const auto deviceId = t.id.substr(3, colon - 3);
    MixerSession* session = devices.sessionOf(deviceId);
    if (!session) {
      out.why = std::format("The interface with {} isn't connected", t.source);
      continue;
    }
    const auto& m = *session->model();
    std::vector<int> channels{n};
    if (const auto* ch = m.input(n); ch && ch->stereoPartner) channels.push_back(*ch->stereoPartner);
    else if (t.source.contains('/')) channels.push_back(pairNeighbour(n));
    auto sendId = [](const std::string& aux, int c) { return std::format("mix.{}.input.{}.level", aux, c); };
    // A loopback that only this track sends to (connected before), else one nothing sends to.
    const Mix* chosen = nullptr;
    bool fresh = false;
    for (int pass = 0; pass < 2 && !chosen; ++pass)
      for (const auto& mix : m.mixes) {
        if (!platform::lower(mix.hardwareLabel).starts_with("loopback")) continue;
        if (std::ranges::any_of(keep, [&](const auto& k) { return k.first == deviceId && k.second.starts_with("mix." + mix.id + "."); }))
          continue;  // taken by another track this frame
        std::vector<int> senders;
        for (const auto& in : m.inputs)
          if (auto v = session->getFloat(sendId(mix.id, in.number)); v && *v > 0.001f) senders.push_back(in.number);
        const bool only = !senders.empty() && std::ranges::all_of(senders, [&](int c) { return std::ranges::contains(channels, c); });
        if ((pass == 0 && only) || (pass == 1 && senders.empty())) {
          chosen = &mix;
          fresh = pass == 1;
          break;
        }
      }
    if (!chosen) {
      out.why = std::format("To record {}, Tormix needs a loopback of {} that nothing else is sent to", t.source, m.info.name);
      continue;
    }
    const float unity = static_cast<float>(dbToFader(0.0));
    for (const int c : channels) {
      const auto id = sendId(chosen->id, c);
      if (!session->param(id)) continue;
      const auto v = session->getFloat(id);
      keep.insert({deviceId, id});
      // One the user turned on stays as it is, its level too, and isn't turned off later.
      if (v && *v > 0.001f && !sent_.contains({deviceId, id})) continue;
      ours.insert({deviceId, id});
      if (!v || std::abs(*v - unity) > 0.002f) setParam(*session, id, unity);
    }
    if (fresh) {
      // A loopback just taken: its own level at 0 dB and on, so it records what plays.
      if (session->param("mix." + chosen->id + ".level")) setParam(*session, "mix." + chosen->id + ".level", unity);
      if (session->param("mix." + chosen->id + ".mute")) setParam(*session, "mix." + chosen->id + ".mute", 0.0f);
    }
    out.input = chosen->hardwareLabel;
  }
  // Sends Tormix turned on that no track needs now: off again.
  for (const auto& [deviceId, id] : sent_) {
    if (ours.contains({deviceId, id})) continue;
    if (auto* s = devices.sessionOf(deviceId)) setParam(*s, id, 0.0f);
  }
  sent_ = std::move(ours);
  return result;
}

}  // namespace tormix::desktop
