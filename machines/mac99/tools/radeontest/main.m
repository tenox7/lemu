/*
 * radeontest: checks the 2D and OpenGL acceleration of Mac OS X.
 *
 *   radeontest [outdir]
 *
 * writes outdir/report.txt and a PNG for each check (the accelerated
 * picture, the reference, and their differences in red); the names of
 * the failed ones end in _FAIL. The exit status is the count of failures.
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "rt.h"

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    const char *outdir = argc > 1 ? argv[1] : "rtout";
    ProcessSerialNumber psn = { 0, kCurrentProcess };
    CGDirectDisplayID d = CGMainDisplayID();
    char path[1024];
    int skip2d = 0, skipgl = 0, i, n;

    for (i = 2; i < argc; i++) {
        skip2d |= !strcmp(argv[i], "-no2d");
        skipgl |= !strcmp(argv[i], "-nogl");
    }
    mkdir(outdir, 0755);
    snprintf(path, sizeof(path), "%s/report.txt", outdir);
    rt_report_open(path);

    /* a real application, in front, so its windows show */
    TransformProcessType(&psn, kProcessTransformToForegroundApplication);
    [NSApplication sharedApplication];
    [NSApp finishLaunching];
    SetFrontProcess(&psn);
    rt_pump(0.5);

    rt_report("radeontest: screen %dx%d, %d bits a pixel, OpenGL "
              "acceleration of the window server (Quartz Extreme) %s\n",
              (int)CGDisplayPixelsWide(d), (int)CGDisplayPixelsHigh(d),
              (int)CGDisplayBitsPerPixel(d),
              CGDisplayUsesOpenGLAcceleration(d) ? "on" : "off");
    if (!skipgl) {
        rt_gl_run(outdir);
    }
    if (!skip2d) {
        rt_2d_run(outdir);
    }
    n = rt_failures();
    rt_report_close();
    [pool release];
    return n;
}
