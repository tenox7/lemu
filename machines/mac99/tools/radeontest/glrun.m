/*
 * radeontest: draws each OpenGL scene with the accelerated renderer and
 * with Apple's software renderer, and compares them.
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#import <Cocoa/Cocoa.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"

#ifndef kCGLRendererGenericID
#define kCGLRendererGenericID 0x00020200
#endif

static NSOpenGLContext *make_context(NSView *view, int software)
{
    NSOpenGLPixelFormatAttribute hw[] = {
        NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24,
        NSOpenGLPFAAlphaSize, 8, NSOpenGLPFADepthSize, 24,
        NSOpenGLPFAStencilSize, 8, NSOpenGLPFAAccelerated,
        NSOpenGLPFANoRecovery, 0
    };
    NSOpenGLPixelFormatAttribute sw[] = {
        NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24,
        NSOpenGLPFAAlphaSize, 8, NSOpenGLPFADepthSize, 24,
        NSOpenGLPFAStencilSize, 8, NSOpenGLPFARendererID,
        kCGLRendererGenericID, 0
    };
    NSOpenGLPixelFormat *pf = [[NSOpenGLPixelFormat alloc]
                                  initWithAttributes:software ? sw : hw];
    NSOpenGLContext *ctx;

    if (!pf) {
        return nil;
    }
    ctx = [[NSOpenGLContext alloc] initWithFormat:pf shareContext:nil];
    [pf release];
    [ctx setView:view];
    [ctx makeCurrentContext];
    return ctx;
}

static void read_back(rt_image *im)
{
    int y;
    unsigned char *tmp = malloc(RT_GL_W * RT_GL_H * 4);

    glReadBuffer(GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, RT_GL_W, RT_GL_H, GL_RGBA, GL_UNSIGNED_BYTE, tmp);
    /* OpenGL's rows go up */
    for (y = 0; y < RT_GL_H; y++) {
        memcpy(im->px + y * RT_GL_W * 4,
               tmp + (RT_GL_H - 1 - y) * RT_GL_W * 4, RT_GL_W * 4);
    }
    free(tmp);
}

/* draws every scene with one renderer; images[i] stays NULL if unsupported */
static void draw_all(NSView *view, int software, rt_image **images,
                     rt_image **screens, char *renderer, int len)
{
    NSOpenGLContext *ctx = make_context(view, software);
    int i;

    renderer[0] = 0;
    if (!ctx) {
        return;
    }
    snprintf(renderer, len, "%s / %s", glGetString(GL_RENDERER),
             glGetString(GL_VERSION));
    for (i = 0; i < rt_gl_nscenes; i++) {
        const rt_gl_scene *sc = &rt_gl_scenes[i];

        images[i] = NULL;
        if (getenv("RT_SCENE") && strcmp(getenv("RT_SCENE"), sc->name)) {
            continue;
        }
        rt_gl_reset_state();
        if (sc->supported && !sc->supported()) {
            continue;
        }
        sc->draw();
        glFinish();
        images[i] = rt_image_new(RT_GL_W, RT_GL_H);
        read_back(images[i]);
        /* show it too, and see what the screen got */
        [ctx flushBuffer];
        if (screens) {
            NSRect f = [[view window] frame];

            glFinish();
            rt_pump(0.2);
            screens[i] = rt_image_new(RT_GL_W, RT_GL_H);
            rt_screen_grab(f.origin.x, CGDisplayPixelsHigh(CGMainDisplayID()) -
                           f.origin.y - RT_GL_H, RT_GL_W, RT_GL_H, screens[i]);
        }
    }
    [NSOpenGLContext clearCurrentContext];
    [ctx clearDrawable];
    [ctx release];
}

void rt_gl_run(const char *outdir)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSWindow *win;
    NSView *view;
    rt_image *hw[64], *sw[64], *scr[64];
    char hwname[256], swname[256], path[1024];
    int i;

    memset(hw, 0, sizeof(hw));
    memset(sw, 0, sizeof(sw));
    memset(scr, 0, sizeof(scr));
    win = [[NSWindow alloc]
              initWithContentRect:NSMakeRect(40, 40, RT_GL_W, RT_GL_H)
                        styleMask:NSBorderlessWindowMask
                          backing:NSBackingStoreBuffered defer:NO];
    [win setLevel:NSScreenSaverWindowLevel];
    view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, RT_GL_W, RT_GL_H)];
    [win setContentView:view];
    [win orderFront:nil];
    rt_pump(0.5);

    draw_all(view, 0, hw, scr, hwname, sizeof(hwname));
    draw_all(view, 1, sw, NULL, swname, sizeof(swname));
    rt_report("GL accelerated: %s\n", hwname[0] ? hwname : "none");
    rt_report("GL software:    %s\n", swname[0] ? swname : "none");
    if (!hwname[0] || !swname[0]) {
        rt_result("gl", "contexts", 0, "no %s renderer",
                  hwname[0] ? "software" : "accelerated");
        goto out;
    }
    for (i = 0; i < rt_gl_nscenes; i++) {
        const rt_gl_scene *sc = &rt_gl_scenes[i];
        rt_image *diff;
        int bad, maxd, pass;
        double frac;

        if (!hw[i] || !sw[i]) {
            rt_report("SKIP gl  %-22s not supported by %s\n", sc->name,
                      hw[i] ? "the software renderer" :
                      "the accelerated renderer");
            continue;
        }
        diff = rt_image_new(RT_GL_W, RT_GL_H);
        rt_compare(hw[i], sw[i], sc->tol, sc->slack, &bad, &maxd, diff);
        frac = (double)bad / (RT_GL_W * RT_GL_H);
        pass = frac <= sc->max_bad;
        rt_result("gl", sc->name, pass,
                  "%d bad pixels (%.2f%%), largest difference %d", bad,
                  frac * 100, maxd);
        {
            const rt_image *ims[4] = { hw[i], sw[i], diff, scr[i] };

            snprintf(path, sizeof(path), "%s/gl_%s%s.png", outdir, sc->name,
                     pass ? "" : "_FAIL");
            rt_write_png(path, ims, scr[i] ? 4 : 3);
        }
        rt_image_free(diff);
    }
out:
    for (i = 0; i < rt_gl_nscenes; i++) {
        rt_image_free(hw[i]);
        rt_image_free(sw[i]);
        rt_image_free(scr[i]);
    }
    [win orderOut:nil];
    [pool release];
}
