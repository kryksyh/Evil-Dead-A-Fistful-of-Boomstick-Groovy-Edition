#import <AppKit/AppKit.h>
#include "host/sdl/dialog.h"
#include "remap_icons.h"
#include <algorithm>

namespace {
NSString *title(const char *s) { return [NSString stringWithUTF8String:s] ?: @""; }

NSImage *picture(host::Dialog &box, double time) {
    int width = box.width, height = box.height;
    std::vector<uint32_t> pixels(size_t(width)*height);
    box.draw(pixels.data(),time);
    auto color = CGColorSpaceCreateDeviceRGB();
    auto context = CGBitmapContextCreate(pixels.data(),width,height,8,width*4,color,
        kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst);
    CGColorSpaceRelease(color);
    if (!context) return nil;
    auto image = CGBitmapContextCreateImage(context);
    CGContextRelease(context);
    NSImage *result = [[NSImage alloc] initWithCGImage:image size:NSMakeSize(width,height)];
    CGImageRelease(image);
    return result;
}
}

void host::show_dialog(Dialog &box) {
    @autoreleasepool {
        NSWindow *parent = NSApp.keyWindow ?: NSApp.mainWindow;
        NSAlert *alert = [NSAlert new];
        alert.messageText = title(box.title);
        alert.informativeText = title(box.text.c_str());
        for (int i=0; i<box.count; ++i) {
            NSButton *button = [alert addButtonWithTitle:title(box.buttons[i].text)];
            if (box.buttons[i].buttonid == 0) button.keyEquivalent = @"\e";
        }
        NSTextField *field = nil;
        NSTimer *animation = nil;
        if (box.input) {
            field = [[NSTextField alloc] initWithFrame:NSMakeRect(0,0,320,25)];
            field.placeholderString = @"Enter a cheat code";
            alert.accessoryView = field;
            alert.window.initialFirstResponder = field;
        } else if (box.draw) {
            NSImageView *view = [[NSImageView alloc] initWithFrame:NSMakeRect(0,0,box.width,box.height)];
            view.image = picture(box,0);
            for (auto &label : box.labels) {
                NSTextField *text = [NSTextField labelWithString:title(label.title.c_str())];
                text.textColor = [NSColor blackColor];
                text.drawsBackground = YES;
                text.backgroundColor = [NSColor colorWithWhite:1 alpha:.83];
                [text sizeToFit];
                [text setFrameOrigin:NSMakePoint(std::clamp<CGFloat>(label.x,0,box.width-text.frame.size.width),
                    box.height-label.y-text.frame.size.height)];
                [view addSubview:text];
            }
            alert.accessoryView = view;
            if (box.animated) {
                auto *source = &box;
                double start = NSProcessInfo.processInfo.systemUptime;
                animation = [NSTimer timerWithTimeInterval:1./24 repeats:YES block:^(NSTimer *) {
                    @autoreleasepool {
                        view.image = picture(*source, NSProcessInfo.processInfo.systemUptime-start);
                    }
                }];
                [NSRunLoop.mainRunLoop addTimer:animation forMode:NSModalPanelRunLoopMode];
            }
        }
        NSInteger index = [alert runModal] - NSAlertFirstButtonReturn;
        [animation invalidate];
        // An AppKit modal can consume the SDL window's key-up event.
        // Give keyboard focus back after the panel releases it.
        if (NSApp.isActive && parent.visible) [parent makeKeyAndOrderFront:nil];
        if (index >= 0 && index < box.count) box.choice = box.buttons[index].buttonid;
        if (field) *box.input = field.stringValue.UTF8String;
    }
}

// Build the title's private stick/keyboard glyph atlas in the same cell
// order as the translated text layout. This bitmap lives only on the GPU.
void host::button_atlas(uint32_t *pixels, bool ps, bool paused) {
    @autoreleasepool {
        constexpr int side = REMAP_ATLAS_SIDE, cell = REMAP_ICON_CELL;
        auto space = CGColorSpaceCreateDeviceRGB();
        auto ctx = CGBitmapContextCreate(pixels,side,side,8,side*4,space,
            kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
        CGColorSpaceRelease(space);
        if (!ctx) return;
        [NSGraphicsContext saveGraphicsState];
        NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:ctx flipped:NO];
        auto key = [&](int i, NSString *caption, int cells=1) {
            NSRect rect = NSMakeRect((i%8)*cell,side-(i/8+1)*cell,cell*cells,cell);
            [[NSColor colorWithWhite:.12 alpha:1] setFill];
            [[NSColor colorWithWhite:.91 alpha:1] setStroke];
            auto shape = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(rect,3,6) xRadius:9 yRadius:9];
            shape.lineWidth = 3;
            [shape fill]; [shape stroke];
            auto attrs = @{NSFontAttributeName:[NSFont boldSystemFontOfSize:caption.length>4 ? 25 : 31],
                           NSForegroundColorAttributeName:NSColor.whiteColor};
            NSSize size = [caption sizeWithAttributes:attrs];
            [caption drawAtPoint:NSMakePoint(NSMidX(rect)-size.width*.5,NSMidY(rect)-size.height*.5)
                  withAttributes:attrs];
        };
        NSArray *buttons = @[@"L",ps?@"L1":@"LB",ps?@"R1":@"RB",ps?@"L2":@"LT",ps?@"R2":@"RT",
                             @"▶",@"◀",@"→",@"←",@"↑",@"↓",@"✚"];
        for (int i=0; i<int(buttons.count); ++i) key(i,buttons[i]);
        NSArray *keys = @[@"Z",@"X",@"C",@"V",@"↑",@"↓",@"←",@"→"];
        for (int i=0; i<8; ++i) key(KEY_Z_ICON+i,keys[i]);
        key(KEY_ENTER_ICON,paused ? @"Enter" : @"Z",2); key(KEY_ESC_ICON,@"X",2); key(KEY_BACKSPACE_ICON,@"Backspace",3);
        key(KEY_Q_ICON,@"Q"); key(KEY_E_ICON,@"E"); key(KEY_TARGET_ICON,@"1"); key(KEY_SPELL_ICON,@"3");
        key(KEY_LOOK_ICON,@"I J K L",3);
        [NSGraphicsContext restoreGraphicsState];
        CGContextRelease(ctx);
    }
}
