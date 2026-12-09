// An AppKit window: opens one on the desktop, draws its content into a bitmap to check that text
// really renders, and quits. Run it in the logged-in user's session, e.g. from SSH:
//   sudo launchctl asuser <uid> sudo -u <user> arm64run out/window
#import <AppKit/AppKit.h>

int main(void) {
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(200, 200, 420, 160)
                                                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
        w.title = @"arm64run: an arm64 AppKit window";
        NSTextField *label = [NSTextField labelWithString:@"Hello from Apple silicon code"];
        label.frame = NSMakeRect(20, 60, 380, 30);
        label.font = [NSFont systemFontOfSize:20];
        [w.contentView addSubview:label];
        [w makeKeyAndOrderFront:nil];
        [app activateIgnoringOtherApps:YES];
        __block int status = 1;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
            // Draw the label's text, black on white, into a bitmap and count the pixels it inked
            // (CoreText and CoreGraphics in arm64 code).
            NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:400 pixelsHigh:60
                bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
                bytesPerRow:0 bitsPerPixel:0];
            [NSGraphicsContext saveGraphicsState];
            NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
            [NSColor.whiteColor setFill];
            NSRectFill(NSMakeRect(0, 0, 400, 60));
            [label.stringValue drawAtPoint:NSMakePoint(10, 20) withAttributes:@{
                NSFontAttributeName: label.font, NSForegroundColorAttributeName: NSColor.blackColor}];
            [NSGraphicsContext restoreGraphicsState];
            long text = 0, all = (long)(rep.pixelsWide * rep.pixelsHigh);
            const unsigned char *px = rep.bitmapData;
            for (long i = 0; i < all; ++i)
                if (px[i * 4] < 128) ++text;
            printf("window visible %d on a %.0fx%.0f screen, %ld of %ld pixels drawn as text\n", w.isVisible,
                   w.screen.frame.size.width, w.screen.frame.size.height, text, all);
            status = w.isVisible && text > 100 && text < all / 2 ? 0 : 1;
            [app stop:nil];
            [app postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0
                                             timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0] atStart:YES];
        });
        [app run];
        return status;
    }
}
