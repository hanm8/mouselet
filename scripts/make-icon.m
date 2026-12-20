// make-icon.m - draws the Mouselet app icon into an .iconset folder.
// Build and run through `make icon`; the result res/Mouselet.icns is kept in the project.
#import <Cocoa/Cocoa.h>

static void draw(CGFloat s)
{
    // Background: macOS icon grid (824/1024 body, continuous-looking corner).
    CGFloat m = s * 100.0 / 1024.0, b = s - 2 * m, r = b * 0.225;
    NSBezierPath *bg = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(m, m, b, b) xRadius:r yRadius:r];
    // Flat fill, no gradient: flat areas compress to a far smaller PNG.
    [[NSColor colorWithSRGBRed:0.12 green:0.14 blue:0.18 alpha:1] setFill];
    [bg fill];

    // Mouse body: a white capsule.
    CGFloat w = s * 0.31, h = s * 0.50, x = (s - w) / 2, y = (s - h) / 2;
    NSBezierPath *body = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(x, y, w, h) xRadius:w / 2 yRadius:w / 2];
    [[NSColor colorWithSRGBRed:0.96 green:0.97 blue:0.98 alpha:1] setFill];
    [body fill];

    // Button split line, from the top down to the middle.
    CGFloat lw = MAX(1, s * 0.012);
    [[NSColor colorWithSRGBRed:0.07 green:0.08 blue:0.11 alpha:0.35] setFill];
    NSRectFill(NSMakeRect(s / 2 - lw / 2, y + h * 0.52, lw, h * 0.48));

    // Scroll wheel: accent-coloured capsule.
    CGFloat ww = s * 0.055, wh = s * 0.13;
    NSBezierPath *wheel = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect((s - ww) / 2, y + h * 0.62, ww, wh)
                                                          xRadius:ww / 2 yRadius:ww / 2];
    [[NSColor colorWithSRGBRed:0.16 green:0.80 blue:0.72 alpha:1] setFill];
    [wheel fill];
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc < 2) return 2;
        NSString *dir = @(argv[1]);
        struct { int px; const char *name; } v[] = {
            {16, "icon_16x16"}, {32, "icon_16x16@2x"}, {32, "icon_32x32"}, {64, "icon_32x32@2x"},
            {128, "icon_128x128"}, {256, "icon_128x128@2x"}, {256, "icon_256x256"},
        };
        for (unsigned i = 0; i < sizeof v / sizeof *v; i++) {
            int p = v[i].px;
            NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:p pixelsHigh:p
                bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
                bytesPerRow:0 bitsPerPixel:0];
            [NSGraphicsContext saveGraphicsState];
            [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:rep]];
            draw(p);
            [NSGraphicsContext restoreGraphicsState];
            NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            [png writeToFile:[NSString stringWithFormat:@"%@/%s.png", dir, v[i].name] atomically:YES];
        }
    }
    return 0;
}
