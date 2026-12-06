// SPDX-License-Identifier: MIT
//
// The menu bar icon (NSStatusItem). Its menu opens the window or stops the
// daemon. The daemon has no Dock icon (an accessory application).
#include "tray.hpp"

#import <AppKit/AppKit.h>

#include <atomic>
#include <vector>

namespace {
const hids::TrayActions* g_actions = nullptr;
std::atomic<bool> g_stop{false};
} // namespace

@interface HidShareTrayTarget : NSObject
- (void)open:(id)sender;
- (void)quit:(id)sender;
@end

@implementation HidShareTrayTarget
- (void)open:(id)sender {
    (void)sender;
    if (g_actions->open)
        g_actions->open();
}
- (void)quit:(id)sender {
    (void)sender;
    if (g_actions->quit)
        g_actions->quit();
}
@end

namespace hids {
namespace {

NSImage* make_image() {
    constexpr int size = 36; // 18 points at 2x
    std::vector<uint32_t> pixels = tray_icon_pixels(size);
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr
                                                                    pixelsWide:size
                                                                    pixelsHigh:size
                                                                 bitsPerSample:8
                                                               samplesPerPixel:4
                                                                      hasAlpha:YES
                                                                      isPlanar:NO
                                                                colorSpaceName:NSDeviceRGBColorSpace
                                                                   bytesPerRow:size * 4
                                                                  bitsPerPixel:32];
    unsigned char* bytes = [rep bitmapData];
    for (size_t index = 0; index < pixels.size(); ++index) {
        const uint32_t pixel = pixels[index];
        const unsigned alpha = pixel >> 24;
        const unsigned grey = pixel & 0xFFU;
        // Premultiplied, as NSBitmapImageRep keeps it.
        const auto value = static_cast<unsigned char>(grey * alpha / 255U);
        bytes[index * 4 + 0] = value;
        bytes[index * 4 + 1] = value;
        bytes[index * 4 + 2] = value;
        bytes[index * 4 + 3] = static_cast<unsigned char>(alpha);
    }
    NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(18, 18)];
    [image addRepresentation:rep];
    return image;
}

} // namespace

bool run_tray(const TrayActions& actions, std::string& why) {
    if ([NSThread isMainThread] == NO) {
        why = "the menu bar icon needs the main thread";
        return false;
    }
    g_actions = &actions;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        HidShareTrayTarget* target = [[HidShareTrayTarget alloc] init];
        NSStatusItem* item =
            [[NSStatusBar systemStatusBar] statusItemWithLength:NSSquareStatusItemLength];
        item.button.image = make_image();
        item.button.toolTip = @"hid_share";
        NSMenu* menu = [[NSMenu alloc] init];
        NSMenuItem* open = [[NSMenuItem alloc] initWithTitle:@"Open hid_share"
                                                      action:@selector(open:)
                                               keyEquivalent:@""];
        open.target = target;
        [menu addItem:open];
        [menu addItem:[NSMenuItem separatorItem]];
        NSMenuItem* quit = [[NSMenuItem alloc] initWithTitle:@"Stop hid_share"
                                                      action:@selector(quit:)
                                               keyEquivalent:@""];
        quit.target = target;
        [menu addItem:quit];
        item.menu = menu;
        if (!g_stop.load())
            [NSApp run];
        [[NSStatusBar systemStatusBar] removeStatusItem:item];
    }
    return true;
}

void stop_tray() {
    g_stop.store(true);
    dispatch_async(dispatch_get_main_queue(), ^{
      [NSApp stop:nil];
      // stop: takes effect after the next event.
      NSEvent* nudge = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                          location:NSZeroPoint
                                     modifierFlags:0
                                         timestamp:0
                                      windowNumber:0
                                           context:nil
                                           subtype:0
                                             data1:0
                                             data2:0];
      [NSApp postEvent:nudge atStart:YES];
    });
}

} // namespace hids
