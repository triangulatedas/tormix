#pragma once
// The Quantum's channels as stereo pairs in PipeWire (Linux).
//
// PipeWire can drive the Quantum only with its "Pro Audio" profile: one node of 30 channels each
// way (AUX0..AUX29), since the device takes 30, 22 or 14 channels and nothing else. This splits
// those nodes into pairs the desktop can pick from ("Quantum HD 8 Main", "Quantum HD 8 ADAT In
// 1/2"), the way Ubuntu's UCM config splits a Scarlett: a loopback per pair, named from the
// device's own channel names. The config runs in a PipeWire process of its own (`pipewire -c`,
// as PipeWire's filter-chain does), started while the device is plugged in
// (installer/linux/tormix-quantum-pairs@.service).

#include <expected>
#include <string>
#include <vector>

#include "tormix/quantum/usb.hpp"

namespace tormix::quantum {

// Channels that go together: two that pair by name ("Main Left" + "Main Right", "Output 3" +
// "Output 4"), else one alone. `channels` are 0-based places in the names given.
struct ChannelGroup {
  std::string name;  // "Main", "Output 3/4", "Reamp 1"
  std::vector<int> channels;
};
[[nodiscard]] std::vector<ChannelGroup> channelGroups(const std::vector<std::string>& names);

// The config for `pipewire -c`. Needs the device's channel names and udev's id of its sound card
// (Device::audioId), which the Pro Audio nodes are named after.
[[nodiscard]] std::expected<std::string, std::string> pipewirePairsConfig(const usb::Device& device);

}  // namespace tormix::quantum
