/*
 * radeontest: images, comparison, PNG files, the report, the screen.
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#import <Cocoa/Cocoa.h>
#include <ApplicationServices/ApplicationServices.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"

rt_image *rt_image_new(int w, int h)
{
    rt_image *im = calloc(1, sizeof(*im));

    im->w = w;
    im->h = h;
    im->px = calloc(w * h, 4);
    return im;
}

void rt_image_free(rt_image *im)
{
    if (im) {
        free(im->px);
        free(im);
    }
}

static int px_delta(const unsigned char *p, const unsigned char *q)
{
    int c, d, m = 0;

    for (c = 0; c < 3; c++) {
        d = abs((int)p[c] - (int)q[c]);
        if (d > m) {
            m = d;
        }
    }
    return m;
}

void rt_compare(const rt_image *a, const rt_image *b, int tol, int slack,
                int *bad, int *maxdelta, rt_image *diff)
{
    int x, y, dx, dy, n = 0, worst = 0;

    for (y = 0; y < a->h; y++) {
        for (x = 0; x < a->w; x++) {
            const unsigned char *p = a->px + (y * a->w + x) * 4;
            int best = 256;

            for (dy = -slack; dy <= slack && best > tol; dy++) {
                for (dx = -slack; dx <= slack && best > tol; dx++) {
                    int xx = x + dx, yy = y + dy, d;

                    if (xx < 0 || yy < 0 || xx >= b->w || yy >= b->h) {
                        continue;
                    }
                    d = px_delta(p, b->px + (yy * b->w + xx) * 4);
                    if (d < best) {
                        best = d;
                    }
                }
            }
            if (best > worst) {
                worst = best;
            }
            if (diff) {
                unsigned char *o = diff->px + (y * diff->w + x) * 4;
                unsigned char v = best > tol ? 255 : best * 4 > 255 ? 255 :
                                  best * 4;
                o[0] = v;
                o[1] = best > tol ? 0 : v;
                o[2] = best > tol ? 0 : v;
                o[3] = 255;
            }
            if (best > tol) {
                n++;
            }
        }
    }
    *bad = n;
    *maxdelta = worst;
}

int rt_write_png(const char *path, const rt_image **ims, int n)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    int i, y, w = 0, h = 0, x0 = 0;
    NSBitmapImageRep *rep;
    NSData *png;
    unsigned char *dst;
    int ok;

    for (i = 0; i < n; i++) {
        w += ims[i]->w + (i ? 4 : 0);
        if (ims[i]->h > h) {
            h = ims[i]->h;
        }
    }
    rep = [[NSBitmapImageRep alloc]
              initWithBitmapDataPlanes:NULL pixelsWide:w pixelsHigh:h
                         bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES
                              isPlanar:NO
                        colorSpaceName:NSDeviceRGBColorSpace
                           bytesPerRow:w * 4 bitsPerPixel:32];
    dst = [rep bitmapData];
    /* a grey gap between the images */
    memset(dst, 128, w * h * 4);
    for (i = 0; i < n; i++) {
        for (y = 0; y < ims[i]->h; y++) {
            int x;

            memcpy(dst + (y * w + x0) * 4, ims[i]->px + y * ims[i]->w * 4,
                   ims[i]->w * 4);
            for (x = 0; x < ims[i]->w; x++) {
                dst[(y * w + x0 + x) * 4 + 3] = 255;
            }
        }
        x0 += ims[i]->w + 4;
    }
    png = [rep representationUsingType:NSPNGFileType properties:nil];
    ok = [png writeToFile:[NSString stringWithCString:path] atomically:NO];
    [rep release];
    [pool release];
    return ok;
}

static FILE *report;
static int failures;

void rt_report_open(const char *path)
{
    report = fopen(path, "w");
    failures = 0;
}

void rt_report(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    if (report) {
        va_start(ap, fmt);
        vfprintf(report, fmt, ap);
        va_end(ap);
        fflush(report);
    }
    fflush(stdout);
}

void rt_result(const char *group, const char *name, int pass,
               const char *fmt, ...)
{
    char buf[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (!pass) {
        failures++;
    }
    rt_report("%-4s %-3s %-22s %s\n", pass ? "PASS" : "FAIL", group, name,
              buf);
}

int rt_failures(void)
{
    return failures;
}

void rt_report_close(void)
{
    rt_report("%d failure%s\n", failures, failures == 1 ? "" : "s");
    if (report) {
        fclose(report);
    }
    report = NULL;
}

void rt_pump(double seconds)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];

    [[NSRunLoop currentRunLoop]
        runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
    [pool release];
}

/*
 * Reads a rectangle of the main screen (top left origin) from the frame
 * buffer, which the window server and the accelerator draw into.
 */
int rt_screen_grab(int x, int y, int w, int h, rt_image *im)
{
    CGDirectDisplayID d = CGMainDisplayID();
    const unsigned char *base = CGDisplayBaseAddress(d);
    int rb = CGDisplayBytesPerRow(d);
    int bpp = CGDisplayBitsPerPixel(d);
    int i, j;

    if (!base || (bpp != 32 && bpp != 16)) {
        return 0;
    }
    for (j = 0; j < h; j++) {
        const unsigned char *row = base + (y + j) * rb;
        unsigned char *o = im->px + j * im->w * 4;

        for (i = 0; i < w; i++, o += 4) {
            if (bpp == 32) {
                const unsigned char *p = row + (x + i) * 4;

                /* xRGB, big-endian */
                o[0] = p[1];
                o[1] = p[2];
                o[2] = p[3];
            } else {
                const unsigned char *p = row + (x + i) * 2;
                unsigned v = p[0] << 8 | p[1];

                /* xRRRRRGGGGGBBBBB */
                o[0] = ((v >> 10) & 31) * 255 / 31;
                o[1] = ((v >> 5) & 31) * 255 / 31;
                o[2] = (v & 31) * 255 / 31;
            }
            o[3] = 255;
        }
    }
    return 1;
}
