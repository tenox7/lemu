/*
 * radeontest: checks the 2D and OpenGL acceleration of Mac OS X against
 * Apple's software renderer and a CPU-only reference.
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef RT_H
#define RT_H

/* an RGBA image, 8 bits a channel, top row first */
typedef struct {
    int w, h;
    unsigned char *px;
} rt_image;

rt_image *rt_image_new(int w, int h);
void rt_image_free(rt_image *im);

/*
 * Compares two images. A pixel of a is bad when no pixel of b within
 * slack pixels of it has every channel within tol; the count of bad
 * pixels goes to *bad. diff, if not NULL, gets white where a is bad.
 */
void rt_compare(const rt_image *a, const rt_image *b, int tol, int slack,
                int *bad, int *maxdelta, rt_image *diff);

/* writes the images side by side, with a gap, to a PNG file */
int rt_write_png(const char *path, const rt_image **ims, int n);

/* the report */
void rt_report_open(const char *path);
void rt_report(const char *fmt, ...);
void rt_result(const char *group, const char *name, int pass,
               const char *fmt, ...);
int rt_failures(void);
void rt_report_close(void);

/* the OpenGL scenes, and whether a renderer can draw one */
#define RT_GL_W 128
#define RT_GL_H 128

typedef struct {
    const char *name;
    int (*supported)(void);     /* NULL: always */
    void (*draw)(void);
    int tol;                    /* per channel */
    int slack;                  /* pixels of displacement allowed */
    double max_bad;             /* the fraction of bad pixels allowed */
} rt_gl_scene;

extern const rt_gl_scene rt_gl_scenes[];
extern const int rt_gl_nscenes;

void rt_gl_reset_state(void);
int rt_gl_has_extension(const char *ext);

/* the 2D checks */
void rt_2d_run(const char *outdir);
void rt_gl_run(const char *outdir);

/* the main screen as the window server shows it */
int rt_screen_grab(int x, int y, int w, int h, rt_image *im);
void rt_pump(double seconds);

#endif
