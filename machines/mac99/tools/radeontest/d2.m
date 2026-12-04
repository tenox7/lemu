/*
 * radeontest: 2D through the window server. Quartz and QuickDraw draw
 * into windows; the window server puts them on the screen with the card's
 * 2D engine. What the frame buffer then holds is checked against the same
 * drawing done by the CPU alone, into a bitmap.
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "rt.h"

#define W2D 200
#define H2D 160

/* the Quartz picture: fills, strokes, an image, text */
static CGImageRef pattern_image(void)
{
    static unsigned char px[32 * 32 * 4];
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef dp;
    CGImageRef im;
    int i;

    for (i = 0; i < 32 * 32; i++) {
        px[i * 4] = 255;
        px[i * 4 + 1] = (i % 32) * 8;
        px[i * 4 + 2] = (i / 32) * 8;
        px[i * 4 + 3] = ((i % 32) ^ (i / 32)) & 4 ? 255 : 0;
    }
    dp = CGDataProviderCreateWithData(NULL, px, sizeof(px), NULL);
    im = CGImageCreate(32, 32, 8, 32, 32 * 4, cs, kCGImageAlphaNoneSkipFirst,
                       dp, NULL, false, kCGRenderingIntentDefault);
    CGDataProviderRelease(dp);
    CGColorSpaceRelease(cs);
    return im;
}

static void draw_quartz(CGContextRef c, int text)
{
    CGImageRef im = pattern_image();
    int i;

    CGContextSetRGBFillColor(c, 1, 1, 1, 1);
    CGContextFillRect(c, CGRectMake(0, 0, W2D, H2D));
    for (i = 0; i < 8; i++) {
        CGContextSetRGBFillColor(c, (i & 1), (i & 2) / 2.0, (i & 4) / 4.0, 1);
        CGContextFillRect(c, CGRectMake(8 + i * 22, 8, 18, 40));
    }
    CGContextSetRGBFillColor(c, 0.2, 0.4, 0.8, 0.5);
    CGContextFillRect(c, CGRectMake(20, 20, 120, 20));
    CGContextSetShouldAntialias(c, false);
    CGContextSetRGBStrokeColor(c, 0, 0, 0, 1);
    CGContextSetLineWidth(c, 1);
    CGContextStrokeRect(c, CGRectMake(4.5, 4.5, W2D - 9, H2D - 9));
    CGContextMoveToPoint(c, 10, 60);
    CGContextAddLineToPoint(c, 190, 150);
    CGContextStrokePath(c);
    CGContextSetShouldAntialias(c, true);
    CGContextSetRGBFillColor(c, 0, 0.6, 0, 1);
    /* an ellipse: CGContextAddEllipseInRect is 10.4 */
    CGContextSaveGState(c);
    CGContextTranslateCTM(c, 160, 80);
    CGContextScaleCTM(c, 30, 20);
    CGContextAddArc(c, 0, 0, 1, 0, 2 * M_PI, 0);
    CGContextRestoreGState(c);
    CGContextFillPath(c);
    CGContextDrawImage(c, CGRectMake(20, 60, 32, 32), im);
    CGContextDrawImage(c, CGRectMake(60, 60, 64, 32), im);
    if (text) {
        CGContextSelectFont(c, "Helvetica", 18, kCGEncodingMacRoman);
        CGContextSetShouldAntialias(c, false);
        CGContextSetRGBFillColor(c, 0, 0, 0, 1);
        CGContextShowTextAtPoint(c, 12, 110, "Radeon 2D test", 14);
        CGContextSetShouldAntialias(c, true);
        CGContextSetRGBFillColor(c, 0.5, 0, 0, 1);
        CGContextShowTextAtPoint(c, 12, 132, "Quartz AaBbQq 0123", 18);
    }
    CGImageRelease(im);
}

/* draws into a CPU bitmap, rows top first */
static void reference(void (*draw)(CGContextRef, int), int text,
                      rt_image *out)
{
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    unsigned char *buf = calloc(W2D * H2D, 4);
    CGContextRef c = CGBitmapContextCreate(buf, W2D, H2D, 8, W2D * 4, cs,
                                           kCGImageAlphaNoneSkipFirst);
    int i;

    draw(c, text);
    CGContextFlush(c);
    for (i = 0; i < W2D * H2D; i++) {
        out->px[i * 4] = buf[i * 4 + 1];
        out->px[i * 4 + 1] = buf[i * 4 + 2];
        out->px[i * 4 + 2] = buf[i * 4 + 3];
        out->px[i * 4 + 3] = 255;
    }
    CGContextRelease(c);
    CGColorSpaceRelease(cs);
    free(buf);
}

@interface RTView : NSView
{
    int text;
}
- (void)setText:(int)t;
@end

@implementation RTView
- (void)setText:(int)t
{
    text = t;
}

- (void)drawRect:(NSRect)r
{
    draw_quartz([[NSGraphicsContext currentContext] graphicsPort], text);
}

- (BOOL)isOpaque
{
    return YES;
}
@end

static int screen_h(void)
{
    return CGDisplayPixelsHigh(CGMainDisplayID());
}

/* the window's content, from the frame buffer */
static int grab_window(NSWindow *win, rt_image *im)
{
    NSRect f = [win frame];

    return rt_screen_grab(f.origin.x, screen_h() - f.origin.y - f.size.height,
                          W2D, H2D, im);
}

static void rt_check(const char *name, const rt_image *got, const rt_image *ref,
                  int tol, double max_bad, const char *outdir)
{
    rt_image *diff = rt_image_new(got->w, got->h);
    int bad, maxd, pass;
    double frac;
    char path[1024];

    rt_compare(got, ref, tol, 0, &bad, &maxd, diff);
    frac = (double)bad / (got->w * got->h);
    pass = frac <= max_bad;
    rt_result("2d", name, pass, "%d bad pixels (%.2f%%), largest difference %d",
              bad, frac * 100, maxd);
    {
        const rt_image *ims[3] = { got, ref, diff };

        snprintf(path, sizeof(path), "%s/2d_%s%s.png", outdir, name,
                 pass ? "" : "_FAIL");
        rt_write_png(path, ims, 3);
    }
    rt_image_free(diff);
}

/* shifts an image as a scroll does: the uncovered part stays */
static void shift(rt_image *im, int dx, int dy)
{
    rt_image *t = rt_image_new(im->w, im->h);
    int x, y;

    memcpy(t->px, im->px, im->w * im->h * 4);
    for (y = 0; y < im->h; y++) {
        for (x = 0; x < im->w; x++) {
            int sx = x - dx, sy = y - dy;

            if (sx >= 0 && sy >= 0 && sx < im->w && sy < im->h) {
                memcpy(im->px + (y * im->w + x) * 4,
                       t->px + (sy * im->w + sx) * 4, 4);
            }
        }
    }
    rt_image_free(t);
}

static void quartz_tests(const char *outdir)
{
    NSWindow *win;
    RTView *view;
    rt_image *got = rt_image_new(W2D, H2D), *ref = rt_image_new(W2D, H2D);
    int sh = screen_h();

    win = [[NSWindow alloc]
              initWithContentRect:NSMakeRect(900, sh - 150 - H2D, W2D, H2D)
                        styleMask:NSBorderlessWindowMask
                          backing:NSBackingStoreBuffered defer:NO];
    [win setLevel:NSScreenSaverWindowLevel];
    [win setHasShadow:NO];
    view = [[RTView alloc] initWithFrame:NSMakeRect(0, 0, W2D, H2D)];
    [win setContentView:view];

    /* fills, strokes and images */
    [view setText:0];
    [win orderFront:nil];
    [win display];
    rt_pump(1.0);
    reference(draw_quartz, 0, ref);
    if (!grab_window(win, got)) {
        rt_result("2d", "screen", 0, "cannot read the frame buffer");
        goto out;
    }
    rt_check("quartz_fill_image", got, ref, 8, 0.001, outdir);

    /* text */
    [view setText:1];
    [view setNeedsDisplay:YES];
    [win display];
    rt_pump(1.0);
    reference(draw_quartz, 1, ref);
    grab_window(win, got);
    rt_check("quartz_text", got, ref, 24, 0.002, outdir);

    /* moving the window: the window server copies it on the screen */
    [win setFrameOrigin:NSMakePoint(900 + 37, sh - 150 - H2D - 23)];
    rt_pump(1.0);
    grab_window(win, got);
    rt_check("window_move", got, ref, 24, 0.002, outdir);

    /* a second window over it, then gone: the exposed part comes back */
    {
        NSWindow *cover = [[NSWindow alloc]
            initWithContentRect:NSMakeRect(960, sh - 220 - 60, 100, 60)
                      styleMask:NSBorderlessWindowMask
                        backing:NSBackingStoreBuffered defer:NO];

        [cover setLevel:NSScreenSaverWindowLevel + 1];
        [cover setBackgroundColor:[NSColor blackColor]];
        [cover orderFront:nil];
        rt_pump(0.5);
        [cover orderOut:nil];
        [cover release];
        rt_pump(1.0);
        grab_window(win, got);
        rt_check("window_expose", got, ref, 24, 0.002, outdir);
    }

    /* scrolling the view's contents */
    [view lockFocus];
    [view scrollRect:NSMakeRect(0, 0, W2D, H2D) by:NSMakeSize(17, -11)];
    [view unlockFocus];
    [win flushWindow];
    rt_pump(1.0);
    /* Cocoa's y goes up: -11 moves the picture down on the screen */
    shift(ref, 17, 11);
    grab_window(win, got);
    rt_check("view_scroll", got, ref, 24, 0.002, outdir);

out:
    [win orderOut:nil];
    [win release];
    rt_image_free(got);
    rt_image_free(ref);
}

/* the QuickDraw picture */
static void draw_qd(void)
{
    RGBColor c;
    Rect r;
    int i;

    c.red = c.green = c.blue = 0xffff;
    RGBForeColor(&c);
    SetRect(&r, 0, 0, W2D, H2D);
    PaintRect(&r);
    for (i = 0; i < 8; i++) {
        c.red = (i & 1) ? 0xffff : 0;
        c.green = (i & 2) ? 0xffff : 0;
        c.blue = (i & 4) ? 0xffff : 0x4000;
        RGBForeColor(&c);
        SetRect(&r, 8 + i * 22, 10, 26 + i * 22, 60);
        PaintRect(&r);
    }
    c.red = 0x8000; c.green = 0; c.blue = 0x8000;
    RGBForeColor(&c);
    SetRect(&r, 30, 70, 120, 130);
    PaintOval(&r);
    c.red = c.green = c.blue = 0;
    RGBForeColor(&c);
    SetRect(&r, 4, 4, W2D - 4, H2D - 4);
    FrameRect(&r);
    MoveTo(10, 150);
    LineTo(190, 70);
    TextFont(kFontIDGeneva);
    TextSize(12);
    TextMode(srcOr);
    MoveTo(130, 100);
    DrawString("\pQuickDraw");
}

static void quickdraw_tests(const char *outdir)
{
    rt_image *got = rt_image_new(W2D, H2D), *ref = rt_image_new(W2D, H2D);
    WindowRef w;
    GWorldPtr gw;
    PixMapHandle pm;
    CGrafPtr save;
    GDHandle savedev;
    Rect r, sr;
    int x, y, top = 420, left = 900;

    /* the reference, by the CPU in an offscreen GWorld */
    SetRect(&r, 0, 0, W2D, H2D);
    if (NewGWorld(&gw, 32, &r, NULL, NULL, 0) != noErr) {
        rt_result("2d", "quickdraw", 0, "NewGWorld failed");
        goto out;
    }
    GetGWorld(&save, &savedev);
    SetGWorld(gw, NULL);
    pm = GetGWorldPixMap(gw);
    LockPixels(pm);
    draw_qd();
    SetRect(&sr, 0, 0, W2D, H2D);
    {
        RgnHandle upd = NewRgn();

        ScrollRect(&sr, 13, 9, upd);
        DisposeRgn(upd);
    }
    for (y = 0; y < H2D; y++) {
        unsigned char *row = (unsigned char *)GetPixBaseAddr(pm) +
                             y * GetPixRowBytes(pm);

        for (x = 0; x < W2D; x++) {
            ref->px[(y * W2D + x) * 4] = row[x * 4 + 1];
            ref->px[(y * W2D + x) * 4 + 1] = row[x * 4 + 2];
            ref->px[(y * W2D + x) * 4 + 2] = row[x * 4 + 3];
            ref->px[(y * W2D + x) * 4 + 3] = 255;
        }
    }
    UnlockPixels(pm);
    SetGWorld(save, savedev);
    DisposeGWorld(gw);

    /* the same in a window on the screen */
    SetRect(&r, left, top, left + W2D, top + H2D);
    if (CreateNewWindow(kPlainWindowClass, kWindowNoShadowAttribute, &r,
                        &w) != noErr) {
        rt_result("2d", "quickdraw", 0, "CreateNewWindow failed");
        goto out;
    }
    SetWindowGroup(w, GetWindowGroupOfClass(kUtilityWindowClass));
    ShowWindow(w);
    SelectWindow(w);
    SetPortWindowPort(w);
    draw_qd();
    QDFlushPortBuffer(GetWindowPort(w), NULL);
    rt_pump(0.5);
    {
        RgnHandle upd = NewRgn();

        ScrollRect(&sr, 13, 9, upd);
        DisposeRgn(upd);
    }
    QDFlushPortBuffer(GetWindowPort(w), NULL);
    rt_pump(1.0);
    rt_screen_grab(left, top, W2D, H2D, got);
    rt_check("quickdraw_scroll", got, ref, 24, 0.002, outdir);
    DisposeWindow(w);
out:
    rt_image_free(got);
    rt_image_free(ref);
}

void rt_2d_run(const char *outdir)
{
    quartz_tests(outdir);
    quickdraw_tests(outdir);
}
