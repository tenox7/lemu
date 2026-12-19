/*
 * radeontest: the OpenGL scenes. Each draws a fixed picture of
 * RT_GL_W x RT_GL_H pixels that any correct OpenGL 1.3 renderer draws
 * the same, to the tolerance its entry gives.
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <OpenGL/glu.h>
#include <math.h>
#include <string.h>
#include "rt.h"

int rt_gl_has_extension(const char *ext)
{
    const char *all = (const char *)glGetString(GL_EXTENSIONS);
    size_t n = strlen(ext);
    const char *p = all;

    while (p && (p = strstr(p, ext)) != NULL) {
        if ((p == all || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) {
            return 1;
        }
        p += n;
    }
    return 0;
}

/* back to the state of a new context, as far as the scenes change it */
void rt_gl_reset_state(void)
{
    int i;

    glViewport(0, 0, RT_GL_W, RT_GL_H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 1, 0, 1, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glClearDepth(1.0);
    glDisable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ZERO);
    glDisable(GL_FOG);
    glDisable(GL_LIGHTING);
    glDisable(GL_LIGHT0);
    glDisable(GL_LIGHT1);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_COLOR_MATERIAL);
    glDisable(GL_NORMALIZE);
    glColorMask(1, 1, 1, 1);
    glShadeModel(GL_SMOOTH);
    glPointSize(1);
    glLineWidth(1);
    for (i = 1; i >= 0; i--) {
        glActiveTextureARB(GL_TEXTURE0_ARB + i);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_TEXTURE_CUBE_MAP_ARB);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    }
    glClearColor(0, 0, 0, 1);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

static void quad(float x0, float y0, float x1, float y1, float z)
{
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex3f(x0, y0, z);
    glTexCoord2f(1, 0); glVertex3f(x1, y0, z);
    glTexCoord2f(1, 1); glVertex3f(x1, y1, z);
    glTexCoord2f(0, 1); glVertex3f(x0, y1, z);
    glEnd();
}

/* a texture of 8x8 texels: a checkerboard of two colours */
static GLuint checker_texture(const unsigned char *c0, const unsigned char *c1,
                              GLenum filter)
{
    unsigned char t[8 * 8 * 4];
    GLuint id;
    int x, y;

    for (y = 0; y < 8; y++) {
        for (x = 0; x < 8; x++) {
            memcpy(t + (y * 8 + x) * 4, ((x ^ y) & 1) ? c1 : c0, 4);
        }
    }
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, t);
    return id;
}

static const unsigned char red[4] = { 255, 0, 0, 255 };
static const unsigned char green[4] = { 0, 255, 0, 255 };
static const unsigned char blue[4] = { 0, 0, 255, 255 };
static const unsigned char white[4] = { 255, 255, 255, 255 };
static const unsigned char yellow[4] = { 255, 255, 0, 255 };
static const unsigned char grey[4] = { 64, 64, 64, 255 };

/* clears, and the depth test with two orders of drawing */
static void scene_clear_depth(void)
{
    glClearColor(0.25, 0.5, 0.75, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    /* glOrtho(-1, 1): z 0.5 is nearer than z -0.5 */
    glColor3ub(255, 0, 0);
    quad(0.1, 0.1, 0.6, 0.6, 0.5);
    glColor3ub(0, 255, 0);
    quad(0.3, 0.3, 0.9, 0.9, -0.5);     /* behind the red one */
    glDepthFunc(GL_GREATER);
    glColor3ub(0, 0, 255);
    quad(0.05, 0.7, 0.45, 0.95, 0.0);   /* in front of the cleared depth? no */
    glDepthFunc(GL_ALWAYS);
    glColor3ub(255, 255, 0);
    quad(0.7, 0.05, 0.95, 0.25, 0.9);
    /* a scissored clear */
    glEnable(GL_SCISSOR_TEST);
    glScissor(96, 96, 24, 24);
    glClearColor(1, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

/* Gouraud shading and flat shading */
static void scene_shading(void)
{
    glBegin(GL_TRIANGLES);
    glColor3ub(255, 0, 0); glVertex2f(0.05, 0.05);
    glColor3ub(0, 255, 0); glVertex2f(0.95, 0.05);
    glColor3ub(0, 0, 255); glVertex2f(0.5, 0.6);
    glEnd();
    glShadeModel(GL_FLAT);
    glBegin(GL_TRIANGLES);
    glColor3ub(255, 0, 0); glVertex2f(0.05, 0.65);
    glColor3ub(0, 255, 0); glVertex2f(0.45, 0.65);
    glColor3ub(255, 255, 255); glVertex2f(0.25, 0.95);
    glEnd();
    glShadeModel(GL_SMOOTH);
    glBegin(GL_QUADS);
    glColor3ub(0, 0, 0); glVertex2f(0.55, 0.65);
    glColor3ub(255, 255, 255); glVertex2f(0.95, 0.65);
    glColor3ub(255, 255, 255); glVertex2f(0.95, 0.95);
    glColor3ub(0, 0, 0); glVertex2f(0.55, 0.95);
    glEnd();
}

/* blending: alpha, additive, and the alpha test */
static void scene_blend(void)
{
    glClearColor(0.2, 0.2, 0.2, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColor3ub(255, 0, 0);
    quad(0.05, 0.05, 0.6, 0.6, 0);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4ub(0, 0, 255, 128);
    quad(0.3, 0.3, 0.95, 0.95, 0);
    glBlendFunc(GL_ONE, GL_ONE);
    glColor4ub(0, 100, 0, 255);
    quad(0.05, 0.65, 0.5, 0.95, 0);
    glBlendFunc(GL_DST_COLOR, GL_ZERO);
    glColor4ub(128, 255, 128, 255);
    quad(0.65, 0.05, 0.95, 0.25, 0);
    glDisable(GL_BLEND);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5);
    glBegin(GL_QUADS);
    glColor4ub(255, 255, 0, 0); glVertex2f(0.65, 0.3);
    glColor4ub(255, 255, 0, 255); glVertex2f(0.95, 0.3);
    glColor4ub(255, 255, 0, 255); glVertex2f(0.95, 0.6);
    glColor4ub(255, 255, 0, 0); glVertex2f(0.65, 0.6);
    glEnd();
}

/* linear and exponential fog on quads at three depths */
static void scene_fog(void)
{
    static const float fogc[4] = { 0.5, 0.5, 0.8, 1 };
    int i;

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 1, 0, 1, 0, 10);         /* eye z from 0 to -10 */
    glMatrixMode(GL_MODELVIEW);
    glEnable(GL_FOG);
    glFogfv(GL_FOG_COLOR, fogc);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 1);
    glFogf(GL_FOG_END, 9);
    for (i = 0; i < 3; i++) {
        glColor3ub(255, 0, 0);
        quad(0.05 + i * 0.32, 0.55, 0.3 + i * 0.32, 0.95, -2 - i * 3);
    }
    glFogi(GL_FOG_MODE, GL_EXP);
    glFogf(GL_FOG_DENSITY, 0.25);
    for (i = 0; i < 3; i++) {
        glColor3ub(0, 255, 0);
        quad(0.05 + i * 0.32, 0.05, 0.3 + i * 0.32, 0.45, -2 - i * 3);
    }
}

/* textures, nearest and bilinear, replace and modulate */
static void scene_texture(void)
{
    GLuint a = checker_texture(red, white, GL_NEAREST);
    GLuint b = checker_texture(blue, yellow, GL_LINEAR);

    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, a);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    /* 8 texels over 64 pixels: 8 pixels a texel */
    quad(0, 0, 0.5, 0.5, 0);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor3ub(128, 255, 128);
    quad(0.5, 0, 1, 0.5, 0);
    glBindTexture(GL_TEXTURE_2D, b);
    glColor3ub(255, 255, 255);
    quad(0, 0.5, 0.5, 1, 0);
    /* repeat: two tiles over the quad */
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(0.5, 0.5);
    glTexCoord2f(2, 0); glVertex2f(1, 0.5);
    glTexCoord2f(2, 2); glVertex2f(1, 1);
    glTexCoord2f(0, 2); glVertex2f(0.5, 1);
    glEnd();
    glDeleteTextures(1, &a);
    glDeleteTextures(1, &b);
}

/* each level of a 64x64 mipmap a colour: quads that pick levels 1 to 4 */
static void scene_mipmap(void)
{
    static const unsigned char cols[7][4] = {
        { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 255 },
        { 255, 255, 0, 255 }, { 0, 255, 255, 255 }, { 255, 0, 255, 255 },
        { 255, 255, 255, 255 },
    };
    unsigned char t[64 * 64 * 4];
    GLuint id;
    int l, s, i;

    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    for (l = 0, s = 64; s >= 1; l++, s /= 2) {
        for (i = 0; i < s * s; i++) {
            memcpy(t + i * 4, cols[l], 4);
        }
        glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, s, s, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, t);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    quad(0, 0, 32 / 128.0, 32 / 128.0, 0);                  /* level 1 */
    quad(0.5, 0, 0.5 + 16 / 128.0, 16 / 128.0, 0);          /* level 2 */
    quad(0, 0.5, 8 / 128.0, 0.5 + 8 / 128.0, 0);            /* level 3 */
    quad(0.5, 0.5, 0.5 + 4 / 128.0, 0.5 + 4 / 128.0, 0);    /* level 4 */
    quad(0.75, 0.75, 1.0, 1.0, 0);                          /* level 0 */
    glDeleteTextures(1, &id);
}

/* two texture units, modulated */
static void scene_multitexture(void)
{
    GLuint a = checker_texture(white, grey, GL_NEAREST);
    GLuint b;
    unsigned char t[4 * 4 * 4];
    int i;

    for (i = 0; i < 16; i++) {
        memcpy(t + i * 4, (i & 1) ? yellow : (i & 2) ? green : white, 4);
    }
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, a);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glActiveTextureARB(GL_TEXTURE1_ARB);
    glGenTextures(1, &b);
    glBindTexture(GL_TEXTURE_2D, b);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, t);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor3ub(255, 200, 255);
    glBegin(GL_QUADS);
    glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 0, 0);
    glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 0, 0);
    glVertex2f(0, 0);
    glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 1, 0);
    glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 1, 0);
    glVertex2f(1, 0);
    glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 1, 1);
    glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 1, 1);
    glVertex2f(1, 1);
    glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 0, 1);
    glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 0, 1);
    glVertex2f(0, 1);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    glDeleteTextures(1, &a);
    glDeleteTextures(1, &b);
}

static int has_dxt(void)
{
    return rt_gl_has_extension("GL_EXT_texture_compression_s3tc");
}

/* DXT1 and DXT5 textures of 16x16 texels, drawn texel for texel x4 */
static void scene_dxt(void)
{
    /* DXT1 blocks: colour 0, colour 1 (RGB565), 2 bit indices */
    unsigned char b1[16 * 8];
    unsigned char b5[16 * 16];
    GLuint id[2];
    int i;

    for (i = 0; i < 16; i++) {
        unsigned char *b = b1 + i * 8;
        unsigned c0 = 0xf800 >> (i & 3) * 0, c1 = 0x001f;

        c0 = (i & 1) ? 0xf800 : 0x07e0;        /* red or green */
        c1 = (i & 2) ? 0x001f : 0xffff;        /* blue or white */
        b[0] = c0 & 0xff; b[1] = c0 >> 8;
        b[2] = c1 & 0xff; b[3] = c1 >> 8;
        /* rows: 0 0 0 0, 1 1 1 1, 2 2 2 2, 3 3 3 3 (c0 > c1: 4 colours) */
        b[4] = 0x00; b[5] = 0x55; b[6] = 0xaa; b[7] = 0xff;
    }
    for (i = 0; i < 16; i++) {
        unsigned char *b = b5 + i * 16;
        unsigned c0 = (i & 1) ? 0xffe0 : 0x07ff, c1 = 0x0000;

        /* alpha 255 and 0, indices: left half 0 (255), right half 1 (0) */
        b[0] = 255; b[1] = 0;
        b[2] = 0x48; b[3] = 0x92; b[4] = 0x24;   /* 0 0 1 1 per row */
        b[5] = 0x48; b[6] = 0x92; b[7] = 0x24;
        b[8] = c0 & 0xff; b[9] = c0 >> 8;
        b[10] = c1 & 0xff; b[11] = c1 >> 8;
        b[12] = 0x00; b[13] = 0x00; b[14] = 0x00; b[15] = 0x00;
    }
    glGenTextures(2, id);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBindTexture(GL_TEXTURE_2D, id[0]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glCompressedTexImage2DARB(GL_TEXTURE_2D, 0,
                              GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 16, 16, 0,
                              sizeof(b1), b1);
    quad(0, 0, 0.5, 0.5, 0);
    glBindTexture(GL_TEXTURE_2D, id[1]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glCompressedTexImage2DARB(GL_TEXTURE_2D, 0,
                              GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 16, 16, 0,
                              sizeof(b5), b5);
    glClearColor(0.5, 0, 0.5, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    quad(0.5, 0.5, 1, 1, 0);
    glDisable(GL_BLEND);
    glDeleteTextures(2, id);
}

static int has_cube(void)
{
    return rt_gl_has_extension("GL_ARB_texture_cube_map") ||
           rt_gl_has_extension("GL_EXT_texture_cube_map");
}

/* a cube map with a colour a face, sampled along each axis */
static void scene_cubemap(void)
{
    static const unsigned char cols[6][4] = {
        { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 255 },
        { 255, 255, 0, 255 }, { 0, 255, 255, 255 }, { 255, 0, 255, 255 },
    };
    static const float dir[6][3] = {
        { 1, 0.2, 0.1 }, { -1, -0.1, 0.2 }, { 0.1, 1, -0.2 },
        { -0.2, -1, 0.1 }, { 0.2, 0.1, 1 }, { -0.1, -0.2, -1 },
    };
    unsigned char t[8 * 8 * 4];
    GLuint id;
    int f, i;

    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_CUBE_MAP_ARB, id);
    for (f = 0; f < 6; f++) {
        for (i = 0; i < 64; i++) {
            memcpy(t + i * 4, cols[f], 4);
        }
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X_ARB + f, 0, GL_RGBA, 8, 8,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, t);
    }
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_MIN_FILTER,
                    GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_MAG_FILTER,
                    GL_NEAREST);
    glEnable(GL_TEXTURE_CUBE_MAP_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    for (f = 0; f < 6; f++) {
        float x = (f % 3) / 3.0 + 0.02, y = (f / 3) / 2.0 + 0.02;

        glBegin(GL_QUADS);
        glTexCoord3fv(dir[f]); glVertex2f(x, y);
        glTexCoord3fv(dir[f]); glVertex2f(x + 0.29, y);
        glTexCoord3fv(dir[f]); glVertex2f(x + 0.29, y + 0.45);
        glTexCoord3fv(dir[f]); glVertex2f(x, y + 0.45);
        glEnd();
    }
    glDisable(GL_TEXTURE_CUBE_MAP_ARB);
    glDeleteTextures(1, &id);
}

/* hardware transform and lighting: lit spheres, two lights */
static void scene_lighting(void)
{
    static const float amb[4] = { 0.1, 0.1, 0.1, 1 };
    static const float dif0[4] = { 1, 0.8, 0.6, 1 };
    static const float pos0[4] = { 1, 1, 1, 0 };
    static const float dif1[4] = { 0.2, 0.4, 1, 1 };
    static const float pos1[4] = { -2, -1, 2, 1 };
    static const float spec[4] = { 1, 1, 1, 1 };
    GLUquadric *q = gluNewQuadric();

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(40, 1, 1, 20);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    gluLookAt(0, 0, 6, 0, 0, 0, 0, 1, 0);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_LIGHT1);
    glEnable(GL_NORMALIZE);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif0);
    glLightfv(GL_LIGHT0, GL_SPECULAR, spec);
    glLightfv(GL_LIGHT0, GL_POSITION, pos0);
    glLightfv(GL_LIGHT1, GL_DIFFUSE, dif1);
    glLightfv(GL_LIGHT1, GL_POSITION, pos1);
    glMaterialfv(GL_FRONT, GL_SPECULAR, spec);
    glMaterialf(GL_FRONT, GL_SHININESS, 20);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT, GL_AMBIENT_AND_DIFFUSE);
    glColor3ub(200, 200, 200);
    glPushMatrix();
    glTranslatef(-0.9, 0.6, 0);
    gluSphere(q, 0.8, 32, 24);
    glPopMatrix();
    glColor3ub(255, 64, 64);
    glPushMatrix();
    glTranslatef(0.9, -0.6, -1);
    glScalef(1.2, 0.8, 1);
    gluSphere(q, 0.8, 32, 24);
    glPopMatrix();
    gluDeleteQuadric(q);
}

/* the stencil test: a triangle marks the stencil, quads test it */
static void scene_stencil(void)
{
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 1, 0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glColorMask(0, 0, 0, 0);
    glBegin(GL_TRIANGLES);
    glVertex2f(0.1, 0.1);
    glVertex2f(0.9, 0.1);
    glVertex2f(0.5, 0.9);
    glEnd();
    glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
    quad(0.0, 0.4, 1.0, 0.6, 0);        /* 2 inside the triangle, 1 out */
    glColorMask(1, 1, 1, 1);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glColor3ub(255, 0, 0);
    quad(0, 0, 1, 1, 0);
    glStencilFunc(GL_EQUAL, 2, 0xff);
    glColor3ub(0, 255, 0);
    quad(0, 0, 1, 1, 0);
    glStencilFunc(GL_EQUAL, 0, 0xff);
    glColor3ub(0, 0, 128);
    quad(0, 0, 1, 1, 0);
}

/* lines, a line strip, a loop and points of two sizes */
static void scene_lines_points(void)
{
    int i;

    glColor3ub(255, 255, 255);
    glBegin(GL_LINES);
    for (i = 0; i < 8; i++) {
        glVertex2f(0.05, 0.05 + i * 0.05);
        glVertex2f(0.45, 0.05 + i * 0.06);
    }
    glEnd();
    glColor3ub(0, 255, 0);
    glBegin(GL_LINE_STRIP);
    for (i = 0; i < 10; i++) {
        glVertex2f(0.55 + (i & 1) * 0.4, 0.05 + i * 0.045);
    }
    glEnd();
    glBegin(GL_LINE_LOOP);
    glColor3ub(255, 0, 0); glVertex2f(0.1, 0.6);
    glColor3ub(0, 0, 255); glVertex2f(0.4, 0.6);
    glColor3ub(255, 255, 0); glVertex2f(0.25, 0.9);
    glEnd();
    glColor3ub(255, 128, 0);
    glBegin(GL_POINTS);
    for (i = 0; i < 10; i++) {
        glVertex2f(0.55 + i * 0.04, 0.6);
    }
    glEnd();
    glPointSize(4);
    glColor3ub(0, 255, 255);
    glBegin(GL_POINTS);
    for (i = 0; i < 6; i++) {
        glVertex2f(0.57 + i * 0.07, 0.85);
    }
    glEnd();
    glLineWidth(3);
    glColor3ub(255, 0, 255);
    glBegin(GL_LINES);
    glVertex2f(0.55, 0.72);
    glVertex2f(0.95, 0.75);
    glEnd();
}

/* vertex arrays with indices: a coloured grid */
static void scene_vertex_arrays(void)
{
    static float v[11 * 11 * 2];
    static unsigned char c[11 * 11 * 4];
    static unsigned short idx[10 * 10 * 4];
    int x, y, n = 0;

    for (y = 0; y <= 10; y++) {
        for (x = 0; x <= 10; x++) {
            int i = y * 11 + x;

            v[i * 2] = 0.05 + x * 0.09;
            v[i * 2 + 1] = 0.05 + y * 0.09 + 0.02 * sin(x);
            c[i * 4] = x * 25;
            c[i * 4 + 1] = y * 25;
            c[i * 4 + 2] = ((x + y) & 1) ? 255 : 0;
            c[i * 4 + 3] = 255;
        }
    }
    for (y = 0; y < 10; y++) {
        for (x = 0; x < 10; x++) {
            idx[n++] = y * 11 + x;
            idx[n++] = y * 11 + x + 1;
            idx[n++] = (y + 1) * 11 + x + 1;
            idx[n++] = (y + 1) * 11 + x;
        }
    }
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, v);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, c);
    glDrawElements(GL_QUADS, n, GL_UNSIGNED_SHORT, idx);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
}

/* glDrawPixels, glCopyPixels and glBitmap */
static void scene_pixels(void)
{
    unsigned char img[32 * 32 * 4];
    unsigned char bm[32 * 4];
    int i;

    for (i = 0; i < 32 * 32; i++) {
        img[i * 4] = (i % 32) * 8;
        img[i * 4 + 1] = (i / 32) * 8;
        img[i * 4 + 2] = 128;
        img[i * 4 + 3] = 255;
    }
    for (i = 0; i < 32 * 4; i++) {
        bm[i] = (i & 4) ? 0xf0 : 0x0f;
    }
    glRasterPos2f(0.1, 0.1);
    glDrawPixels(32, 32, GL_RGBA, GL_UNSIGNED_BYTE, img);
    glRasterPos2f(0.5, 0.1);
    glCopyPixels(12, 12, 32, 32, GL_COLOR);
    glColor3ub(255, 255, 0);
    glRasterPos2f(0.1, 0.6);
    glBitmap(32, 32, 0, 0, 0, 0, bm);
}

const rt_gl_scene rt_gl_scenes[] = {
    { "clear_depth", NULL, scene_clear_depth, 8, 1, 0.01 },
    { "shading", NULL, scene_shading, 10, 1, 0.01 },
    { "blend", NULL, scene_blend, 10, 1, 0.01 },
    { "fog", NULL, scene_fog, 12, 1, 0.01 },
    { "texture", NULL, scene_texture, 12, 1, 0.02 },
    { "mipmap", NULL, scene_mipmap, 8, 1, 0.01 },
    { "multitexture", NULL, scene_multitexture, 10, 1, 0.01 },
    { "dxt", has_dxt, scene_dxt, 12, 1, 0.01 },
    { "cubemap", has_cube, scene_cubemap, 8, 1, 0.01 },
    { "lighting", NULL, scene_lighting, 16, 1, 0.02 },
    { "stencil", NULL, scene_stencil, 8, 1, 0.01 },
    { "lines_points", NULL, scene_lines_points, 16, 1, 0.01 },
    { "vertex_arrays", NULL, scene_vertex_arrays, 12, 1, 0.01 },
    { "pixels", NULL, scene_pixels, 8, 1, 0.01 },
};
const int rt_gl_nscenes = sizeof(rt_gl_scenes) / sizeof(rt_gl_scenes[0]);
