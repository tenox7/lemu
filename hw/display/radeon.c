/*
 * QEMU ATI SVGA emulation
 *
 * Copyright (c) 2019 BALATON Zoltan
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * This work is licensed under the GNU GPL license version 2 or later.
 */

/*
 * The radeon device: every chip of the R100 and R200 generations (the
 * Radeon 7000 to 9250, their Mobility, FireGL and IGP parts and the
 * ES1000), with the command processor, the 3D and TCL engines and the byte
 * swap model that the AmigaOS and MorphOS drivers need. ati-vga serves the
 * Rage 128 and older; the two share only the register names of ati_dbg.c.
 */

/*
 * The viewport, PLL and surface programming follow Linux's
 * radeon_legacy_crtc.c and r100.c:
 *
 * Copyright 2007-8 Advanced Micro Devices, Inc.
 * Copyright 2008 Red Hat Inc.
 * Copyright 2009 Jerome Glisse.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */

#include "qemu/osdep.h"
#include "radeon_int.h"
#include "radeon_regs.h"
#include "vga-access.h"
#include "hw/core/qdev-properties.h"
#include "vga_regs.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "ui/console.h"
#include "trace.h"
#include "migration/vmstate.h"

#define ATI_DEBUG_HW_CURSOR 0

/* where an AGP card has its AGP capability, as the real Radeons do */
#define RADEON_AGP_CAP                  0x58

/* the display registers and bits that radeon_regs.h does not have */
#define CRTC_STATUS                     0x005c
#define DAC_EXT_CNTL                    0x0280
#define DAC_MACRO_CNTL                  0x0d04
#define CRTC_VBLANK_CUR                 BIT(0)
#define CRTC_VBLANK_SAVE                BIT(1)
#define CRTC_VLINE_SYNC                 BIT(2)
#define CRTC_FRAME                      BIT(3)
#define CRTC_OFFSET_MASK                0x07fffff8U
#define CRTC_OFFSET_GUI_TRIG_OFFSET     BIT(30)
#define CRTC_OFFSET_LOCK                BIT(31)
#define CRTC_TILE_LINE_MASK             0xfU
#define CRTC_TILE_EN                    BIT(15)
#define SURF_TILE_MODE(info)            extract32(info, 16, 2)
#define SURF_TILE_COLOR_MACRO           0
#define SURF_TILE_COLOR_BOTH            1
/* the R200 family codes the tiling of a surface another way */
#define R200_SURF_TILE_NONE             0
#define R200_SURF_TILE_COLOR_MACRO      1
#define R200_SURF_TILE_COLOR_MICRO      2
#define R200_SURF_TILE_COLOR_BOTH       3
#define PLL_INDEX_MASK                  0x0000003f
#define PLL_DIV_SEL_MASK                0x00000300
#define PLL_INDEX_CNTL_MASK             (PLL_INDEX_MASK | PLL_WR_EN | \
                                         PLL_DIV_SEL_MASK)
#define APER_REG_ENDIAN_SHIFT           4
#define APER_REG_ENDIAN_BOTH            1
#define APER_REG_ENDIAN_1               2
#define APER_REG_ENDIAN_0               3
#define DAC_CMP_EN                      BIT(3)
#define DAC_CMP_OUTPUT                  BIT(7)
#define DAC_FORCE_BLANK_OFF_EN          BIT(4)
#define DAC_FORCE_DATA_EN               BIT(5)
#define DAC_FORCE_DATA_SEL_MASK         (3U << 6)
#define DAC_FORCE_DATA_MASK             (0x3ffU << 8)
#define DAC_PDWN_R                      BIT(16)
#define DAC_PDWN_G                      BIT(17)
#define DAC_PDWN_B                      BIT(18)

/* the reset values of the R100 */
#define RADEON_CRTC_GEN_CNTL_RESET      0x04000000U
#define RADEON_DAC_CNTL_RESET           0xff00000aU
#define RADEON_CRTC_OFFSET_CNTL_RESET   0x10000000U

/* the frame without a CRTC, or with a clock that the PLL cannot make */
#define RADEON_FRAME_NS                 (NANOSECONDS_PER_SECOND / 60)
#define RADEON_CRTC_LINE_MASK           0xfff
#define RADEON_CRTC_FRAME_MASK          0x001fffffU

#ifdef CONFIG_PIXMAN
#define DEFAULT_X_PIXMAN 3
#else
#define DEFAULT_X_PIXMAN 0
#endif

/*
 * Every chip of the R100 and R200 generations: the IDs of Linux's radeon
 * driver, and 516C and 5963, which only Mac OS X's ATIRadeon8500.kext
 * knows. subsys_id is the board ID of ATI's own cards where a driver
 * looks for it: the Windows 98 driver only takes a Radeon VE as 1002:013A,
 * the AIX driver only an ES1000 as 1002:515E.
 */
static const RadeonModel radeon_models[] = {
    { 0x5144, RADEON_R100, RADEON_SINGLE_CRTC, 0x008a, "r100",
      "Radeon QD (7200)" },
    { 0x5145, RADEON_R100, RADEON_SINGLE_CRTC, 0, NULL, "Radeon QE" },
    { 0x5146, RADEON_R100, RADEON_SINGLE_CRTC, 0, NULL, "Radeon QF" },
    { 0x5147, RADEON_R100, RADEON_SINGLE_CRTC, 0, NULL, "Radeon QG" },
    { 0x5159, RADEON_RV100, 0, 0x013a, "rv100", "Radeon 7000 / VE" },
    { 0x515a, RADEON_RV100, 0, 0, NULL, "Radeon VE QZ" },
    { 0x515e, RADEON_RV100, RADEON_SINGLE_CRTC | RADEON_PM_CAP, 0x515e,
      "es1000", "ES1000" },
    { 0x5969, RADEON_RV100, RADEON_SINGLE_CRTC, 0, NULL, "ES1000 (5969)" },
    { 0x4c59, RADEON_RV100, RADEON_MOBILITY, 0, "m6", "Mobility M6 LY" },
    { 0x4c5a, RADEON_RV100, RADEON_MOBILITY, 0, NULL, "Mobility M6 LZ" },
    { 0x4136, RADEON_RS100, RADEON_IGP, 0, "rs100", "IGP 320 (A)" },
    { 0x4336, RADEON_RS100, RADEON_IGP | RADEON_MOBILITY, 0, NULL,
      "IGP 320M" },
    { 0x5157, RADEON_RV200, 0, 0x013a, "rv200", "Radeon 7500" },
    { 0x5158, RADEON_RV200, 0, 0, NULL, "Radeon 7500 QX" },
    { 0x4c57, RADEON_RV200, RADEON_MOBILITY, 0, "m7", "Mobility M7 LW" },
    { 0x4c58, RADEON_RV200, RADEON_MOBILITY, 0, NULL,
      "Mobility FireGL 7800" },
    { 0x4137, RADEON_RS200, RADEON_IGP, 0, "rs200", "IGP 340" },
    { 0x4237, RADEON_RS200, RADEON_IGP, 0, NULL, "IGP 340 (B)" },
    { 0x4337, RADEON_RS200, RADEON_IGP | RADEON_MOBILITY, 0, NULL,
      "IGP 340M" },
    { 0x4437, RADEON_RS200, RADEON_IGP | RADEON_MOBILITY, 0, NULL,
      "Mobility 7000 IGP" },
    { 0x514c, RADEON_R200, 0, 0, "r200", "Radeon 8500 QL" },
    { 0x514d, RADEON_R200, 0, 0, NULL, "Radeon 9100 QM" },
    { 0x5148, RADEON_R200, 0, 0, NULL, "FireGL 8800 QH" },
    { 0x4242, RADEON_R200, 0, 0, NULL, "All-In-Wonder 8500 DV" },
    { 0x516c, RADEON_R200, 0, 0, NULL, "Radeon 8500 (Mac)" },
    { 0x4966, RADEON_RV250, 0, 0, "rv250d", "Radeon 9000 If" },
    { 0x4967, RADEON_RV250, 0, 0, NULL, "Radeon 9000 Ig" },
    { 0x4c64, RADEON_RV250, RADEON_MOBILITY, 0, NULL, "Mobility M9 Ld" },
    { 0x4c66, RADEON_RV250, RADEON_MOBILITY, 0, "rv250", "Mobility M9 Lf" },
    { 0x4c67, RADEON_RV250, RADEON_MOBILITY, 0, NULL, "Mobility M9 Lg" },
    { 0x5834, RADEON_RS300, RADEON_IGP, 0, "rs300", "IGP 9100" },
    { 0x5835, RADEON_RS300, RADEON_IGP | RADEON_MOBILITY, 0, NULL,
      "Mobility 9100 IGP" },
    { 0x7834, RADEON_RS300, RADEON_IGP, 0, NULL, "IGP 9100 PRO (RS350)" },
    { 0x7835, RADEON_RS300, RADEON_IGP | RADEON_MOBILITY, 0, NULL,
      "Mobility 9000 IGP (RS350)" },
    { 0x5960, RADEON_RV280, 0, 0, "rv280", "Radeon 9250 / 9200 PRO" },
    { 0x5961, RADEON_RV280, 0, 0, "rv280b", "Radeon 9200" },
    { 0x5962, RADEON_RV280, 0, 0, NULL, "Radeon 9200 (5962)" },
    { 0x5963, RADEON_RV280, 0, 0, NULL, "Radeon 9200 (Mac)" },
    { 0x5964, RADEON_RV280, 0, 0, NULL, "Radeon 9200 SE" },
    { 0x5965, RADEON_RV280, 0, 0, NULL, "FireMV 2200" },
    { 0x5c61, RADEON_RV280, RADEON_MOBILITY, 0, NULL, "Mobility M9+ (5C61)" },
    { 0x5c63, RADEON_RV280, RADEON_MOBILITY, 0, "m9plus",
      "Mobility M9+ (5C63)" },
};

const RadeonModel *radeon_find_model(uint16_t dev_id)
{
    for (int i = 0; i < ARRAY_SIZE(radeon_models); i++) {
        if (radeon_models[i].dev_id == dev_id) {
            return &radeon_models[i];
        }
    }
    return NULL;
}

static const RadeonModel *radeon_find_alias(const char *name)
{
    char *end;
    unsigned long id;

    for (int i = 0; i < ARRAY_SIZE(radeon_models); i++) {
        if (radeon_models[i].alias && !strcmp(radeon_models[i].alias, name)) {
            return &radeon_models[i];
        }
    }
    /* or the device ID itself, model=5157 or model=0x5157 */
    id = strtoul(name, &end, 16);
    return *name && !*end && id <= 0xffff ? radeon_find_model(id) : NULL;
}

enum { VGA_MODE, EXT_MODE };

static void radeon_vga_set_offset(VGACommonState *vga, uint32_t offs)
{
    int bypp = DIV_ROUND_UP(vga->vbe_regs[VBE_DISPI_INDEX_BPP], BITS_PER_BYTE);

    if (!bypp ||
        vga->vbe_regs[VBE_DISPI_INDEX_YRES] *
        vga->vbe_regs[VBE_DISPI_INDEX_VIRT_WIDTH] * bypp + offs >
        vga->vbe_size) {
        return;
    }
    vga->vbe_start_addr = offs / 4;
}

static int radeon_nonsurf_xm(RadeonState *s);

/* the display reads the visible buffer in the order it is kept in */
static bool radeon_big_endian_fb(RadeonState *s)
{
    return (s->vis_pin ? s->vis_xm : radeon_nonsurf_xm(s)) != 0;
}

/*
 * Byte swapping of the frame buffer apertures. QEMU keeps the video memory
 * as the CPU sees it through the apertures, while the engines see it little
 * endian; the swap is a byte address mask within each dword: 1 swaps the
 * bytes of each 16 bit word, 3 those of each 32 bit word. The swap of
 * aperture 0 counts, or that of aperture 1 if 0 does not swap.
 */
static int radeon_swp_xm(uint32_t v)
{
    if (v & (NONSURF_AP0_SWP_32BPP | NONSURF_AP0_SWP_16BPP)) {
        return v & NONSURF_AP0_SWP_32BPP ? 3 : 1;
    }
    if (v & (NONSURF_AP1_SWP_32BPP | NONSURF_AP1_SWP_16BPP)) {
        return v & NONSURF_AP1_SWP_32BPP ? 3 : 1;
    }
    return 0;
}

/* the swap outside the surfaces */
static int radeon_nonsurf_xm(RadeonState *s)
{
    int xm = radeon_swp_xm(s->regs.surface_cntl);
    int ap;

    for (ap = 0; !xm && ap < 2; ap++) {
        switch ((s->regs.config_cntl >> (ap * 2)) & 3) {
        case 1:
            xm = 1;
            break;
        case 2:
            xm = 3;
            break;
        }
    }
    return xm;
}

/*
 * Surface n covers [*lo, *hi] of the video memory with its own swap
 * (SURFACE_INFO uses the bits of SURFACE_CNTL). The bounds are offsets in
 * the video memory, in bits 26 to 10, so in 1 KB steps: AmigaOS 4.0 gives
 * GPU addresses, whose top bits the surface does not look at, and AmigaOS
 * 4.1 Final Edition offsets with an upper bound of 0xffffffff. A surface
 * with its upper bound below its lower one is off.
 */
static bool radeon_surface(RadeonState *s, int n, uint32_t *lo, uint32_t *hi,
                        int *xm)
{
    uint32_t base = SURFACE0_LOWER_BOUND + n * 0x10;
    uint32_t lower = s->mmregs[base / 4] & 0x07fffc00;
    uint32_t upper = s->mmregs[(base + 4) / 4] | 0x3ff;

    /* SURF_TRANSLATION_DIS turns all of them off */
    if (s->regs.surface_cntl & SURF_TRANSLATION_DIS) {
        return false;
    }
    upper &= 0x07ffffff;
    if (!s->mmregs[(base + 4) / 4] || upper <= lower ||
        lower >= s->vga.vram_size) {
        return false;
    }
    *lo = lower;
    *hi = MIN(upper, s->vga.vram_size - 1);
    *xm = radeon_swp_xm(s->mmregs[(base + 8) / 4]);
    return true;
}

int radeon_vram_xm(RadeonState *s, uint32_t off)
{
    uint32_t lo, hi;
    int n, xm;

    for (n = 0; n < ATI_SURFACES; n++) {
        if (radeon_surface(s, n, &lo, &hi, &xm) && off >= lo && off <= hi) {
            return xm;
        }
    }
    if (s->vis_pin && off >= s->vis_lo && off <= s->vis_hi) {
        return s->vis_xm;
    }
    return radeon_nonsurf_xm(s);
}

/* reorders the bytes of the dwords in [lo, hi] by the byte address mask */
static void radeon_vram_permute(RadeonState *s, uint32_t lo, uint32_t hi,
                             int mask)
{
    uint32_t *p, *end, v;

    lo &= ~3;
    if (!mask || lo >= s->vga.vram_size || hi < lo) {
        return;
    }
    hi = MIN(hi | 3, s->vga.vram_size - 1);
    p = (uint32_t *)(s->vga.vram_ptr + lo);
    end = (uint32_t *)(s->vga.vram_ptr + hi + 1);
    /* the same on hosts of either byte order */
    switch (mask) {
    case 1: /* the bytes of each 16 bit word */
        for (; p < end; p++) {
            v = *p;
            *p = ((v & 0x00ff00ffu) << 8) | ((v >> 8) & 0x00ff00ffu);
        }
        break;
    case 2: /* the 16 bit words */
        for (; p < end; p++) {
            v = *p;
            *p = (v << 16) | (v >> 16);
        }
        break;
    default: /* all four bytes */
        for (; p < end; p++) {
            *p = bswap32(*p);
        }
        break;
    }
}

/*
 * The CPU sees [lo, hi] with another swap: reorder the bytes of its dwords
 * from the order of swap 'from' to that of swap 'to'.
 */
static void radeon_vram_reswap(RadeonState *s, uint32_t lo, uint32_t hi,
                            int from, int to)
{
    if (from == to || lo >= s->vga.vram_size) {
        return;
    }
    radeon_vram_permute(s, lo, hi, from ^ to);
    hi = MIN(hi | 3, s->vga.vram_size - 1);
    memory_region_set_dirty(&s->vga.vram, lo & ~3, hi + 1 - (lo & ~3));
}

/* the part of the video memory that the display shows */
static bool radeon_visible(RadeonState *s, uint32_t *lo, uint32_t *hi, int *bpp)
{
    VGACommonState *vga = &s->vga;
    uint32_t len;

    if (s->mode != EXT_MODE ||
        !(vga->vbe_regs[VBE_DISPI_INDEX_ENABLE] & VBE_DISPI_ENABLED)) {
        return false;
    }
    *bpp = vga->vbe_regs[VBE_DISPI_INDEX_BPP];
    *lo = vga->vbe_start_addr * 4;
    len = vga->vbe_line_offset * vga->vbe_regs[VBE_DISPI_INDEX_YRES];
    if (!len || *lo >= vga->vram_size) {
        return false;
    }
    *hi = MIN(*lo + len, vga->vram_size) - 1;
    return true;
}

/* whether the display can show pixels of bpp bits kept with swap xm */
static bool radeon_xm_displayable(int xm, int bpp)
{
    switch (bpp) {
    case 32:
        return xm == 0 || xm == 3;
    case 15:
    case 16:
        return xm == 0 || xm == 1;
    default:
        return true;
    }
}

/* the swap whose width is that of the pixels: 32 or 16 bit */
static int radeon_xm_of_depth(int bpp)
{
    switch (bpp) {
    case 32:
        return 3;
    case 15:
    case 16:
        return 1;
    default:
        return 0;
    }
}

/*
 * The visible buffer goes back to the order of the memory around it, as
 * the display is about to show another one.
 */
static void radeon_vis_unpin(RadeonState *s)
{
    if (s->vis_pin) {
        s->vis_pin = false;
        radeon_vram_reswap(s, s->vis_lo, s->vis_hi, s->vis_xm,
                        radeon_nonsurf_xm(s));
    }
}

/*
 * The swap outside the surfaces changes: the memory that no surface
 * covers is reordered to what the CPU now sees, so that the CPU and the
 * engines agree whichever swap was on when it was written. Drivers flip it
 * between bitmaps: AmigaOS writes 16 bit bitmaps with the 16 bit swap and
 * 32 bit ones with the 32 bit swap, and turns it off for 8 bit ones, many
 * times for each window it opens.
 * The visible buffer only follows into the swap of its pixels' width (the
 * 32 bit one for 32 bit pixels, the 16 bit one for 16 bit ones), and out
 * of an order the display cannot show (32 bit pixels with the 16 bit swap,
 * 16 bit ones with the 32 bit swap) into one it can; otherwise it keeps
 * its order. AmigaOS 4.1 still draws its 32 bit screen as with the 32 bit
 * swap while it is off: following it there turned the screen's red and
 * blue around for a moment now and then, and drew checkboxes wrongly.
 */
static void radeon_nonsurf_reswap(RadeonState *s, int from, int to)
{
    uint32_t lo[ATI_SURFACES + 1], hi[ATI_SURFACES + 1];
    uint32_t start = 0, end, vlo = 0, vhi = 0;
    int n, i, k = 0, xm, bpp = 0, cur, target;
    bool vis;

    if (from == to) {
        return;
    }
    for (n = 0; n < ATI_SURFACES; n++) {
        if (radeon_surface(s, n, &lo[k], &hi[k], &xm)) {
            k++;
        }
    }
    vis = radeon_visible(s, &vlo, &vhi, &bpp);
    if (s->vis_pin && (!vis || vlo != s->vis_lo || vhi != s->vis_hi)) {
        /* should not happen: the pin goes when the display changes */
        radeon_vram_reswap(s, s->vis_lo, s->vis_hi, s->vis_xm, from);
        s->vis_pin = false;
    }
    if (vis) {
        lo[k] = vlo;
        hi[k] = vhi;
        k++;
    }
    while (start < s->vga.vram_size) {
        /* skip the surfaces (and the visible buffer) that cover start */
        for (i = 0; i < k; i++) {
            if ((lo[i] & ~3) <= start && hi[i] >= start) {
                start = (hi[i] | 3) + 1;
                i = -1;
            }
        }
        if (start >= s->vga.vram_size) {
            break;
        }
        /* reorder up to the next one */
        end = s->vga.vram_size;
        for (i = 0; i < k; i++) {
            if ((lo[i] & ~3) > start) {
                end = MIN(end, lo[i] & ~3);
            }
        }
        radeon_vram_permute(s, start, end - 1, from ^ to);
        start = end;
    }
    if (vis) {
        cur = s->vis_pin ? s->vis_xm : from;
        if (to == radeon_xm_of_depth(bpp) ||
            (!radeon_xm_displayable(cur, bpp) &&
             radeon_xm_displayable(to, bpp))) {
            target = to;
        } else {
            target = cur;
        }
        radeon_vram_reswap(s, vlo, vhi, cur, target);
        s->vis_pin = target != to;
        s->vis_lo = vlo;
        s->vis_hi = vhi;
        s->vis_xm = target;
        s->vga.big_endian_fb = target != 0;
    }
    trace_radeon_nonsurf_swap(from, to, vis, vlo, vhi, s->vis_pin,
                           s->vga.big_endian_fb);
}

static inline void radeon_reg_write_offs(uint32_t *reg, int offs,
                                      uint64_t data, unsigned int size);

/*
 * The R200 still takes the R100 registers of texture units 0 to 2 (filter,
 * format, offset, texture factor, size and pitch of non power of two
 * textures), as the MorphOS Radeon driver and ATI's Mac OS X driver set
 * them; they write the R200 ones. PP_CNTL and the viewport have second
 * addresses.
 */
static uint32_t radeon_r200_alias(uint32_t addr)
{
    int n;

    /* PP_CNTL, also written at 0x2cc0 by AmigaOS 4.1 and TinyGL */
    if (addr == 0x1c38) {
        return 0x2cc0;
    }
    if (addr == 0x2cc0) {
        return 0x1c38;
    }
    /*
     * RB3D_BLENDCNTL is RB3D_CBLENDCNTL too: ATI's Mac OS X driver blends
     * with RB3D_CBLENDCNTL and ABLENDCNTL alone, SEPARATE_ALPHA_ENABLE off;
     * Mesa writes RB3D_BLENDCNTL, then RB3D_CBLENDCNTL.
     */
    if (addr == 0x1c20) {
        return 0x3220;
    }
    if (addr == 0x3220) {
        return 0x1c20;
    }
    /*
     * RB3D_DEPTHCLEARVALUE, which 3D_CLEAR_ZMASK clears with: the Linux
     * DRM writes it at 0x3230, ATI's Mac OS X driver at 0x1c30
     */
    if (addr == 0x1c30) {
        return 0x3230;
    }
    if (addr == 0x3230) {
        return 0x1c30;
    }
    /*
     * SE_VPORT_XSCALE to _ZOFFSET: Mesa writes them at 0x1d98, TinyGL at
     * 0x2098
     */
    if (addr >= 0x1d98 && addr <= 0x1dac) {
        return addr + 0x300;
    }
    if (addr >= 0x2098 && addr <= 0x20ac) {
        return addr - 0x300;
    }
    if (addr >= 0x1c54 && addr < 0x1c54 + 3 * 0x18) {
        n = (addr - 0x1c54) / 0x18;
        switch ((addr - 0x1c54) % 0x18) {
        case 0: /* PP_TXFILTER */
            return 0x2c00 + n * 0x20;
        case 4: /* PP_TXFORMAT */
            return 0x2c04 + n * 0x20;
        case 8: /* PP_TXOFFSET */
            return 0x2d00 + n * 0x18;
        case 0x14:
            /*
             * PP_TFACTOR: ATI's Mac OS X driver sets the texture factor
             * of the window server's combiners at 0x1c68, whose alpha its
             * alpha test then needs
             */
            return 0x2ee0 + n * 4;
        }
        return 0;
    }
    if (addr >= 0x1d04 && addr < 0x1d04 + 3 * 8) {
        n = (addr - 0x1d04) / 8;
        /* PP_TEX_SIZE and PP_TEX_PITCH */
        return (addr & 4 ? 0x2c0c : 0x2c10) + n * 0x20;
    }
    return 0;
}

/*
 * A surface register changes: the old surface's memory goes back to the
 * swap outside the surfaces, the new one's takes its own swap.
 */
static void radeon_surface_write(RadeonState *s, hwaddr addr, uint64_t data,
                              unsigned int size)
{
    int n = (addr - SURFACE0_LOWER_BOUND) / 0x10;
    int nxm = radeon_nonsurf_xm(s);
    uint32_t lo, hi;
    int xm;

    if (radeon_surface(s, n, &lo, &hi, &xm)) {
        radeon_vram_reswap(s, lo, hi, xm, nxm);
    }
    radeon_reg_write_offs(&s->mmregs[addr / 4], addr & 3, data, size);
    if (radeon_surface(s, n, &lo, &hi, &xm)) {
        radeon_vram_reswap(s, lo, hi, nxm, xm);
    }
    radeon_surface_update(s);
}

/*
 * SURF_TRANSLATION_DIS changes: the surfaces go back to the swap outside
 * them (off), or come out of it (on).
 */
static void radeon_surfaces_reswap(RadeonState *s, bool on)
{
    int nxm = radeon_nonsurf_xm(s);
    uint32_t lo, hi;
    int n, xm;

    for (n = 0; n < ATI_SURFACES; n++) {
        if (radeon_surface(s, n, &lo, &hi, &xm)) {
            if (on) {
                radeon_vram_reswap(s, lo, hi, nxm, xm);
            } else {
                radeon_vram_reswap(s, lo, hi, xm, nxm);
            }
        }
    }
}

/*
 * A surface with a pitch in SURFACE_INFO is tiled: the CPU writes and
 * reads it as linear rows of that pitch, which the chip spreads over its
 * tiles as the 2D engine and the display find them (DST_TILE, CRTC_TILE_EN).
 * Each tiled surface gets an aperture over the frame buffer BAR that does
 * this; the byte order there is that of the swap model, as elsewhere.
 */
static bool radeon_surf_aper_offset(RadeonSurfAper *a, hwaddr addr,
                                    uint32_t *off)
{
    uint32_t rel = addr;
    uint64_t tiled;

    /* an access that goes on past the surface reaches plain memory */
    if (addr > a->hi - a->lo) {
        *off = a->lo + addr;
        return a->lo + addr < a->s->vga.vram_size;
    }
    if (!radeon_tile_offset(a->lo, a->pitch, 4, a->tile, rel % a->pitch,
                            rel / a->pitch, &tiled) ||
        a->lo + tiled > a->hi) {
        return false;
    }
    *off = a->lo + tiled;
    return true;
}

static uint64_t radeon_surf_aper_read(void *opaque, hwaddr addr,
                                      unsigned int size)
{
    RadeonSurfAper *a = opaque;
    uint64_t value = 0;
    uint32_t off;

    for (unsigned int i = 0; i < size; i++) {
        uint8_t byte = 0xff;

        if (radeon_surf_aper_offset(a, addr + i, &off)) {
            byte = a->s->vga.vram_ptr[off];
        }
        value |= (uint64_t)byte << (i * 8);
    }
    return value;
}

static void radeon_surf_aper_write(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned int size)
{
    RadeonSurfAper *a = opaque;
    uint32_t off;

    for (unsigned int i = 0; i < size; i++) {
        if (radeon_surf_aper_offset(a, addr + i, &off)) {
            a->s->vga.vram_ptr[off] = value >> (i * 8);
            memory_region_set_dirty(&a->s->vga.vram, off, 1);
        }
    }
}

static const MemoryRegionOps radeon_surf_aper_ops = {
    .read = radeon_surf_aper_read,
    .write = radeon_surf_aper_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/* the apertures follow the surface registers */
void radeon_surface_update(RadeonState *s)
{
    memory_region_transaction_begin();
    for (int n = 0; n < ATI_SURFACES; n++) {
        RadeonSurfAper *a = &s->surf_aper[n];
        uint32_t info = s->mmregs[(SURFACE0_INFO + n * 0x10) / 4];
        uint32_t lo, hi;
        int xm;
        bool on = radeon_surface(s, n, &lo, &hi, &xm) && (info & 0xffff);

        if (radeon_is_r200(s)) {
            /* 0 is no tiling: macro tiles are 1, as the X.Org driver sets */
            switch (SURF_TILE_MODE(info)) {
            case R200_SURF_TILE_COLOR_MACRO:
                a->tile = 1;
                break;
            case R200_SURF_TILE_COLOR_MICRO:
                a->tile = 2;
                break;
            case R200_SURF_TILE_COLOR_BOTH:
                a->tile = 3;
                break;
            default:
                on = false;
                break;
            }
        } else {
            switch (SURF_TILE_MODE(info)) {
            case SURF_TILE_COLOR_MACRO:
                a->tile = 1;
                break;
            case SURF_TILE_COLOR_BOTH:
                a->tile = 3;
                break;
            default:
                /* depth buffer tiling: not modelled, the CPU sees it as is */
                on = false;
                break;
            }
        }
        if (on) {
            a->lo = lo;
            a->hi = hi;
            a->pitch = (info & 0xffff) * 16;
            memory_region_set_size(&a->mr, (uint64_t)hi - lo + 1);
            memory_region_set_address(&a->mr, lo);
            trace_radeon_surface_tiled(n, lo, hi, a->pitch, a->tile);
        }
        memory_region_set_enabled(&a->mr, on);
    }
    radeon_aper_swap_update(s);
    memory_region_transaction_commit();
}

/*
 * A byte of the video memory as aperture n shows it: through a tiled
 * surface, as is in an untiled one (whose swap is the same for both
 * apertures), else with the bytes moved by the difference of the swaps
 */
static uint8_t *radeon_aper_swap_byte(RadeonAperSwap *a, uint32_t off,
                                      RadeonSurfAper **tiled)
{
    RadeonState *s = a->s;
    uint32_t lo, hi;
    int n, xm;

    *tiled = NULL;
    for (n = 0; n < ATI_SURFACES; n++) {
        RadeonSurfAper *t = &s->surf_aper[n];

        if (t->mr.enabled && off >= t->lo && off <= t->hi) {
            *tiled = t;
            return NULL;
        }
        if (radeon_surface(s, n, &lo, &hi, &xm) && off >= lo && off <= hi) {
            return &s->vga.vram_ptr[off];
        }
    }
    return &s->vga.vram_ptr[off ^ a->xm];
}

static uint64_t radeon_aper_swap_read(void *opaque, hwaddr addr,
                                      unsigned int size)
{
    RadeonAperSwap *a = opaque;
    uint64_t value = 0;

    for (unsigned int i = 0; i < size; i++) {
        uint32_t off = addr + i;
        RadeonSurfAper *t;
        uint8_t *p, byte = 0xff;

        if (off < a->s->vga.vram_size) {
            p = radeon_aper_swap_byte(a, off, &t);
            byte = p ? *p : radeon_surf_aper_read(t, off - t->lo, 1);
        }
        value |= (uint64_t)byte << (i * 8);
    }
    return value;
}

static void radeon_aper_swap_write(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned int size)
{
    RadeonAperSwap *a = opaque;

    for (unsigned int i = 0; i < size; i++) {
        uint32_t off = addr + i;
        RadeonSurfAper *t;
        uint8_t *p;

        if (off >= a->s->vga.vram_size) {
            continue;
        }
        p = radeon_aper_swap_byte(a, off, &t);
        if (p) {
            *p = value >> (i * 8);
            memory_region_set_dirty(&a->s->vga.vram,
                                    p - a->s->vga.vram_ptr, 1);
        } else {
            radeon_surf_aper_write(t, off - t->lo, (value >> (i * 8)) & 0xff,
                                   1);
        }
    }
}

static const MemoryRegionOps radeon_aper_swap_ops = {
    .read = radeon_aper_swap_read,
    .write = radeon_aper_swap_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/*
 * The swap of aperture n alone: the SURFACE_CNTL bits when the driver uses
 * them, else those of CONFIG_CNTL
 */
static int radeon_aper_xm(RadeonState *s, int n)
{
    uint32_t v = s->regs.surface_cntl;

    if (v & (NONSURF_AP0_SWP_32BPP | NONSURF_AP0_SWP_16BPP |
             NONSURF_AP1_SWP_32BPP | NONSURF_AP1_SWP_16BPP)) {
        v >>= n * 2;
        return v & NONSURF_AP0_SWP_32BPP ? 3 :
               v & NONSURF_AP0_SWP_16BPP ? 1 : 0;
    }
    switch ((s->regs.config_cntl >> (n * 2)) & 3) {
    case 1:
        return 1;
    case 2:
        return 3;
    default:
        return 0;
    }
}

/*
 * The video memory is kept in the order of the swap radeon_nonsurf_xm()
 * picks; an aperture with another swap goes through its converter
 */
void radeon_aper_swap_update(RadeonState *s)
{
    int kept = radeon_nonsurf_xm(s);

    memory_region_transaction_begin();
    for (int n = 0; n < 2; n++) {
        RadeonAperSwap *a = &s->aper_swap[n];

        if (!a->s) {
            continue;
        }
        a->xm = kept ^ radeon_aper_xm(s, n);
        memory_region_set_enabled(&a->mr, a->xm != 0);
    }
    memory_region_transaction_commit();
}

static void radeon_vga_switch_mode(RadeonState *s)
{
    radeon_vis_unpin(s);
    DPRINTF("%d -> %d\n",
            s->mode, !!(s->regs.crtc_gen_cntl & CRTC2_EXT_DISP_EN));
    if (s->regs.crtc_gen_cntl & CRTC2_EXT_DISP_EN) {
        /* Extended mode enabled */
        s->mode = EXT_MODE;
        if (s->regs.crtc_gen_cntl & CRTC2_EN) {
            /* CRT controller enabled, use CRTC values */
            /* FIXME Should these be the same as VGA CRTC regs? */
            uint32_t offs = s->crtc_offset_active;
            int stride = (s->crtc_pitch_active & 0x7ff) * 8;
            int bpp = 0;
            int h, v;

            if (s->regs.crtc_h_total_disp == 0) {
                s->regs.crtc_h_total_disp = ((640 / 8) - 1) << 16;
            }
            if (s->regs.crtc_v_total_disp == 0) {
                s->regs.crtc_v_total_disp = (480 - 1) << 16;
            }
            h = ((s->regs.crtc_h_total_disp >> 16) + 1) * 8;
            v = (s->regs.crtc_v_total_disp >> 16) + 1;
            switch (s->regs.crtc_gen_cntl & CRTC_PIX_WIDTH_MASK) {
            case CRTC_PIX_WIDTH_4BPP:
                bpp = 4;
                break;
            case CRTC_PIX_WIDTH_8BPP:
                bpp = 8;
                break;
            case CRTC_PIX_WIDTH_15BPP:
                bpp = 15;
                break;
            case CRTC_PIX_WIDTH_16BPP:
                bpp = 16;
                break;
            case CRTC_PIX_WIDTH_24BPP:
                bpp = 24;
                break;
            case CRTC_PIX_WIDTH_32BPP:
                bpp = 32;
                break;
            default:
                qemu_log_mask(LOG_UNIMP, "Unsupported bpp value\n");
                return;
            }
            DPRINTF("Switching to %dx%d %d %d @ %x\n", h, v, stride, bpp, offs);
            vbe_ioport_write_index(&s->vga, 0, VBE_DISPI_INDEX_ENABLE);
            vbe_ioport_write_data(&s->vga, 0, VBE_DISPI_DISABLED);
            s->vga.big_endian_fb = radeon_big_endian_fb(s);
            /* reset VBE regs then set up mode */
            s->vga.vbe_regs[VBE_DISPI_INDEX_XRES] = h;
            s->vga.vbe_regs[VBE_DISPI_INDEX_YRES] = v;
            s->vga.vbe_regs[VBE_DISPI_INDEX_BPP] = bpp;
            /* enable mode via ioport so it updates vga regs */
            vbe_ioport_write_index(&s->vga, 0, VBE_DISPI_INDEX_ENABLE);
            vbe_ioport_write_data(&s->vga, 0, VBE_DISPI_ENABLED |
                VBE_DISPI_LFB_ENABLED | VBE_DISPI_NOCLEARMEM |
                (s->regs.dac_cntl & DAC_8BIT_EN ? VBE_DISPI_8BIT_DAC : 0));
            /* now set offset and stride because enable resets these */
            if (stride) {
                vbe_ioport_write_index(&s->vga, 0, VBE_DISPI_INDEX_VIRT_WIDTH);
                vbe_ioport_write_data(&s->vga, 0, stride);
            }
            radeon_vga_set_offset(&s->vga, offs);
        }
    } else {
        /* VGA mode enabled */
        s->mode = VGA_MODE;
        vbe_ioport_write_index(&s->vga, 0, VBE_DISPI_INDEX_ENABLE);
        vbe_ioport_write_data(&s->vga, 0, VBE_DISPI_DISABLED);
    }
}

/*
 * Radeon cursor modes other than mono: 64x64 pixels of 32 bits.
 * Mode 1, which AIX uses on the ES1000: the low 24 bits are a colour and
 * the top 8 an AND mask, as in the mono mode: a mask of 0 shows the
 * colour, a mask of 0xff XORs it into the screen. The cursors of AIX 5.3
 * only have opaque pixels and 0xff000000, which is clear.
 * Modes 2 and 3 are ARGB, blended into the screen by their alpha: 2 with
 * the colour already multiplied by it (X.org's cursors), 3 without
 * (AmigaOS 4.1 and MorphOS, whose clear pixels are white with alpha 0).
 */
static uint32_t radeon_cursor_mode(RadeonState *s)
{
    uint32_t mode = s->regs.crtc_gen_cntl & CRTC_CUR_MODE_MASK;

    return mode;
}

static bool radeon_cursor_24bpp(RadeonState *s)
{
    return radeon_cursor_mode(s) == CRTC_CUR_MODE_24BPP_AND;
}

static bool radeon_cursor_argb(RadeonState *s)
{
    uint32_t mode = radeon_cursor_mode(s);

    return mode == CRTC_CUR_MODE_ARGB_PREMULT || mode == CRTC_CUR_MODE_ARGB;
}

static bool radeon_cursor_32bpp(RadeonState *s)
{
    return radeon_cursor_24bpp(s) || radeon_cursor_argb(s);
}

/* a pixel as the display reads it, through the swap of its memory */
static uint32_t radeon_cursor_pixel(RadeonState *s, uint32_t off)
{
    const uint8_t *p = s->vga.vram_ptr;
    int xm = radeon_vram_xm(s, off);
    uint32_t v = 0;

    for (int i = 0; i < 4; i++) {
        v |= (uint32_t)p[(off + i) ^ xm] << (i * 8);
    }
    return v;
}

/* an ARGB cursor pixel without the alpha multiplied in, as the UIs take */
static uint32_t radeon_cursor_argb_pixel(RadeonState *s, uint32_t px)
{
    uint32_t a = px >> 24, v = a << 24;

    if (!a) {
        return 0;
    }
    if (radeon_cursor_mode(s) == CRTC_CUR_MODE_ARGB) {
        return px;
    }
    for (int sh = 0; sh < 24; sh += 8) {
        v |= MIN(((px >> sh) & 0xff) * 255 / a, 255) << sh;
    }
    return v;
}

/* blends an ARGB cursor pixel into a screen pixel */
static uint32_t radeon_cursor_blend(RadeonState *s, uint32_t px, uint32_t dst)
{
    uint32_t a = px >> 24, v = 0xff000000;
    bool premult = radeon_cursor_mode(s) == CRTC_CUR_MODE_ARGB_PREMULT;

    if (!a) {
        /* clear, also in a premultiplied cursor with colour left in it */
        return dst;
    }
    for (int sh = 0; sh < 24; sh += 8) {
        uint32_t c = (px >> sh) & 0xff, d = (dst >> sh) & 0xff;

        c = premult ? c + d * (255 - a) / 255 :
                      (c * a + d * (255 - a)) / 255;
        v |= MIN(c, 255) << sh;
    }
    return v;
}

/*
 * At the left and top edges of the screen the guest puts the cursor at 0
 * and writes the hidden part to CUR_HORZ_VERT_OFF. The hardware skips that
 * many pixels at the start of each line. For the hidden lines the guest
 * moves CUR_OFFSET down itself (AIX, Linux and X.org all do), so the
 * hardware only shows 64 minus that many lines.
 */
static int radeon_cursor_xoff(uint32_t hv_offs)
{
    return (hv_offs >> 16) & 0x3f;
}

static int radeon_cursor_lines(uint32_t hv_offs)
{
    return 64 - (hv_offs & 0x3f);
}

/* what the host cursor is made from: its image, mode, colours and offsets */
static uint32_t radeon_cursor_hash(RadeonState *s)
{
    uint32_t img = s->regs.cur_offset & 0x07fffff0;
    uint32_t len = radeon_cursor_32bpp(s) ? 64 * 64 * 4 : 64 * 16;
    uint32_t regs[] = {
        radeon_cursor_mode(s), s->regs.cur_color0, s->regs.cur_color1,
        s->regs.cur_hv_offs, radeon_vram_xm(s, img),
    };
    uint32_t h = qemu_cursor_shape(0, regs, sizeof(regs));

    if (img + len <= s->vga.vram_size) {
        h = qemu_cursor_shape(h, s->vga.vram_ptr + img, len);
    }
    return h;
}

/*
 * One line of a mono cursor plane: 64 pixels, the leftmost in the top bit,
 * read as the card sees it, through the swap of its memory. The HP-UX
 * 11.31 X server writes its mono cursor through the 32 bit swap.
 */
static uint64_t radeon_cursor_bits(RadeonState *s, uint32_t off)
{
    const uint8_t *p = s->vga.vram_ptr;
    int xm = radeon_vram_xm(s, off);
    uint64_t v = 0;

    for (int i = 0; i < 8; i++) {
        v = v << 8 | p[(off + i) ^ xm];
    }
    return v;
}

/*
 * Used by host side hardware cursor. Each new image goes into a new
 * QEMUCursor: a display (cocoa) may still draw from the old one. An
 * unchanged image is not sent again, as the guest may rewrite CUR_OFFSET
 * at every move.
 */
static void radeon_cursor_define(RadeonState *s)
{
    uint8_t data[1024];
    uint32_t srcoff;
    int xoff = radeon_cursor_xoff(s->regs.cur_hv_offs);
    int lines = radeon_cursor_lines(s->regs.cur_hv_offs);
    QEMUCursor *c;

    if ((s->regs.cur_offset & BIT(31)) || s->cursor_guest_mode ||
        !s->cursor_host_visible) {
        /* not if locked, rendered by the guest or not shown */
        return;
    }
    s->cursor_hash = radeon_cursor_hash(s);
    srcoff = s->regs.cur_offset & 0x07fffff0;
    if (radeon_cursor_32bpp(s)) {
        bool argb = radeon_cursor_argb(s);

        if (srcoff > s->vga.vram_size - 64 * 64 * 4) {
            return;
        }
        c = cursor_alloc(64, 64);
        for (int i = 0; i < 64; i++) {
            for (int j = 0; j < 64; j++) {
                uint32_t px = argb ? 0 : 0xff000000; /* clear */

                if (i < lines && j < 64 - xoff) {
                    px = radeon_cursor_pixel(s, srcoff + i * 64 * 4 +
                                             (j + xoff) * 4);
                }
                if (argb) {
                    c->data[i * 64 + j] = radeon_cursor_argb_pixel(s, px);
                } else if (!(px & 0xff000000)) {
                    c->data[i * 64 + j] = px | 0xff000000;
                } else if (px & 0xffffff) {
                    /* the host cursor cannot XOR, show it black */
                    c->data[i * 64 + j] = 0xff000000;
                } else {
                    c->data[i * 64 + j] = 0;
                }
            }
        }
    } else {
        if (srcoff > s->vga.vram_size - 64 * 16) {
            return;
        }
        for (int i = 0; i < 64; i++, srcoff += 16) {
            uint64_t abits = UINT64_MAX, xbits = 0; /* transparent */

            if (i < lines) {
                abits = radeon_cursor_bits(s, srcoff) << xoff |
                        (BIT_ULL(xoff) - 1);
                xbits = radeon_cursor_bits(s, srcoff + 8) << xoff;
            }
            stq_be_p(&data[i * 8], abits);
            stq_be_p(&data[512 + i * 8], xbits);
        }
        c = cursor_alloc(64, 64);
        cursor_set_mono(c, s->regs.cur_color1, s->regs.cur_color0,
                        &data[512], 1, &data[0]);
    }
    if (s->cursor && !memcmp(c->data, s->cursor->data, 64 * 64 * 4)) {
        cursor_unref(c);
        return;
    }
    cursor_unref(s->cursor);
    s->cursor = c;
    qemu_console_set_cursor(s->vga.con, s->cursor);
}

/*
 * The display shows the cursor only in a native mode: with CUR_EN, the
 * CRTC on and the VBE mode that it set still on (a VGA sequencer reset
 * turns that off, as firmware does when it goes back to its VGA console).
 */
static bool radeon_cursor_shown(RadeonState *s)
{
    return (s->regs.crtc_gen_cntl &
            (CRTC2_CUR_EN | CRTC2_EXT_DISP_EN | CRTC2_EN)) ==
           (CRTC2_CUR_EN | CRTC2_EXT_DISP_EN | CRTC2_EN) &&
           (s->vga.vbe_regs[VBE_DISPI_INDEX_ENABLE] & VBE_DISPI_ENABLED);
}

/* the host shows no cursor, and gets the next image even if unchanged */
static void radeon_cursor_hide_host(RadeonState *s)
{
    QEMUCursor *hidden = cursor_builtin_hidden();

    qemu_console_set_cursor(s->vga.con, hidden);
    cursor_unref(hidden);
    cursor_unref(s->cursor);
    s->cursor = NULL;
}

/* the cursor is shown or hidden as the display mode now says */
static void radeon_cursor_update(RadeonState *s)
{
    bool shown = radeon_cursor_shown(s);

    if (s->cursor_guest_mode) {
        if (s->vga.force_shadow != shown) {
            s->vga.force_shadow = shown;
            s->vga.graphic_mode = -1;
        }
        return;
    }
    if (shown == s->cursor_host_visible) {
        return;
    }
    s->cursor_host_visible = shown;
    if (shown) {
        radeon_cursor_define(s);
        qemu_console_set_mouse(s->vga.con, s->regs.cur_hv_pos >> 16,
                               s->regs.cur_hv_pos & 0xffff, true);
    } else {
        radeon_cursor_hide_host(s);
        qemu_console_set_mouse(s->vga.con, 0, 0, false);
    }
}

/* Where the cursor image is, read from the registers as the guest set them */
static bool radeon_cursor_state(VGACommonState *vga, QemuCursorState *cs)
{
    RadeonState *s = container_of(vga, RadeonState, vga);
    uint32_t offs = s->regs.cur_hv_offs;
    uint32_t img = s->regs.cur_offset & 0x07fffff0;
    uint32_t len = radeon_cursor_32bpp(s) ? 64 * 64 * 4 : 64 * 16;

    cs->visible = radeon_cursor_shown(s);
    /* less the part hidden beyond the left and top edges */
    cs->x = (int)(s->regs.cur_hv_pos >> 16) - radeon_cursor_xoff(offs);
    cs->y = (int)(s->regs.cur_hv_pos & 0xffff) - (int)(offs & 0x3f);
    cs->w = 64;
    cs->h = 64;
    if (img + len <= s->vga.vram_size) {
        cs->shape = qemu_cursor_shape(0, s->vga.vram_ptr + img, len);
    }
    return true;
}

/* Alternatively support guest rendered hardware cursor */
static void radeon_cursor_invalidate(VGACommonState *vga)
{
    RadeonState *s = container_of(vga, RadeonState, vga);
    int size = radeon_cursor_shown(s) ? 64 : 0;

    if (s->regs.cur_offset & BIT(31)) {
        /* locked: the image and position wait, but it shows or hides */
        if (s->cursor_size != size) {
            s->cursor_size = size;
            vga_invalidate_scanlines(vga, vga->hw_cursor_y,
                                     vga->hw_cursor_y + 63);
        }
        return;
    }
    if (s->cursor_size != size ||
        vga->hw_cursor_x != s->regs.cur_hv_pos >> 16 ||
        vga->hw_cursor_y != (s->regs.cur_hv_pos & 0xffff) ||
        s->cursor_offset != (s->regs.cur_offset & 0x07fffff0) ||
        s->cursor_hv_offs != s->regs.cur_hv_offs) {
        /* Remove old cursor then update and show new one if needed */
        vga_invalidate_scanlines(vga, vga->hw_cursor_y, vga->hw_cursor_y + 63);
        vga->hw_cursor_x = s->regs.cur_hv_pos >> 16;
        vga->hw_cursor_y = s->regs.cur_hv_pos & 0xffff;
        s->cursor_offset = s->regs.cur_offset & 0x07fffff0;
        s->cursor_hv_offs = s->regs.cur_hv_offs;
        s->cursor_size = size;
        if (size) {
            vga_invalidate_scanlines(vga,
                                     vga->hw_cursor_y, vga->hw_cursor_y + 63);
        }
    }
}

static void radeon_cursor_draw_line(VGACommonState *vga, uint8_t *d, int scr_y)
{
    RadeonState *s = container_of(vga, RadeonState, vga);
    uint32_t h, srcoff, color;
    uint64_t abits, xbits, mask;
    uint32_t *dp = (uint32_t *)d;
    int xoff = radeon_cursor_xoff(s->cursor_hv_offs);
    int lines = radeon_cursor_lines(s->cursor_hv_offs);

    if (!s->cursor_size ||
        scr_y < vga->hw_cursor_y || scr_y >= vga->hw_cursor_y + lines ||
        scr_y > s->regs.crtc_v_total_disp >> 16) {
        return;
    }
    dp = &dp[vga->hw_cursor_x];
    h = ((s->regs.crtc_h_total_disp >> 16) + 1) * 8;
    if (radeon_cursor_32bpp(s)) {
        bool argb = radeon_cursor_argb(s);

        srcoff = s->cursor_offset + (scr_y - vga->hw_cursor_y) * 64 * 4;
        if (srcoff > s->vga.vram_size - 64 * 4) {
            return;
        }
        srcoff += xoff * 4;
        for (int i = 0; i < 64 - xoff; i++, srcoff += 4) {
            uint32_t px = radeon_cursor_pixel(s, srcoff);

            if (vga->hw_cursor_x + i >= h) {
                return; /* end of screen, don't span to next line */
            }
            if (argb) {
                dp[i] = radeon_cursor_blend(s, px, dp[i]);
            } else if (px & 0xff000000) {
                dp[i] ^= px & 0xffffff;
            } else {
                dp[i] = px | 0xff000000;
            }
        }
        return;
    }
    srcoff = s->cursor_offset + (scr_y - vga->hw_cursor_y) * 16;
    if (srcoff > s->vga.vram_size - 16) {
        return;
    }
    abits = radeon_cursor_bits(s, srcoff) << xoff;
    xbits = radeon_cursor_bits(s, srcoff + 8) << xoff;
    mask = BIT_ULL(63);
    for (int i = 0; i < 64 - xoff; i++, mask >>= 1) {
        if (vga->hw_cursor_x + i >= h) {
            return; /* end of screen, don't span to next line */
        }
        if (abits & mask) {
            if (xbits & mask) {
                color = dp[i] ^ 0xffffffff; /* complement */
            } else {
                continue; /* transparent, no change */
            }
        } else {
            color = (xbits & mask ? s->regs.cur_color1 :
                                    s->regs.cur_color0) | 0xff000000;
        }
        dp[i] = color;
    }
}

static uint64_t radeon_i2c(bitbang_i2c_interface *i2c, uint64_t data, int base)
{
    bool c = (data & BIT(base + 17) ? !!(data & BIT(base + 1)) : 1);
    bool d = (data & BIT(base + 16) ? !!(data & BIT(base)) : 1);

    bitbang_i2c_set(i2c, BITBANG_I2C_SCL, c);
    d = bitbang_i2c_set(i2c, BITBANG_I2C_SDA, d);

    data &= ~0xf00ULL;
    if (c) {
        data |= BIT(base + 9);
    }
    if (d) {
        data |= BIT(base + 8);
    }
    return data;
}

static void radeon_vga_update_irq(RadeonState *s)
{
    pci_set_irq(&s->dev, !!(s->regs.gen_int_status & s->regs.gen_int_cntl));
}

/* the 2D engine finished an operation: it is idle again */
void radeon_2d_complete(RadeonState *s)
{
    s->regs.gen_int_status |= RADEON_GUI_IDLE_INT;
    radeon_vga_update_irq(s);
}

static inline uint32_t radeon_reg_read_offs(uint32_t reg, int offs,
                                         unsigned int size)
{
    if (offs == 0 && size == 4) {
        return reg;
    } else {
        return extract32(reg, offs * BITS_PER_BYTE, size * BITS_PER_BYTE);
    }
}

static bool radeon_crtc_enabled(RadeonState *s)
{
    return (s->regs.crtc_gen_cntl & (CRTC2_EXT_DISP_EN | CRTC2_EN)) ==
           (CRTC2_EXT_DISP_EN | CRTC2_EN);
}

/*
 * A flip that waited for the vertical blank: the offset and pitch written
 * while CRTC_OFFSET was locked, or after that, now take effect.
 */
static void radeon_crtc_commit_offset(RadeonState *s)
{
    bool pitch_changed;

    if (!(s->regs.crtc_offset & CRTC_OFFSET_GUI_TRIG_OFFSET) ||
        (s->regs.crtc_offset & CRTC_OFFSET_LOCK)) {
        return;
    }
    s->regs.crtc_offset &= ~CRTC_OFFSET_GUI_TRIG_OFFSET;
    pitch_changed = s->crtc_pitch_active != s->regs.crtc_pitch;
    if (s->crtc_tile_line_active !=
        (s->regs.crtc_offset_cntl & CRTC_TILE_LINE_MASK)) {
        /* the tile row of a tiled pan comes with its offset */
        s->crtc_tile_line_active = s->regs.crtc_offset_cntl &
                                   CRTC_TILE_LINE_MASK;
        qemu_console_hw_invalidate(s->vga.con);
    }
    if (!pitch_changed &&
        s->crtc_offset_active == (s->regs.crtc_offset & CRTC_OFFSET_MASK)) {
        return;
    }
    radeon_vis_unpin(s);
    s->crtc_offset_active = s->regs.crtc_offset & CRTC_OFFSET_MASK;
    s->crtc_pitch_active = s->regs.crtc_pitch;
    if (radeon_crtc_enabled(s)) {
        if (pitch_changed) {
            radeon_vga_switch_mode(s);
        } else {
            radeon_vga_set_offset(&s->vga, s->crtc_offset_active);
            s->vga.big_endian_fb = radeon_big_endian_fb(s);
        }
        qemu_console_hw_invalidate(s->vga.con);
    }
}

/*
 * The frame period: the pixel clock of the PLL (a 27 MHz reference times
 * the feedback divider over the reference and post dividers that
 * CLOCK_CNTL_INDEX selects) over the CRTC's totals. Until the guest has
 * programmed the PLL, or for dividers that make no sense, a 60 Hz frame.
 */
static uint64_t radeon_crtc_frame_ns(RadeonState *s)
{
    static const unsigned int postdiv[] = { 1, 2, 4, 8, 3, 16, 6, 12 };
    uint32_t div = s->pll_active[1 + extract32(s->regs.clock_cntl_index,
                                               8, 2)];
    unsigned int ref = s->pll_active[0] & PPLL_REF_DIV_MASK;
    unsigned int fb = div & PPLL_FB3_DIV_MASK;
    unsigned int post = postdiv[extract32(div, 16, 3)];
    uint64_t pixels, period;

    if (!ref || !fb || (s->regs.pll[PPLL_CNTL] & PPLL_RESET)) {
        return RADEON_FRAME_NS;
    }
    pixels = ((s->regs.crtc_h_total_disp & 0x3ff) + 1) * 8ULL *
             ((s->regs.crtc_v_total_disp & RADEON_CRTC_LINE_MASK) + 1);
    /* in kHz, so that the divisor of muldiv64 stays within 32 bits */
    period = muldiv64(pixels * ref * post, 1000000, 27000 * fb);
    return period >= 1000000 && period <= NANOSECONDS_PER_SECOND ?
           period : RADEON_FRAME_NS;
}

static uint32_t radeon_crtc_vtotal(RadeonState *s)
{
    return (s->regs.crtc_v_total_disp & RADEON_CRTC_LINE_MASK) + 1;
}

/* the first line of the vertical blank, if it is within the frame */
static bool radeon_crtc_vblank_line(RadeonState *s, uint32_t *line)
{
    uint32_t value = ((s->regs.crtc_v_total_disp >> 16) &
                      RADEON_CRTC_LINE_MASK) + 1;

    if (value >= radeon_crtc_vtotal(s)) {
        return false;
    }
    *line = value;
    return true;
}

static bool radeon_crtc_vsync_line(RadeonState *s, uint32_t *line)
{
    uint32_t value = (s->regs.crtc_v_sync_strt_wid &
                      RADEON_CRTC_LINE_MASK) + 1;

    if (value >= radeon_crtc_vtotal(s)) {
        return false;
    }
    *line = value;
    return true;
}

static uint32_t radeon_crtc_current_line(RadeonState *s)
{
    int64_t elapsed;
    uint64_t frame;

    if (!radeon_crtc_enabled(s)) {
        return 0;
    }
    elapsed = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->crtc_frame_start_ns;
    if (elapsed <= 0) {
        return 0;
    }
    frame = radeon_crtc_frame_ns(s);
    return muldiv64(elapsed % frame, radeon_crtc_vtotal(s), frame);
}

/* the next line after current where something happens, or the frame end */
static uint32_t radeon_crtc_next_event_line(RadeonState *s, uint32_t current)
{
    uint32_t next = radeon_crtc_vtotal(s);
    uint32_t line;

    if (radeon_crtc_vblank_line(s, &line) && line > current) {
        next = MIN(next, line);
    }
    if (radeon_crtc_vsync_line(s, &line) && line > current) {
        next = MIN(next, line);
    }
    line = s->crtc_vline & RADEON_CRTC_LINE_MASK;
    if (line < radeon_crtc_vtotal(s) && line > current) {
        next = MIN(next, line);
    }
    return next;
}

static void radeon_crtc_schedule_from_line(RadeonState *s, uint32_t current)
{
    s->crtc_event_line = radeon_crtc_next_event_line(s, current);
    timer_mod(&s->vblank_timer, s->crtc_frame_start_ns +
              DIV_ROUND_UP(radeon_crtc_frame_ns(s) * s->crtc_event_line,
                           radeon_crtc_vtotal(s)));
}

/*
 * The CRTC starts a frame: it was turned on, or its clock changed. Without
 * the CRTC the frame timer goes on at 60 Hz.
 */
static void radeon_crtc_start(RadeonState *s)
{
    if (!radeon_crtc_enabled(s)) {
        if (!timer_pending(&s->vblank_timer)) {
            timer_mod(&s->vblank_timer,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + RADEON_FRAME_NS);
        }
        return;
    }
    s->crtc_frame_start_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    if (!(s->crtc_vline & RADEON_CRTC_LINE_MASK)) {
        s->regs.gen_int_status |= CRTC_VLINE_INT;
    }
    radeon_crtc_schedule_from_line(s, 0);
    radeon_vga_update_irq(s);
}

/* the timing changed within the frame */
static void radeon_crtc_reschedule(RadeonState *s)
{
    if (radeon_crtc_enabled(s)) {
        radeon_crtc_schedule_from_line(s, radeon_crtc_current_line(s));
    }
}

static uint32_t radeon_crtc_status(RadeonState *s)
{
    uint32_t status = s->crtc_vblank_save ? CRTC_VBLANK_SAVE : 0;
    uint32_t line = radeon_crtc_current_line(s);
    uint32_t vblank;

    if (radeon_crtc_enabled(s)) {
        if (radeon_crtc_vblank_line(s, &vblank) && line >= vblank) {
            status |= CRTC_VBLANK_CUR;
        }
        if (line & 1) {
            status |= CRTC_VLINE_SYNC;
        }
    }
    if (s->crtc_frame & 1) {
        status |= CRTC_FRAME;
    }
    return status;
}

static void radeon_crtc_vblank(RadeonState *s)
{
    radeon_crtc_commit_offset(s);
    s->crtc_vblank_save = true;
    s->regs.gen_int_status |= CRTC_VBLANK_INT | RADEON_CRTC2_VBLANK_STAT;
}

static void radeon_crtc_vsync(RadeonState *s)
{
    s->crtc_frame = (s->crtc_frame + 1) & RADEON_CRTC_FRAME_MASK;
    s->regs.gen_int_status |= CRTC_VSYNC_INT;
}

/* once a frame */
static void radeon_crtc_frame(RadeonState *s)
{
    /*
     * Guests also change the cursor's image in place, without writing a
     * cursor register (busy pointers): the host's copy follows it.
     */
    if (!s->cursor_guest_mode && s->cursor_host_visible &&
        !(s->regs.cur_offset & BIT(31)) &&
        radeon_cursor_hash(s) != s->cursor_hash) {
        radeon_cursor_define(s);
    }
}

/*
 * The frame timer. With the CRTC on it follows the scan: the vertical
 * blank, the vertical sync and CRTC_VLINE come at their lines of a frame
 * as long as the PLL and the CRTC's totals make it. The R100 and R200 set
 * the status bits every frame, enabled or not, and drivers poll them to
 * wait for the vertical retrace (AmigaOS waits for VSYNC): so the timer
 * always runs, at 60 Hz without the CRTC, and a vertical blank or sync
 * whose line is past the end of the frame comes at its end.
 */
static void radeon_vga_vblank_irq(void *opaque)
{
    RadeonState *s = opaque;
    uint32_t line = s->crtc_event_line;
    uint32_t event_line;

    if (!radeon_crtc_enabled(s)) {
        timer_mod(&s->vblank_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  RADEON_FRAME_NS);
        radeon_crtc_vblank(s);
        s->regs.gen_int_status |= CRTC_VSYNC_INT;
        radeon_vga_update_irq(s);
        radeon_crtc_frame(s);
        return;
    }
    if (line >= radeon_crtc_vtotal(s)) {
        s->crtc_frame_start_ns += radeon_crtc_frame_ns(s);
        if (!(s->crtc_vline & RADEON_CRTC_LINE_MASK)) {
            s->regs.gen_int_status |= CRTC_VLINE_INT;
        }
        if (!radeon_crtc_vblank_line(s, &event_line)) {
            radeon_crtc_vblank(s);
        }
        if (!radeon_crtc_vsync_line(s, &event_line)) {
            radeon_crtc_vsync(s);
        }
        radeon_crtc_schedule_from_line(s, 0);
        radeon_vga_update_irq(s);
        radeon_crtc_frame(s);
        return;
    }
    if (radeon_crtc_vblank_line(s, &event_line) && line == event_line) {
        radeon_crtc_vblank(s);
    }
    if ((s->crtc_vline & RADEON_CRTC_LINE_MASK) == line) {
        s->regs.gen_int_status |= CRTC_VLINE_INT;
    }
    if (radeon_crtc_vsync_line(s, &event_line) && line == event_line) {
        radeon_crtc_vsync(s);
    }
    radeon_crtc_schedule_from_line(s, line);
    radeon_vga_update_irq(s);
}

/* the PLL takes the new dividers */
static void radeon_pll_commit(RadeonState *s)
{
    for (int i = 0; i < ARRAY_SIZE(s->pll_active); i++) {
        s->regs.pll[PPLL_REF_DIV + i] &= ~PPLL_ATOMIC_UPDATE_R;
        s->pll_active[i] = s->regs.pll[PPLL_REF_DIV + i];
    }
}

/*
 * Writes are taken without PLL_WR_EN too: the HP-UX X server writes the
 * data when the index is already right, and may not have set PLL_WR_EN.
 * With PPLL_ATOMIC_UPDATE_EN the dividers wait for PPLL_ATOMIC_UPDATE_W.
 * The update completes at once (the PLL's settling is not modelled), so
 * PPLL_ATOMIC_UPDATE_R, on which HP-UX waits, always reads 0.
 */
static void radeon_pll_write(RadeonState *s, hwaddr addr, uint64_t data,
                             unsigned int size)
{
    unsigned int idx = s->regs.clock_cntl_index & PLL_INDEX_MASK;

    radeon_reg_write_offs(&s->regs.pll[idx], addr - CLOCK_CNTL_DATA,
                          data, size);
    if (idx >= PPLL_REF_DIV && idx <= PPLL_DIV_3) {
        bool atomic = s->regs.pll[PPLL_CNTL] &
                      (PPLL_ATOMIC_UPDATE_EN | PPLL_VGA_ATOMIC_UPDATE_EN);
        bool request = ((data << ((addr - CLOCK_CNTL_DATA) * 8)) &
                        PPLL_ATOMIC_UPDATE_W) != 0;

        s->regs.pll[idx] &= ~PPLL_ATOMIC_UPDATE_R;
        if (!atomic || request) {
            radeon_pll_commit(s);
            radeon_crtc_start(s);
        }
    } else if (idx == P2PLL_REF_DIV) {
        /* the second PLL takes the new dividers at once */
        s->regs.pll[idx] &= ~PPLL_ATOMIC_UPDATE_R;
    } else if (idx == PPLL_CNTL &&
               !(s->regs.pll[idx] &
                 (PPLL_ATOMIC_UPDATE_EN | PPLL_VGA_ATOMIC_UPDATE_EN))) {
        radeon_pll_commit(s);
        radeon_crtc_start(s);
    }
}

/*
 * DAC_CNTL with the result of the primary DAC's load detection: a monitor
 * is always connected, so a powered DAC that drives forced data into its
 * channels sees a load.
 */
static uint32_t radeon_dac_read(RadeonState *s)
{
    uint32_t value = s->regs.dac_cntl & ~DAC_CMP_OUTPUT;
    uint32_t force = DAC_FORCE_BLANK_OFF_EN | DAC_FORCE_DATA_EN;
    unsigned int select = (s->regs.dac_ext_cntl & DAC_FORCE_DATA_SEL_MASK) >> 6;
    uint32_t channels = select == 3 ? DAC_PDWN_R | DAC_PDWN_G | DAC_PDWN_B :
                                      BIT(16 + select);

    if ((value & DAC_CMP_EN) && !(value & DAC_PDWN) &&
        (s->regs.crtc_ext_cntl & CRT_CRTC_ON) &&
        (s->regs.dac_ext_cntl & force) == force &&
        (s->regs.dac_ext_cntl & DAC_FORCE_DATA_MASK) &&
        !(s->regs.dac_macro_cntl & channels)) {
        value |= DAC_CMP_OUTPUT;
    }
    return value;
}

/*
 * The R100, RV200, R200, RV250 and RV280 have a 128-bit memory bus of two
 * channels, and each channel holds half of the video memory; the others
 * have one channel, or the memory of the host.
 */
static bool radeon_two_channels(RadeonState *s)
{
    switch (s->chip->family) {
    case RADEON_R100:
    case RADEON_RV200:
    case RADEON_R200:
    case RADEON_RV250:
    case RADEON_RV280:
        return true;
    default:
        return false;
    }
}

/*
 * Where MM_DATA reaches the video memory, wrapping around its end. With
 * MEM_CNTL set to one channel of two, only that channel's half answers:
 * the Open Firmware of ATI's Mac cards sizes each channel that way and adds
 * the two, and put its second head past the end of a 64 MB card when both
 * channels seemed to hold all of it.
 */
static uint32_t radeon_mm_vram_offset(RadeonState *s, hwaddr addr)
{
    uint32_t span = s->vga.vram_size;

    if (radeon_two_channels(s) &&
        !(s->mmregs[MEM_CNTL / 4] & MEM_NUM_CHANNELS)) {
        span /= 2;
    }
    return ((s->regs.mm_index & ~BIT(31)) + addr - MM_DATA) & (span - 1);
}

/* DP_CNTL_XDIR_YDIR_YMAJOR: the direction bits of DP_CNTL elsewhere */
static uint32_t radeon_dp_cntl_directions(RadeonState *s)
{
    return (s->regs.dp_cntl & DST_X_LEFT_TO_RIGHT ? BIT(31) : 0) |
           (s->regs.dp_cntl & DST_Y_TOP_TO_BOTTOM ? BIT(15) : 0) |
           (s->regs.dp_cntl & DST_Y_MAJOR);
}

static uint64_t radeon_mm_read(void *opaque, hwaddr addr, unsigned int size)
{
    RadeonState *s = opaque;
    uint32_t val = 0;

    if (!s->cp.in_reg) {
        /* the guest ran: its GART tables may have changed */
        radeon_tlb_flush(s);
    }
    switch (addr) {
    case MM_INDEX:
        val = s->regs.mm_index;
        break;
    case CLOCK_CNTL_INDEX ... CLOCK_CNTL_INDEX + 3:
        val = radeon_reg_read_offs(s->regs.clock_cntl_index,
                                addr - CLOCK_CNTL_INDEX, size);
        break;
    case CLOCK_CNTL_DATA ... CLOCK_CNTL_DATA + 3:
        val = radeon_reg_read_offs(
            s->regs.pll[s->regs.clock_cntl_index & PLL_INDEX_MASK],
            addr - CLOCK_CNTL_DATA, size);
        break;
    case MM_DATA ... MM_DATA + 3:
        /* indexed access to regs or memory */
        if (s->regs.mm_index & BIT(31)) {
            val = ldn_le_p(s->vga.vram_ptr + radeon_mm_vram_offset(s, addr),
                           size);
        } else if (s->regs.mm_index > MM_DATA + 3) {
            val = radeon_mm_read(s, s->regs.mm_index + addr - MM_DATA, size);
        } else {
            qemu_log_mask(LOG_GUEST_ERROR,
                "radeon_mm_read: mm_index too small: %u\n", s->regs.mm_index);
        }
        break;
    case BIOS_0_SCRATCH ... BUS_CNTL - 1:
    {
        int i = (addr - BIOS_0_SCRATCH) / 4;
        val = radeon_reg_read_offs(s->regs.bios_scratch[i],
                                addr - (BIOS_0_SCRATCH + i * 4), size);
        break;
    }
    case GEN_INT_CNTL:
        val = s->regs.gen_int_cntl;
        break;
    case GEN_INT_STATUS:
        val = s->regs.gen_int_status;
        break;
    case CRTC_GEN_CNTL ... CRTC_GEN_CNTL + 3:
        val = radeon_reg_read_offs(s->regs.crtc_gen_cntl,
                                addr - CRTC_GEN_CNTL, size);
        break;
    case CRTC_EXT_CNTL ... CRTC_EXT_CNTL + 3:
        val = radeon_reg_read_offs(s->regs.crtc_ext_cntl,
                                addr - CRTC_EXT_CNTL, size);
        break;
    case DAC_CNTL ... DAC_CNTL + 3:
        val = radeon_reg_read_offs(radeon_dac_read(s), addr - DAC_CNTL, size);
        break;
    case DAC_EXT_CNTL ... DAC_EXT_CNTL + 3:
        val = radeon_reg_read_offs(s->regs.dac_ext_cntl,
                                   addr - DAC_EXT_CNTL, size);
        break;
    case DAC_MACRO_CNTL ... DAC_MACRO_CNTL + 3:
        val = radeon_reg_read_offs(s->regs.dac_macro_cntl,
                                   addr - DAC_MACRO_CNTL, size);
        break;
    case CRTC_STATUS ... CRTC_STATUS + 3:
        val = radeon_reg_read_offs(radeon_crtc_status(s), addr - CRTC_STATUS,
                                   size);
        break;
    case GPIO_VGA_DDC ... GPIO_VGA_DDC + 3:
        val = radeon_reg_read_offs(s->regs.gpio_vga_ddc,
                                addr - GPIO_VGA_DDC, size);
        break;
    case GPIO_DVI_DDC ... GPIO_DVI_DDC + 3:
        val = radeon_reg_read_offs(s->regs.gpio_dvi_ddc,
                                addr - GPIO_DVI_DDC, size);
        break;
    case GPIO_MONID ... GPIO_MONID + 3:
        val = radeon_reg_read_offs(s->regs.gpio_monid,
                                addr - GPIO_MONID, size);
        break;
    case PALETTE_INDEX ... PALETTE_INDEX + 3:
        /* the read index of the DAC, not what VGA_PEL_IR reads */
        val = s->vga.dac_read_index << 16 | s->vga.dac_write_index;
        val = radeon_reg_read_offs(val, addr - PALETTE_INDEX, size);
        break;
    case PALETTE_DATA ... PALETTE_DATA + 3:
        /* an access reads a whole entry, 0x00RRGGBB, not one component */
        s->vga.dac_sub_index = 0;
        val = vga_ioport_read(&s->vga, VGA_PEL_D) << 16;
        val |= vga_ioport_read(&s->vga, VGA_PEL_D) << 8;
        val |= vga_ioport_read(&s->vga, VGA_PEL_D);
        val = radeon_reg_read_offs(val, addr - PALETTE_DATA, size);
        break;
    case PALETTE_30_DATA:
    {
        unsigned int index = s->vga.dac_read_index++;
        uint8_t *rgb = &s->vga.palette[index * 3];

        /* the 8 bits the VGA palette keeps, and the 2 low bits of each */
        val = (s->regs.palette[index] & 0x00300c03) |
              ((uint32_t)rgb[0] << 22) | (rgb[1] << 12) | (rgb[2] << 2);
        s->vga.dac_sub_index = 0;
        break;
    }
    case CNFG_CNTL:
        val = s->regs.config_cntl;
        break;
    case CNFG_MEMSIZE:
        val = s->vga.vram_size;
        break;
    case SURFACE_CNTL:
        val = s->regs.surface_cntl;
        break;
    case CONFIG_APER_0_BASE:
    case CONFIG_APER_1_BASE:
        val = pci_default_read_config(&s->dev,
                                      PCI_BASE_ADDRESS_0, size) & 0xfffffff0;
        break;
    case CONFIG_APER_SIZE:
        val = memory_region_size(&s->linear_aper) / 2;
        break;
    case CONFIG_REG_1_BASE:
        val = pci_default_read_config(&s->dev,
                                      PCI_BASE_ADDRESS_2, size) & 0xfffffff0;
        break;
    case CONFIG_REG_APER_SIZE:
        val = memory_region_size(&s->mm) / 2;
        break;
    case HOST_PATH_CNTL:
        val = BIT(23); /* Radeon HDP_APER_CNTL */
        break;
    case MC_STATUS:
        val = 5;
        break;
    case RADEON_DMA_GUI_STATUS:
    case RADEON_DMA_VID_STATUS:
        /*
         * The bus master DMA channels never run, so their state machines
         * are always stopped: the GUI channel reads 2 and the video one 8.
         * ATI's Windows 98 driver stops them at start and waits for these.
         */
        val = (s->mmregs[addr / 4] & ~0x1f) |
              (addr == RADEON_DMA_GUI_STATUS ? 2 : 8);
        break;
    case MEM_SDRAM_MODE_REG:
        val = BIT(28) | BIT(20);
        break;
    case GPIOPAD_Y:
        if (s->dev_id == PCI_DEVICE_ID_ATI_RADEON_ES1000) {
            /* the AIX driver allows X11 only if this pad reads high */
            val = BIT(15);
        }
        break;
    case RBBM_STATUS:
    case GUI_STAT:
        val = 64; /* free CMDFIFO entries */
        if (radeon_cp_busy(s)) {
            val |= BIT(31); /* GUI_ACTIVE: the CP has work left */
        }
        break;
    case RBBM_GUICNTL:
        val = s->regs.rbbm_guicntl;
        break;
    case CRTC_H_TOTAL_DISP ... CRTC_H_TOTAL_DISP + 3:
        val = radeon_reg_read_offs(s->regs.crtc_h_total_disp,
                                   addr - CRTC_H_TOTAL_DISP, size);
        break;
    case CRTC_H_SYNC_STRT_WID ... CRTC_H_SYNC_STRT_WID + 3:
        val = radeon_reg_read_offs(s->regs.crtc_h_sync_strt_wid,
                                   addr - CRTC_H_SYNC_STRT_WID, size);
        break;
    case CRTC_V_TOTAL_DISP ... CRTC_V_TOTAL_DISP + 3:
        val = radeon_reg_read_offs(s->regs.crtc_v_total_disp,
                                   addr - CRTC_V_TOTAL_DISP, size);
        break;
    case CRTC_V_SYNC_STRT_WID ... CRTC_V_SYNC_STRT_WID + 3:
        val = radeon_reg_read_offs(s->regs.crtc_v_sync_strt_wid,
                                   addr - CRTC_V_SYNC_STRT_WID, size);
        break;
    case CRTC_VLINE_CRNT_VLINE ... CRTC_VLINE_CRNT_VLINE + 3:
        val = radeon_reg_read_offs(s->crtc_vline |
                                   (radeon_crtc_current_line(s) << 16),
                                   addr - CRTC_VLINE_CRNT_VLINE, size);
        break;
    case CRTC_CRNT_FRAME ... CRTC_CRNT_FRAME + 3:
        val = radeon_reg_read_offs(s->crtc_frame, addr - CRTC_CRNT_FRAME,
                                   size);
        break;
    case CRTC_OFFSET ... CRTC_OFFSET + 3:
        val = radeon_reg_read_offs(s->regs.crtc_offset, addr - CRTC_OFFSET,
                                   size);
        break;
    case CRTC_OFFSET_CNTL ... CRTC_OFFSET_CNTL + 3:
        /* OFFSET_LOCK and GUI_TRIG_OFFSET are those of CRTC_OFFSET */
        val = radeon_reg_read_offs(
            (s->regs.crtc_offset_cntl &
             ~(CRTC_OFFSET_LOCK | CRTC_OFFSET_GUI_TRIG_OFFSET)) |
            (s->regs.crtc_offset &
             (CRTC_OFFSET_LOCK | CRTC_OFFSET_GUI_TRIG_OFFSET)),
            addr - CRTC_OFFSET_CNTL, size);
        break;
    case CRTC_PITCH:
        val = s->regs.crtc_pitch;
        break;
    case 0xf00 ... 0xfff:
        val = pci_default_read_config(&s->dev, addr - 0xf00, size);
        break;
    case CUR_OFFSET ... CUR_OFFSET + 3:
        val = radeon_reg_read_offs(s->regs.cur_offset, addr - CUR_OFFSET, size);
        break;
    case CUR_HORZ_VERT_POSN ... CUR_HORZ_VERT_POSN + 3:
        val = radeon_reg_read_offs(s->regs.cur_hv_pos,
                                addr - CUR_HORZ_VERT_POSN, size);
        if (addr + size > CUR_HORZ_VERT_POSN + 3) {
            val |= (s->regs.cur_offset & BIT(31)) >> (4 - size);
        }
        break;
    case CUR_HORZ_VERT_OFF ... CUR_HORZ_VERT_OFF + 3:
        val = radeon_reg_read_offs(s->regs.cur_hv_offs,
                                addr - CUR_HORZ_VERT_OFF, size);
        if (addr + size > CUR_HORZ_VERT_OFF + 3) {
            val |= (s->regs.cur_offset & BIT(31)) >> (4 - size);
        }
        break;
    case CUR_CLR0 ... CUR_CLR0 + 3:
        val = radeon_reg_read_offs(s->regs.cur_color0, addr - CUR_CLR0, size);
        break;
    case CUR_CLR1 ... CUR_CLR1 + 3:
        val = radeon_reg_read_offs(s->regs.cur_color1, addr - CUR_CLR1, size);
        break;
    case DST_OFFSET:
        val = s->regs.dst_offset;
        break;
    case DST_PITCH:
        val = s->regs.dst_pitch;
        break;
    case DST_WIDTH:
        val = s->regs.dst_width;
        break;
    case DST_HEIGHT:
        val = s->regs.dst_height;
        break;
    case SRC_X:
        val = s->regs.src_x;
        break;
    case SRC_Y:
        val = s->regs.src_y;
        break;
    case DST_X:
        val = s->regs.dst_x;
        break;
    case DST_Y:
        val = s->regs.dst_y;
        break;
    case DP_GUI_MASTER_CNTL:
        /* DP_GUI_MASTER_CNTL aliases fields from DP_MIX and DP_DATATYPE */
        val = s->regs.dp_gui_master_cntl |
              ((s->regs.dp_datatype & DP_BRUSH_DATATYPE) >> 4) |
              ((s->regs.dp_datatype & DP_DST_DATATYPE) << 8) |
              ((s->regs.dp_datatype & DP_SRC_DATATYPE) >> 4) |
              (s->regs.dp_mix & DP_ROP3) |
              ((s->regs.dp_mix & DP_SRC_SOURCE) << 16);
        /* GMC_SRC_DATATYPE2 is DP_DATATYPE's third source type bit */
        val = (val & ~GMC_SRC_DATATYPE2) |
              ((s->regs.dp_datatype & DP_SRC_DATATYPE2) << 9);
        break;
    case BRUSH_Y_X ... BRUSH_Y_X + 3:
        val = radeon_reg_read_offs(s->regs.brush_y_x, addr - BRUSH_Y_X, size);
        break;
    case SRC_OFFSET:
        val = s->regs.src_offset;
        break;
    case SRC_PITCH:
        val = s->regs.src_pitch;
        break;
    case DP_BRUSH_BKGD_CLR:
        val = s->regs.dp_brush_bkgd_clr;
        break;
    case DP_BRUSH_FRGD_CLR:
        val = s->regs.dp_brush_frgd_clr;
        break;
    case BRUSH_DATA0 ... BRUSH_DATA63 + 3:
        val = radeon_reg_read_offs(s->regs.brush_data[(addr - BRUSH_DATA0) / 4],
                                addr & 3, size);
        break;
    case DST_LINE_START:
        val = s->regs.dst_line_start;
        break;
    case DP_SRC_FRGD_CLR:
        val = s->regs.dp_src_frgd_clr;
        break;
    case DP_SRC_BKGD_CLR:
        val = s->regs.dp_src_bkgd_clr;
        break;
    case DP_CNTL:
        val = s->regs.dp_cntl;
        break;
    case DP_CNTL_XDIR_YDIR_YMAJOR ... DP_CNTL_XDIR_YDIR_YMAJOR + 3:
        val = radeon_reg_read_offs(radeon_dp_cntl_directions(s),
                                   addr - DP_CNTL_XDIR_YDIR_YMAJOR, size);
        break;
    case DP_DATATYPE:
        val = s->regs.dp_datatype;
        break;
    case DP_MIX:
        val = s->regs.dp_mix;
        break;
    case DP_WRITE_MASK:
        val = s->regs.dp_write_mask;
        break;
    case CLR_CMP_CNTL:
        val = s->regs.clr_cmp_cntl;
        break;
    case CLR_CMP_CLR_SRC:
        val = s->regs.clr_cmp_clr_src;
        break;
    case CLR_CMP_CLR_DST:
        val = s->regs.clr_cmp_clr_dst;
        break;
    case CLR_CMP_MASK:
        val = s->regs.clr_cmp_mask;
        break;
    case DEFAULT_OFFSET:
        val = s->regs.default_offset >> 10;
        val |= s->regs.default_pitch << 16;
        val |= s->regs.default_tile << 30;
        break;
    case DEFAULT_PITCH:
        val = s->regs.default_pitch;
        val |= s->regs.default_tile << 16;
        break;
    case DEFAULT_SC_BOTTOM_RIGHT:
        val = s->regs.default_sc_right;
        val |= s->regs.default_sc_bottom << 16;
        break;
    case SC_TOP:
        val = s->regs.sc_top;
        break;
    case SC_LEFT:
        val = s->regs.sc_left;
        break;
    case SC_BOTTOM:
        val = s->regs.sc_bottom;
        break;
    case SC_RIGHT:
        val = s->regs.sc_right;
        break;
    case SRC_SC_BOTTOM:
        val = s->regs.src_sc_bottom;
        break;
    case SRC_SC_RIGHT:
        val = s->regs.src_sc_right;
        break;
    case SC_TOP_LEFT:
    case SC_BOTTOM_RIGHT:
    case SRC_SC_BOTTOM_RIGHT:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "Read from write-only register 0x%x\n", (unsigned)addr);
        break;
    default:
        /*
         * On the R100 and R200, registers we do not model read back what
         * was written; on the others they read 0.
         */
        if (!radeon_3d_mm_read(s, addr, size, &val) &&
            !radeon_cp_mm_read(s, addr, size, &val) &&
            addr < memory_region_size(&s->mm)) {
            val = radeon_reg_read_offs(s->mmregs[addr / 4], addr & 3, size);
        }
        break;
    }
    if (addr < CUR_OFFSET || addr > CUR_CLR1 || ATI_DEBUG_HW_CURSOR) {
        trace_radeon_mm_read(size, addr, ati_reg_name(addr & ~3ULL), val);
    }
    return val;
}

static inline void radeon_reg_write_offs(uint32_t *reg, int offs,
                                      uint64_t data, unsigned int size)
{
    if (offs == 0 && size == 4) {
        *reg = data;
    } else {
        *reg = deposit32(*reg, offs * BITS_PER_BYTE, size * BITS_PER_BYTE,
                         data);
    }
}

/*
 * With GMC_SRC/DST_PITCH_OFFSET_CNTL clear the engine uses the default pitch
 * and offset, which may also be set after DP_GUI_MASTER_CNTL (AIX does).
 */
static void radeon_update_default_pitch_offset(RadeonState *s)
{
    if (!(s->regs.dp_gui_master_cntl & GMC_SRC_PITCH_OFFSET_CNTL)) {
        s->regs.src_offset = s->regs.default_offset;
        s->regs.src_pitch = s->regs.default_pitch;
        s->regs.src_tile = s->regs.default_tile & 1;
    }
    if (!(s->regs.dp_gui_master_cntl & GMC_DST_PITCH_OFFSET_CNTL)) {
        s->regs.dst_offset = s->regs.default_offset;
        s->regs.dst_pitch = s->regs.default_pitch;
        s->regs.dst_tile = s->regs.default_tile;
    }
}

void radeon_mm_write(void *opaque, hwaddr addr, uint64_t data,
                     unsigned int size)
{
    RadeonState *s = opaque;

    if (!s->cp.in_reg) {
        /* the guest ran: its GART tables may have changed */
        radeon_tlb_flush(s);
    }
    if (addr < CUR_OFFSET || addr > CUR_CLR1 || ATI_DEBUG_HW_CURSOR) {
        trace_radeon_mm_write(size, addr, ati_reg_name(addr & ~3ULL), data);
    }
    switch (addr) {
    case MM_INDEX:
        s->regs.mm_index = data & ~3;
        break;
    case CLOCK_CNTL_INDEX ... CLOCK_CNTL_INDEX + 3:
    {
        uint32_t old = s->regs.clock_cntl_index;

        radeon_reg_write_offs(&s->regs.clock_cntl_index,
                           addr - CLOCK_CNTL_INDEX, data, size);
        s->regs.clock_cntl_index &= PLL_INDEX_CNTL_MASK;
        if ((old ^ s->regs.clock_cntl_index) & PLL_DIV_SEL_MASK) {
            /* the pixel clock now comes from other dividers */
            radeon_crtc_start(s);
        }
        break;
    }
    case CLOCK_CNTL_DATA ... CLOCK_CNTL_DATA + 3:
        radeon_pll_write(s, addr, data, size);
        break;
    case MM_DATA ... MM_DATA + 3:
        /* indexed access to regs or memory */
        if (s->regs.mm_index & BIT(31)) {
            uint32_t off = radeon_mm_vram_offset(s, addr);

            stn_le_p(s->vga.vram_ptr + off, size, data);
            memory_region_set_dirty(&s->vga.vram, off, size);
        } else if (s->regs.mm_index > MM_DATA + 3) {
            radeon_mm_write(s, s->regs.mm_index + addr - MM_DATA, data, size);
        } else {
            qemu_log_mask(LOG_GUEST_ERROR,
                "radeon_mm_write: mm_index too small: %u\n", s->regs.mm_index);
        }
        break;
    case BIOS_0_SCRATCH ... BUS_CNTL - 1:
    {
        int i = (addr - BIOS_0_SCRATCH) / 4;
        radeon_reg_write_offs(&s->regs.bios_scratch[i],
                           addr - (BIOS_0_SCRATCH + i * 4), data, size);
        break;
    }
    case GEN_INT_CNTL:
        s->regs.gen_int_cntl = data;
        /* the frame timer always runs, see radeon_vga_vblank_irq() */
        radeon_vga_update_irq(s);
        break;
    case GEN_INT_STATUS:
    {
        bool fire = data & RADEON_SW_INT_FIRE;

        /* SW_INT_TEST is acked by writing it, as the other bits */
        data &= (0xfc080effUL | RADEON_SW_INT_TEST) & ~RADEON_SW_INT_FIRE;
        s->regs.gen_int_status &= ~data;
        if (fire) {
            /* the CP writes this to raise an interrupt (fences) */
            s->regs.gen_int_status |= RADEON_SW_INT_TEST;
        }
        radeon_vga_update_irq(s);
        break;
    }
    case CRTC_GEN_CNTL ... CRTC_GEN_CNTL + 3:
    {
        uint32_t val = s->regs.crtc_gen_cntl;
        bool was_enabled = radeon_crtc_enabled(s);

        radeon_reg_write_offs(&s->regs.crtc_gen_cntl,
                           addr - CRTC_GEN_CNTL, data, size);
        if ((val ^ s->regs.crtc_gen_cntl) & CRTC_CUR_MODE_MASK &&
            val & s->regs.crtc_gen_cntl & CRTC2_CUR_EN) {
            /* the cursor stays on in another mode: show it again */
            if (s->cursor_guest_mode) {
                vga_invalidate_scanlines(&s->vga, s->vga.hw_cursor_y,
                                         s->vga.hw_cursor_y + 63);
            } else {
                radeon_cursor_define(s);
            }
        }
        if ((val ^ s->regs.crtc_gen_cntl) &
            (CRTC2_EXT_DISP_EN | CRTC2_EN |
             CRTC_PIX_WIDTH_MASK)) {
            /* MorphOS changes the depth while the CRTC stays on */
            radeon_vga_switch_mode(s);
        }
        if (was_enabled != radeon_crtc_enabled(s)) {
            /* a new frame, or the 60 Hz frame without the CRTC */
            radeon_crtc_start(s);
        }
        radeon_cursor_update(s);
        break;
    }
    case CRTC_EXT_CNTL ... CRTC_EXT_CNTL + 3:
        radeon_reg_write_offs(&s->regs.crtc_ext_cntl,
                           addr - CRTC_EXT_CNTL, data, size);
        /*
         * Blanking hides the picture but keeps the mode: firmware that
         * restored its console through the VBE ports keeps it when it
         * unblanks.
         */
        if (s->regs.crtc_ext_cntl & CRT_CRTC_DISPLAY_DIS) {
            DPRINTF("Display disabled\n");
            s->vga.ar_index &= ~BIT(5);
        } else {
            DPRINTF("Display enabled\n");
            s->vga.ar_index |= BIT(5);
        }
        break;
    case DAC_CNTL ... DAC_CNTL + 3:
        radeon_reg_write_offs(&s->regs.dac_cntl, addr - DAC_CNTL, data, size);
        /* DAC_CMP_OUTPUT is read only */
        s->regs.dac_cntl &= 0xffffe3ff & ~DAC_CMP_OUTPUT;
        s->vga.dac_8bit = !!(s->regs.dac_cntl & DAC_8BIT_EN);
        break;
    case DAC_EXT_CNTL ... DAC_EXT_CNTL + 3:
        radeon_reg_write_offs(&s->regs.dac_ext_cntl, addr - DAC_EXT_CNTL,
                              data, size);
        break;
    case DAC_MACRO_CNTL ... DAC_MACRO_CNTL + 3:
        radeon_reg_write_offs(&s->regs.dac_macro_cntl, addr - DAC_MACRO_CNTL,
                              data, size);
        break;
    case CRTC_STATUS ... CRTC_STATUS + 3:
    {
        uint32_t value = 0;

        /* writing CRTC_VBLANK_SAVE clears it; the rest is read only */
        radeon_reg_write_offs(&value, addr - CRTC_STATUS, data, size);
        if (value & CRTC_VBLANK_SAVE) {
            s->crtc_vblank_save = false;
        }
        break;
    }
    /*
     * GPIO regs for DDC access. Because some drivers access these via
     * multiple byte writes we have to be careful when we send bits to
     * avoid spurious changes in bitbang_i2c state. Only do it when either
     * the enable bits are changed or output bits changed while enabled.
     * The monitor's EDID answers on the VGA and DVI DDC lines and on
     * MONID, whichever the driver reads it from.
     */
    case GPIO_VGA_DDC ... GPIO_VGA_DDC + 3:
        radeon_reg_write_offs(&s->regs.gpio_vga_ddc,
                              addr - GPIO_VGA_DDC, data, size);
        if ((addr <= GPIO_VGA_DDC + 2 && addr + size > GPIO_VGA_DDC + 2) ||
            (addr == GPIO_VGA_DDC && (s->regs.gpio_vga_ddc & 0x30000))) {
            s->regs.gpio_vga_ddc = radeon_i2c(&s->bbi2c,
                                              s->regs.gpio_vga_ddc, 0);
        }
        break;
    case GPIO_DVI_DDC ... GPIO_DVI_DDC + 3:
        radeon_reg_write_offs(&s->regs.gpio_dvi_ddc,
                              addr - GPIO_DVI_DDC, data, size);
        if ((addr <= GPIO_DVI_DDC + 2 && addr + size > GPIO_DVI_DDC + 2) ||
            (addr == GPIO_DVI_DDC && (s->regs.gpio_dvi_ddc & 0x30000))) {
            s->regs.gpio_dvi_ddc = radeon_i2c(&s->bbi2c,
                                              s->regs.gpio_dvi_ddc, 0);
        }
        break;
    case GPIO_MONID ... GPIO_MONID + 3:
        radeon_reg_write_offs(&s->regs.gpio_monid, addr - GPIO_MONID, data,
                              size);
        if ((addr <= GPIO_MONID + 2 && addr + size > GPIO_MONID + 2) ||
            (addr == GPIO_MONID && (s->regs.gpio_monid & 0x70000))) {
            s->regs.gpio_monid = radeon_i2c(&s->bbi2c, s->regs.gpio_monid, 0);
        }
        break;
    case PALETTE_INDEX ... PALETTE_INDEX + 3:
        /* the write index in byte 0, the read index in byte 2 */
        if (addr <= PALETTE_INDEX + 2 && addr + size > PALETTE_INDEX + 2) {
            vga_ioport_write(&s->vga, VGA_PEL_IR,
                             (data >> ((PALETTE_INDEX + 2 - addr) * 8)) &
                             0xff);
        }
        if (addr == PALETTE_INDEX) {
            vga_ioport_write(&s->vga, VGA_PEL_IW, data & 0xff);
        }
        break;
    case PALETTE_DATA ... PALETTE_DATA + 3:
    {
        /* an access writes a whole entry, 0x00RRGGBB, the rest kept */
        unsigned int index = s->vga.dac_write_index;
        uint8_t *rgb = &s->vga.palette[index * 3];
        uint32_t color = rgb[0] << 16 | rgb[1] << 8 | rgb[2];

        radeon_reg_write_offs(&color, addr - PALETTE_DATA, data, size);
        s->regs.palette[index] = ((color & 0xff0000) << 6) |
                                 ((color & 0x00ff00) << 4) |
                                 ((color & 0x0000ff) << 2);
        s->vga.dac_sub_index = 0;
        vga_ioport_write(&s->vga, VGA_PEL_D, (color >> 16) & 0xff);
        vga_ioport_write(&s->vga, VGA_PEL_D, (color >> 8) & 0xff);
        vga_ioport_write(&s->vga, VGA_PEL_D, color & 0xff);
        break;
    }
    case PALETTE_30_DATA:
        s->regs.palette[s->vga.dac_write_index] = data;
        s->vga.dac_sub_index = 0;
        vga_ioport_write(&s->vga, VGA_PEL_D, (data >> 22) & 0xff);
        vga_ioport_write(&s->vga, VGA_PEL_D, (data >> 12) & 0xff);
        vga_ioport_write(&s->vga, VGA_PEL_D, (data >> 2) & 0xff);
        break;
    case CNFG_CNTL: {
        int xm = radeon_nonsurf_xm(s);

        s->regs.config_cntl = data;
        radeon_nonsurf_reswap(s, xm, radeon_nonsurf_xm(s));
        radeon_aper_swap_update(s);
        break;
    }
    case 0x2200 ... 0x220f: /* SE_TCL_VECTOR/SCALAR_INDX/DATA_REG */
        if (size == 4 && !(addr & 3)) {
            s->mmregs[addr / 4] = data;
            trace_radeon_reg_store(addr, data);
            radeon_tcl_write(s, addr, data);
        }
        break;
    case SURFACE_CNTL ... SURFACE_CNTL + 3:
    {
        int xm = radeon_nonsurf_xm(s);
        uint32_t value = s->regs.surface_cntl;
        bool toggle;

        radeon_reg_write_offs(&value, addr - SURFACE_CNTL, data, size);
        trace_radeon_reg_store(SURFACE_CNTL, value);
        toggle = (value ^ s->regs.surface_cntl) & SURF_TRANSLATION_DIS;
        if (toggle) {
            /*
             * The surfaces go off or on: their memory goes to the swap
             * outside them, and back once all is in the new one.
             */
            radeon_surfaces_reswap(s, false);
            s->regs.surface_cntl = value | SURF_TRANSLATION_DIS;
            radeon_nonsurf_reswap(s, xm, radeon_nonsurf_xm(s));
            s->regs.surface_cntl = value;
            radeon_surfaces_reswap(s, true);
        } else {
            s->regs.surface_cntl = value;
            radeon_nonsurf_reswap(s, xm, radeon_nonsurf_xm(s));
        }
        if (s->mode == EXT_MODE) {
            s->vga.big_endian_fb = radeon_big_endian_fb(s);
        }
        radeon_surface_update(s);
        break;
    }
    case CRTC_H_TOTAL_DISP ... CRTC_H_TOTAL_DISP + 3:
    {
        uint32_t old = s->regs.crtc_h_total_disp;

        radeon_reg_write_offs(&s->regs.crtc_h_total_disp,
                              addr - CRTC_H_TOTAL_DISP, data, size);
        s->regs.crtc_h_total_disp &= 0x07ff07ff;
        if (radeon_crtc_enabled(s) &&
            ((old ^ s->regs.crtc_h_total_disp) & 0xffff0000)) {
            radeon_vga_switch_mode(s);
        }
        if (old != s->regs.crtc_h_total_disp) {
            radeon_crtc_reschedule(s);
        }
        break;
    }
    case CRTC_H_SYNC_STRT_WID ... CRTC_H_SYNC_STRT_WID + 3:
        radeon_reg_write_offs(&s->regs.crtc_h_sync_strt_wid,
                              addr - CRTC_H_SYNC_STRT_WID, data, size);
        s->regs.crtc_h_sync_strt_wid &= 0x17bf1fff;
        break;
    case CRTC_V_TOTAL_DISP ... CRTC_V_TOTAL_DISP + 3:
    {
        uint32_t old = s->regs.crtc_v_total_disp;

        radeon_reg_write_offs(&s->regs.crtc_v_total_disp,
                              addr - CRTC_V_TOTAL_DISP, data, size);
        s->regs.crtc_v_total_disp &= 0x0fff0fff;
        if (radeon_crtc_enabled(s) &&
            ((old ^ s->regs.crtc_v_total_disp) & 0xffff0000)) {
            radeon_vga_switch_mode(s);
        }
        radeon_crtc_reschedule(s);
        break;
    }
    case CRTC_V_SYNC_STRT_WID ... CRTC_V_SYNC_STRT_WID + 3:
        radeon_reg_write_offs(&s->regs.crtc_v_sync_strt_wid,
                              addr - CRTC_V_SYNC_STRT_WID, data, size);
        s->regs.crtc_v_sync_strt_wid &= 0x009f0fff;
        radeon_crtc_reschedule(s);
        break;
    case CRTC_VLINE_CRNT_VLINE ... CRTC_VLINE_CRNT_VLINE + 3:
    {
        uint32_t value = s->crtc_vline;

        radeon_reg_write_offs(&value, addr - CRTC_VLINE_CRNT_VLINE,
                              data, size);
        s->crtc_vline = value & RADEON_CRTC_LINE_MASK;
        radeon_crtc_reschedule(s);
        break;
    }
    case CRTC_OFFSET:
    {
        /*
         * With the CRTC on, an offset written while CRTC_OFFSET_LOCK is
         * set, or while an earlier flip still waits, takes effect at the
         * next vertical blank, and GUI_TRIG_OFFSET reads 1 until then.
         * Otherwise it takes effect at once.
         */
        uint32_t old = s->regs.crtc_offset;
        uint32_t value = data & (CRTC_OFFSET_MASK | CRTC_OFFSET_LOCK);

        if (radeon_crtc_enabled(s) &&
            ((value & CRTC_OFFSET_LOCK) ||
             (old & (CRTC_OFFSET_LOCK | CRTC_OFFSET_GUI_TRIG_OFFSET)))) {
            s->regs.crtc_offset = value | CRTC_OFFSET_GUI_TRIG_OFFSET;
            break;
        }
        s->regs.crtc_offset = value;
        if (s->crtc_tile_line_active !=
            (s->regs.crtc_offset_cntl & CRTC_TILE_LINE_MASK)) {
            s->crtc_tile_line_active = s->regs.crtc_offset_cntl &
                                       CRTC_TILE_LINE_MASK;
            qemu_console_hw_invalidate(s->vga.con);
        }
        if (s->crtc_offset_active != (value & CRTC_OFFSET_MASK) ||
            s->crtc_pitch_active != s->regs.crtc_pitch) {
            radeon_vis_unpin(s);
            s->crtc_offset_active = value & CRTC_OFFSET_MASK;
            if (s->crtc_pitch_active != s->regs.crtc_pitch) {
                s->crtc_pitch_active = s->regs.crtc_pitch;
                radeon_vga_switch_mode(s);
            } else {
                radeon_vga_set_offset(&s->vga, s->crtc_offset_active);
            }
            if (s->mode == EXT_MODE) {
                s->vga.big_endian_fb = radeon_big_endian_fb(s);
            }
            qemu_console_hw_invalidate(s->vga.con);
        }
        break;
    }
    case CRTC_OFFSET_CNTL ... CRTC_OFFSET_CNTL + 3:
    {
        /*
         * OFFSET_LOCK is that of CRTC_OFFSET and may be written here too;
         * GUI_TRIG_OFFSET reads here but is read only.
         */
        uint32_t old = s->regs.crtc_offset_cntl;
        uint32_t value = (s->regs.crtc_offset_cntl &
                          ~(CRTC_OFFSET_LOCK | CRTC_OFFSET_GUI_TRIG_OFFSET)) |
                         (s->regs.crtc_offset & CRTC_OFFSET_LOCK);

        radeon_reg_write_offs(&value, addr - CRTC_OFFSET_CNTL, data, size);
        s->regs.crtc_offset_cntl = value &
                                   ~(CRTC_OFFSET_LOCK |
                                     CRTC_OFFSET_GUI_TRIG_OFFSET);
        s->regs.crtc_offset = (s->regs.crtc_offset & ~CRTC_OFFSET_LOCK) |
                              (value & CRTC_OFFSET_LOCK);
        if ((old ^ value) & CRTC_TILE_EN) {
            qemu_console_hw_invalidate(s->vga.con);
        }
        /*
         * CRTC_TILE_LINE, the row in the tile row where a tiled pan
         * starts, goes with the offset: at once, or with a flip that
         * waits for the vertical blank.
         */
        if ((old ^ value) & CRTC_TILE_LINE_MASK) {
            if (!radeon_crtc_enabled(s) ||
                !(s->regs.crtc_offset & (CRTC_OFFSET_LOCK |
                                         CRTC_OFFSET_GUI_TRIG_OFFSET))) {
                s->crtc_tile_line_active = value & CRTC_TILE_LINE_MASK;
                qemu_console_hw_invalidate(s->vga.con);
            } else {
                s->regs.crtc_offset |= CRTC_OFFSET_GUI_TRIG_OFFSET;
            }
        }
        if (!radeon_crtc_enabled(s)) {
            /* without the CRTC an unlocked flip takes effect at once */
            radeon_crtc_commit_offset(s);
        }
        break;
    }
    case CRTC_PITCH:
        /* a pitch written while a flip waits comes with the flip */
        data &= 0x07ff07ff;
        if (s->regs.crtc_pitch != data) {
            s->regs.crtc_pitch = data;
            if (!(s->regs.crtc_offset & CRTC_OFFSET_GUI_TRIG_OFFSET)) {
                s->crtc_pitch_active = data;
                radeon_vga_switch_mode(s);
            }
        }
        break;
    case 0xf00 ... 0xfff:
        /* read-only copy of PCI config space so ignore writes */
        break;
    case CUR_OFFSET ... CUR_OFFSET + 3:
    {
        uint32_t t = s->regs.cur_offset;
        bool unlock;

        radeon_reg_write_offs(&t, addr - CUR_OFFSET, data, size);
        t &= 0x87fffff0;
        unlock = (s->regs.cur_offset & ~t) & BIT(31);
        if (s->regs.cur_offset != t) {
            s->regs.cur_offset = t;
            radeon_cursor_define(s);
        }
        /*
         * X.org and the HP-UX 11.31 X server move the cursor with
         * CUR_HORZ_VERT_OFF and _POSN locked, then unlock it here.
         */
        if (unlock && !s->cursor_guest_mode &&
            s->cursor_host_visible) {
            qemu_console_set_mouse(s->vga.con, s->regs.cur_hv_pos >> 16,
                                   s->regs.cur_hv_pos & 0xffff, true);
        }
        break;
    }
    case CUR_HORZ_VERT_POSN ... CUR_HORZ_VERT_POSN + 3:
    {
        uint32_t t = s->regs.cur_hv_pos | (s->regs.cur_offset & BIT(31));

        radeon_reg_write_offs(&t, addr - CUR_HORZ_VERT_POSN, data, size);
        s->regs.cur_hv_pos = t & 0x3fff0fff;
        if (t & BIT(31)) {
            s->regs.cur_offset |= t & BIT(31);
        } else if (s->regs.cur_offset & BIT(31)) {
            s->regs.cur_offset &= ~BIT(31);
            radeon_cursor_define(s);
        }
        if (!s->cursor_guest_mode &&
            s->cursor_host_visible && !(t & BIT(31))) {
            qemu_console_set_mouse(s->vga.con, s->regs.cur_hv_pos >> 16,
                                   s->regs.cur_hv_pos & 0xffff, true);
        }
        break;
    }
    case CUR_HORZ_VERT_OFF:
    {
        uint32_t t = s->regs.cur_hv_offs | (s->regs.cur_offset & BIT(31));

        radeon_reg_write_offs(&t, addr - CUR_HORZ_VERT_OFF, data, size);
        s->regs.cur_hv_offs = t & 0x3f003f;
        if (t & BIT(31)) {
            s->regs.cur_offset |= t & BIT(31);
        } else if (s->regs.cur_offset & BIT(31)) {
            s->regs.cur_offset &= ~BIT(31);
            radeon_cursor_define(s);
        }
        break;
    }
    case CUR_CLR0 ... CUR_CLR0 + 3:
    {
        uint32_t t = s->regs.cur_color0;

        radeon_reg_write_offs(&t, addr - CUR_CLR0, data, size);
        t &= 0xffffff;
        if (s->regs.cur_color0 != t) {
            s->regs.cur_color0 = t;
            radeon_cursor_define(s);
        }
        break;
    }
    case CUR_CLR1 ... CUR_CLR1 + 3:
        /*
         * Update cursor unconditionally here because some clients set up
         * other registers before actually writing cursor data to memory at
         * offset so we would miss cursor change unless always updating here
         */
        radeon_reg_write_offs(&s->regs.cur_color1, addr - CUR_CLR1, data, size);
        s->regs.cur_color1 &= 0xffffff;
        radeon_cursor_define(s);
        break;
    case DST_OFFSET:
            s->regs.dst_offset = data & 0xfffffff0;
        break;
    case DST_PITCH:
        s->regs.dst_pitch = data & 0x3fff;
        break;
    case DST_TILE:
        s->regs.dst_tile = data & 3;
        break;
    case DST_WIDTH:
        s->regs.dst_width = data & 0x3fff;
        radeon_2d_blt(s);
        break;
    case DST_HEIGHT:
        s->regs.dst_height = data & 0x3fff;
        break;
    case SRC_X:
        s->regs.src_x = data & 0x3fff;
        break;
    case SRC_Y:
        s->regs.src_y = data & 0x3fff;
        break;
    case DST_X:
        s->regs.dst_x = data & 0x3fff;
        break;
    case DST_Y:
        s->regs.dst_y = data & 0x3fff;
        break;
    case SRC_PITCH_OFFSET:
        s->regs.src_offset = (data & 0x3fffff) << 10;
        s->regs.src_pitch = (data & 0x3fc00000) >> 16;
        s->regs.src_tile = (data >> 30) & 1;
        break;
    case DST_PITCH_OFFSET:
        s->regs.dst_offset = (data & 0x3fffff) << 10;
        s->regs.dst_pitch = (data & 0x3fc00000) >> 16;
        s->regs.dst_tile = data >> 30;
        break;
    case SRC_Y_X:
        s->regs.src_x = data & 0x3fff;
        s->regs.src_y = (data >> 16) & 0x3fff;
        break;
    case DST_Y_X:
        s->regs.dst_x = data & 0x3fff;
        s->regs.dst_y = (data >> 16) & 0x3fff;
        break;
    case DST_HEIGHT_WIDTH:
        s->regs.dst_width = data & 0x3fff;
        s->regs.dst_height = (data >> 16) & 0x3fff;
        radeon_2d_blt(s);
        break;
    case DP_GUI_MASTER_CNTL:
        s->regs.dp_gui_master_cntl = data & 0xf800000f;
        s->regs.dp_datatype = (data & 0x0f00) >> 8 | (data & 0x30f0) << 4 |
                              (data & 0x4000) << 16 |
                              (data & GMC_SRC_DATATYPE2) >> 9 |
                              (s->regs.dp_datatype & DP_HOST_BIG_ENDIAN_EN);
        s->regs.dp_mix = (data & GMC_ROP3_MASK) | (data & 0x7000000) >> 16;
        /*
         * It sets the directions to left to right and top to bottom: a
         * blit in reverse writes DP_CNTL after it (X.Org, Linux's radeonfb).
         * ATI's Mac OS X Radeon 7000 driver clears DP_CNTL once and then
         * blits from top left corners after a write of this register;
         * AIX 5.3's X server and AmigaOS 4.1 set DP_CNTL and do not write
         * this register between it and their blits.
         */
        s->regs.dp_cntl |= DST_X_LEFT_TO_RIGHT | DST_Y_TOP_TO_BOTTOM;
        /*
         * Only the write mask: ATI's Mac OS 9 driver sets CLR_CMP_MSK to
         * the alpha byte, then blits its icons with GMC_WR_MSK_DIS and a
         * colour key of 0, whose clear pixels are 0x00ffffff.
         */
        if (data & GMC_WRITE_MASK_SET) {
            s->regs.dp_write_mask = UINT32_MAX;
        }
        if (data & GMC_DST_CLR_CMP_FCN_CLEAR) {
            s->regs.clr_cmp_cntl &= ~(CLR_CMP_FN_SRC | CLR_CMP_FN_DST);
        }
        radeon_update_default_pitch_offset(s);
        if (!(data & GMC_SRC_CLIPPING)) {
            s->regs.src_sc_right = s->regs.default_sc_right;
            s->regs.src_sc_bottom = s->regs.default_sc_bottom;
        }
        if (!(data & GMC_DST_CLIPPING)) {
            s->regs.sc_top = 0;
            s->regs.sc_left = 0;
            s->regs.sc_right = s->regs.default_sc_right;
            s->regs.sc_bottom = s->regs.default_sc_bottom;
        }
        break;
    case BRUSH_Y_X ... BRUSH_Y_X + 3:
        radeon_reg_write_offs(&s->regs.brush_y_x, addr - BRUSH_Y_X, data, size);
        s->regs.brush_y_x &= 0x707;
        break;
    case DST_WIDTH_X:
        s->regs.dst_x = data & 0x3fff;
        s->regs.dst_width = (data >> 16) & 0x3fff;
        radeon_2d_blt(s);
        break;
    case SRC_X_Y:
        s->regs.src_y = data & 0x3fff;
        s->regs.src_x = (data >> 16) & 0x3fff;
        break;
    case DST_X_Y:
        s->regs.dst_y = data & 0x3fff;
        s->regs.dst_x = (data >> 16) & 0x3fff;
        break;
    case DST_WIDTH_HEIGHT:
        s->regs.dst_height = data & 0x3fff;
        s->regs.dst_width = (data >> 16) & 0x3fff;
        radeon_2d_blt(s);
        break;
    case DST_HEIGHT_Y:
        s->regs.dst_y = data & 0x3fff;
        s->regs.dst_height = (data >> 16) & 0x3fff;
        break;
    case SRC_OFFSET:
            s->regs.src_offset = data & 0xfffffff0;
        break;
    case SRC_PITCH:
        s->regs.src_pitch = data & 0x3fff;
        break;
    case DP_BRUSH_BKGD_CLR:
        s->regs.dp_brush_bkgd_clr = data;
        break;
    case DP_BRUSH_FRGD_CLR:
        s->regs.dp_brush_frgd_clr = data;
        break;
    case BRUSH_DATA0 ... BRUSH_DATA63 + 3:
        radeon_reg_write_offs(&s->regs.brush_data[(addr - BRUSH_DATA0) / 4],
                           addr & 3, data, size);
        break;
    case DST_LINE_START:
        s->regs.dst_line_start = data;
        break;
    case DST_LINE_END:
        radeon_2d_line(s, data);
        break;
    case DP_CNTL:
        s->regs.dp_cntl = data;
        break;
    case DP_SRC_FRGD_CLR:
        s->regs.dp_src_frgd_clr = data;
        break;
    case DP_SRC_BKGD_CLR:
        s->regs.dp_src_bkgd_clr = data;
        break;
    case DP_DATATYPE:
        s->regs.dp_datatype = data & 0xe0070f0f;
        break;
    case DP_MIX:
        s->regs.dp_mix = data & 0x00ff0700;
        break;
    case DP_WRITE_MASK:
        s->regs.dp_write_mask = data;
        break;
    case DP_CNTL_XDIR_YDIR_YMAJOR ... DP_CNTL_XDIR_YDIR_YMAJOR + 3:
    {
        uint32_t val = radeon_dp_cntl_directions(s);

        radeon_reg_write_offs(&val, addr - DP_CNTL_XDIR_YDIR_YMAJOR,
                              data, size);
        s->regs.dp_cntl &= ~(DST_X_LEFT_TO_RIGHT | DST_Y_TOP_TO_BOTTOM |
                             DST_Y_MAJOR);
        s->regs.dp_cntl |= (val & BIT(31) ? DST_X_LEFT_TO_RIGHT : 0) |
                           (val & BIT(15) ? DST_Y_TOP_TO_BOTTOM : 0) |
                           (val & DST_Y_MAJOR);
        break;
    }
    case CLR_CMP_CNTL:
        s->regs.clr_cmp_cntl = data & (CLR_CMP_FN_SRC | CLR_CMP_FN_DST |
                                       CLR_CMP_SRC_SOURCE);
        break;
    case CLR_CMP_CLR_SRC:
        s->regs.clr_cmp_clr_src = data;
        break;
    case CLR_CMP_CLR_DST:
        s->regs.clr_cmp_clr_dst = data;
        break;
    case CLR_CMP_MASK:
        s->regs.clr_cmp_mask = data;
        break;
    case DST_BRES_LNTH:
    case DST_BRES_LNTH_SUB:
        s->mmregs[addr / 4] = data;
        /* the length, in 1/16 pixels for _SUB */
        radeon_2d_bresenham(s, s->mmregs[DST_BRES_ERR / 4],
                            s->mmregs[DST_BRES_INC / 4],
                            s->mmregs[DST_BRES_DEC / 4],
                            (data >> (addr == DST_BRES_LNTH_SUB ? 4 : 0)) &
                            0x3fff);
        break;
    case DEFAULT_OFFSET:
        /* Radeon has DEFAULT_PITCH_OFFSET here like DST_PITCH_OFFSET */
        s->regs.default_offset = (data & 0x3fffff) << 10;
        s->regs.default_pitch = (data & 0x3fc00000) >> 16;
        s->regs.default_tile = data >> 30;
        radeon_update_default_pitch_offset(s);
        break;
    case DEFAULT_SC_BOTTOM_RIGHT:
        s->regs.default_sc_right = data & 0x3fff;
        s->regs.default_sc_bottom = (data >> 16) & 0x3fff;
        break;
    case SC_TOP_LEFT:
        s->regs.sc_left = data & RADEON_SC_MASK;
        s->regs.sc_top = (data >> 16) & RADEON_SC_MASK;
        break;
    case SC_LEFT:
        s->regs.sc_left = data & RADEON_SC_MASK;
        break;
    case SC_TOP:
        s->regs.sc_top = data & RADEON_SC_MASK;
        break;
    case SC_BOTTOM_RIGHT:
        s->regs.sc_right = data & RADEON_SC_MASK;
        s->regs.sc_bottom = (data >> 16) & RADEON_SC_MASK;
        break;
    case SC_RIGHT:
        s->regs.sc_right = data & RADEON_SC_MASK;
        break;
    case SC_BOTTOM:
        s->regs.sc_bottom = data & RADEON_SC_MASK;
        break;
    case SRC_SC_BOTTOM_RIGHT:
        s->regs.src_sc_right = data & RADEON_SC_MASK;
        s->regs.src_sc_bottom = (data >> 16) & RADEON_SC_MASK;
        break;
    case SRC_SC_RIGHT:
        s->regs.src_sc_right = data & RADEON_SC_MASK;
        break;
    case SRC_SC_BOTTOM:
        s->regs.src_sc_bottom = data & RADEON_SC_MASK;
        break;
    case RBBM_GUICNTL:
        s->regs.rbbm_guicntl = data & HOST_DATA_SWAP_MASK;
        break;
    case HOST_DATA0:
    case HOST_DATA1:
    case HOST_DATA2:
    case HOST_DATA3:
    case HOST_DATA4:
    case HOST_DATA5:
    case HOST_DATA6:
    case HOST_DATA7:
    case HOST_DATA_LAST:
        if (!s->host_data.active) {
            break;
        }
        switch (s->regs.rbbm_guicntl & HOST_DATA_SWAP_MASK) {
        case HOST_DATA_SWAP_16BIT:
            data = ((data & 0x00ff00ff) << 8) | ((data >> 8) & 0x00ff00ff);
            break;
        case HOST_DATA_SWAP_32BIT:
            data = bswap32(data);
            break;
        case HOST_DATA_SWAP_HDW:
            data = ror32(data, 16);
            break;
        }
        radeon_host_data_write(s, data, addr == HOST_DATA_LAST);
        break;
    case SURFACE0_LOWER_BOUND ... SURFACE0_LOWER_BOUND + ATI_SURFACES * 0x10 - 1:
        if (addr & 0xf) {
            radeon_surface_write(s, addr, data, size);
            break;
        }
        /* fall through */
    default:
        /* registers that are not modelled keep what is written */
        if (!radeon_3d_mm_write(s, addr, data, size) &&
            !radeon_cp_mm_write(s, addr, data, size) &&
            addr < memory_region_size(&s->mm)) {
            uint32_t alias;

            radeon_reg_write_offs(&s->mmregs[addr / 4], addr & 3, data, size);
            trace_radeon_reg_store(addr, s->mmregs[addr / 4]);
            alias = radeon_is_r200(s) ? radeon_r200_alias(addr) : 0;
            if (alias) {
                s->mmregs[alias / 4] = s->mmregs[addr / 4];
            }
        }
        break;
    }
}

/*
 * With APER_REG_ENDIAN set the register aperture swaps the bytes of each
 * 32-bit word, so a big endian host can use plain loads and stores (the
 * AIX X server does). The command queue apertures are not swapped: their
 * data goes to the CP as it is, in the little endian order of a ring
 * buffer in memory, which is how the AmigaOS 4.1 Radeon driver writes its
 * PIO packets there.
 */
static bool radeon_mm_aper_swapped(RadeonState *s, hwaddr addr)
{
    /*
     * The register aperture is two 32 KB views of the same registers;
     * APER_REG_ENDIAN in CONFIG_CNTL picks which of them swap: both (1),
     * the upper one (2) or the lower one (3).
     */
    unsigned int mode = extract32(s->regs.config_cntl,
                                  APER_REG_ENDIAN_SHIFT, 2);

    if (mode != APER_REG_ENDIAN_BOTH &&
        mode != (addr & (ATI_R100_MMIO_SIZE / 2) ?
                 APER_REG_ENDIAN_1 : APER_REG_ENDIAN_0)) {
        return false;
    }
    addr &= ATI_R100_MMIO_SIZE / 2 - 1;
    if ((addr >= RADEON_CP_CSQ_APER_PRIMARY &&
         addr < RADEON_CP_CSQ_APER_PRIMARY + 0x200) ||
        (addr >= RADEON_CP_CSQ_APER_INDIRECT &&
         addr < RADEON_CP_CSQ_APER_INDIRECT + 0x100)) {
        return false;
    }
    return true;
}

static uint64_t radeon_mm_aper_read(void *opaque, hwaddr addr,
                                    unsigned int size)
{
    RadeonState *s = opaque;
    bool swap = radeon_mm_aper_swapped(s, addr);

    addr &= ATI_R100_MMIO_SIZE / 2 - 1;
    if (!swap) {
        return radeon_mm_read(s, addr, size);
    }
    switch (size) {
    case 1:
        return radeon_mm_read(s, addr ^ 3, size);
    case 2:
        return bswap16(radeon_mm_read(s, addr ^ 2, size));
    default:
        return bswap32(radeon_mm_read(s, addr, size));
    }
}

static void radeon_mm_aper_write(void *opaque, hwaddr addr,
                              uint64_t data, unsigned int size)
{
    RadeonState *s = opaque;
    bool swap = radeon_mm_aper_swapped(s, addr);

    addr &= ATI_R100_MMIO_SIZE / 2 - 1;
    if (!swap) {
        radeon_mm_write(s, addr, data, size);
        return;
    }
    switch (size) {
    case 1:
        radeon_mm_write(s, addr ^ 3, data, size);
        break;
    case 2:
        radeon_mm_write(s, addr ^ 2, bswap16(data), size);
        break;
    default:
        radeon_mm_write(s, addr, bswap32(data), size);
        break;
    }
}

static const MemoryRegionOps radeon_mm_ops = {
    .read = radeon_mm_aper_read,
    .write = radeon_mm_aper_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

/*
 * The display: VGA's, after the cursor has followed the mode, which the
 * VGA ports can also change (a sequencer reset leaves the native mode).
 */
static void radeon_graphic_invalidate(void *opaque)
{
    RadeonState *s = opaque;

    s->vga.hw_ops->invalidate(&s->vga);
}

/*
 * Tiled scanout (CRTC_TILE_EN): CRTC_OFFSET gives the tile and the
 * position in it where the display starts, unswizzled, CRTC_TILE_LINE the
 * row in the tile row; the display reads the rows of macro tiles of the
 * pitch, as the 2D engine writes them with DST_TILE.
 */
static void radeon_scanout_prepare(VGACommonState *vga)
{
    RadeonState *s = container_of(vga, RadeonState, vga);

    s->scanout.cpp = DIV_ROUND_UP(vga->get_bpp(vga), 8);
    s->scanout.pitch = vga->params.line_offset;
    s->scanout.base = s->crtc_offset_active;
    s->scanout.start_line = s->crtc_tile_line_active & CRTC_TILE_LINE_MASK;
    s->scanout.start_tile = (s->scanout.base >> 11) -
        (s->scanout.start_line >> 3) * (s->scanout.pitch >> 8);
}

static uint64_t radeon_scanout_map(VGACommonState *vga, uint32_t address,
                                   uint32_t *length)
{
    RadeonState *s = container_of(vga, RadeonState, vga);
    uint32_t pitch = s->scanout.pitch;
    uint32_t base = s->scanout.base;
    unsigned int start_line = s->scanout.start_line;
    uint32_t x, y;
    uint64_t offset;

    if (!pitch || address < base) {
        if (address < base) {
            *length = MIN(*length, base - address);
        }
        return UINT64_MAX;
    }
    x = (address - base) % pitch;
    y = (address - base) / pitch;
    *length = MIN(*length, pitch - x);
    x += base & 255;
    y += start_line;
    *length = MIN(*length, 64 - (x & 63));
    if (!radeon_tile_offset(s->scanout.start_tile << 11, pitch,
                            s->scanout.cpp, 1, x, y, &offset)) {
        return UINT64_MAX;
    }
    offset += base & ~0x7ffU;
    offset -= (uint64_t)(start_line >> 3) * pitch * 8;
    return offset;
}

static bool radeon_graphic_update(void *opaque)
{
    RadeonState *s = opaque;
    bool complete;

    radeon_cursor_update(s);
    s->vga.scanout_map = (s->regs.crtc_offset_cntl & CRTC_TILE_EN) &&
                         s->mode == EXT_MODE && s->vga.get_bpp(&s->vga) >= 8 ?
                         radeon_scanout_map : NULL;
    s->vga.scanout_prepare = radeon_scanout_prepare;
    complete = s->vga.hw_ops->gfx_update(&s->vga);
    s->vga.scanout_map = NULL;
    return complete;
}

static void radeon_graphic_text_update(void *opaque, uint32_t *text)
{
    RadeonState *s = opaque;

    s->vga.hw_ops->text_update(&s->vga, text);
}

static bool radeon_graphic_cursor_state(void *opaque, QemuCursorState *cs)
{
    RadeonState *s = opaque;

    return radeon_cursor_state(&s->vga, cs);
}

static const GraphicHwOps radeon_graphic_ops = {
    .invalidate = radeon_graphic_invalidate,
    .gfx_update = radeon_graphic_update,
    .text_update = radeon_graphic_text_update,
    .cursor_state = radeon_graphic_cursor_state,
};

static void radeon_vga_realize(PCIDevice *dev, Error **errp)
{
    RadeonState *s = RADEON(dev);
    VGACommonState *vga = &s->vga;
    I2CBus *i2cbus;

#ifndef CONFIG_PIXMAN
    if (s->use_pixman != 0) {
        warn_report("x-pixman != 0, not effective without PIXMAN");
    }
#endif

    s->default_rom = dev->romfile == NULL;
    if (s->model) {
        s->chip = radeon_find_alias(s->model);
        if (!s->chip) {
            g_autoptr(GString) names = g_string_new("");
            for (int i = 0; i < ARRAY_SIZE(radeon_models); i++) {
                if (radeon_models[i].alias) {
                    g_string_append_printf(names, " %s",
                                           radeon_models[i].alias);
                }
            }
            error_setg(errp, "Unknown radeon model %s", s->model);
            error_append_hint(errp, "Models:%s, or an R100 or R200 PCI "
                              "device ID in hex\n", names->str);
            return;
        }
        s->dev_id = s->chip->dev_id;
    } else {
        s->chip = radeon_find_model(s->dev_id);
        if (!s->chip) {
            error_setg(errp, "Unknown radeon device id 0x%04x, not an R100 "
                       "or R200", s->dev_id);
            return;
        }
    }
    pci_set_word(dev->config + PCI_DEVICE_ID, s->dev_id);
    pci_set_byte(dev->config + PCI_REVISION_ID, s->revision);
    if (s->subsys_vendor || s->chip->subsys_id) {
        pci_set_word(dev->config + PCI_SUBSYSTEM_VENDOR_ID,
                     s->subsys_vendor ?: PCI_VENDOR_ID_ATI);
        pci_set_word(dev->config + PCI_SUBSYSTEM_ID,
                     s->subsys_id ?: s->chip->subsys_id);
    }

    if (s->chip->flags & RADEON_PM_CAP) {
        /* the ES1000 has PCI power management 1.1, D1 and D2 */
        int pm_cap = pci_pm_init(dev, 0x50, errp);

        if (pm_cap < 0) {
            return;
        }
        pci_set_word(dev->config + pm_cap + PCI_PM_PMC,
                     PCI_PM_CAP_VER_1_1 | PCI_PM_CAP_D1 | PCI_PM_CAP_D2);
        pci_set_word(dev->wmask + pm_cap + PCI_PM_CTRL,
                     PCI_PM_CTRL_STATE_MASK);
    }
    if (s->dev_id == PCI_DEVICE_ID_ATI_RADEON_ES1000) {
        /* its 128 KiB ROM, and the values of HP's and IBM's boards */
        if (dev->romsize == UINT32_MAX) {
            dev->romsize = 128 * KiB;
        }
        pci_set_byte(dev->config + PCI_CACHE_LINE_SIZE, 0x10);
        pci_set_byte(dev->config + PCI_LATENCY_TIMER, 0x40);
        pci_set_byte(dev->config + PCI_MIN_GNT, 0x08);
    }

    if (s->vga.vram_size_mb < 16) {
        warn_report("Too small video memory for device id");
        s->vga.vram_size_mb = 16;
    }

    /* init vga bits */
    if (!vga_common_init(vga, OBJECT(s), errp)) {
        return;
    }
    /*
     * The modes of the CRTC go through the VBE registers without touching
     * the VGA's; a sequencer reset leaves them, as firmware does when it
     * goes back to its VGA console.
     */
    vga->vbe_legacy_mode_switch = true;
    vga->vbe_keep_legacy_regs = true;
    vga_init(vga, OBJECT(s), pci_address_space(dev),
             pci_address_space_io(dev), true);
    vga->con = qemu_graphic_console_create(DEVICE(s), 0, &radeon_graphic_ops,
                                           s);
    if (s->cursor_guest_mode) {
        vga->cursor_invalidate = radeon_cursor_invalidate;
        vga->cursor_draw_line = radeon_cursor_draw_line;
        /* the screen has the cursor: the host shows none */
        radeon_cursor_hide_host(s);
    }

    /* ddc, edid */
    i2cbus = i2c_init_bus(DEVICE(s), "radeon.ddc");
    bitbang_i2c_init(&s->bbi2c, i2cbus);
    i2c_slave_set_address(I2C_SLAVE(&s->i2cddc), 0x50);
    qdev_realize(DEVICE(&s->i2cddc), BUS(i2cbus), &error_abort);

    /* mmio register space */
    memory_region_init_io(&s->mm, OBJECT(s), &radeon_mm_ops, s, "radeon.mmregs",
                          ATI_R100_MMIO_SIZE);
    s->mmregs = g_new0(uint32_t, memory_region_size(&s->mm) / 4);
    radeon_cp_init(s);
    /* io space is alias to beginning of mmregs */
    memory_region_init_alias(&s->io, OBJECT(s), "radeon.io", &s->mm, 0, 0x100);

    /* the framebuffer is at the beginning of the linear aperture */
    if (!s->linear_aper_sz) {
        s->linear_aper_sz = ATI_R100_LINEAR_APER_SIZE;
    }
    if (s->linear_aper_sz > 256 * MiB) {
        error_setg(errp, "x-linear-aper-size is too large (maximum 256 MiB)");
        return;
    }
    if (s->linear_aper_sz < 16 * MiB) {
        error_setg(errp, "x-linear-aper-size is too small (minimum 16 MiB)");
        return;
    }
    memory_region_init(&s->linear_aper, OBJECT(dev), "radeon-linear-aperture0",
                       s->linear_aper_sz);
    /* the video memory as the CPU sees it, with the tiled surfaces on it */
    memory_region_init(&s->vram_view, OBJECT(dev), "radeon-vram-view",
                       vga->vram_size);
    memory_region_add_subregion(&s->vram_view, 0, &vga->vram);
    for (int n = 0; n < ATI_SURFACES; n++) {
        RadeonSurfAper *a = &s->surf_aper[n];

        a->s = s;
        memory_region_init_io(&a->mr, OBJECT(dev), &radeon_surf_aper_ops, a,
                              "radeon-tiled-surface", vga->vram_size);
        memory_region_set_enabled(&a->mr, false);
        memory_region_add_subregion_overlap(&s->vram_view, 0, &a->mr, 1);
    }
    memory_region_init_alias(&s->aper0, OBJECT(dev), "radeon-aperture0",
                             &s->vram_view, 0,
                             MIN(vga->vram_size, s->linear_aper_sz));
    memory_region_add_subregion(&s->linear_aper, 0, &s->aper0);
    /*
     * Aperture 1, the second half of the linear aperture, shows the video
     * memory again when it fits there. The Open Firmware FCode of Apple's
     * ATI cards and Mac OS X put the frame buffer there. The swap of both
     * is the one radeon_nonsurf_xm() picks.
     */
    if (vga->vram_size <= s->linear_aper_sz / 2) {
        memory_region_init_alias(&s->aper1, OBJECT(dev), "radeon-aperture1",
                                 &s->vram_view, 0, vga->vram_size);
        memory_region_add_subregion(&s->linear_aper, s->linear_aper_sz / 2,
                                    &s->aper1);
    }
    for (int n = 0; n < 2; n++) {
        RadeonAperSwap *a = &s->aper_swap[n];
        uint64_t size = n ? (vga->vram_size <= s->linear_aper_sz / 2 ?
                             vga->vram_size : 0) :
                            MIN(vga->vram_size, s->linear_aper_sz);

        if (!size) {
            continue;
        }
        a->s = s;
        memory_region_init_io(&a->mr, OBJECT(dev), &radeon_aper_swap_ops, a,
                              n ? "radeon-aperture1-swap" :
                                  "radeon-aperture0-swap", size);
        memory_region_set_enabled(&a->mr, false);
        memory_region_add_subregion_overlap(&s->linear_aper,
                                            n ? s->linear_aper_sz / 2 : 0,
                                            &a->mr, 1);
    }

    pci_register_bar(dev, 0, PCI_BASE_ADDRESS_MEM_PREFETCH, &s->linear_aper);
    pci_register_bar(dev, 1, PCI_BASE_ADDRESS_SPACE_IO, &s->io);
    pci_register_bar(dev, 2, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->mm);

    /*
     * On an AGP bus, such as mac99's, the bridge's GART (its "agp-aperture"
     * link) takes the card's AGP transfers: those to the AGP aperture at
     * MC_AGP_LOCATION, which go out at AGP_BASE. The card is an AGP one
     * there unless agp=off.
     */
    {
        Object *host = OBJECT(BUS(pci_get_bus(dev))->parent);
        Object *gart = object_property_get_link(host, "agp-aperture", NULL);

        s->agp = s->agp_mode == ON_OFF_AUTO_ON ||
                 (s->agp_mode == ON_OFF_AUTO_AUTO && gart);
        if (s->agp && gart) {
            address_space_init(&s->agp_as, MEMORY_REGION(gart), "radeon-agp");
            s->agp_gart = true;
        }
    }

    /*
     * The AGP capability of an AGP card: version 2.0, 1x, 2x and 4x, side
     * band addressing, a request queue of 48. Behind a bridge without a
     * GART there is no AGP transfer mode: the card still does PCI cycles.
     */
    if (s->agp) {
        int cap = pci_add_capability(dev, PCI_CAP_ID_AGP, RADEON_AGP_CAP,
                                     PCI_AGP_SIZEOF, errp);
        if (cap < 0) {
            return;
        }
        pci_set_byte(dev->config + cap + PCI_AGP_VERSION, 0x20);
        pci_set_long(dev->config + cap + PCI_AGP_STATUS,
                     (47u << 24) | PCI_AGP_STATUS_SBA | PCI_AGP_STATUS_RATE4 |
                     PCI_AGP_STATUS_RATE2 | PCI_AGP_STATUS_RATE1);
        pci_set_long(dev->wmask + cap + PCI_AGP_COMMAND,
                     PCI_AGP_COMMAND_RQ_MASK | PCI_AGP_COMMAND_SBA |
                     PCI_AGP_COMMAND_AGP | PCI_AGP_COMMAND_64BIT |
                     PCI_AGP_COMMAND_FW | PCI_AGP_COMMAND_RATE4 |
                     PCI_AGP_COMMAND_RATE2 | PCI_AGP_COMMAND_RATE1);
    }

    /* most interrupts are not yet emulated but MacOS needs at least VBlank */
    dev->config[PCI_INTERRUPT_PIN] = 1;
    timer_init_ns(&s->vblank_timer, QEMU_CLOCK_VIRTUAL, radeon_vga_vblank_irq,
                  s);
}

bool radeon_has_default_rom(PCIDevice *dev)
{
    return RADEON(dev)->default_rom;
}

void radeon_reg_write(PCIDevice *dev, uint32_t addr, uint32_t val)
{
    radeon_mm_write(RADEON(dev), addr, val, 4);
}

static void radeon_vga_reset(DeviceState *dev)
{
    RadeonState *s = RADEON(dev);

    /* QEMU's VGA BIOS gets the tables of ATI's (radeon_combios.c) */
    if (s->default_rom && s->dev.has_rom &&
        radeon_combios_install(s, memory_region_get_ram_ptr(&s->dev.rom),
                               memory_region_size(&s->dev.rom))) {
        memory_region_set_dirty(&s->dev.rom, 0,
                                memory_region_size(&s->dev.rom));
    }

    /* a DDC transfer in flight ends */
    i2c_end_transfer(s->bbi2c.bus);
    bitbang_i2c_init(&s->bbi2c, s->bbi2c.bus);

    /* the display registers take their reset values */
    s->regs.gen_int_cntl = 0;
    /* the engine is idle after a reset */
    s->regs.gen_int_status = RADEON_GUI_IDLE_INT;
    s->regs.crtc_gen_cntl = RADEON_CRTC_GEN_CNTL_RESET;
    s->regs.crtc_ext_cntl = 0;
    s->regs.dac_cntl = RADEON_DAC_CNTL_RESET;
    s->regs.dac_ext_cntl = 0;
    s->regs.dac_macro_cntl = 0;
    s->regs.gpio_vga_ddc = BIT(8) | BIT(9);
    s->regs.gpio_dvi_ddc = BIT(8) | BIT(9);
    s->regs.gpio_monid = BIT(9) | BIT(10);
    s->regs.crtc_h_total_disp = 0;
    s->regs.crtc_h_sync_strt_wid = 0;
    s->regs.crtc_v_total_disp = 0;
    s->regs.crtc_v_sync_strt_wid = 0;
    s->regs.crtc_offset = 0;
    s->regs.crtc_offset_cntl = RADEON_CRTC_OFFSET_CNTL_RESET;
    s->regs.crtc_pitch = 0;
    s->regs.cur_offset = 0;
    s->regs.cur_hv_pos = 0;
    s->regs.cur_hv_offs = 0;
    s->regs.cur_color0 = 0;
    s->regs.cur_color1 = 0;
    s->crtc_offset_active = 0;
    s->crtc_pitch_active = 0;
    s->crtc_tile_line_active = 0;
    s->crtc_frame_start_ns = 0;
    s->crtc_event_line = 0;
    s->crtc_frame = 0;
    s->crtc_vline = 0;
    s->crtc_vblank_save = false;
    s->cursor_size = 0;
    s->cursor_offset = 0;
    s->cursor_hv_offs = 0;
    s->vga.force_shadow = false;
    if (s->cursor_guest_mode) {
        radeon_cursor_hide_host(s);
    } else if (s->cursor_host_visible) {
        s->cursor_host_visible = false;
        radeon_cursor_hide_host(s);
        qemu_console_set_mouse(s->vga.con, 0, 0, false);
    }
    radeon_vga_update_irq(s);
    /* the frame timer runs all the time, see radeon_vga_vblank_irq() */
    timer_del(&s->vblank_timer);
    radeon_crtc_start(s);

    /* reset vga */
    vga_common_reset(&s->vga);
    s->mode = VGA_MODE;

    s->host_data.active = false;
    s->host_data.row = 0;
    s->host_data.col = 0;

    /* a reset turns AGP off until a driver enables it again */
    if (s->agp) {
        pci_set_long(s->dev.config + RADEON_AGP_CAP + PCI_AGP_COMMAND, 0);
    }
    radeon_2d_reset(s);
    /*
     * A reset clears the registers that are only stored, and the BIOS
     * scratch ones, where drivers keep what state the card is in: ATI's
     * Windows 98 driver stops at the next boot when it finds its own.
     */
    memset(s->mmregs, 0, memory_region_size(&s->mm));
    memset(s->regs.bios_scratch, 0, sizeof(s->regs.bios_scratch));
    /* the video BIOS leaves a two-channel card using both channels */
    if (radeon_two_channels(s)) {
        s->mmregs[MEM_CNTL / 4] = MEM_NUM_CHANNELS;
    }
    /*
     * ATI's video BIOS leaves its segment in BIOS_1_SCRATCH when it starts,
     * and ATI2VXAG.VXD of Windows 98 reads the ROM's tables there. QEMU's
     * VGA BIOS does not, so the reset does it for that one: without it the
     * driver reads its PLL table from low memory, and once that holds a 0
     * where the reference divider should be, it divides by 0 and Windows
     * stops with a protection error.
     */
    if (s->default_rom && s->dev.has_rom) {
        s->regs.bios_scratch[1] = 0xc000;
    }
    s->regs.rbbm_guicntl = 0;
    s->regs.config_cntl = 0;
    s->regs.surface_cntl = 0;
    radeon_cp_reset(s);
    memset(&s->tcl, 0, sizeof(s->tcl));
    s->vis_pin = false;
    s->vga.big_endian_fb = s->vga.default_endian_fb;
    radeon_surface_update(s);
    /*
     * The PLL dividers are a 27 MHz reference / 12, as on many Radeons, so
     * drivers that work out the clocks from them don't divide by zero.
     * They are not in use until the guest programs the PLL: until then
     * the frame is 60 Hz.
     */
    s->regs.clock_cntl_index = 0;
    memset(s->regs.pll, 0, sizeof(s->regs.pll));
    s->regs.pll[PPLL_REF_DIV] = 12;
    s->regs.pll[PPLL_DIV_3] = 0x00030060;
    s->regs.pll[P2PLL_REF_DIV] = 12;
    s->regs.pll[X_MPLL_REF_FB_DIV] = 0x0058580c;
    memset(s->pll_active, 0, sizeof(s->pll_active));
}

static void radeon_vga_exit(PCIDevice *dev)
{
    RadeonState *s = RADEON(dev);

    timer_del(&s->vblank_timer);
    qemu_graphic_console_close(s->vga.con);
    radeon_cp_exit(s);
    g_free(s->mmregs);
    g_free(s->tcl.st_buf);
}

static const Property radeon_vga_properties[] = {
    DEFINE_PROP_UINT32("vgamem_mb", RadeonState, vga.vram_size_mb, 16),
    DEFINE_PROP_STRING("model", RadeonState, model),
    DEFINE_PROP_UINT16("x-device-id", RadeonState, dev_id,
                       PCI_DEVICE_ID_ATI_RADEON_QY),
    /* 0: ATI's own board where the model has one, else QEMU's default */
    DEFINE_PROP_UINT16("x-subsys-vendor", RadeonState, subsys_vendor, 0),
    DEFINE_PROP_UINT16("x-subsys-id", RadeonState, subsys_id, 0),
    DEFINE_PROP_UINT8("x-revision", RadeonState, revision, 0),
    DEFINE_PROP_BOOL("guest_hwcursor", RadeonState, cursor_guest_mode, false),
    DEFINE_PROP_ON_OFF_AUTO("agp", RadeonState, agp_mode, ON_OFF_AUTO_AUTO),
    /* this is a debug option, prefer PROP_UINT over PROP_BIT for simplicity */
    DEFINE_PROP_UINT8("x-pixman", RadeonState, use_pixman, DEFAULT_X_PIXMAN),
    DEFINE_PROP_UINT64("x-linear-aper-size", RadeonState, linear_aper_sz, 0),
    DEFINE_EDID_PROPERTIES(RadeonState, i2cddc.edid_info),
};

/* Migration */

/* the registers that are only stored, a fixed array behind a pointer */
#define VMSTATE_RADEON_MMREGS(_f, _s) {                                \
    .name       = (stringify(_f)),                                     \
    .num        = ATI_R100_MMIO_SIZE / 4,                              \
    .info       = &vmstate_info_uint32,                                \
    .size       = sizeof(uint32_t),                                    \
    .flags      = VMS_ARRAY | VMS_POINTER,                             \
    .offset     = vmstate_offset_pointer(_s, _f, uint32_t),            \
}

/*
 * The display's registers, the registers that are only stored (the
 * surfaces among them) and the order the visible buffer is kept in. The
 * video memory goes with the RAM as it is, already in the order of each
 * part's swap, so nothing is reordered when it comes back.
 */
static const VMStateDescription vmstate_radeon_regs = {
    .name = "radeon/regs",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(regs.mm_index, RadeonState),
        VMSTATE_UINT32(regs.clock_cntl_index, RadeonState),
        VMSTATE_UINT32_ARRAY(regs.pll, RadeonState, 64),
        VMSTATE_UINT32_ARRAY(regs.bios_scratch, RadeonState, 8),
        VMSTATE_UINT32(regs.gen_int_cntl, RadeonState),
        VMSTATE_UINT32(regs.gen_int_status, RadeonState),
        VMSTATE_UINT32(regs.crtc_gen_cntl, RadeonState),
        VMSTATE_UINT32(regs.crtc_ext_cntl, RadeonState),
        VMSTATE_UINT32(regs.dac_cntl, RadeonState),
        VMSTATE_UINT32(regs.dac_ext_cntl, RadeonState),
        VMSTATE_UINT32(regs.dac_macro_cntl, RadeonState),
        VMSTATE_UINT32(regs.gpio_vga_ddc, RadeonState),
        VMSTATE_UINT32(regs.gpio_dvi_ddc, RadeonState),
        VMSTATE_UINT32(regs.gpio_monid, RadeonState),
        VMSTATE_UINT32(regs.config_cntl, RadeonState),
        VMSTATE_UINT32(regs.surface_cntl, RadeonState),
        VMSTATE_UINT32_ARRAY(regs.palette, RadeonState, 256),
        VMSTATE_UINT32(regs.crtc_h_total_disp, RadeonState),
        VMSTATE_UINT32(regs.crtc_h_sync_strt_wid, RadeonState),
        VMSTATE_UINT32(regs.crtc_v_total_disp, RadeonState),
        VMSTATE_UINT32(regs.crtc_v_sync_strt_wid, RadeonState),
        VMSTATE_UINT32(regs.crtc_offset, RadeonState),
        VMSTATE_UINT32(regs.crtc_offset_cntl, RadeonState),
        VMSTATE_UINT32(regs.crtc_pitch, RadeonState),
        VMSTATE_UINT32(regs.cur_offset, RadeonState),
        VMSTATE_UINT32(regs.cur_hv_pos, RadeonState),
        VMSTATE_UINT32(regs.cur_hv_offs, RadeonState),
        VMSTATE_UINT32(regs.cur_color0, RadeonState),
        VMSTATE_UINT32(regs.cur_color1, RadeonState),
        VMSTATE_RADEON_MMREGS(mmregs, RadeonState),
        VMSTATE_BOOL(vis_pin, RadeonState),
        VMSTATE_UINT32(vis_lo, RadeonState),
        VMSTATE_UINT32(vis_hi, RadeonState),
        VMSTATE_INT32(vis_xm, RadeonState),
        VMSTATE_END_OF_LIST()
    },
};

/*
 * Where the CRTC is: the dividers and the offset and pitch in use, how far
 * into its frame it is and the next line the frame timer stops at, and the
 * cursor that the screen shows (with the cursor locked, the one from
 * before the lock).
 */
static const VMStateDescription vmstate_radeon_crtc = {
    .name = "radeon/crtc",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(pll_active, RadeonState, 5),
        VMSTATE_UINT32(crtc_offset_active, RadeonState),
        VMSTATE_UINT32(crtc_pitch_active, RadeonState),
        VMSTATE_INT64(crtc_frame_elapsed_ns, RadeonState),
        VMSTATE_UINT32(crtc_event_line, RadeonState),
        VMSTATE_UINT32(crtc_frame, RadeonState),
        VMSTATE_UINT16(crtc_vline, RadeonState),
        VMSTATE_BOOL(crtc_vblank_save, RadeonState),
        VMSTATE_TIMER(vblank_timer, RadeonState),
        VMSTATE_UINT16(cursor_size, RadeonState),
        VMSTATE_UINT32(cursor_offset, RadeonState),
        VMSTATE_UINT32(cursor_hv_offs, RadeonState),
        VMSTATE_UINT32(vga.hw_cursor_x, RadeonState),
        VMSTATE_UINT32(vga.hw_cursor_y, RadeonState),
        VMSTATE_END_OF_LIST()
    },
};

/* the bit banged DDC: where a transfer to the monitor's EDID is */
static const VMStateDescription vmstate_radeon_bitbang_i2c = {
    .name = "radeon/bitbang_i2c",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_SINGLE(state, bitbang_i2c_interface, 0,
                       vmstate_info_int32, bitbang_i2c_state),
        VMSTATE_INT32(last_data, bitbang_i2c_interface),
        VMSTATE_INT32(last_clock, bitbang_i2c_interface),
        VMSTATE_INT32(device_out, bitbang_i2c_interface),
        VMSTATE_UINT8(buffer, bitbang_i2c_interface),
        VMSTATE_INT32(current_addr, bitbang_i2c_interface),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_radeon_ddc = {
    .name = "radeon/ddc",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT(bbi2c, RadeonState, 0, vmstate_radeon_bitbang_i2c,
                       bitbang_i2c_interface),
        VMSTATE_END_OF_LIST()
    },
};

static int radeon_pre_save(void *opaque)
{
    RadeonState *s = opaque;
    int64_t elapsed;

    s->crtc_frame_elapsed_ns = 0;
    if (radeon_crtc_enabled(s)) {
        elapsed = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) -
                  s->crtc_frame_start_ns;
        if (elapsed > 0) {
            s->crtc_frame_elapsed_ns = elapsed % radeon_crtc_frame_ns(s);
        }
    }
    return 0;
}

/*
 * After all the subsections: the frame goes on from where it was, and
 * what the host shows (the mode, the cursor) follows the registers. The
 * VBE registers that the CRTC set came with the VGA state, so the mode is
 * not set again, which would reorder the visible buffer.
 */
/* tiled scanout: the tile line the display took with the offset */
static const VMStateDescription vmstate_radeon_tiling = {
    .name = "radeon/tiling",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(crtc_tile_line_active, RadeonState),
        VMSTATE_END_OF_LIST()
    },
};

static int radeon_post_load(void *opaque, int version_id)
{
    RadeonState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (s->crtc_frame & ~RADEON_CRTC_FRAME_MASK ||
        s->crtc_frame_elapsed_ns < 0 ||
        (uint64_t)s->crtc_frame_elapsed_ns >= radeon_crtc_frame_ns(s) ||
        (s->cursor_size != 0 && s->cursor_size != 64) ||
        s->vis_xm < 0 || s->vis_xm > 3 ||
        /* MM_DATA reaches 4 bytes at MM_INDEX, which a write aligns */
        s->regs.mm_index & 3 ||
        /* the pinned visible buffer is reordered in place */
        (s->vis_pin && (s->vis_lo > s->vis_hi ||
                        s->vis_hi >= s->vga.vram_size)) ||
        /* the cursor's place is 16 bits of CUR_HORZ_VERT_POSN each */
        s->vga.hw_cursor_x > 0xffff || s->vga.hw_cursor_y > 0xffff ||
        s->bbi2c.state < STOPPED || s->bbi2c.state > SENT_NACK ||
        s->bbi2c.last_data < 0 || s->bbi2c.last_data > 1 ||
        s->bbi2c.last_clock < 0 || s->bbi2c.last_clock > 1 ||
        s->bbi2c.device_out < 0 || s->bbi2c.device_out > 1 ||
        s->bbi2c.current_addr < -1 || s->bbi2c.current_addr > UINT8_MAX) {
        return -EINVAL;
    }
    s->mode = s->regs.crtc_gen_cntl & CRTC2_EXT_DISP_EN ? EXT_MODE : VGA_MODE;

    if (radeon_crtc_enabled(s)) {
        s->crtc_frame_start_ns = now - s->crtc_frame_elapsed_ns;
        if (s->crtc_event_line > radeon_crtc_vtotal(s)) {
            radeon_crtc_reschedule(s);
        } else {
            timer_mod(&s->vblank_timer, s->crtc_frame_start_ns +
                      DIV_ROUND_UP(radeon_crtc_frame_ns(s) *
                                   s->crtc_event_line,
                                   radeon_crtc_vtotal(s)));
        }
    } else {
        s->crtc_frame_start_ns = 0;
        if (!timer_pending(&s->vblank_timer)) {
            timer_mod(&s->vblank_timer, now + RADEON_FRAME_NS);
        }
    }

    /* the host's cursor is made again */
    s->vga.force_shadow = false;
    if (s->cursor_guest_mode) {
        radeon_cursor_hide_host(s);
    } else {
        s->cursor_host_visible = false;
        s->cursor_hash = 0;
        radeon_cursor_hide_host(s);
        qemu_console_set_mouse(s->vga.con, 0, 0, false);
    }
    radeon_cursor_update(s);

    /* the apertures of the tiled surfaces, from their registers */
    radeon_surface_update(s);

    radeon_vga_update_irq(s);
    s->vga.graphic_mode = -1;
    qemu_console_hw_invalidate(s->vga.con);
    return 0;
}

/*
 * The parts of the chip are subsections, each in the file that has the
 * part; one that gets more state adds a subsection of its own. The frame
 * buffer goes with the RAM.
 */
static const VMStateDescription vmstate_radeon = {
    .name = "radeon",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save = radeon_pre_save,
    .post_load = radeon_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(dev, RadeonState),
        VMSTATE_STRUCT(vga, RadeonState, 0, vmstate_vga_common,
                       VGACommonState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_radeon_regs,
        &vmstate_radeon_crtc,
        &vmstate_radeon_ddc,
        &vmstate_radeon_2d,
        &vmstate_radeon_cp,
        &vmstate_radeon_tcl,
        &vmstate_radeon_tiling,
        &vmstate_radeon_3d,
        &vmstate_radeon_color,
        NULL
    },
};

static void radeon_vga_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);

    device_class_set_legacy_reset(dc, radeon_vga_reset);
    device_class_set_props(dc, radeon_vga_properties);
    dc->hotpluggable = false;
    dc->vmsd = &vmstate_radeon;
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);

    k->class_id = PCI_CLASS_DISPLAY_VGA;
    k->vendor_id = PCI_VENDOR_ID_ATI;
    k->device_id = PCI_DEVICE_ID_ATI_RADEON_QY;
    k->romfile = "vgabios-ati.bin";
    k->realize = radeon_vga_realize;
    k->exit = radeon_vga_exit;
}

static void radeon_vga_init(Object *o)
{
    RadeonState *s = RADEON(o);

    object_initialize_child(o, "edid", &s->i2cddc, TYPE_I2CDDC);
    object_property_set_description(o, "x-pixman", "Use pixman for: "
                                    "1: fill, 2: blit");
}

static const TypeInfo radeon_vga_info = {
    .name = TYPE_RADEON,
    .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(RadeonState),
    .class_init = radeon_vga_class_init,
    .instance_init = radeon_vga_init,
    .interfaces = (const InterfaceInfo[]) {
          { INTERFACE_CONVENTIONAL_PCI_DEVICE },
          { },
    },
};

static void radeon_vga_register_types(void)
{
    type_register_static(&radeon_vga_info);
}

type_init(radeon_vga_register_types)
