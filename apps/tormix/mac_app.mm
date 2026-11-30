#include "mac_app.hpp"

#import <AppKit/AppKit.h>
#import <ServiceManagement/ServiceManagement.h>
#include <utmpx.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <ctime>
#include <string_view>
#include <utility>

@interface TormixAboutTarget : NSObject
@property(nonatomic) std::function<void()> open;
- (void)showAbout:(id)sender;
@end

@implementation TormixAboutTarget
- (void)showAbout:(id)sender {
  (void)sender;
  if (self.open) self.open();
}
@end

namespace tormix::desktop {

namespace {

NSWindow* nsWindow(SDL_Window* window) {
  return (__bridge NSWindow*)SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                     SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
}

}  // namespace

void routeAboutMenu(std::function<void()> openAbout) {
  static TormixAboutTarget* target = nil;  // menu items don't retain their target
  if (!target) target = [[TormixAboutTarget alloc] init];
  target.open = std::move(openAbout);
  NSMenu* appMenu = [[[NSApp mainMenu] itemAtIndex:0] submenu];
  for (NSMenuItem* item in [appMenu itemArray])
    if ([item action] == @selector(orderFrontStandardAboutPanel:)) {
      [item setTarget:target];
      [item setAction:@selector(showAbout:)];
      [item setTitle:@"About Tormix"];
    }
}

void useCustomTitleBar(SDL_Window* window) {
  NSWindow* win = nsWindow(window);
  if (!win) return;
  win.titlebarAppearsTransparent = YES;
  win.titleVisibility = NSWindowTitleHidden;
  win.styleMask |= NSWindowStyleMaskFullSizeContentView;
}

float placeWindowButtons(SDL_Window* window, float toolbarHeight) {
  NSWindow* win = nsWindow(window);
  if (!win || (win.styleMask & NSWindowStyleMaskFullScreen)) return 0.0f;
  constexpr CGFloat kLeft = 14.0, kStep = 20.0, kAfter = 14.0;
  CGFloat right = 0.0;
  int i = 0;
  for (NSWindowButton kind : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
    NSButton* b = [win standardWindowButton:kind];
    NSView* bar = b.superview;
    if (!b || !bar) continue;
    NSRect f = b.frame;
    // The title bar view is not flipped: y counts from its bottom.
    const CGFloat centreFromTop = toolbarHeight > 0 ? toolbarHeight * 0.5 : bar.bounds.size.height * 0.5;
    const CGFloat y = std::max<CGFloat>(0.0, bar.bounds.size.height - centreFromTop - f.size.height * 0.5);
    NSPoint origin = NSMakePoint(kLeft + kStep * i, y);
    if (!NSEqualPoints(f.origin, origin)) [b setFrameOrigin:origin];
    right = origin.x + f.size.width;
    ++i;
  }
  return static_cast<float>(right + kAfter);
}

bool isDoubleClick() {
  NSEvent* e = [NSApp currentEvent];
  return e && e.type == NSEventTypeLeftMouseDown && e.clickCount >= 2;
}

void titleBarDoubleClick(SDL_Window* window) {
  NSWindow* win = nsWindow(window);
  if (!win) return;
  NSString* action = [[NSUserDefaults standardUserDefaults] stringForKey:@"AppleActionOnDoubleClick"];
  if ([action isEqualToString:@"Minimize"]) [win performMiniaturize:nil];
  else if (![action isEqualToString:@"None"]) [win performZoom:nil];  // the default: zoom ("Fill")
}

void showInDock(bool shown) {
  [NSApp setActivationPolicy:shown ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory];
  if (shown) [NSApp activateIgnoringOtherApps:YES];
}

void onReopen(std::function<void()> reopen) {
  static id observer = nil;
  if (observer) [[NSNotificationCenter defaultCenter] removeObserver:observer];
  observer = nil;
  if (!reopen) return;
  // Opening a running app activates it; without a window that's the only sign of it.
  observer = [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidBecomeActiveNotification
                                                               object:nil
                                                                queue:nil
                                                           usingBlock:^(NSNotification*) { reopen(); }];
}

bool startsAtLogin() { return SMAppService.mainAppService.status == SMAppServiceStatusEnabled; }

std::string setStartAtLogin(bool on) {
  NSError* error = nil;
  SMAppService* service = SMAppService.mainAppService;
  const BOOL ok = on ? [service registerAndReturnError:&error] : [service unregisterAndReturnError:&error];
  if (on && service.status == SMAppServiceStatusRequiresApproval) {
    [SMAppService openSystemSettingsLoginItems];
    return "Allow Tormix in System Settings > General > Login Items";
  }
  if (!ok && error) return error.localizedDescription.UTF8String;
  return "";
}

bool startedAtLogin() {
  // The console login's time, from the login records.
  std::time_t login = 0;
  setutxent();
  while (const utmpx* u = getutxent())
    if (u->ut_type == USER_PROCESS && std::string_view(u->ut_line) == "console") login = std::max<std::time_t>(login, u->ut_tv.tv_sec);
  endutxent();
  return login > 0 && std::time(nullptr) - login < 120;
}

}  // namespace tormix::desktop
