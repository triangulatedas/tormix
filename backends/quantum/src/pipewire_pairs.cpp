#include "tormix/quantum/pipewire_pairs.hpp"

#include <format>

#include "tormix/quantum/usb_protocol.hpp"

namespace tormix::quantum {

namespace {

// A string for PipeWire's config (SPA JSON): quoted, with " and \ escaped.
std::string spaString(std::string_view s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out + "\"";
}

// Node names: letters, digits and a few marks only.
std::string nodeKey(std::string_view s) {
  std::string out;
  for (const char c : s) {
    const bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    out += keep ? c : '_';
  }
  return out;
}

std::string positions(const ChannelGroup& g, bool device) {
  std::string out = "[";
  for (std::size_t i = 0; i < g.channels.size(); ++i) {
    const auto side = g.channels.size() == 1 ? std::string("MONO") : std::string(i == 0 ? "FL" : "FR");
    out += std::format(" {}", device ? std::format("AUX{}", g.channels[i]) : side);
  }
  return out + " ]";
}

// One loopback: for an output, a sink the desktop plays to, into the device's channels; for an
// input, the device's channels as a source. The side at the device is passive, so the device
// isn't kept running for a pair nobody uses.
std::string loopback(const usb::Device& d, const ChannelGroup& g, bool output, int index) {
  const auto base = std::format("tormix.quantum.{}.{}.{}", nodeKey(d.serial.empty() ? d.product : d.serial),
                                output ? "out" : "in", index);
  const auto description = std::format("{} {}", d.product, g.name);
  const auto target = std::format("alsa_{}.{}.pro-{}-0", output ? "output" : "input", d.audioId, output ? "output" : "input");
  const auto virtualSide = std::format(
      "        node.name = {}\n"
      "        node.description = {}\n"
      "        media.class = {}\n"
      "        audio.position = {}\n",
      spaString(base), spaString(description), output ? "\"Audio/Sink\"" : "\"Audio/Source\"", positions(g, false));
  const auto deviceSide = std::format(
      "        node.name = {}\n"
      "        node.description = {}\n"
      "        audio.position = {}\n"
      "        target.object = {}\n"
      "        stream.dont-remix = true\n"
      "        node.passive = true\n",
      spaString(base + ".device"), spaString(description), positions(g, true), spaString(target));
  return std::format(
      "  {{ name = libpipewire-module-loopback\n"
      "    args = {{\n"
      "      node.description = {}\n"
      "      capture.props = {{\n{}      }}\n"
      "      playback.props = {{\n{}      }}\n"
      "    }}\n"
      "  }}\n",
      spaString(description), output ? virtualSide : deviceSide, output ? deviceSide : virtualSide);
}

}  // namespace

std::vector<ChannelGroup> channelGroups(const std::vector<std::string>& names) {
  std::vector<ChannelGroup> out;
  for (std::size_t i = 0; i < names.size();) {
    if (i + 1 < names.size()) {
      auto pair = usb::pairName(names[i], names[i + 1]);
      if (!pair.contains(" + ")) {
        out.push_back({std::move(pair), {static_cast<int>(i), static_cast<int>(i + 1)}});
        i += 2;
        continue;
      }
    }
    out.push_back({names[i], {static_cast<int>(i)}});
    ++i;
  }
  return out;
}

std::expected<std::string, std::string> pipewirePairsConfig(const usb::Device& d) {
  if (d.audioId.empty()) return std::unexpected(std::format("{}: its sound card isn't known to udev", d.product));
  if (d.captureChannels.empty() && d.playbackChannels.empty())
    return std::unexpected(std::format("{} names no channels", d.product));
  std::string out = std::format(
      "# The {} ({}) as stereo pairs, named from its own channel names. Written by Tormix\n"
      "# (tormix-cli quantum pairs) each time the device is plugged in; changes here don't last.\n"
      "# The pairs need the device's \"Pro Audio\" profile.\n"
      "context.properties = {{ log.level = 0 }}\n"
      "context.spa-libs = {{\n"
      "  audio.convert.* = audioconvert/libspa-audioconvert\n"
      "  support.* = support/libspa-support\n"
      "}}\n"
      "context.modules = [\n"
      "  {{ name = libpipewire-module-rt args = {{ }} flags = [ ifexists nofail ] }}\n"
      "  {{ name = libpipewire-module-protocol-native }}\n"
      "  {{ name = libpipewire-module-client-node }}\n"
      "  {{ name = libpipewire-module-adapter }}\n",
      d.product, d.serial);
  int index = 0;
  for (const auto& g : channelGroups(d.playbackChannels)) out += loopback(d, g, true, ++index);
  index = 0;
  for (const auto& g : channelGroups(d.captureChannels)) out += loopback(d, g, false, ++index);
  out += "]\n";
  return out;
}

}  // namespace tormix::quantum
