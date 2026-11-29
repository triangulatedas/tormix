#pragma once
// macOS: the app menu's "About Tormix" opens Tormix's own About window, not the
// standard panel (so there is one About). No-op elsewhere.

#include <functional>

namespace tormix::desktop {

// Call after the window exists (SDL has built the menu by then).
void routeAboutMenu(std::function<void()> openAbout);

}  // namespace tormix::desktop
