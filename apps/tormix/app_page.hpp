#pragma once
// A page or window of the App that keeps its own state: what it shares with the App.

#include <functional>
#include <string>
#include <string_view>
#include <utility>

#include "tormix/mixer/session.hpp"
#include "tormix/surface/layout.hpp"
#include "device_set.hpp"

namespace tormix::desktop {

struct PageShare {
  DeviceSet& devices;
  surface::LayoutStore& layouts;
  std::string& status;  // the status line
  std::function<void()> layoutChanged;  // saves it soon
  // A parameter change on a device; a failure shows in the status line.
  std::function<bool(MixerSession& s, std::string_view id, ParamValue value)> setParam;
};

class AppPage {
 protected:
  explicit AppPage(PageShare share)
      : devices_(share.devices), layouts_(share.layouts), status_(share.status),
        layoutChanged_(std::move(share.layoutChanged)), setParam_(std::move(share.setParam)) {}
  void markLayoutDirty() { layoutChanged_(); }
  bool setParam(MixerSession& s, std::string_view id, ParamValue value) { return setParam_(s, id, std::move(value)); }

  DeviceSet& devices_;
  surface::LayoutStore& layouts_;
  std::string& status_;

 private:
  std::function<void()> layoutChanged_;
  std::function<bool(MixerSession&, std::string_view, ParamValue)> setParam_;
};

}  // namespace tormix::desktop
