#include "platform_shell.hpp"
#include "plugin_window.hpp"

#import <AppKit/AppKit.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <ServiceManagement/ServiceManagement.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <UserNotifications/UserNotifications.h>
#include <objc/runtime.h>
#include <utmpx.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <memory>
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

@interface TormixPluginWindowDelegate : NSObject <NSWindowDelegate>
@property(nonatomic) std::function<void()> onClose;
@property(nonatomic) std::function<void(int, int)> onResize;
@property(nonatomic) BOOL quiet;  // closing from code: no onClose
@end

@implementation TormixPluginWindowDelegate
- (void)windowWillClose:(NSNotification*)note {
  (void)note;
  if (!self.quiet && self.onClose) self.onClose();
}
- (void)windowDidResize:(NSNotification*)note {
  NSWindow* w = note.object;
  const NSSize size = [w contentRectForFrameRect:w.frame].size;
  if (self.onResize) self.onResize(static_cast<int>(size.width), static_cast<int>(size.height));
}
@end

namespace tormix::desktop {

struct PluginWindow {
  NSWindow* window = nil;
  TormixPluginWindowDelegate* delegate = nil;
};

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

void systemMaximizeButton(SDL_Window*, std::function<bool(float, float)>, std::function<void(int)>, std::function<void()>) {}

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

namespace {
std::function<void()>& reopenHandler() {
  static std::function<void()> f;
  return f;
}
}  // namespace

void onReopen(std::function<void()> reopen) {
  reopenHandler() = std::move(reopen);
  // Opening the running app again (the Dock, Finder, Spotlight) asks its delegate to reopen;
  // merely switching to it (Cmd-Tab, a plug-in's window) doesn't. SDL's delegate has no such
  // method: it gets one, once.
  static bool added = false;
  id delegate = NSApp.delegate;
  if (added || !delegate) return;
  added = true;
  IMP imp = imp_implementationWithBlock(^BOOL(id, NSApplication*, BOOL) {
    if (const auto& f = reopenHandler()) f();
    return YES;
  });
  class_addMethod(object_getClass(delegate), @selector(applicationShouldHandleReopen:hasVisibleWindows:), imp, "c@:@c");
}

void showInFinder(const std::string& path, bool select) {
  @autoreleasepool {
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
    if (select) [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ url ]];
    else [[NSWorkspace sharedWorkspace] openURL:url];
  }
}

std::string moveToTrash(const std::string& path) {
  @autoreleasepool {
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
    NSError* error = nil;
    if ([[NSFileManager defaultManager] trashItemAtURL:url resultingItemURL:nil error:&error]) return {};
    return error ? std::string(error.localizedDescription.UTF8String) : std::string("Couldn't move it to the Trash");
  }
}

}  // namespace tormix::desktop

// Shows Tormix's notifications while it is the active app too (macOS hides them then), and
// opens the window when one is clicked (as reopening the app does).
@interface TormixNotifications : NSObject <UNUserNotificationCenterDelegate>
@end

@implementation TormixNotifications
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
       willPresentNotification:(UNNotification*)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))done {
  (void)center;
  (void)notification;
  done(UNNotificationPresentationOptionBanner | UNNotificationPresentationOptionList);
}
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
    didReceiveNotificationResponse:(UNNotificationResponse*)response
             withCompletionHandler:(void (^)(void))done {
  (void)center;
  (void)response;
  dispatch_async(dispatch_get_main_queue(), ^{
    if (const auto& f = tormix::desktop::reopenHandler()) f();
    [NSApp activateIgnoringOtherApps:YES];
  });
  done();
}
@end

namespace tormix::desktop {

// Through UNUserNotificationCenter: macOS asks the user once whether Tormix may show them
// (System Settings > Notifications > Tormix after that). Silent: a sound could land in a
// recording. A tag is the request's identifier, so a newer one replaces the last.
void notify(const std::string& title, const std::string& text, const std::string& tag) {
  @autoreleasepool {
    if (!NSBundle.mainBundle.bundleIdentifier) return;  // not run from Tormix.app: macOS has no app to show them for
    UNUserNotificationCenter* center = UNUserNotificationCenter.currentNotificationCenter;
    static TormixNotifications* delegate = [] {
      auto* d = [[TormixNotifications alloc] init];
      UNUserNotificationCenter.currentNotificationCenter.delegate = d;
      return d;
    }();
    (void)delegate;
    UNMutableNotificationContent* content = [[UNMutableNotificationContent alloc] init];
    content.title = [NSString stringWithUTF8String:title.c_str()];
    content.body = [NSString stringWithUTF8String:text.c_str()];
    NSString* identifier = tag.empty() ? NSUUID.UUID.UUIDString : [NSString stringWithFormat:@"tormix.%s", tag.c_str()];
    UNNotificationRequest* request = [UNNotificationRequest requestWithIdentifier:identifier content:content trigger:nil];
    [center requestAuthorizationWithOptions:UNAuthorizationOptionAlert
                          completionHandler:^(BOOL granted, NSError*) {
                            if (granted) [center addNotificationRequest:request withCompletionHandler:nil];
                          }];
  }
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

PluginWindow* openPluginWindow(const std::string& title, int width, int height, bool resizable,
                               std::function<void()> onClose, std::function<void(int, int)> onResize) {
  NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable;
  if (resizable) style |= NSWindowStyleMaskResizable;
  NSWindow* win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, std::max(width, 100), std::max(height, 60))
                                              styleMask:style
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
  win.releasedWhenClosed = NO;
  win.title = [NSString stringWithUTF8String:title.c_str()];
  auto* pw = new PluginWindow;
  pw->window = win;
  pw->delegate = [[TormixPluginWindowDelegate alloc] init];
  pw->delegate.onClose = std::move(onClose);
  pw->delegate.onResize = std::move(onResize);
  win.delegate = pw->delegate;
  [win center];
  [win makeKeyAndOrderFront:nil];
  return pw;
}

void* pluginWindowView(PluginWindow* w) { return w ? (__bridge void*)w->window.contentView : nullptr; }

void resizePluginWindow(PluginWindow* w, int width, int height) {
  if (!w) return;
  w->delegate.quiet = YES;  // not the user's resize: don't send it back to the plug-in
  auto onResize = w->delegate.onResize;
  w->delegate.onResize = nullptr;
  [w->window setContentSize:NSMakeSize(width, height)];
  w->delegate.onResize = onResize;
  w->delegate.quiet = NO;
}

void setPluginWindowResizable(PluginWindow* w, bool resizable) {
  if (!w || !w->window) return;
  NSWindowStyleMask style = w->window.styleMask;
  if (resizable) style |= NSWindowStyleMaskResizable;
  else style &= ~NSWindowStyleMaskResizable;
  w->window.styleMask = style;
}

void raisePluginWindow(PluginWindow* w) {
  if (w) [w->window makeKeyAndOrderFront:nil];
}

void onPluginWindowScale(PluginWindow*, std::function<void(double)>) {}  // macOS scales views itself

void freePluginWindow(PluginWindow* w) {
  if (!w) return;
  w->window.delegate = nil;
  delete w;
}

void closePluginWindow(PluginWindow* w) {
  if (!w) return;
  w->delegate.quiet = YES;
  [w->window close];
  w->window.delegate = nil;
  delete w;
}

std::vector<std::uint8_t> capturePluginWindow(PluginWindow* w, int& width, int& height) {
  width = height = 0;
  if (!w) return {};
  NSView* view = w->window.contentView;
  const NSRect bounds = view.bounds;
  NSBitmapImageRep* rep = [view bitmapImageRepForCachingDisplayInRect:bounds];
  if (!rep) return {};
  [view cacheDisplayInRect:bounds toBitmapImageRep:rep];
  CGImageRef image = rep.CGImage;
  if (!image) return {};
  width = static_cast<int>(CGImageGetWidth(image));
  height = static_cast<int>(CGImageGetHeight(image));
  if (width <= 0 || height <= 0) return {};
  std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * height * 4);
  CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
  CGContextRef ctx = CGBitmapContextCreate(rgba.data(), width, height, 8, width * 4, space,
                                           static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) | static_cast<uint32_t>(kCGBitmapByteOrder32Big));
  CGColorSpaceRelease(space);
  if (!ctx) return {};
  CGContextDrawImage(ctx, CGRectMake(0, 0, width, height), image);
  CGContextRelease(ctx);
  // Blank (one colour nearly everywhere): the plug-in draws where this can't see.
  std::size_t same = 0;
  const auto* first = rgba.data();
  for (std::size_t i = 0; i < rgba.size(); i += 4 * 7)
    same += rgba[i] == first[0] && rgba[i + 1] == first[1] && rgba[i + 2] == first[2] ? 1 : 0;
  if (same * 4 * 7 > rgba.size() * 97 / 100) return {};
  for (std::size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;  // a window picture is opaque
  return rgba;
}

namespace {

// A CGImage as RGBA (opaque), leaving out `cropTop` rows (the title bar).
std::vector<std::uint8_t> rgbaOf(CGImageRef image, int cropTop, int& width, int& height) {
  width = static_cast<int>(CGImageGetWidth(image));
  const int full = static_cast<int>(CGImageGetHeight(image));
  height = full - cropTop;
  if (width <= 0 || height <= 0) return {};
  std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * full * 4);
  CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
  CGContextRef ctx = CGBitmapContextCreate(rgba.data(), width, full, 8, width * 4, space,
                                           static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) |
                                               static_cast<uint32_t>(kCGBitmapByteOrder32Big));
  CGColorSpaceRelease(space);
  if (!ctx) return {};
  CGContextDrawImage(ctx, CGRectMake(0, 0, width, full), image);
  CGContextRelease(ctx);
  rgba.erase(rgba.begin(), rgba.begin() + static_cast<std::ptrdiff_t>(cropTop) * width * 4);
  for (std::size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
  return rgba;
}

}  // namespace

void captureWindowAsShown(PluginWindow* w, std::function<void(std::vector<std::uint8_t>, int, int)> done) {
  if (!w) {
    done({}, 0, 0);
    return;
  }
  if (@available(macOS 14.4, *)) {
    NSWindow* win = w->window;
    const CGWindowID wid = static_cast<CGWindowID>(win.windowNumber);
    const CGFloat scale = win.backingScaleFactor;
    const NSRect frame = win.frame;
    const NSRect content = [win contentRectForFrameRect:frame];
    const int cropTop = static_cast<int>(std::lround((frame.size.height - content.size.height) * scale));
    auto finish = std::make_shared<std::function<void(std::vector<std::uint8_t>, int, int)>>(std::move(done));
    [SCShareableContent getCurrentProcessShareableContentWithCompletionHandler:^(SCShareableContent* sc, NSError* error) {
      SCWindow* target = nil;
      if (!error)
        for (SCWindow* x in sc.windows)
          if (x.windowID == wid) target = x;
      if (!target) {
        (*finish)({}, 0, 0);
        return;
      }
      SCContentFilter* filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:target];
      SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
      config.width = static_cast<size_t>(frame.size.width * scale);
      config.height = static_cast<size_t>(frame.size.height * scale);
      config.showsCursor = NO;
      config.ignoreShadowsSingleWindow = YES;
      [SCScreenshotManager captureImageWithFilter:filter
                                    configuration:config
                                completionHandler:^(CGImageRef image, NSError* err) {
                                  if (!image || err) {
                                    (*finish)({}, 0, 0);
                                    return;
                                  }
                                  int width = 0, height = 0;
                                  auto rgba = rgbaOf(image, cropTop, width, height);
                                  (*finish)(std::move(rgba), width, height);
                                }];
    }];
  } else {
    done({}, 0, 0);
  }
}

std::string chooseSaveLocation(const std::string& title, const std::string& folder, const std::string& name,
                               const std::string& extension) {
  @autoreleasepool {
    NSSavePanel* panel = [NSSavePanel savePanel];
    panel.title = [NSString stringWithUTF8String:title.c_str()];
    panel.message = panel.title;
    panel.canCreateDirectories = YES;
    panel.nameFieldStringValue = [NSString stringWithUTF8String:name.c_str()];
    if (!folder.empty()) panel.directoryURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:folder.c_str()] isDirectory:YES];
    if (!extension.empty())
      if (UTType* type = [UTType typeWithFilenameExtension:[NSString stringWithUTF8String:extension.c_str()]])
        panel.allowedContentTypes = @[ type ];
    NSWindow* key = [NSApp keyWindow];
    const NSModalResponse r = [panel runModal];
    [key makeKeyAndOrderFront:nil];
    if (r != NSModalResponseOK || !panel.URL) return {};
    return panel.URL.path.UTF8String;
  }
}

std::string chooseFolder(const std::string& title, const std::string& folder) {
  @autoreleasepool {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.title = [NSString stringWithUTF8String:title.c_str()];
    panel.message = panel.title;
    panel.canChooseDirectories = YES;
    panel.canChooseFiles = NO;
    panel.canCreateDirectories = YES;
    panel.allowsMultipleSelection = NO;
    panel.prompt = @"Choose";
    if (!folder.empty()) panel.directoryURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:folder.c_str()] isDirectory:YES];
    NSWindow* key = [NSApp keyWindow];
    const NSModalResponse r = [panel runModal];
    [key makeKeyAndOrderFront:nil];
    if (r != NSModalResponseOK || !panel.URL) return {};
    return panel.URL.path.UTF8String;
  }
}

}  // namespace tormix::desktop
