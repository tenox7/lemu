/*
 * QTest testcase for the radeon device (the R100 and R200 generations)
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "libqos/pci.h"
#include "hw/pci/pci_regs.h"
#include "pci-boot.h"

#define CLOCK_CNTL_INDEX    0x0008
#define CLOCK_CNTL_DATA     0x000c
#define GEN_INT_CNTL        0x0040
#define GEN_INT_STATUS      0x0044
#define CSQ_APER_PRIMARY    0x1000
#define DP_GUI_MASTER_CNTL  0x146c
#define SRC_PITCH_OFFSET    0x1428
#define DST_PITCH_OFFSET    0x142c
#define SRC_X_Y             0x1590
#define DST_X_Y             0x1594
#define DST_WIDTH_HEIGHT    0x1598
#define DP_CNTL             0x16c0
#define DP_DATATYPE         0x16c4
#define DP_MIX              0x16c8
#define DP_WRITE_MASK       0x16cc
#define DP_CNTL_XDIR_YDIR_YMAJOR 0x16d0
#define DEFAULT_SC_BOTTOM_RIGHT 0x16e8
#define SC_TOP_LEFT         0x16ec
#define SC_BOTTOM_RIGHT     0x16f0
#define PP_CNTL             0x1c38

#define GMC_SRC_PITCH_OFFSET 0x00000001
#define GMC_DST_PITCH_OFFSET 0x00000002
#define GMC_DST_CLIP        0x00000008

#define PLL_WR_EN           0x80
#define PPLL_REF_DIV        0x03
#define PPLL_ATOMIC_UPDATE  0x00008000

#define CRTC_VBLANK_INT     0x00000001
#define SW_INT_TEST         0x02000000
#define SW_INT_FIRE         0x04000000

typedef struct {
    QOSState *qs;
    QTestState *qts;
    QPCIBus *bus;
    QPCIDevice *dev;
    QPCIBar mmio;
} Ctx;

static void start(Ctx *t, const char *model)
{
    t->qs = pci_boot("-vga none -device radeon,model=%s,addr=04.0",
                     model);
    t->qts = t->qs->qts;
    t->bus = t->qs->pcibus;
    t->dev = qpci_device_find(t->bus, QPCI_DEVFN(4, 0));
    g_assert(t->dev);
    qpci_device_enable(t->dev);
    t->mmio = qpci_iomap(t->dev, 2, NULL);
}

static void stop(Ctx *t)
{
    g_free(t->dev);
    qtest_shutdown(t->qs);
}

static void reg(Ctx *t, uint32_t r, uint32_t v)
{
    qpci_io_writel(t->dev, t->mmio, r, v);
}

static uint32_t rd(Ctx *t, uint32_t r)
{
    return qpci_io_readl(t->dev, t->mmio, r);
}

static const char *const models[] = { "rv100", "rv250", "rv280" };

/* registers that are not modeled read back what was written */
static void test_readback(void)
{
    Ctx t;

    for (int i = 0; i < ARRAY_SIZE(models); i++) {
        start(&t, models[i]);
        reg(&t, PP_CNTL, 0x12345678);
        g_assert_cmphex(rd(&t, PP_CNTL), ==, 0x12345678);
        stop(&t);
    }
}

/*
 * The PLL registers keep their values, and an update of the dividers is
 * done at once, so a driver that waits for it goes on.
 */
static void test_pll(void)
{
    Ctx t;

    for (int i = 0; i < ARRAY_SIZE(models); i++) {
        start(&t, models[i]);
        reg(&t, CLOCK_CNTL_INDEX, PPLL_REF_DIV | PLL_WR_EN);
        reg(&t, CLOCK_CNTL_DATA, PPLL_ATOMIC_UPDATE | 0x1c);
        reg(&t, CLOCK_CNTL_INDEX, PPLL_REF_DIV);
        g_assert_cmphex(rd(&t, CLOCK_CNTL_DATA), ==, 0x1c);
        stop(&t);
    }
}

/* the software interrupt that the CP fires can be acked */
static void test_sw_int(void)
{
    Ctx t;

    for (int i = 0; i < ARRAY_SIZE(models); i++) {
        start(&t, models[i]);
        reg(&t, GEN_INT_STATUS, SW_INT_FIRE);
        g_assert_cmphex(rd(&t, GEN_INT_STATUS) & SW_INT_TEST, ==,
                        SW_INT_TEST);
        reg(&t, GEN_INT_STATUS, SW_INT_TEST);
        g_assert_cmphex(rd(&t, GEN_INT_STATUS) & SW_INT_TEST, ==, 0);
        stop(&t);
    }
}

/*
 * A type 0 packet that writes the CSQ aperture would feed the CP from
 * inside itself, one level for each dword of the packet: it is dropped, and
 * QEMU does not run out of stack. 0x4000 levels fit in Linux's 8 MB stack
 * but not in macOS's 512 KB thread stacks; run with ulimit -s 512 to see
 * QEMU crash without the check.
 */
static void test_csq_recursion(void)
{
    /* type 0, CSQ_APER_PRIMARY, one register, 0x4000 dwords */
    uint32_t hdr = 0x3fff << 16 | 1 << 15 | CSQ_APER_PRIMARY >> 2;
    Ctx t;

    start(&t, "rv100");
    for (int i = 0; i < 64; i++) {
        reg(&t, CSQ_APER_PRIMARY, hdr);
    }
    reg(&t, PP_CNTL, 0xcafe);
    g_assert_cmphex(rd(&t, PP_CNTL), ==, 0xcafe);
    stop(&t);
}

/* the frame timer runs all the time and sets the status bits every frame */
static void test_vblank(void)
{
    Ctx t;

    for (int i = 0; i < ARRAY_SIZE(models); i++) {
        start(&t, models[i]);
        qtest_clock_step(t.qts, 100 * 1000 * 1000);
        g_assert_cmphex(rd(&t, GEN_INT_STATUS) & CRTC_VBLANK_INT, ==,
                        CRTC_VBLANK_INT);
        stop(&t);
    }
}

/* every chip of the R100 and R200 generations, with its PCI identity */
static const struct {
    const char *model;
    uint16_t dev_id;
    uint16_t subsys;    /* of ATI's board, 0: none */
} ids[] = {
    { "5144", 0x5144, 0x008a }, { "5145", 0x5145 }, { "5146", 0x5146 },
    { "5147", 0x5147 }, { "rv100", 0x5159, 0x013a }, { "515a", 0x515a },
    { "es1000", 0x515e, 0x515e }, { "5969", 0x5969 }, { "m6", 0x4c59 },
    { "4c5a", 0x4c5a }, { "rs100", 0x4136 }, { "4336", 0x4336 },
    { "rv200", 0x5157, 0x013a }, { "5158", 0x5158 }, { "m7", 0x4c57 },
    { "4c58", 0x4c58 }, { "rs200", 0x4137 }, { "4237", 0x4237 },
    { "4337", 0x4337 }, { "4437", 0x4437 }, { "r200", 0x514c },
    { "514d", 0x514d }, { "5148", 0x5148 }, { "4242", 0x4242 },
    { "516c", 0x516c }, { "rv250d", 0x4966 }, { "4967", 0x4967 },
    { "4c64", 0x4c64 }, { "rv250", 0x4c66 }, { "4c67", 0x4c67 },
    { "rs300", 0x5834 }, { "5835", 0x5835 }, { "7834", 0x7834 },
    { "7835", 0x7835 }, { "rv280", 0x5960 }, { "rv280b", 0x5961 },
    { "5962", 0x5962 }, { "0x5963", 0x5963 }, { "5964", 0x5964 },
    { "5965", 0x5965 }, { "5c61", 0x5c61 }, { "m9plus", 0x5c63 },
};

static void test_ids(void)
{
    Ctx t;

    for (int i = 0; i < ARRAY_SIZE(ids); i++) {
        start(&t, ids[i].model);
        g_assert_cmphex(qpci_config_readw(t.dev, PCI_VENDOR_ID), ==, 0x1002);
        g_assert_cmphex(qpci_config_readw(t.dev, PCI_DEVICE_ID), ==,
                        ids[i].dev_id);
        g_assert_cmphex(qpci_config_readw(t.dev, PCI_CLASS_DEVICE), ==,
                        0x0300);
        if (ids[i].subsys) {
            g_assert_cmphex(qpci_config_readw(t.dev,
                                              PCI_SUBSYSTEM_VENDOR_ID), ==,
                            0x1002);
            g_assert_cmphex(qpci_config_readw(t.dev, PCI_SUBSYSTEM_ID), ==,
                            ids[i].subsys);
        }
        stop(&t);
    }
}

/* the machine can give the board's own subsystem and revision */
static void test_subsys(void)
{
    Ctx t;

    t.qs = pci_boot("-vga none -device radeon,model=rv200,x-subsys-vendor="
                    "0x103c,x-subsys-id=0x1292,x-revision=2,addr=04.0");
    t.qts = t.qs->qts;
    t.bus = t.qs->pcibus;
    t.dev = qpci_device_find(t.bus, QPCI_DEVFN(4, 0));
    g_assert(t.dev);
    g_assert_cmphex(qpci_config_readw(t.dev, PCI_SUBSYSTEM_VENDOR_ID), ==,
                    0x103c);
    g_assert_cmphex(qpci_config_readw(t.dev, PCI_SUBSYSTEM_ID), ==, 0x1292);
    g_assert_cmphex(qpci_config_readb(t.dev, PCI_REVISION_ID), ==, 2);
    stop(&t);
}

/* Migration: a running card is saved and comes back as it was */

#define MC_FB_LOCATION      0x0148
#define CRTC_GEN_CNTL       0x0050
#define CRTC_H_TOTAL_DISP   0x0200
#define CRTC_V_TOTAL_DISP   0x0208
#define CRTC_VLINE_CRNT_VLINE 0x0210
#define CRTC_OFFSET         0x0224
#define CRTC_PITCH          0x022c
#define SURFACE_CNTL        0x0b00
#define SURFACE0_LOWER      0x0b04
#define SURFACE0_UPPER      0x0b08
#define SURFACE0_INFO       0x0b0c
#define CP_RB_BASE          0x0700
#define CP_RB_CNTL          0x0704
#define CP_RB_RPTR          0x0710
#define CP_RB_WPTR          0x0714
#define CP_CSQ_CNTL         0x0740
#define CSQ_APER_INDIRECT   0x1300
#define SCRATCH_REG0        0x15e0
#define SCRATCH_REG1        0x15e4
#define PP_MISC             0x1c14
#define RB3D_CNTL           0x1c3c
#define RB3D_COLOROFFSET    0x1c40
#define RE_WIDTH_HEIGHT     0x1c44
#define RB3D_COLORPITCH     0x1c48
#define SE_CNTL             0x1c4c
#define SE_COORD_FMT        0x1c50
#define SE_CNTL_STATUS      0x2140
#define RE_TOP_LEFT         0x26c0
#define TCL_VECTOR_INDX     0x2200
#define TCL_VECTOR_DATA     0x2204
#define R100_SE_VPORT_XSCALE    0x1d98
#define R100_TCL_MATRIX_SELECT_0 0x225c
#define R100_TCL_MATRIX_SELECT_1 0x2260
#define R200_SE_VAP_CNTL        0x2080
#define R200_SE_VTX_FMT_0       0x2088
#define R200_SE_VTX_FMT_1       0x208c
#define R200_SE_TCL_OUTPUT_FMT_0 0x2090
#define R200_SE_VPORT_XSCALE    0x2098
#define R200_SE_VTE_CNTL        0x20b0
#define R200_TCL_MATRIX_SEL_0   0x2230
#define R200_PP_TXCBLEND_0      0x2f00
#define R200_PP_TXCBLEND2_0     0x2f04
#define R200_PP_TXABLEND_0      0x2f08
#define R200_PP_TXABLEND2_0     0x2f0c

#define CRTC_EXT_DISP_EN    0x01000000
#define CRTC_EN             0x02000000
#define CRTC_PIX_WIDTH_32   0x00000600
#define SWP_16BPP           0x00100000
#define SWP_32BPP           0x00200000
#define CSQ_PRIBM_INDBM     (4u << 28)
#define RB_NO_UPDATE        (1u << 27)

#define MIG_W           64      /* the screen, and the 3D colour buffer */
#define MIG_H           32
#define MIG_SURFACE     0x200000
#define MIG_MARKER      0x300000
#define MIG_CB          0x400000
#define MIG_VB          0x480000
#define MIG_RING        0x500000
#define MIG_HEAVY       6       /* draws whose cost is more than a slice */

static uint32_t f2u(float f)
{
    uint32_t u;

    memcpy(&u, &f, 4);
    return u;
}

static void fbw(Ctx *t, QPCIBar fb, uint32_t off, uint32_t v)
{
    qpci_io_writel(t->dev, fb, off, v);
}

static uint32_t fbr(Ctx *t, QPCIBar fb, uint32_t off)
{
    return qpci_io_readl(t->dev, fb, off);
}

static char *mig_screendump(QTestState *qts, const char *dir,
                            const char *name)
{
    char *path = g_build_filename(dir, name, NULL);
    char *contents;
    gsize len;

    qtest_qmp_assert_success(qts, "{'execute':'screendump','arguments':"
                             " {'filename':%s}}", path);
    g_assert_true(g_file_get_contents(path, &contents, &len, NULL));
    g_assert_true(g_str_has_prefix(contents, "P6\n64 32\n255\n"));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_free(path);
    return contents;
}

static void mig_wait(QTestState *qts)
{
    for (;;) {
        QDict *r = qtest_qmp_assert_success_ref(qts,
                                                "{'execute':'query-migrate'}");
        const char *st = qdict_get_try_str(r, "status");

        if (st && !strcmp(st, "completed")) {
            qobject_unref(r);
            return;
        }
        g_assert_true(!st || (strcmp(st, "failed") &&
                              strcmp(st, "cancelled")));
        qobject_unref(r);
        g_usleep(1000);
    }
}

/* loads n vectors of four floats at addr, all but the last 'less' */
static void mig_vectors(Ctx *t, int addr, const float *v, int n, int less)
{
    reg(t, TCL_VECTOR_INDX, addr | 1 << 16);
    for (int i = 0; i < n * 4 - less; i++) {
        reg(t, TCL_VECTOR_DATA, f2u(v[i]));
    }
}

/*
 * The TCL with identity matrices and a 64 x 64 viewport, as in
 * radeon-3d-test, but for the last two floats of the last matrix, which
 * come after the migration.
 */
static void mig_tcl_state(Ctx *t, bool r200)
{
    static const float ident[16] = {
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1
    };
    static const float vport[6] = { 32, 32, 32, 32, 0.5f, 0.5f };

    reg(t, RB3D_COLOROFFSET, MIG_CB);
    reg(t, RB3D_COLORPITCH, MIG_W);
    reg(t, RE_TOP_LEFT, 0);
    reg(t, RE_WIDTH_HEIGHT, (MIG_W - 1) | (MIG_W - 1) << 16);
    reg(t, RB3D_CNTL, 6 << 10);                 /* ARGB8888, no depth */
    reg(t, PP_MISC, 0);
    if (r200) {
        reg(t, SE_COORD_FMT, 3);
        reg(t, SE_CNTL, (3 << 1) | (3 << 3) | (2 << 8) | (2 << 10));
        reg(t, PP_CNTL, 1 << 12);
        reg(t, R200_PP_TXCBLEND_0, 4 << 10);
        reg(t, R200_PP_TXCBLEND2_0, 1 << 16);
        reg(t, R200_PP_TXABLEND_0, 4 << 10);
        reg(t, R200_PP_TXABLEND2_0, 1 << 16);
        reg(t, R200_SE_VAP_CNTL, 1);
        reg(t, SE_CNTL_STATUS, 0);
        reg(t, R200_SE_TCL_OUTPUT_FMT_0, 1 | 2 | 3 << 11);
        reg(t, R200_SE_VTE_CNTL, 0x3f);
        for (int i = 0; i < 6; i++) {
            reg(t, R200_SE_VPORT_XSCALE + i * 4, f2u(vport[i]));
        }
        reg(t, R200_TCL_MATRIX_SEL_0, 0);
        reg(t, R200_TCL_MATRIX_SEL_0 + 4, 0);
        reg(t, R200_TCL_MATRIX_SEL_0 + 8, 1);
        reg(t, R200_SE_VTX_FMT_0, 1 | 2 | 3 << 11);
        reg(t, R200_SE_VTX_FMT_1, 0);
        mig_vectors(t, 0x80, ident, 4, 0);
        mig_vectors(t, 0x84, ident, 4, 2);
    } else {
        reg(t, PP_CNTL, 0);
        reg(t, SE_CNTL_STATUS, 0);
        reg(t, SE_CNTL, (3 << 1) | (3 << 3) | (2 << 8) | (2 << 10) |
            (3 << 24));
        reg(t, SE_COORD_FMT, 1 << 16);
        for (int i = 0; i < 6; i++) {
            reg(t, R100_SE_VPORT_XSCALE + i * 4, f2u(vport[i]));
        }
        reg(t, R100_TCL_MATRIX_SELECT_0, 1 | 2 << 16);
        reg(t, R100_TCL_MATRIX_SELECT_1, 0);
        mig_vectors(t, 0, ident, 4, 0);
        mig_vectors(t, 4, ident, 4, 0);
        mig_vectors(t, 8, ident, 4, 2);
    }
}

/*
 * A running card is migrated in the middle of everything: a mode on the
 * screen with its PLL programmed, a surface with its own swap and the
 * visible buffer kept in another order than the memory around it, the
 * ring stopped with work left in its read-ahead FIFO, a packet half
 * written to the indirect PIO aperture and a TCL vector half loaded.
 * The screen must look the same, the memory must not be reordered again,
 * and everything must go on where it stopped.
 */
static void test_migration(const void *data)
{
    const char *model = data;
    bool r200 = !strcmp(model, "rv280");
    static const float pos[3][4] = {
        { -0.5f, -0.5f, 0, 1 }, { 0.5f, -0.5f, 0, 1 }, { -0.5f, 0.5f, 0, 1 }
    };
    g_autofree char *dir = g_dir_make_tmp("radeon-migration-XXXXXX", NULL);
    g_autofree char *file = g_build_filename(dir, "state", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", file);
    g_autofree char *before = NULL;
    g_autofree char *after = NULL;
    uint32_t ring = 0, vb[3 * 8];
    QPCIBar fb, vga;
    QOSState *dst;
    Ctx t, d;

    t.qs = pci_boot("-S -vga none -device radeon,model=%s,addr=04.0", model);
    t.qts = t.qs->qts;
    t.bus = t.qs->pcibus;
    t.dev = qpci_device_find(t.bus, QPCI_DEVFN(4, 0));
    g_assert(t.dev);
    qpci_device_enable(t.dev);
    fb = qpci_iomap(t.dev, 0, NULL);
    t.mmio = qpci_iomap(t.dev, 2, NULL);
    vga = qpci_legacy_iomap(t.dev, 0x3c0);

    /* the frame buffer at GPU address 0 */
    reg(&t, MC_FB_LOCATION, 0x00ff0000);
    mig_tcl_state(&t, r200);

    /* a 64 x 32 mode of 32 bit pixels, and the PLL programmed */
    for (int y = 0; y < MIG_H; y++) {
        for (int x = 0; x < MIG_W; x++) {
            fbw(&t, fb, (y * MIG_W + x) * 4,
                0xff000000 | (x * 4) << 16 | (y * 8) << 8 | 0x40);
        }
    }
    reg(&t, CRTC_H_TOTAL_DISP, (MIG_W / 8 - 1) << 16 | 15);
    reg(&t, CRTC_V_TOTAL_DISP, (MIG_H - 1) << 16 | 39);
    reg(&t, CRTC_OFFSET, 0);
    reg(&t, CRTC_PITCH, MIG_W / 8);
    reg(&t, CRTC_GEN_CNTL, CRTC_EXT_DISP_EN | CRTC_EN | CRTC_PIX_WIDTH_32);
    qpci_io_readb(t.dev, vga, 0x1a);
    qpci_io_writeb(t.dev, vga, 0, 0x20);
    reg(&t, CLOCK_CNTL_INDEX, PPLL_REF_DIV | PLL_WR_EN);
    reg(&t, CLOCK_CNTL_DATA, PPLL_ATOMIC_UPDATE | 0x1c);
    reg(&t, CLOCK_CNTL_INDEX, PPLL_REF_DIV);

    /* a surface with the 32 bit swap */
    reg(&t, SURFACE0_INFO, SWP_32BPP);
    reg(&t, SURFACE0_LOWER, MIG_SURFACE);
    reg(&t, SURFACE0_UPPER, MIG_SURFACE + 0xfffff);
    fbw(&t, fb, MIG_SURFACE, 0xaabbccdd);
    fbw(&t, fb, MIG_MARKER, 0x11223344);

    /* half of 3D_LOAD_VBPNTR through the indirect PIO aperture */
    reg(&t, CSQ_APER_INDIRECT, 0xc0000000 | 3 << 16 | 0x2f << 8);
    reg(&t, CSQ_APER_INDIRECT, 2);
    reg(&t, CSQ_APER_INDIRECT, 4 | 4 << 8 | 4 << 16 | 4 << 24);

    /*
     * The ring: draws of no vertices that cost a slice of work together,
     * then a scratch register. The CP reads it all into its FIFO and
     * stops after the first slice.
     */
    for (int i = 0; i < MIG_HEAVY; i++) {
        fbw(&t, fb, MIG_RING + ring++ * 4, 0xc0000000 | 0x35 << 8);
        fbw(&t, fb, MIG_RING + ring++ * 4, 0xffffu << 16);
    }
    fbw(&t, fb, MIG_RING + ring++ * 4, SCRATCH_REG0 >> 2);
    fbw(&t, fb, MIG_RING + ring++ * 4, 0x600df00d);
    reg(&t, SCRATCH_REG0, 0);
    reg(&t, CP_RB_BASE, MIG_RING);
    reg(&t, CP_RB_CNTL, 8 | RB_NO_UPDATE);      /* 512 dwords */
    reg(&t, CP_CSQ_CNTL, CSQ_PRIBM_INDBM);
    reg(&t, CP_RB_WPTR, ring);
    g_assert_cmphex(rd(&t, CP_RB_RPTR), ==, ring);
    g_assert_cmphex(rd(&t, SCRATCH_REG0), ==, 0);

    /*
     * The swap outside the surfaces: the marker is reordered, the visible
     * buffer stays as it is (pinned) and the surface keeps its own.
     */
    reg(&t, SURFACE_CNTL, SWP_16BPP);
    g_assert_cmphex(fbr(&t, fb, MIG_MARKER), ==, 0x22114433);
    g_assert_cmphex(fbr(&t, fb, MIG_SURFACE), ==, 0xaabbccdd);
    g_assert_cmphex(fbr(&t, fb, 4), ==, 0xff040040);
    g_assert_cmphex(rd(&t, SCRATCH_REG0), ==, 0);
    before = mig_screendump(t.qts, dir, "before.ppm");

    qtest_qmp_assert_success(t.qts, "{'execute':'migrate','arguments':"
                             " {'uri':%s}}", uri);
    mig_wait(t.qts);
    g_free(t.dev);
    qtest_shutdown(t.qs);

    dst = pci_boot("-S -vga none -device radeon,model=%s,addr=04.0 "
                   "-incoming defer", model);
    d.qs = dst;
    d.qts = dst->qts;
    d.bus = dst->pcibus;
    d.dev = qpci_device_find(d.bus, QPCI_DEVFN(4, 0));
    g_assert(d.dev);
    d.mmio = t.mmio;
    qtest_qmp_assert_success(d.qts, "{'execute':'migrate-incoming',"
                             " 'arguments':{'uri':%s}}", uri);
    mig_wait(d.qts);
    g_assert_cmpint(g_unlink(file), ==, 0);

    /* the screen, the memory and the registers as they were */
    after = mig_screendump(d.qts, dir, "after.ppm");
    g_assert_cmpmem(before, MIG_W * MIG_H * 3 + 13,
                    after, MIG_W * MIG_H * 3 + 13);
    g_assert_cmphex(fbr(&d, fb, MIG_MARKER), ==, 0x22114433);
    g_assert_cmphex(fbr(&d, fb, MIG_SURFACE), ==, 0xaabbccdd);
    g_assert_cmphex(fbr(&d, fb, 4), ==, 0xff040040);
    g_assert_cmphex(rd(&d, CRTC_PITCH), ==, MIG_W / 8);
    g_assert_cmphex(rd(&d, SURFACE0_LOWER), ==, MIG_SURFACE);
    g_assert_cmphex(rd(&d, SURFACE0_INFO), ==, SWP_32BPP);
    g_assert_cmphex(rd(&d, SURFACE_CNTL), ==, SWP_16BPP);
    reg(&d, CLOCK_CNTL_INDEX, PPLL_REF_DIV);
    g_assert_cmphex(rd(&d, CLOCK_CNTL_DATA), ==, 0x1c);
    g_assert_cmphex(rd(&d, CP_RB_RPTR), ==, ring);

    /* the ring goes on with the work it had left */
    g_assert_cmphex(rd(&d, SCRATCH_REG0), ==, 0);
    qtest_qmp_assert_success(d.qts, "{'execute':'cont'}");
    qtest_clock_step(d.qts, 1000 * 1000);
    g_assert_cmphex(rd(&d, SCRATCH_REG0), ==, 0x600df00d);
    /* and the frame timer with the scan */
    qtest_clock_step(d.qts, 100 * 1000 * 1000);
    g_assert_cmphex(rd(&d, GEN_INT_STATUS) & CRTC_VBLANK_INT, ==,
                    CRTC_VBLANK_INT);

    /* the swaps come off as they would have before */
    reg(&d, SURFACE_CNTL, 0);
    g_assert_cmphex(fbr(&d, fb, MIG_MARKER), ==, 0x11223344);
    g_assert_cmphex(fbr(&d, fb, 4), ==, 0xff040040);
    reg(&d, SURFACE0_UPPER, 0);
    g_assert_cmphex(fbr(&d, fb, MIG_SURFACE), ==, 0xddccbbaa);

    /* the TCL vector and the packet are finished, and a triangle drawn */
    reg(&d, TCL_VECTOR_DATA, 0);
    reg(&d, TCL_VECTOR_DATA, f2u(1));
    for (int i = 0; i < MIG_W * MIG_W; i++) {
        fbw(&d, fb, MIG_CB + i * 4, 0xff000000);
    }
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 4; k++) {
            vb[i * 4 + k] = f2u(pos[i][k]);
            vb[12 + i * 4 + k] = f2u(k == 1 || k == 3 ? 1 : 0);
        }
    }
    for (int i = 0; i < 24; i++) {
        fbw(&d, fb, MIG_VB + i * 4, vb[i]);
    }
    reg(&d, CSQ_APER_INDIRECT, MIG_VB);
    reg(&d, CSQ_APER_INDIRECT, MIG_VB + 12 * 4);
    if (r200) {
        reg(&d, CSQ_APER_INDIRECT, 0xc0000000 | 0x34 << 8);
        reg(&d, CSQ_APER_INDIRECT, 4 | 2 << 4 | 1 << 6 | 3 << 16);
    } else {
        reg(&d, CSQ_APER_INDIRECT, 0xc0000000 | 1 << 16 | 0x28 << 8);
        reg(&d, CSQ_APER_INDIRECT, 1u << 31 | 1 | 2 | 4);
        reg(&d, CSQ_APER_INDIRECT, 4 | 2 << 4 | 1 << 9 | 3 << 16);
    }
    /* (16,16) (48,16) (16,48) */
    g_assert_cmphex(fbr(&d, fb, MIG_CB + (20 * MIG_W + 20) * 4), ==,
                    0xff00ff00);
    g_assert_cmphex(fbr(&d, fb, MIG_CB + (36 * MIG_W + 36) * 4), ==,
                    0xff000000);

    g_free(d.dev);
    qtest_shutdown(d.qs);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/*
 * A CNTL_BITBLT packet gives top left corners and picks its own directions:
 * a source and a destination that overlap copy as a whole, whatever
 * DP_CNTL says. ATI's Windows 98 driver moves windows so, with DP_CNTL
 * left to right and top to bottom; a window moved down and right left a
 * copy of its corner inside itself. DP_CNTL keeps what was written.
 */
#define BLT_PITCH       64      /* pixels */
#define BLT_SIZE        32      /* the square that is drawn first */
#define CP3_CNTL_BITBLT 0x92

static uint32_t blt_pixel(int x, int y)
{
    return 0xff000000 | y << 8 | x;
}

static void blt_overlap(Ctx *t, QPCIBar fb, int sx, int sy, int dx, int dy,
                        int w, int h)
{
    const uint32_t pkt[] = {
        0xc0000000 | 7 << 16 | CP3_CNTL_BITBLT << 8,
        /* both pitch offsets and the scissor, no brush, SRCCOPY, 32 bit */
        0x72cc36f0 | GMC_SRC_PITCH_OFFSET | GMC_DST_PITCH_OFFSET |
        GMC_DST_CLIP,
        (BLT_PITCH * 4 / 64) << 22, (BLT_PITCH * 4 / 64) << 22,
        0, BLT_SIZE << 16 | BLT_SIZE,
        sx << 16 | sy, dx << 16 | dy, w << 16 | h,
    };

    for (int y = 0; y < BLT_SIZE; y++) {
        for (int x = 0; x < BLT_SIZE; x++) {
            fbw(t, fb, (y * BLT_PITCH + x) * 4, blt_pixel(x, y));
        }
    }
    reg(t, DP_CNTL, 3);
    for (int i = 0; i < ARRAY_SIZE(pkt); i++) {
        reg(t, CSQ_APER_PRIMARY, pkt[i]);
    }
    for (int y = 0; y < BLT_SIZE; y++) {
        for (int x = 0; x < BLT_SIZE; x++) {
            bool in = x >= dx && x < dx + w && y >= dy && y < dy + h;
            uint32_t want = in ? blt_pixel(x - dx + sx, y - dy + sy) :
                                 blt_pixel(x, y);

            g_assert_cmphex(fbr(t, fb, (y * BLT_PITCH + x) * 4), ==, want);
        }
    }
    g_assert_cmphex(rd(t, DP_CNTL) & 3, ==, 3);
}

static void test_bitblt_overlap(void)
{
    QPCIBar fb;
    Ctx t;

    for (int i = 0; i < ARRAY_SIZE(models); i++) {
        start(&t, models[i]);
        fb = qpci_iomap(t.dev, 0, NULL);
        reg(&t, MC_FB_LOCATION, 0x00ff0000);
        /* the source scissor that DP_GUI_MASTER_CNTL takes */
        reg(&t, DEFAULT_SC_BOTTOM_RIGHT, BLT_SIZE << 16 | BLT_SIZE);
        blt_overlap(&t, fb, 4, 4, 9, 11, 16, 16);   /* down and right */
        blt_overlap(&t, fb, 9, 11, 4, 4, 16, 16);   /* up and left */
        blt_overlap(&t, fb, 4, 6, 10, 6, 16, 8);    /* right on its rows */
        blt_overlap(&t, fb, 12, 4, 4, 9, 16, 16);   /* down and left */
        stop(&t);
    }
}

/*
 * The 2D directions: a DP_GUI_MASTER_CNTL write sets them left to right
 * and top to bottom, as ATI's Mac OS X Radeon 7000 driver needs (it clears
 * DP_CNTL once and blits from top left corners). DST_X_Y leaves them:
 * AIX 5.3's X server sets DP_CNTL_XDIR_YDIR_YMAJOR, then copies down and
 * right from the bottom right corners; AmigaOS 4.1 writes DST_X_Y first
 * and DP_CNTL after it.
 */
static void test_blit_directions(void)
{
    const int sx = 4, sy = 4, dx = 9, dy = 11, w = 16, h = 16;
    QPCIBar fb;
    Ctx t;

    for (int i = 0; i < ARRAY_SIZE(models); i++) {
        start(&t, models[i]);
        fb = qpci_iomap(t.dev, 0, NULL);
        reg(&t, MC_FB_LOCATION, 0x00ff0000);

        reg(&t, DP_CNTL, 0);
        reg(&t, DP_GUI_MASTER_CNTL, 0x72cc36f0 | GMC_DST_CLIP);
        g_assert_cmphex(rd(&t, DP_CNTL) & 3, ==, 3);

        reg(&t, DST_X_Y, 10 << 16 | 20);
        reg(&t, DP_CNTL, 0);
        reg(&t, DST_X_Y, 10 << 16 | 20);
        g_assert_cmphex(rd(&t, DP_CNTL) & 3, ==, 0);

        /* AIX's copy of an overlapping square down and right */
        for (int y = 0; y < BLT_SIZE; y++) {
            for (int x = 0; x < BLT_SIZE; x++) {
                fbw(&t, fb, (y * BLT_PITCH + x) * 4, blt_pixel(x, y));
            }
        }
        reg(&t, SRC_PITCH_OFFSET, (BLT_PITCH * 4 / 64) << 22);
        reg(&t, DST_PITCH_OFFSET, (BLT_PITCH * 4 / 64) << 22);
        reg(&t, SC_TOP_LEFT, 0);
        reg(&t, SC_BOTTOM_RIGHT, BLT_SIZE << 16 | BLT_SIZE);
        reg(&t, DP_MIX, 0xcc0000);
        reg(&t, DP_DATATYPE, 0x30d06);
        reg(&t, DP_WRITE_MASK, UINT32_MAX);
        reg(&t, DP_CNTL_XDIR_YDIR_YMAJOR, 0);
        reg(&t, SRC_X_Y, (sx + w - 1) << 16 | (sy + h - 1));
        reg(&t, DST_X_Y, (dx + w - 1) << 16 | (dy + h - 1));
        reg(&t, DST_WIDTH_HEIGHT, w << 16 | h);
        for (int y = 0; y < BLT_SIZE; y++) {
            for (int x = 0; x < BLT_SIZE; x++) {
                bool in = x >= dx && x < dx + w && y >= dy && y < dy + h;
                uint32_t want = in ? blt_pixel(x - dx + sx, y - dy + sy) :
                                     blt_pixel(x, y);

                g_assert_cmphex(fbr(&t, fb, (y * BLT_PITCH + x) * 4), ==,
                                want);
            }
        }
        stop(&t);
    }
}

/*
 * ATI's Mac OS 9 driver places the frame buffer with two 16-bit writes, the
 * start to MC_FB_LOCATION and the top to the half above it. Each changes
 * its own half, and the halves read back.
 */
static void test_mc_fb_halves(void)
{
    Ctx t;

    start(&t, "rv100");
    reg(&t, MC_FB_LOCATION, 0x9fffa000);
    qpci_io_writew(t.dev, t.mmio, MC_FB_LOCATION, 0xa000);
    qpci_io_writew(t.dev, t.mmio, MC_FB_LOCATION + 2, 0xa3ff);
    g_assert_cmphex(rd(&t, MC_FB_LOCATION), ==, 0xa3ffa000);
    g_assert_cmphex(qpci_io_readw(t.dev, t.mmio, MC_FB_LOCATION + 2), ==,
                    0xa3ff);
    qpci_io_writeb(t.dev, t.mmio, MC_FB_LOCATION + 1, 0x00);
    g_assert_cmphex(rd(&t, MC_FB_LOCATION), ==, 0xa3ff0000);
    stop(&t);
}

/*
 * The HOST_DATA swap of RBBM_GUICNTL swaps what the CPU writes to the
 * HOST_DATA registers, not the words of a HOSTDATA_BLT packet: ATI's Mac
 * OS 9 driver sets the 32-bit swap and puts its pixels in its packets in
 * the order they have in the frame buffer.
 */
#define RBBM_GUICNTL        0x172c
#define HOST_DATA_LAST      0x17e0
#define DST_Y_X             0x1438
#define DST_HEIGHT_WIDTH    0x143c
#define CP3_HOSTDATA_BLT    0x94
#define HOST_SWAP_32BIT     2

static void test_hostdata_guicntl(void)
{
    /* dst pitch offset, no brush, 32 bit, colour source, SRCCOPY, host */
    const uint32_t gmc = 0x03cc36f0 | GMC_DST_PITCH_OFFSET;
    const uint32_t pkt[] = {
        0xc0000000 | 7 << 16 | CP3_HOSTDATA_BLT << 8,
        gmc, (BLT_PITCH * 4 / 64) << 22, 0, 0,
        0 << 16 | 1, 1 << 16 | 1, 1, 0x11223344,
    };
    QPCIBar fb;
    Ctx t;

    for (int i = 0; i < ARRAY_SIZE(models); i++) {
        start(&t, models[i]);
        fb = qpci_iomap(t.dev, 0, NULL);
        reg(&t, MC_FB_LOCATION, 0x00ff0000);
        reg(&t, DEFAULT_SC_BOTTOM_RIGHT, BLT_SIZE << 16 | BLT_SIZE);
        reg(&t, DP_WRITE_MASK, UINT32_MAX);
        reg(&t, RBBM_GUICNTL, HOST_SWAP_32BIT);
        fbw(&t, fb, 4, 0);
        for (int j = 0; j < ARRAY_SIZE(pkt); j++) {
            reg(&t, CSQ_APER_PRIMARY, pkt[j]);
        }
        g_assert_cmphex(fbr(&t, fb, 4), ==, 0x11223344);
        g_assert_cmphex(rd(&t, RBBM_GUICNTL), ==, HOST_SWAP_32BIT);

        /* the CPU's own writes are swapped */
        fbw(&t, fb, 8, 0);
        reg(&t, DST_PITCH_OFFSET, (BLT_PITCH * 4 / 64) << 22);
        reg(&t, DP_GUI_MASTER_CNTL, gmc);
        reg(&t, DST_Y_X, 0 << 16 | 2);
        reg(&t, DST_HEIGHT_WIDTH, 1 << 16 | 1);
        reg(&t, HOST_DATA_LAST, 0x11223344);
        g_assert_cmphex(fbr(&t, fb, 8), ==, 0x44332211);
        stop(&t);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/radeon/ids", test_ids);
    qtest_add_func("/radeon/subsys", test_subsys);
    qtest_add_func("/radeon/readback", test_readback);
    qtest_add_func("/radeon/pll", test_pll);
    qtest_add_func("/radeon/sw-int", test_sw_int);
    qtest_add_func("/radeon/csq-recursion", test_csq_recursion);
    qtest_add_func("/radeon/vblank", test_vblank);
    qtest_add_func("/radeon/bitblt-overlap", test_bitblt_overlap);
    qtest_add_func("/radeon/blit-directions", test_blit_directions);
    qtest_add_func("/radeon/mc-fb-halves", test_mc_fb_halves);
    qtest_add_func("/radeon/hostdata-guicntl", test_hostdata_guicntl);
    qtest_add_data_func("/radeon/rv100/migration", "rv100", test_migration);
    qtest_add_data_func("/radeon/rv280/migration", "rv280", test_migration);
    return g_test_run();
}
