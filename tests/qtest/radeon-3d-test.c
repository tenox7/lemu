/*
 * QTest testcase for the 3D engine of the ATI Radeon (R100 and R200)
 * emulation
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "libqos/pci.h"
#include "pci-boot.h"

/*
 * The test sets the 3D state through MMIO and sends the draw packets to the
 * command processor through its PIO aperture, then reads the colour buffer
 * back from the frame buffer BAR. The frame buffer is at GPU address 0.
 */

#define MC_FB_LOCATION          0x0148
#define SURFACE_CNTL            0x0b00
#define SURFACE0_LOWER_BOUND    0x0b04
#define SURFACE0_UPPER_BOUND    0x0b08
#define SURFACE0_INFO           0x0b0c
#define CSQ_APER                0x1000
#define PP_MISC                 0x1c14
#define RB3D_DEPTHOFFSET        0x1c24
#define RB3D_DEPTHPITCH         0x1c28
#define RB3D_ZSTENCILCNTL       0x1c2c
#define PP_CNTL                 0x1c38
#define RB3D_CNTL               0x1c3c
#define RB3D_COLOROFFSET        0x1c40
#define RE_WIDTH_HEIGHT         0x1c44
#define RB3D_COLORPITCH         0x1c48
#define SE_CNTL                 0x1c4c
#define SE_COORD_FMT            0x1c50
#define PP_TXFILTER_0           0x1c54
#define PP_TXFORMAT_0           0x1c58
#define PP_TXOFFSET_0           0x1c5c
#define PP_TXCBLEND_0           0x1c60
#define PP_TXABLEND_0           0x1c64
#define PP_TFACTOR_0            0x1c68
#define RB3D_STENCILREFMASK     0x1d7c
#define PP_CUBIC_OFFSET_T0(f)   (0x1dd0 + (f) * 4)
#define SE_CNTL_STATUS          0x2140
#define RE_TOP_LEFT             0x26c0

#define CB          0x000000    /* 64 x 64 ARGB8888 */
#define ZB          0x100000    /* 64 x 64 depth */
#define TEX         0x200000
#define VB          0x300000
#define W           64

#define RB_COLOR_ARGB8888   (6 << 10)
#define RB_STENCIL_ENABLE   (1 << 7)
#define RB_Z_ENABLE         (1 << 8)
#define Z_WRITE             (1 << 30)
#define Z_TEST(f)           ((f) << 4)
#define ST_TEST(f)          ((f) << 12)
#define ST_ZPASS(op)        ((op) << 20)
#define FUNC_LESS           1
#define FUNC_EQUAL          3
#define FUNC_ALWAYS         7
#define ST_REPLACE          2
#define DEPTH_16            0
#define DEPTH_24_8          2

/* both faces drawn, gouraud colour and alpha */
#define SE_SOLID            ((3 << 1) | (3 << 3) | (2 << 8) | (2 << 10))
#define SE_CULL_BACK        ((3 << 3) | (2 << 8) | (2 << 10))

#define VTX_PKCOLOR         (1 << 3)
#define VTX_ST0             (1 << 7)
#define VTX_ST2             (1 << 10)
#define VTX_Q0              (1 << 14)
#define VTX_Z               (1u << 31)
#define FMT_COLOR           (VTX_Z | VTX_PKCOLOR)
#define FMT_TEX             (VTX_Z | VTX_PKCOLOR | VTX_ST0)
#define PRIM_TRIS           4
#define PRIM_RECTS          8
#define WALK_IND            (1 << 4)
#define WALK_DATA           (3 << 4)
#define VF_COLOR_RGBA       (1 << 6)

#define RED                 0xffff0000
#define GREEN               0xff00ff00
#define BLUE                0xff0000ff
#define BLACK               0xff000000

typedef struct {
    QOSState *qs;
    QTestState *qts;
    QPCIBus *bus;
    QPCIDevice *dev;
    QPCIBar fb, mmio;
} Ctx;

static uint32_t f2u(float f)
{
    uint32_t u;

    memcpy(&u, &f, 4);
    return u;
}

static void reg(Ctx *t, uint32_t r, uint32_t v)
{
    qpci_io_writel(t->dev, t->mmio, r, v);
}

static void pkt3(Ctx *t, int op, const uint32_t *d, int n)
{
    int i;

    reg(t, CSQ_APER, 0xc0000000 | (n - 1) << 16 | op << 8);
    for (i = 0; i < n; i++) {
        reg(t, CSQ_APER, d[i]);
    }
}

static uint32_t pixel(Ctx *t, int x, int y)
{
    return qpci_io_readl(t->dev, t->fb, CB + (y * W + x) * 4);
}

static void start_model(Ctx *t, const char *model)
{
    t->qs = pci_boot("-vga none -device radeon,model=%s,addr=04.0",
                     model);
    t->qts = t->qs->qts;
    t->bus = t->qs->pcibus;
    t->dev = qpci_device_find(t->bus, QPCI_DEVFN(4, 0));
    g_assert(t->dev);
    qpci_device_enable(t->dev);
    t->fb = qpci_iomap(t->dev, 0, NULL);
    t->mmio = qpci_iomap(t->dev, 2, NULL);

    /* the frame buffer at GPU address 0, 16 MB, no byte swapping */
    reg(t, MC_FB_LOCATION, 0x00ff0000);
    reg(t, SURFACE_CNTL, 0);
    reg(t, RB3D_COLOROFFSET, CB);
    reg(t, RB3D_COLORPITCH, W);
    reg(t, RB3D_DEPTHOFFSET, ZB);
    reg(t, RB3D_DEPTHPITCH, W);
    reg(t, RE_TOP_LEFT, 0);
    reg(t, RE_WIDTH_HEIGHT, (W - 1) | (W - 1) << 16);
    reg(t, SE_COORD_FMT, 3);     /* x, y and z are in window coordinates */
    reg(t, SE_CNTL, SE_SOLID);
    reg(t, PP_CNTL, 0);
    reg(t, PP_MISC, 0);
}

static void start(Ctx *t)
{
    start_model(t, "rv100");
}

static void stop(Ctx *t)
{
    g_free(t->dev);
    qtest_shutdown(t->qs);
}

/* a rectangle from x0, y0 to x1, y1 at depth z, in one colour */
static void rect(Ctx *t, float x0, float y0, float x1, float y1, float z,
                 uint32_t argb)
{
    uint32_t d[2 + 3 * 4] = {
        FMT_COLOR, PRIM_RECTS | WALK_DATA | 3 << 16,
        f2u(x0), f2u(y0), f2u(z), argb,
        f2u(x1), f2u(y0), f2u(z), argb,
        f2u(x1), f2u(y1), f2u(z), argb,
    };

    pkt3(t, 0x29, d, ARRAY_SIZE(d));
}

static void tri(Ctx *t, const float *xy, float z, uint32_t argb)
{
    uint32_t d[2 + 3 * 4];
    int i;

    d[0] = FMT_COLOR;
    d[1] = PRIM_TRIS | WALK_DATA | 3 << 16;
    for (i = 0; i < 3; i++) {
        d[2 + i * 4] = f2u(xy[i * 2]);
        d[3 + i * 4] = f2u(xy[i * 2 + 1]);
        d[4 + i * 4] = f2u(z);
        d[5 + i * 4] = argb;
    }
    pkt3(t, 0x29, d, ARRAY_SIZE(d));
}

/* clears the colour to black and the depth to the far plane */
static void clear(Ctx *t, int depth_fmt)
{
    reg(t, RB3D_CNTL, RB_COLOR_ARGB8888 | RB_Z_ENABLE);
    reg(t, RB3D_ZSTENCILCNTL, depth_fmt | Z_TEST(FUNC_ALWAYS) | Z_WRITE);
    rect(t, 0, 0, W, W, 1.0f, BLACK);
}

/* a nearer rectangle hides a farther one drawn after it */
static void test_depth(void)
{
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    reg(&t, RB3D_ZSTENCILCNTL, DEPTH_16 | Z_TEST(FUNC_LESS) | Z_WRITE);
    rect(&t, 0, 0, 32, 64, 0.25f, RED);
    rect(&t, 0, 0, 64, 64, 0.5f, GREEN);
    rect(&t, 16, 0, 48, 64, 0.75f, BLUE);
    g_assert_cmphex(pixel(&t, 8, 8), ==, RED);
    g_assert_cmphex(pixel(&t, 40, 8), ==, GREEN);
    g_assert_cmphex(pixel(&t, 60, 60), ==, GREEN);
    stop(&t);
}

/*
 * A vertex format without colour takes the colour of the last vertex that
 * had one: ATI's Mac OS X driver draws glBitmap as points of x and y alone
 * after a point in the raster colour.
 */
static void test_color_kept(void)
{
    uint32_t d[2 + 3 * 3] = {
        VTX_Z, PRIM_RECTS | WALK_DATA | 3 << 16,
        f2u(32), f2u(0), f2u(0.5f),
        f2u(64), f2u(0), f2u(0.5f),
        f2u(64), f2u(64), f2u(0.5f),
    };
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    reg(&t, RB3D_CNTL, RB_COLOR_ARGB8888);
    rect(&t, 0, 0, 32, 64, 0.5f, BLUE);
    pkt3(&t, 0x29, d, ARRAY_SIZE(d));
    g_assert_cmphex(pixel(&t, 8, 8), ==, BLUE);
    g_assert_cmphex(pixel(&t, 48, 8), ==, BLUE);
    stop(&t);
}

/* with back faces culled, the order of the vertices decides */
static void test_cull(void)
{
    /* clockwise on the screen (y goes down), then the other way round */
    static const float cw[6] = { 0, 0, 32, 0, 0, 32 };
    static const float ccw[6] = { 32, 32, 32, 63, 63, 32 };
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    reg(&t, RB3D_CNTL, RB_COLOR_ARGB8888);
    reg(&t, SE_CNTL, SE_CULL_BACK);
    tri(&t, cw, 0.5f, RED);
    tri(&t, ccw, 0.5f, GREEN);
    g_assert_cmphex(pixel(&t, 4, 4), ==, RED);
    g_assert_cmphex(pixel(&t, 36, 36), ==, BLACK);
    stop(&t);
}

/* a rectangle marks the stencil; only the marked pixels pass EQUAL */
static void test_stencil(void)
{
    Ctx t;

    start(&t);
    clear(&t, DEPTH_24_8);
    reg(&t, RB3D_CNTL, RB_COLOR_ARGB8888 | RB_Z_ENABLE | RB_STENCIL_ENABLE);
    reg(&t, RB3D_STENCILREFMASK, 1 | 0xff << 16 | 0xff << 24);
    reg(&t, RB3D_ZSTENCILCNTL, DEPTH_24_8 | Z_TEST(FUNC_ALWAYS) |
        ST_TEST(FUNC_ALWAYS) | ST_ZPASS(ST_REPLACE));
    rect(&t, 16, 16, 32, 32, 0.5f, RED);
    reg(&t, RB3D_ZSTENCILCNTL, DEPTH_24_8 | Z_TEST(FUNC_ALWAYS) |
        ST_TEST(FUNC_EQUAL));
    rect(&t, 0, 0, 64, 64, 0.5f, GREEN);
    g_assert_cmphex(pixel(&t, 20, 20), ==, GREEN);
    g_assert_cmphex(pixel(&t, 40, 40), ==, BLACK);
    g_assert_cmphex(pixel(&t, 4, 4), ==, BLACK);
    stop(&t);
}

/* 3D_RNDR_GEN_INDX_PRIM: two triangles picked by indices from a buffer */
static void test_indexed(void)
{
    static const float xy[4][2] = { { 8, 8 }, { 40, 8 }, { 40, 40 }, { 8, 40 } };
    uint32_t vb[4 * 4];
    uint32_t d[4 + 3];
    int i;
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    reg(&t, RB3D_CNTL, RB_COLOR_ARGB8888);
    for (i = 0; i < 4; i++) {
        vb[i * 4] = cpu_to_le32(f2u(xy[i][0]));
        vb[i * 4 + 1] = cpu_to_le32(f2u(xy[i][1]));
        vb[i * 4 + 2] = cpu_to_le32(f2u(0.5f));
        vb[i * 4 + 3] = cpu_to_le32(BLUE);
    }
    qpci_memwrite(t.dev, t.fb, VB, vb, sizeof(vb));
    d[0] = VB;
    d[1] = 4;
    d[2] = FMT_COLOR;
    d[3] = PRIM_TRIS | WALK_IND | 6 << 16;
    d[4] = 0 | 1 << 16;
    d[5] = 2 | 0 << 16;
    d[6] = 2 | 3 << 16;
    pkt3(&t, 0x23, d, ARRAY_SIZE(d));
    g_assert_cmphex(pixel(&t, 12, 36), ==, BLUE);
    g_assert_cmphex(pixel(&t, 36, 12), ==, BLUE);
    g_assert_cmphex(pixel(&t, 50, 50), ==, BLACK);
    stop(&t);
}

/* a textured rectangle from s, t 0-1 over w x w pixels */
static void tex_rect(Ctx *t, float x, float y, float w)
{
    uint32_t d[2 + 3 * 6] = {
        FMT_TEX, PRIM_RECTS | WALK_DATA | 3 << 16,
        f2u(x), f2u(y), f2u(0.5f), 0xffffffff, f2u(0), f2u(0),
        f2u(x + w), f2u(y), f2u(0.5f), 0xffffffff, f2u(1), f2u(0),
        f2u(x + w), f2u(y + w), f2u(0.5f), 0xffffffff, f2u(1), f2u(1),
    };

    pkt3(t, 0x29, d, ARRAY_SIZE(d));
}

/* texture 0 replaces the colour, nearest texel of the nearest level */
static void tex_state(Ctx *t, int levels_log2)
{
    reg(t, RB3D_CNTL, RB_COLOR_ARGB8888);
    reg(t, PP_CNTL, 1 << 4 | 1 << 12);
    reg(t, PP_TXCBLEND_0, 10 | 1 << 16 | 1 << 23);   /* T0 x 1 + 0 */
    reg(t, PP_TXABLEND_0, 5 | 1 << 16 | 1 << 23);
    reg(t, PP_TXFILTER_0, 2 << 1 | levels_log2 << 16 | 2 << 23 | 2 << 27);
    reg(t, PP_TXFORMAT_0, 6 | 0x40 | levels_log2 << 8 | levels_log2 << 12);
    reg(t, PP_TXOFFSET_0, TEX);
}

/* the levels of a 4 x 4 texture follow each other, rows 32 byte aligned */
static void test_mipmap(void)
{
    static const uint32_t colour[3] = { RED, GREEN, BLUE };
    static const int off[3] = { 0, 4 * 32, 4 * 32 + 2 * 32 };
    int l, i;
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    for (l = 0; l < 3; l++) {
        int side = 4 >> l;

        for (i = 0; i < side * side; i++) {
            qpci_io_writel(t.dev, t.fb, TEX + off[l] + (i / side) * 32 +
                           (i % side) * 4, colour[l]);
        }
    }
    tex_state(&t, 2);
    tex_rect(&t, 0, 0, 4);       /* a texel a pixel: level 0 */
    tex_rect(&t, 8, 0, 2);       /* two texels a pixel: level 1 */
    tex_rect(&t, 16, 0, 1);      /* four texels a pixel: level 2 */
    g_assert_cmphex(pixel(&t, 1, 1), ==, RED);
    g_assert_cmphex(pixel(&t, 8, 0), ==, GREEN);
    g_assert_cmphex(pixel(&t, 16, 0), ==, BLUE);
    stop(&t);
}

/*
 * A texel written through a surface that swaps 32 bit words: the engine
 * sees it little endian once the surface is gone.
 */
static void test_surface_swap(void)
{
    static const uint8_t be_green[4] = { 0xff, 0x00, 0xff, 0x00 };
    uint8_t raw[4];
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    reg(&t, SURFACE0_LOWER_BOUND, TEX);
    reg(&t, SURFACE0_UPPER_BOUND, TEX + 0xfff);
    reg(&t, SURFACE0_INFO, 1 << 21);     /* aperture 0 swaps 32 bit words */
    qpci_memwrite(t.dev, t.fb, TEX, be_green, 4);
    reg(&t, SURFACE0_UPPER_BOUND, 0);    /* the surface is off */
    qpci_memread(t.dev, t.fb, TEX, raw, 4);
    g_assert_cmphex((uint32_t)ldl_le_p(raw), ==, GREEN);
    tex_state(&t, 0);
    tex_rect(&t, 0, 0, 4);
    g_assert_cmphex(pixel(&t, 2, 2), ==, GREEN);
    stop(&t);
}

/*
 * With VF_COLOR_ORDER_RGBA a packed colour is R, G, B, A in memory: the
 * dword is ABGR, as Mesa's r100 driver and Warp3D send it.
 */
static void test_color_order(void)
{
    uint32_t d[2 + 3 * 4] = {
        FMT_COLOR, PRIM_RECTS | WALK_DATA | VF_COLOR_RGBA | 3 << 16,
        f2u(0), f2u(0), f2u(0.5f), 0xff00b0ff,
        f2u(8), f2u(0), f2u(0.5f), 0xff00b0ff,
        f2u(8), f2u(8), f2u(0.5f), 0xff00b0ff,
    };
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    reg(&t, RB3D_CNTL, RB_COLOR_ARGB8888);
    pkt3(&t, 0x29, d, ARRAY_SIZE(d));
    g_assert_cmphex(pixel(&t, 2, 2), ==, 0xffffb000);
    stop(&t);
}

/*
 * A texel written while SURFACE_CNTL swaps 32 bit words outside the
 * surfaces: the engine still sees it little endian after the swap is off.
 */
static void test_nonsurf_swap(void)
{
    static const uint8_t be_red[4] = { 0xff, 0xff, 0x00, 0x00 };
    uint8_t raw[4];
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    reg(&t, SURFACE_CNTL, 1 << 21);      /* aperture 0 swaps 32 bit words */
    qpci_memwrite(t.dev, t.fb, TEX, be_red, 4);
    reg(&t, SURFACE_CNTL, 0);
    qpci_memread(t.dev, t.fb, TEX, raw, 4);
    g_assert_cmphex((uint32_t)ldl_le_p(raw), ==, RED);
    tex_state(&t, 0);
    tex_rect(&t, 0, 0, 4);
    g_assert_cmphex(pixel(&t, 2, 2), ==, RED);
    stop(&t);
}

/* the third texture unit of the R100 replaces the colour */
static void test_tex_unit2(void)
{
    uint32_t d[2 + 3 * 6] = {
        VTX_Z | VTX_PKCOLOR | VTX_ST2, PRIM_RECTS | WALK_DATA | 3 << 16,
        f2u(0), f2u(0), f2u(0.5f), 0xffffffff, f2u(0), f2u(0),
        f2u(8), f2u(0), f2u(0.5f), 0xffffffff, f2u(1), f2u(0),
        f2u(8), f2u(8), f2u(0.5f), 0xffffffff, f2u(1), f2u(1),
    };
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    qpci_io_writel(t.dev, t.fb, TEX, GREEN);
    reg(&t, RB3D_CNTL, RB_COLOR_ARGB8888);
    reg(&t, PP_CNTL, 1 << 6 | 1 << 14);
    reg(&t, PP_TXCBLEND_0 + 2 * 0x18, 14 | 1 << 16 | 1 << 23);   /* T2 */
    reg(&t, PP_TXABLEND_0 + 2 * 0x18, 7 | 1 << 16 | 1 << 23);
    reg(&t, PP_TXFILTER_0 + 2 * 0x18, 0);
    reg(&t, PP_TXFORMAT_0 + 2 * 0x18, 6 | 0x40);
    reg(&t, PP_TXOFFSET_0 + 2 * 0x18, TEX);
    pkt3(&t, 0x29, d, ARRAY_SIZE(d));
    g_assert_cmphex(pixel(&t, 4, 4), ==, GREEN);
    stop(&t);
}

/*
 * A cube map of 1 x 1 faces, a colour each: s, t and q (r) point at the
 * faces +x, -x, +y, -y, +z and -z in turn.
 */
static void test_cube(void)
{
    static const uint32_t colour[6] = {
        RED, GREEN, BLUE, 0xffffff00, 0xff00ffff, 0xffff00ff,
    };
    static const float dir[6][3] = {
        { 1, 0.2f, 0.1f }, { -1, 0.1f, 0.2f }, { 0.2f, 1, 0.1f },
        { 0.1f, -1, 0.2f }, { 0.2f, 0.1f, 1 }, { 0.1f, 0.2f, -1 },
    };
    int f, i;
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    for (f = 0; f < 6; f++) {
        qpci_io_writel(t.dev, t.fb, TEX + f * 0x100, colour[f]);
    }
    tex_state(&t, 0);
    reg(&t, PP_TXFILTER_0, 0);
    reg(&t, PP_TXFORMAT_0, 6 | 0x40 | 1u << 30);     /* CUBIC_MAP_ENABLE */
    for (f = 1; f < 6; f++) {
        reg(&t, PP_CUBIC_OFFSET_T0(f - 1), TEX + f * 0x100);
    }
    for (f = 0; f < 6; f++) {
        float x = f * 8;
        uint32_t d[2 + 3 * 7] = {
            FMT_TEX | VTX_Q0, PRIM_RECTS | WALK_DATA | 3 << 16,
        };

        for (i = 0; i < 3; i++) {
            uint32_t *v = d + 2 + i * 7;

            v[0] = f2u(x + (i ? 4 : 0));
            v[1] = f2u(i == 2 ? 4 : 0);
            v[2] = f2u(0.5f);
            v[3] = 0xffffffff;
            v[4] = f2u(dir[f][0]);
            v[5] = f2u(dir[f][1]);
            v[6] = f2u(dir[f][2]);
        }
        pkt3(&t, 0x29, d, ARRAY_SIZE(d));
        g_assert_cmphex(pixel(&t, x + 2, 2), ==, colour[f]);
    }
    stop(&t);
}

/*
 * 3D_DRAW_INDX without indices, then 3D_INDX_BUFFER with them in memory;
 * the vertices are interleaved in one array (x, y, z, colour).
 */
static void test_indx_buffer(void)
{
    static const float xy[4][2] = { { 8, 8 }, { 40, 8 }, { 40, 40 }, { 8, 40 } };
    uint32_t vb[4 * 4], ib[3];
    uint32_t aos[3] = { 1, 4 | 4 << 8, VB };
    uint32_t draw[2] = { FMT_COLOR, PRIM_TRIS | WALK_IND | 6 << 16 };
    uint32_t indx[3] = { 0x80000000 | 0x2040 >> 2, VB + 0x100, 3 };
    int i;
    Ctx t;

    start(&t);
    clear(&t, DEPTH_16);
    reg(&t, RB3D_CNTL, RB_COLOR_ARGB8888);
    for (i = 0; i < 4; i++) {
        vb[i * 4] = cpu_to_le32(f2u(xy[i][0]));
        vb[i * 4 + 1] = cpu_to_le32(f2u(xy[i][1]));
        vb[i * 4 + 2] = cpu_to_le32(f2u(0.5f));
        vb[i * 4 + 3] = cpu_to_le32(BLUE);
    }
    ib[0] = cpu_to_le32(0 | 1 << 16);
    ib[1] = cpu_to_le32(2 | 0 << 16);
    ib[2] = cpu_to_le32(2 | 3 << 16);
    qpci_memwrite(t.dev, t.fb, VB, vb, sizeof(vb));
    qpci_memwrite(t.dev, t.fb, VB + 0x100, ib, sizeof(ib));
    reg(&t, SE_CNTL_STATUS, 0);
    pkt3(&t, 0x2f, aos, ARRAY_SIZE(aos));
    pkt3(&t, 0x2a, draw, ARRAY_SIZE(draw));
    g_assert_cmphex(pixel(&t, 12, 36), ==, BLACK);
    pkt3(&t, 0x33, indx, ARRAY_SIZE(indx));
    g_assert_cmphex(pixel(&t, 12, 36), ==, BLUE);
    g_assert_cmphex(pixel(&t, 36, 12), ==, BLUE);
    g_assert_cmphex(pixel(&t, 50, 50), ==, BLACK);
    stop(&t);
}

/* R200 transform and lighting */
#define R200_SE_VAP_CNTL            0x2080
#define R200_SE_VTX_FMT_0           0x2088
#define R200_SE_VTX_FMT_1           0x208c
#define R200_SE_TCL_OUTPUT_FMT_0    0x2090
#define R200_SE_TCL_OUTPUT_FMT_1    0x2094
#define R200_SE_VPORT_XSCALE        0x2098
#define R200_SE_VTE_CNTL            0x20b0
#define R200_SE_VAP_CNTL_STATUS     0x2140
#define R200_TCL_VECTOR_INDX        0x2200
#define R200_TCL_VECTOR_DATA        0x2204
#define R200_TCL_MATRIX_SEL_0       0x2230
#define R200_TCL_LIGHT_MODEL_CTL_0  0x2268
#define R200_TCL_LIGHT_MODEL_CTL_1  0x226c
#define R200_TCL_PER_LIGHT_CTL_0    0x2270
#define R200_PP_TXFILTER_0          0x2c00
#define R200_PP_TXFORMAT_0          0x2c04
#define R200_PP_TXSIZE_0            0x2c0c
#define R200_PP_TXPITCH_0           0x2c10
#define R200_PP_TXOFFSET_0          0x2d00
#define R200_PP_TXCBLEND_0          0x2f00
#define R200_PP_TXCBLEND2_0         0x2f04
#define R200_PP_TXABLEND_0          0x2f08
#define R200_PP_TXABLEND2_0         0x2f0c

#define R200_VTX_Z0                 (1 << 0)
#define R200_VTX_W0                 (1 << 1)
#define R200_VTX_N0                 (1 << 6)
#define R200_VTX_FP_RGBA0           (3 << 11)

/* loads n vectors of four floats at vector address addr */
static void tcl_vectors(Ctx *t, int addr, const float *v, int n)
{
    int i;

    reg(t, R200_TCL_VECTOR_INDX, addr | 1 << 16);
    for (i = 0; i < n * 4; i++) {
        reg(t, R200_TCL_VECTOR_DATA, f2u(v[i]));
    }
}

/*
 * The TCL on with identity matrices (matrix 0 the modelview, matrix 1
 * the projection), a 64 x 64 viewport, the colour out of combiner stage
 * 0 straight from the diffuse colour.
 */
static void tcl_start(Ctx *t, const char *model)
{
    static const float ident[16] = {
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1
    };
    static const float vport[6] = { 32, 32, 32, 32, 0.5f, 0.5f };
    static uint32_t black[W * W];
    int i;

    start_model(t, model);
    /* black, written directly: the R200 reads vertices differently */
    for (i = 0; i < W * W; i++) {
        black[i] = cpu_to_le32(BLACK);
    }
    qpci_memwrite(t->dev, t->fb, CB, black, sizeof(black));
    reg(t, RB3D_CNTL, RB_COLOR_ARGB8888);
    reg(t, PP_CNTL, 1 << 12);
    reg(t, R200_PP_TXCBLEND_0, 4 << 10);         /* 0 * 0 + diffuse */
    reg(t, R200_PP_TXCBLEND2_0, 1 << 16);        /* to R0 */
    reg(t, R200_PP_TXABLEND_0, 4 << 10);
    reg(t, R200_PP_TXABLEND2_0, 1 << 16);
    reg(t, R200_SE_VAP_CNTL, 1);                 /* TCL on */
    reg(t, R200_SE_VAP_CNTL_STATUS, 0);          /* little endian arrays */
    reg(t, R200_SE_TCL_OUTPUT_FMT_0, R200_VTX_Z0 | R200_VTX_W0 |
        R200_VTX_FP_RGBA0);
    reg(t, R200_SE_VTE_CNTL, 0x3f);              /* the viewport */
    for (i = 0; i < 6; i++) {
        reg(t, R200_SE_VPORT_XSCALE + i * 4, f2u(vport[i]));
    }
    reg(t, R200_TCL_MATRIX_SEL_0, 0);            /* modelview */
    reg(t, R200_TCL_MATRIX_SEL_0 + 4, 0);        /* for the normals */
    reg(t, R200_TCL_MATRIX_SEL_0 + 8, 1);        /* model to clip space */
    tcl_vectors(t, 0x80, ident, 4);
    tcl_vectors(t, 0x84, ident, 4);
}

/*
 * A triangle from two vertex arrays in video memory: positions (x, y,
 * z, w) and a second attribute of n floats per vertex.
 */
static void tcl_tri(Ctx *t, const float pos[3][4], const float *attr, int n)
{
    uint32_t vb[3 * 8];
    uint32_t d[5];
    int i, k;

    for (i = 0; i < 3; i++) {
        for (k = 0; k < 4; k++) {
            vb[i * 4 + k] = cpu_to_le32(f2u(pos[i][k]));
        }
        for (k = 0; k < n; k++) {
            vb[12 + i * n + k] = cpu_to_le32(f2u(attr[i * n + k]));
        }
    }
    qpci_memwrite(t->dev, t->fb, VB, vb, (12 + 3 * n) * 4);
    d[0] = 2;                                    /* two arrays */
    d[1] = 4 | 4 << 8 | n << 16 | n << 24;      /* sizes and strides */
    d[2] = VB;
    d[3] = VB + 12 * 4;
    pkt3(t, 0x2f, d, 4);                         /* 3D_LOAD_VBPNTR */
    d[0] = PRIM_TRIS | (2 << 4) | (1 << 6) | 3 << 16;
    pkt3(t, 0x34, d, 1);                         /* 3D_DRAW_VBUF_2 */
}

/*
 * The R200's ABGR8888 texture format (22), which Mesa's r200 driver gives
 * to GL_RGBA textures: four bytes a texel, red in the low one.
 */
static void test_r200_abgr(const void *model)
{
    uint32_t d[1 + 3 * 5] = {
        PRIM_RECTS | WALK_DATA | 3 << 16,
        f2u(0), f2u(0), f2u(0.5f), f2u(0), f2u(0),
        f2u(8), f2u(0), f2u(0.5f), f2u(1), f2u(0),
        f2u(8), f2u(8), f2u(0.5f), f2u(1), f2u(1),
    };
    Ctx t;

    start_model(&t, model);
    qpci_io_writel(t.dev, t.fb, TEX, 0xff0000ff);   /* A B G R: red */
    qpci_io_writel(t.dev, t.fb, CB + (4 * W + 4) * 4, 0);
    reg(&t, RB3D_CNTL, RB_COLOR_ARGB8888);
    reg(&t, R200_SE_VAP_CNTL, 0);                /* no TCL */
    reg(&t, R200_SE_VTX_FMT_0, R200_VTX_Z0);
    reg(&t, R200_SE_VTX_FMT_1, 2);               /* s, t for texture 0 */
    reg(&t, R200_PP_TXFILTER_0, 0);
    reg(&t, R200_PP_TXFORMAT_0, 22 | 0x40);      /* ABGR8888, 1 x 1 */
    reg(&t, R200_PP_TXOFFSET_0, TEX);
    reg(&t, PP_CNTL, 1 << 4 | 1 << 12);
    reg(&t, R200_PP_TXCBLEND_0, 10 << 10);       /* 0 * 0 + R0 */
    reg(&t, R200_PP_TXCBLEND2_0, 1 << 16);       /* to R0 */
    reg(&t, R200_PP_TXABLEND_0, 10 << 10);
    reg(&t, R200_PP_TXABLEND2_0, 1 << 16);
    pkt3(&t, 0x35, d, ARRAY_SIZE(d));            /* 3D_DRAW_IMMD_2 */
    g_assert_cmphex(pixel(&t, 4, 4), ==, RED);
    stop(&t);
}

/* clip space to the viewport, and the perspective divide by w */
static void test_tcl_transform(const void *model)
{
    /* the second triangle is the first one at w = 2: half the size */
    static const float pos[3][4] = {
        { -0.5f, -0.5f, 0, 1 }, { 0.5f, -0.5f, 0, 1 }, { -0.5f, 0.5f, 0, 1 }
    };
    static const float pos2[3][4] = {
        { 0.5f, 0.5f, 0, 2 }, { 1.5f, 0.5f, 0, 2 }, { 0.5f, 1.5f, 0, 2 }
    };
    static const float green[12] = { 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1 };
    static const float blue[12] = { 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1 };
    Ctx t;

    tcl_start(&t, model);
    reg(&t, R200_SE_VTX_FMT_0, R200_VTX_Z0 | R200_VTX_W0 | R200_VTX_FP_RGBA0);
    reg(&t, R200_SE_VTX_FMT_1, 0);
    tcl_tri(&t, pos, green, 4);
    tcl_tri(&t, pos2, blue, 4);
    /* (16,16) (48,16) (16,48), and (40,40) (56,40) (40,56) */
    g_assert_cmphex(pixel(&t, 20, 20), ==, GREEN);
    g_assert_cmphex(pixel(&t, 36, 36), ==, BLACK);
    g_assert_cmphex(pixel(&t, 43, 43), ==, BLUE);
    g_assert_cmphex(pixel(&t, 58, 58), ==, BLACK);
    stop(&t);
}

/* a directional light straight onto a red material */
static void test_tcl_light(const void *model)
{
    static const float pos[3][4] = {
        { -1, -1, 0, 1 }, { 1, -1, 0, 1 }, { -1, 1, 0, 1 }
    };
    static const float nrm[9] = { 0, 0, 1, 0, 0, 1, 0, 0, 1 };
    static const float white[4] = { 1, 1, 1, 1 };
    static const float dir[4] = { 0, 0, 1, 0 };
    static const float red[4] = { 1, 0, 0, 1 };
    static const float zero[4] = { 0, 0, 0, 0 };
    Ctx t;

    tcl_start(&t, model);
    reg(&t, R200_SE_VTX_FMT_0, R200_VTX_Z0 | R200_VTX_W0 | R200_VTX_N0);
    reg(&t, R200_SE_VTX_FMT_1, 0);
    reg(&t, R200_TCL_LIGHT_MODEL_CTL_0, 1);      /* lighting on */
    reg(&t, R200_TCL_LIGHT_MODEL_CTL_1, 0x1111); /* all from material 0 */
    reg(&t, R200_TCL_PER_LIGHT_CTL_0, 1);        /* light 0, diffuse */
    tcl_vectors(&t, 0x30, white, 1);             /* its diffuse colour */
    tcl_vectors(&t, 0x40, dir, 1);               /* towards the light */
    tcl_vectors(&t, 0x5c, zero, 1);              /* no global ambient */
    tcl_vectors(&t, 0xb0, zero, 1);              /* no emission */
    tcl_vectors(&t, 0xb1, zero, 1);              /* no ambient */
    tcl_vectors(&t, 0xb2, red, 1);               /* diffuse */
    tcl_tri(&t, pos, nrm, 3);
    g_assert_cmphex(pixel(&t, 8, 8), ==, RED);
    stop(&t);
}

/* R100 transform and lighting */
#define R100_SE_VPORT_XSCALE        0x1d98
#define R100_MATERIAL_EMISSIVE      0x2210
#define R100_MATERIAL_AMBIENT       0x2220
#define R100_MATERIAL_DIFFUSE       0x2230
#define R100_TCL_OUTPUT_VTX_SEL     0x2258
#define R100_TCL_MATRIX_SELECT_0    0x225c
#define R100_TCL_MATRIX_SELECT_1    0x2260
#define R100_TCL_TEXTURE_PROC_CTL   0x2268
#define R100_TCL_LIGHT_MODEL_CTL    0x226c
#define R100_TCL_PER_LIGHT_CTL_0    0x2270
#define SE_VPORT_XFORM              (3 << 24)
#define CF_W0_IS_W                  (1 << 16)
#define VTX_W0                      (1 << 0)
#define VTX_FPCOLOR                 (1 << 1)
#define VTX_FPALPHA                 (1 << 2)
#define VTX_N0                      (1 << 18)
#define VTX_POS                     (VTX_Z | VTX_W0)
#define VF_TCL                      (1 << 9)

/*
 * The R100's TCL on with identity matrices: matrix 0 model to clip space,
 * matrix 1 the modelview, matrix 2 its inverse transposed for the normals.
 */
static void r100_tcl_start(Ctx *t)
{
    static const float ident[16] = {
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1
    };
    static const float vport[6] = { 32, 32, 32, 32, 0.5f, 0.5f };
    int i;

    start(t);
    clear(t, DEPTH_16);
    reg(t, SE_CNTL_STATUS, 0);                   /* no bypass */
    reg(t, SE_CNTL, SE_SOLID | SE_VPORT_XFORM);
    reg(t, SE_COORD_FMT, CF_W0_IS_W);            /* clip space x, y, z, w */
    for (i = 0; i < 6; i++) {
        reg(t, R100_SE_VPORT_XSCALE + i * 4, f2u(vport[i]));
    }
    reg(t, R100_TCL_MATRIX_SELECT_0, 1 | 2 << 16);
    reg(t, R100_TCL_MATRIX_SELECT_1, 0);
    for (i = 0; i < 3; i++) {
        tcl_vectors(t, i * 4, ident, 4);
    }
}

/*
 * A triangle with 3D_DRAW_VBUF from two vertex arrays in video memory:
 * positions (x, y, z, w) and a second attribute of n floats per vertex.
 */
static void r100_tcl_tri(Ctx *t, uint32_t fmt, const float pos[3][4],
                         const float *attr, int n)
{
    uint32_t vb[3 * 8];
    uint32_t d[5];
    int i, k;

    for (i = 0; i < 3; i++) {
        for (k = 0; k < 4; k++) {
            vb[i * 4 + k] = cpu_to_le32(f2u(pos[i][k]));
        }
        for (k = 0; k < n; k++) {
            vb[12 + i * n + k] = cpu_to_le32(f2u(attr[i * n + k]));
        }
    }
    qpci_memwrite(t->dev, t->fb, VB, vb, (12 + 3 * n) * 4);
    d[0] = 2;                                    /* two arrays */
    d[1] = 4 | 4 << 8 | n << 16 | n << 24;      /* sizes and strides */
    d[2] = VB;
    d[3] = VB + 12 * 4;
    pkt3(t, 0x2f, d, 4);                         /* 3D_LOAD_VBPNTR */
    d[0] = fmt;
    d[1] = PRIM_TRIS | (2 << 4) | VF_TCL | 3 << 16;
    pkt3(t, 0x28, d, 2);                         /* 3D_DRAW_VBUF */
}

/* clip space to the viewport, from arrays and from 3D_DRAW_IMMD */
static void test_r100_tcl_transform(void)
{
    static const float pos[3][4] = {
        { -0.5f, -0.5f, 0, 1 }, { 0.5f, -0.5f, 0, 1 }, { -0.5f, 0.5f, 0, 1 }
    };
    static const float green[12] = { 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1 };
    /* the same at w = 2 and moved: half the size, packed blue colour */
    uint32_t d[2 + 3 * 5] = {
        VTX_POS | VTX_PKCOLOR, PRIM_TRIS | WALK_DATA | VF_TCL | 3 << 16,
        f2u(0.5f), f2u(0.5f), f2u(0), f2u(2), BLUE,
        f2u(1.5f), f2u(0.5f), f2u(0), f2u(2), BLUE,
        f2u(0.5f), f2u(1.5f), f2u(0), f2u(2), BLUE,
    };
    Ctx t;

    r100_tcl_start(&t);
    r100_tcl_tri(&t, VTX_POS | VTX_FPCOLOR | VTX_FPALPHA, pos, green, 4);
    pkt3(&t, 0x29, d, ARRAY_SIZE(d));            /* 3D_DRAW_IMMD */
    /* (16,16) (48,16) (16,48), and (40,40) (56,40) (40,56) */
    g_assert_cmphex(pixel(&t, 20, 20), ==, GREEN);
    g_assert_cmphex(pixel(&t, 36, 36), ==, BLACK);
    g_assert_cmphex(pixel(&t, 43, 43), ==, BLUE);
    g_assert_cmphex(pixel(&t, 58, 58), ==, BLACK);
    stop(&t);
}

/* a directional light straight onto a red material in the registers */
static void test_r100_tcl_light(void)
{
    static const float pos[3][4] = {
        { -1, -1, 0, 1 }, { 1, -1, 0, 1 }, { -1, 1, 0, 1 }
    };
    static const float nrm[9] = { 0, 0, 1, 0, 0, 1, 0, 0, 1 };
    static const float white[4] = { 1, 1, 1, 1 };
    static const float dir[4] = { 0, 0, 1, 0 };
    static const float zero[4] = { 0, 0, 0, 0 };
    Ctx t;
    int i;

    r100_tcl_start(&t);
    /* lighting on, every material colour from the registers */
    reg(&t, R100_TCL_LIGHT_MODEL_CTL, 1 | 0x55 << 16);
    reg(&t, R100_TCL_PER_LIGHT_CTL_0, 1);        /* light 0, diffuse */
    tcl_vectors(&t, 72, white, 1);               /* its diffuse colour */
    tcl_vectors(&t, 88, dir, 1);                 /* towards the light */
    tcl_vectors(&t, 122, zero, 1);               /* no global ambient */
    for (i = 0; i < 4; i++) {
        reg(&t, R100_MATERIAL_EMISSIVE + i * 4, 0);
        reg(&t, R100_MATERIAL_AMBIENT + i * 4, 0);
        reg(&t, R100_MATERIAL_DIFFUSE + i * 4, f2u(i == 0 || i == 3));
    }
    r100_tcl_tri(&t, VTX_POS | VTX_N0, pos, nrm, 3);
    g_assert_cmphex(pixel(&t, 8, 8), ==, RED);
    stop(&t);
}

/*
 * Texture coordinates from the object position through texture matrix 3
 * (s = x / 2 + 1/2, in Mesa's row order s, t, q, r): the left half of a
 * quad over the whole viewport shows texel 0, the right half texel 1.
 */
static void test_r100_tcl_texgen(void)
{
    static const float texmat[16] = {
        0.5f, 0, 0, 0.5f, 0, 0.5f, 0, 0.5f, 0, 0, 0, 1, 0, 0, 0, 0
    };
    static const float quad[6][2] = {
        { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, -1 }, { 1, 1 }, { -1, 1 }
    };
    uint32_t d[2 + 6 * 4];
    Ctx t;
    int i;

    r100_tcl_start(&t);
    for (i = 0; i < 2; i++) {
        qpci_io_writel(t.dev, t.fb, TEX + i * 32, RED);
        qpci_io_writel(t.dev, t.fb, TEX + i * 32 + 4, GREEN);
    }
    tex_state(&t, 1);
    tcl_vectors(&t, 12, texmat, 4);
    reg(&t, R100_TCL_MATRIX_SELECT_1, 3 << 16);  /* texture matrix 0 */
    /* unit 0: texgen from the object position, then its matrix */
    reg(&t, R100_TCL_TEXTURE_PROC_CTL, 1 | 1 << 4 | 4 << 16);
    reg(&t, R100_TCL_OUTPUT_VTX_SEL, 8 << 16);   /* computed coordinates */
    d[0] = VTX_POS;
    d[1] = PRIM_TRIS | WALK_DATA | VF_TCL | 6 << 16;
    for (i = 0; i < 6; i++) {
        d[2 + i * 4] = f2u(quad[i][0]);
        d[3 + i * 4] = f2u(quad[i][1]);
        d[4 + i * 4] = f2u(0);
        d[5 + i * 4] = f2u(1);
    }
    pkt3(&t, 0x29, d, ARRAY_SIZE(d));
    g_assert_cmphex(pixel(&t, 8, 32), ==, RED);
    g_assert_cmphex(pixel(&t, 56, 32), ==, GREEN);
    stop(&t);
}

/*
 * The offset of pixel x, y of a macro tiled ARGB8888 buffer at base, which
 * gives the bank of its first tile
 */
static uint32_t macro_tiled(uint32_t base, uint32_t pitch, int x, int y)
{
    uint32_t xb = x * 4, o;

    o = ((y >> 3) * (pitch >> 8) + (xb >> 8)) << 11;
    o |= (((y >> 2) ^ (xb >> 8) ^ (base >> 11)) & 1) << 10;
    o |= (((y >> 3) ^ (xb >> 7)) & 1) << 9;
    o |= (((y >> 1) ^ (xb >> 7)) & 1) << 8;
    o |= (((y >> 2) ^ (xb >> 6)) & 1) << 7;
    o |= (y & 1) << 6;
    return o | (xb & 63);
}

/*
 * A rectangle texture (NON_POWER2, TXSIZE and TXPITCH) with texel
 * coordinates (SE_VTE_CNTL's ST_DENORM), drawn with the TCL into a macro
 * tiled colour buffer, as Mac OS X's window server composites its menu
 * bar: a 1280 x 22 buffer away from 0, a piece of 256 texels at x 512.
 * Its alpha is the texture factor's, which ATI's driver sets at the R100's
 * PP_TFACTOR_0, and an alpha test lets only alpha above 0 through. Every
 * pixel gets the texel it maps to.
 */
#define MENU_BAR    0x7fd000

static void test_r200_rect_texture(const void *model)
{
    static const float quad[4][2] = { { 0, 0 }, { 256, 0 }, { 256, 22 },
                                      { 0, 22 } };
    static const float vport[4] = { 640, 640, 11, 11 };
    static uint32_t tex[256 * 22];
    uint32_t vb[4 * 8], d[5];
    Ctx t;
    int i, x, y;

    tcl_start(&t, model);
    for (y = 0; y < 22; y++) {
        for (x = 0; x < 256; x++) {
            tex[y * 256 + x] = cpu_to_le32(0xff000000 | x << 8 | y);
        }
    }
    qpci_memwrite(t.dev, t.fb, TEX, tex, sizeof(tex));
    reg(&t, RB3D_COLOROFFSET, MENU_BAR);
    reg(&t, RB3D_COLORPITCH, 1280 | 1 << 16);    /* macro tiled */
    reg(&t, RE_WIDTH_HEIGHT, 1279 | 21 << 16);
    for (i = 0; i < 4; i++) {
        reg(&t, R200_SE_VPORT_XSCALE + i * 4, f2u(vport[i]));
    }
    reg(&t, R200_PP_TXFILTER_0, 0);
    reg(&t, R200_PP_TXFORMAT_0, 6 | 0x40 | 0x80); /* ARGB8888, NON_POWER2 */
    reg(&t, R200_PP_TXSIZE_0, 255 | 21 << 16);
    reg(&t, R200_PP_TXPITCH_0, 1024 - 32);
    reg(&t, R200_PP_TXOFFSET_0, TEX);
    reg(&t, PP_CNTL, 1 << 4 | 1 << 12 | 1 << 23); /* alpha test */
    reg(&t, PP_MISC, 5 << 8);                    /* alpha above 0 */
    reg(&t, PP_TFACTOR_0, 0xff000000);
    reg(&t, R200_PP_TXCBLEND_0, 10 << 10);       /* 0 * 0 + R0 */
    reg(&t, R200_PP_TXABLEND_0, 8 << 10);        /* 0 * 0 + TFACTOR */
    reg(&t, R200_SE_VTE_CNTL, 0x3f | 1 << 10 | 1 << 12);
    reg(&t, R200_SE_VTX_FMT_0, R200_VTX_Z0 | R200_VTX_W0);
    reg(&t, R200_SE_VTX_FMT_1, 4);               /* s, t, r, q */
    reg(&t, R200_SE_TCL_OUTPUT_FMT_0, R200_VTX_Z0 | R200_VTX_W0);
    reg(&t, R200_SE_TCL_OUTPUT_FMT_1, 4);
    /* clip space from the corners */
    for (i = 0; i < 4; i++) {
        vb[i * 4] = cpu_to_le32(f2u((quad[i][0] + 512) / 640 - 1));
        vb[i * 4 + 1] = cpu_to_le32(f2u(quad[i][1] / 11 - 1));
        vb[i * 4 + 2] = 0;
        vb[i * 4 + 3] = cpu_to_le32(f2u(1));
        vb[16 + i * 4] = cpu_to_le32(f2u(quad[i][0]));
        vb[16 + i * 4 + 1] = cpu_to_le32(f2u(quad[i][1]));
        vb[16 + i * 4 + 2] = 0;
        vb[16 + i * 4 + 3] = cpu_to_le32(f2u(1));
    }
    qpci_memwrite(t.dev, t.fb, VB, vb, sizeof(vb));
    d[0] = 2;
    d[1] = 4 | 4 << 8 | 4 << 16 | 4 << 24;
    d[2] = VB;
    d[3] = VB + 16 * 4;
    pkt3(&t, 0x2f, d, 4);                        /* 3D_LOAD_VBPNTR */
    d[0] = 13 | (2 << 4) | 4 << 16;              /* a quad */
    pkt3(&t, 0x34, d, 1);                        /* 3D_DRAW_VBUF_2 */
    for (y = 0; y < 22; y += 3) {
        for (x = 0; x < 256; x += 7) {
            uint32_t v = qpci_io_readl(t.dev, t.fb, MENU_BAR +
                                       macro_tiled(MENU_BAR, 1280 * 4,
                                                   512 + x, y));

            g_assert_cmphex(v, ==, 0xff000000 | x << 8 | y);
        }
    }
    stop(&t);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    if (!qtest_has_device("radeon")) {
        return g_test_run();
    }
    qtest_add_func("/radeon-3d/depth", test_depth);
    qtest_add_func("/radeon-3d/cull", test_cull);
    qtest_add_func("/radeon-3d/color-kept", test_color_kept);
    qtest_add_func("/radeon-3d/stencil", test_stencil);
    qtest_add_func("/radeon-3d/indexed", test_indexed);
    qtest_add_func("/radeon-3d/mipmap", test_mipmap);
    qtest_add_func("/radeon-3d/surface-swap", test_surface_swap);
    qtest_add_func("/radeon-3d/color-order", test_color_order);
    qtest_add_func("/radeon-3d/nonsurf-swap", test_nonsurf_swap);
    qtest_add_func("/radeon-3d/tex-unit2", test_tex_unit2);
    qtest_add_func("/radeon-3d/cube", test_cube);
    qtest_add_func("/radeon-3d/indx-buffer", test_indx_buffer);
    qtest_add_func("/radeon-3d/rv100/tcl-transform", test_r100_tcl_transform);
    qtest_add_func("/radeon-3d/rv100/tcl-light", test_r100_tcl_light);
    qtest_add_func("/radeon-3d/rv100/tcl-texgen", test_r100_tcl_texgen);
    /* the Mobility 9000 (M9) and the Radeon 9250 */
    qtest_add_data_func("/radeon-3d/rv250/tcl-transform", "rv250",
                        test_tcl_transform);
    qtest_add_data_func("/radeon-3d/rv250/tcl-light", "rv250", test_tcl_light);
    qtest_add_data_func("/radeon-3d/rv280/tcl-transform", "rv280",
                        test_tcl_transform);
    qtest_add_data_func("/radeon-3d/rv280/tcl-light", "rv280", test_tcl_light);
    qtest_add_data_func("/radeon-3d/rv250/abgr8888", "rv250", test_r200_abgr);
    qtest_add_data_func("/radeon-3d/rv280/rect-texture", "rv280",
                        test_r200_rect_texture);
    return g_test_run();
}
