#include "mac_menu.hpp"

#import <AppKit/AppKit.h>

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

}  // namespace tormix::desktop
