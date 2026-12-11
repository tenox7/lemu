/*
 * QEMU ATI SVGA emulation
 * 2D engine functions
 *
 * Copyright (c) 2019 BALATON Zoltan
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * This work is licensed under the GNU GPL license version 2 or later.
 */

/*
 * The tiling address equations are adapted from Mesa's radeon_span.c.
 * The following upstream notice applies to those equations:
 *
 * Copyright (C) The Weather Channel, Inc. 2002. All Rights Reserved.
 * Copyright 2000, 2001 ATI Technologies Inc., Ontario, Canada, and
 *                      VA Linux Systems Inc., Fremont, California.
 *
 * The Weather Channel (TM) funded Tungsten Graphics to develop the initial
 * release of the Radeon 8500 driver under the XFree86 license. This notice
 * must be preserved.
 *
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT OWNER(S) AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * Authors:
 *   Kevin E. Martin <martin@valinux.com>
 *   Gareth Hughes <gareth@valinux.com>
 *   Keith Whitwell <keith@tungstengraphics.com>
 */

#include "qemu/osdep.h"
#include "radeon_int.h"
#include "radeon_regs.h"
#include "qemu/log.h"
#include "ui/pixel_ops.h"
#include "ui/console.h"
#include "ui/rect.h"
#include "trace.h"
#include "migration/vmstate.h"

/*
 * NOTE:
 * This is 2D _acceleration_ and supposed to be fast. Therefore, don't try to
 * reinvent the wheel (unlikely to get better with a naive implementation than
 * existing libraries) and avoid (poorly) reimplementing gfx primitives.
 * That is unnecessary and would become a performance problem. Instead, try to
 * map to and reuse existing optimised facilities (e.g. pixman) wherever
 * possible.
 */

/* DP_BRUSH_DATATYPE >> 8 */
#define BRUSH_TYPE_SOLID        13
#define BRUSH_TYPE_SOLID_LINE   14
/*
 * No brush: the pattern is DP_BRUSH_FRGD_CLR, as for a solid one. The
 * ATIRadeon.chip of AmigaOS 4.1 Final Edition fills this way (PATCOPY with
 * brush type 15), on a real Radeon 9250 too.
 */
#define BRUSH_TYPE_NONE         15

/* CLR_CMP_CNTL */
#define CLR_CMP_FN_SRC_MASK     CLR_CMP_FN_SRC
#define CLR_CMP_FN_DST_MASK     CLR_CMP_FN_DST
#define CLR_CMP_FN_DST_SHIFT    8
#define CLR_CMP_ENABLE_MASK     CLR_CMP_SRC_SOURCE
#define CLR_CMP_ENABLE_SHIFT    24
#define CLR_CMP_ENABLE_DST      0
#define CLR_CMP_ENABLE_SRC      1
#define CLR_CMP_ENABLE_BOTH     2
#define CLR_CMP_FALSE           0
#define CLR_CMP_TRUE            1
#define CLR_CMP_EQUAL           4
#define CLR_CMP_NOT_EQUAL       5
#define CLR_CMP_EQUAL_FLIP      7

static int radeon_bpp_from_datatype(const RadeonState *s)
{
    switch (s->regs.dp_datatype & 0xf) {
    case 2:
        return 8;
    case 3:
    case 4:
        return 16;
    case 6:
        return 32;
    default:
        /* 5 (24 bpp on the Rage 128) is reserved on the Radeons */
        qemu_log_mask(LOG_UNIMP, "Unknown dst datatype %d\n",
                      s->regs.dp_datatype & 0xf);
        return 0;
    }
}

/* scissors have a sign in bit 15 and a 14 bit magnitude */
static int radeon_sc_coord(uint16_t value)
{
    return value & BIT(15) ? -(value & 0x3fff) : value & 0x3fff;
}

/*
 * A surface as the engine reaches it: in the video memory at base, or
 * elsewhere (the GART, AGP or the bus) at GPU address base, linear or
 * tiled (DST_TILE, the tile bit of SRC_PITCH_OFFSET).
 */
typedef struct RadeonSurf2D {
    bool vram;
    bool need_swap;
    int xm;                     /* the swap the video memory is kept in */
    int endian;                 /* DP_SRC_ENDIAN, outside the video memory */
    uint32_t base;
    uint32_t stride;
    unsigned int tile;
} RadeonSurf2D;

typedef struct {
    RadeonState *s;
    VGACommonState *vga;
    int bpp;
    uint32_t pix_mask;
    uint32_t rop3;
    bool host_data_active;
    bool left_to_right;
    bool top_to_bottom;
    bool need_swap;
    uint32_t frgd_clr;
    uint32_t bkgd_clr;
    unsigned int brush_type;
    unsigned int brush_x;
    unsigned int brush_y;
    const uint32_t *brush_data;
    bool lsb_first;
    uint32_t write_mask;
    uint32_t src_frgd_clr;
    uint32_t clr_cmp_cntl;
    uint32_t clr_cmp_clr_src;
    uint32_t clr_cmp_clr_dst;
    uint32_t clr_cmp_mask;
    bool color_compare;
    QemuRect scissor;
    bool src_clip;
    int src_clip_right;
    int src_clip_bottom;

    QemuRect dst;
    int dst_stride;
    uint8_t *dst_bits;
    uint32_t dst_offset;

    QemuRect src;
    int src_stride;
    const uint8_t *src_bits;
    uint32_t src_offset;
    /* for a one line source: 0 marks transparent pixels */
    const uint8_t *src_mask;

    /*
     * A surface is tiled or outside the video memory: the pixels go
     * through radeon_2d_px_read() and radeon_2d_px_write().
     */
    bool general;
    RadeonSurf2D dsurf;
    RadeonSurf2D ssurf;
} ATI2DCtx;

/*
 * The offset from base of byte xbyte of row y of a surface of pitch bytes,
 * tiled as tile says: bit 0 macro tiles, bit 1 micro tiles. Byte
 * coordinates keep the layout the same for every pixel size. A macro tile
 * is 2 KB, eight rows of 256 bytes whose 64 byte pieces the banks
 * interleave; base, the surface's offset, gives the bank of its first tile.
 * Micro tiles are two rows of 16 bytes.
 */
bool radeon_tile_offset(uint32_t base, uint32_t pitch, unsigned int cpp,
                        unsigned int tile, uint32_t xbyte, uint32_t y,
                        uint64_t *offset)
{
    uint64_t address;

    if (!pitch || !cpp || xbyte >= pitch) {
        return false;
    }
    /*
     * Rows too short for a macro tile (the small mipmap levels of a tiled
     * texture) are only micro tiled, or not at all, as the 3D engine reads
     * them (radeon_3d_tile_offset())
     */
    if ((tile & 1) && pitch < (tile & 2 ? 128 : 256)) {
        tile &= ~1;
    }
    if (!tile) {
        *offset = (uint64_t)y * pitch + xbyte;
        return true;
    }
    if (tile & 2) {
        /*
         * In bytes, the same for every pixel size: ATI's Windows 98 OpenGL
         * driver uploads 16 bit textures micro tiled
         */
        if ((tile & 1) && (pitch & 127)) {
            return false;
        }
        if (tile & 1) {
            address = (((uint64_t)y >> 4) * (pitch >> 7) +
                       (xbyte >> 7)) << 11;
            address |= (((y >> 3) ^ (xbyte >> 7)) & 1U) << 10;
            address |= (((y >> 4) ^ (xbyte >> 6)) & 1U) << 9;
            address |= (((y >> 2) ^ (xbyte >> 6)) & 1U) << 8;
            address |= (((y >> 3) ^ (xbyte >> 5)) & 1U) << 7;
            address |= ((y >> 1) & 1U) << 6;
            address |= ((xbyte >> 4) & 1U) << 5;
            address |= (y & 1U) << 4;
            address |= xbyte & 15;
        } else {
            address = (uint64_t)(y >> 1) * pitch * 2 +
                      (uint64_t)(xbyte >> 4) * 32 +
                      (y & 1) * 16 + (xbyte & 15);
        }
    } else {
        if ((pitch & 255) || cpp == 3) {
            return false;
        }
        address = (((uint64_t)y >> 3) * (pitch >> 8) +
                   (xbyte >> 8)) << 11;
        address |= (((y >> 2) ^ (xbyte >> 8) ^ (base >> 11)) & 1U) << 10;
        address |= (((y >> 3) ^ (xbyte >> 7)) & 1U) << 9;
        address |= (((y >> 1) ^ (xbyte >> 7)) & 1U) << 8;
        address |= (((y >> 2) ^ (xbyte >> 6)) & 1U) << 7;
        address |= (y & 1U) << 6;
        address |= xbyte & 63;
    }
    *offset = address;
    return true;
}

static void radeon_2d_surf(RadeonState *s, RadeonSurf2D *sf, uint32_t addr,
                           uint32_t stride, unsigned int tile)
{
    sf->vram = radeon_2d_vram_offset(s, addr, &sf->base);
    if (!sf->vram) {
        sf->base = addr;
        /*
         * Only the memory controller of the video memory tiles: ATI's Mac
         * OS X driver uploads textures from the GART with the macro tile
         * bit set and rows of 32 bytes.
         */
        tile = 0;
    }
    sf->stride = stride;
    sf->tile = tile;
    /* the video memory keeps the order of the swap there, the rest LE */
    sf->xm = sf->vram ? radeon_vram_xm(s, sf->base) : 0;
    sf->need_swap = HOST_BIG_ENDIAN != (sf->xm != 0);
    sf->endian = 0;
}

/*
 * Whether pixels of bypp bytes move within the dwords of memory kept with
 * swap xm, so that they cannot be read in place: 8 bit pixels with any
 * swap, 16 bit ones with the 32 bit one. ATI's Mac OS X driver keeps the
 * video memory in the 32 bit swap and uploads 8 bit alpha textures, the
 * window shadows of Mac OS X 10.4.
 */
static bool radeon_2d_xm_moves(unsigned int bypp, int xm)
{
    return bypp == 1 ? xm != 0 : bypp == 2 && xm == 3;
}

/* where pixel (x, y) of a surface is: a VRAM offset or a GPU address */
static bool radeon_2d_px_addr(const ATI2DCtx *ctx, const RadeonSurf2D *sf,
                              int x, int y, uint64_t *addr)
{
    unsigned int bypp = ctx->bpp / 8;
    uint64_t rel;

    if (x < 0 || y < 0 || x > 0x3fff || y > 0x3fff ||
        !radeon_tile_offset(sf->base, sf->stride, bypp, sf->tile, x * bypp,
                            y, &rel)) {
        return false;
    }
    *addr = sf->base + rel;
    if (sf->vram) {
        return *addr + bypp <= ctx->vga->vram_size;
    }
    return *addr + bypp - 1 <= UINT32_MAX;
}

static uint32_t radeon_2d_swap(const ATI2DCtx *ctx, bool swap, uint32_t v)
{
    unsigned int bypp = ctx->bpp / 8;

    if (swap) {
        v = (bypp == 4 ? bswap32(v) : bypp == 2 ? bswap16(v) : v);
    }
    return v;
}

/*
 * DP_SRC_ENDIAN: the swap of source pixels that come over the bus, as
 * RB3D_COLORPITCH's COLOR_ENDIAN: 1 swaps the bytes of each 16 bit word,
 * 2 all the bytes of a 32 bit pixel, 3 its two 16 bit halves. ATI's Mac
 * OS X driver uploads textures from the GART with the 32 bit swap.
 */
static uint32_t radeon_2d_endian(const ATI2DCtx *ctx, int endian, uint32_t v)
{
    unsigned int bypp = ctx->bpp / 8;

    switch (endian) {
    case 1:
        return bypp == 4 ? ((v & 0x00ff00ff) << 8) | ((v >> 8) & 0x00ff00ff) :
               bypp == 2 ? bswap16(v) : v;
    case 2:
        return bypp == 4 ? bswap32(v) : bypp == 2 ? bswap16(v) : v;
    case 3:
        return bypp == 4 ? ror32(v, 16) : v;
    default:
        return v;
    }
}

static uint32_t radeon_2d_px_read(const ATI2DCtx *ctx, const RadeonSurf2D *sf,
                                  int x, int y)
{
    unsigned int bypp = ctx->bpp / 8;
    uint8_t buf[8] = { 0 };
    uint64_t a;

    if (!radeon_2d_px_addr(ctx, sf, x, y, &a)) {
        return 0;
    }
    if (sf->vram) {
        uint32_t v = 0;

        /* the bytes of the pixel, wherever the swap keeps them */
        for (unsigned int i = 0; i < bypp; i++) {
            v |= (uint32_t)ctx->vga->vram_ptr[(a + i) ^ sf->xm] << (i * 8);
        }
        return radeon_2d_endian(ctx, sf->endian, v);
    }
    radeon_gpu_rw(ctx->s, a, buf, bypp, false);
    return radeon_2d_endian(ctx, sf->endian,
                            radeon_2d_swap(ctx, sf->need_swap,
                                           ldn_he_p(buf, bypp)));
}

static void radeon_2d_px_write(const ATI2DCtx *ctx, const RadeonSurf2D *sf,
                               int x, int y, uint32_t v)
{
    unsigned int bypp = ctx->bpp / 8;
    uint8_t buf[8];
    uint64_t a;

    if (!radeon_2d_px_addr(ctx, sf, x, y, &a)) {
        return;
    }
    if (sf->vram) {
        for (unsigned int i = 0; i < bypp; i++) {
            ctx->vga->vram_ptr[(a + i) ^ sf->xm] = v >> (i * 8);
        }
        return;
    }
    stn_he_p(buf, bypp, radeon_2d_swap(ctx, sf->need_swap, v));
    {
        radeon_gpu_rw(ctx->s, a, buf, bypp, true);
    }
}

/*
 * Before a general blit touches anything: is every pixel of r that it may
 * use mapped? A pixel that mask leaves out is not touched. The chip checks
 * its page table entries first, so a blit through a bad one draws nothing.
 */
static bool radeon_2d_check(const ATI2DCtx *ctx, const RadeonSurf2D *sf,
                            const QemuRect *r, const uint8_t *mask,
                            int mask_x, bool write)
{
    unsigned int bypp = ctx->bpp / 8;
    uint64_t page = UINT64_MAX;
    uint64_t a;
    int x, y;

    for (y = r->y; y < r->y + r->height; y++) {
        for (x = r->x; x < r->x + r->width; x++) {
            if (mask && !mask[mask_x + x - r->x]) {
                continue;
            }
            if (!radeon_2d_px_addr(ctx, sf, x, y, &a)) {
                return false;
            }
            if (sf->vram || (a >> 12 == page && (a + bypp - 1) >> 12 == page)) {
                continue;
            }
            if (!radeon_gpu_mapped(ctx->s, a, bypp, write)) {
                return false;
            }
            page = (a + bypp - 1) >> 12 == a >> 12 ? a >> 12 : UINT64_MAX;
        }
    }
    return true;
}

/*
 * The video memory a blit wrote, for the display and migration. A tiled
 * rectangle has its rows in the tile rows around it.
 */
static void radeon_set_dirty(const ATI2DCtx *ctx, const QemuRect *rect)
{
    VGACommonState *vga = ctx->vga;
    unsigned int bypp = ctx->bpp / 8;
    const RadeonSurf2D *sf = &ctx->dsurf;
    uint64_t start, end;

    if (rect->width <= 0 || rect->height <= 0 || !sf->vram) {
        return;
    }
    if (sf->tile) {
        start = sf->base + (uint64_t)(rect->y & ~15) * sf->stride;
        end = sf->base + (uint64_t)((rect->y + rect->height - 1) | 15) *
                         sf->stride + sf->stride;
    } else {
        start = sf->base + (uint64_t)rect->y * sf->stride + rect->x * bypp;
        end = start + (uint64_t)(rect->height - 1) * sf->stride +
              rect->width * bypp;
    }
    DPRINTF("%p %u rop: %x\n", vga->vram_ptr, vga->vbe_start_addr,
            ctx->rop3 >> 16);
    end = MIN(end, vga->vram_size);
    if (start < end) {
        memory_region_set_dirty(&vga->vram, start, end - start);
    }
}

static bool radeon_color_compare_on(uint32_t cntl)
{
    switch ((cntl & CLR_CMP_ENABLE_MASK) >> CLR_CMP_ENABLE_SHIFT) {
    case CLR_CMP_ENABLE_DST:
        return cntl & CLR_CMP_FN_DST_MASK;
    case CLR_CMP_ENABLE_SRC:
        return cntl & CLR_CMP_FN_SRC_MASK;
    case CLR_CMP_ENABLE_BOTH:
        return cntl & (CLR_CMP_FN_SRC_MASK | CLR_CMP_FN_DST_MASK);
    default:
        /* reserved: nothing passes */
        return true;
    }
}

static void setup_2d_blt_ctx(RadeonState *s, ATI2DCtx *ctx)
{
    int sc_left = radeon_sc_coord(s->regs.sc_left);
    int sc_top = radeon_sc_coord(s->regs.sc_top);
    int sc_right = radeon_sc_coord(s->regs.sc_right);
    int sc_bottom = radeon_sc_coord(s->regs.sc_bottom);

    ctx->s = s;
    ctx->vga = &s->vga;
    ctx->bpp = radeon_bpp_from_datatype(s);
    ctx->pix_mask = ctx->bpp == 32 ? UINT32_MAX :
                    ctx->bpp ? BIT(ctx->bpp) - 1 : 0;
    ctx->rop3 = s->regs.dp_mix & GMC_ROP3_MASK;
    ctx->host_data_active = s->host_data.active;
    /*
     * Host data fills its rows from the left whatever DST_X_DIR says (the
     * X.Org radeon driver leaves it as it was), but follows DST_Y_DIR.
     */
    ctx->left_to_right = (s->regs.dp_cntl & DST_X_LEFT_TO_RIGHT) ||
                         ctx->host_data_active;
    ctx->top_to_bottom = s->regs.dp_cntl & DST_Y_TOP_TO_BOTTOM;
    ctx->frgd_clr = s->regs.dp_brush_frgd_clr;
    ctx->bkgd_clr = s->regs.dp_brush_bkgd_clr;
    ctx->brush_type = (s->regs.dp_datatype & DP_BRUSH_DATATYPE) >> 8;
    ctx->brush_x = s->regs.brush_y_x & 7;
    ctx->brush_y = (s->regs.brush_y_x >> 8) & 7;
    ctx->brush_data = s->regs.brush_data;
    ctx->lsb_first = s->regs.dp_datatype & DP_BYTE_PIX_ORDER;
    ctx->write_mask = s->regs.dp_write_mask & ctx->pix_mask;
    ctx->src_frgd_clr = s->regs.dp_src_frgd_clr;
    ctx->clr_cmp_cntl = s->regs.clr_cmp_cntl;
    ctx->clr_cmp_clr_src = s->regs.clr_cmp_clr_src;
    ctx->clr_cmp_clr_dst = s->regs.clr_cmp_clr_dst;
    ctx->clr_cmp_mask = s->regs.clr_cmp_mask;
    ctx->color_compare = radeon_color_compare_on(ctx->clr_cmp_cntl);
    radeon_2d_surf(s, &ctx->dsurf, s->regs.dst_offset, s->regs.dst_pitch,
                   s->regs.dst_tile);
    radeon_2d_surf(s, &ctx->ssurf, s->regs.src_offset, s->regs.src_pitch,
                   s->regs.src_tile);
    if (!ctx->ssurf.vram) {
        ctx->ssurf.endian = s->mmregs[DP_SRC_ENDIAN / 4] & 3;
    }
    ctx->dst_offset = ctx->dsurf.base;
    /* pixels are kept in the order of the swap at their address */
    ctx->need_swap = ctx->dsurf.need_swap;

    /* the bottom right edges of the scissors are exclusive on the Radeon */
    ctx->scissor.x = sc_left;
    ctx->scissor.y = sc_top;
    ctx->scissor.width = MAX(sc_right - sc_left, 0);
    ctx->scissor.height = MAX(sc_bottom - sc_top, 0);
    ctx->src_clip = (s->regs.dp_mix & DP_SRC_SOURCE) == DP_SRC_RECT;
    ctx->src_clip_right = radeon_sc_coord(s->regs.src_sc_right);
    ctx->src_clip_bottom = radeon_sc_coord(s->regs.src_sc_bottom);

    ctx->dst.width = s->regs.dst_width;
    ctx->dst.height = s->regs.dst_height;
    ctx->dst.x = (ctx->left_to_right ?
                 s->regs.dst_x : s->regs.dst_x + 1 - ctx->dst.width);
    ctx->dst.y = (ctx->top_to_bottom ?
                 s->regs.dst_y : s->regs.dst_y + 1 - ctx->dst.height);
    ctx->dst_stride = s->regs.dst_pitch;
    ctx->dst_bits = s->vga.vram_ptr + ctx->dst_offset;

    ctx->src.x = (ctx->left_to_right ?
                 s->regs.src_x : s->regs.src_x + 1 - ctx->dst.width);
    ctx->src.y = (ctx->top_to_bottom ?
                 s->regs.src_y : s->regs.src_y + 1 - ctx->dst.height);
    ctx->src_stride = s->regs.src_pitch;
    ctx->src_offset = ctx->ssurf.base;
    ctx->src_bits = s->vga.vram_ptr + ctx->src_offset;
    ctx->src_mask = NULL;
    /* the source counts when the blit uses it: radeon_2d_do_blt() */
    ctx->general = !ctx->dsurf.vram || ctx->dsurf.tile;
    DPRINTF("%d %d %d, %d %d %d, (%d,%d) -> (%d,%d) %dx%d %c %c\n",
            s->regs.src_offset, s->regs.dst_offset, s->regs.default_offset,
            ctx->src_stride, ctx->dst_stride, s->regs.default_pitch,
            ctx->src.x, ctx->src.y, ctx->dst.x, ctx->dst.y,
            ctx->dst.width, ctx->dst.height,
            (ctx->left_to_right ? '>' : '<'),
            (ctx->top_to_bottom ? 'v' : '^'));
}

static uint32_t make_filler(int bpp, uint32_t color)
{
    if (bpp < 24) {
        color |= color << 16;
        if (bpp < 15) {
            color |= color << 8;
        }
    }
    return color;
}

static bool rop3_uses_pat(uint8_t rop)
{
    return (rop >> 4) != (rop & 0xf);
}

static bool rop3_uses_src(uint8_t rop)
{
    return ((rop >> 2) & 0x33) != (rop & 0x33);
}

static uint32_t rop3(uint8_t rop, uint32_t p, uint32_t s, uint32_t d)
{
    uint32_t r = 0;
    int i;

    switch (rop) {
    case 0x00:
        return 0;
    case 0xff:
        return UINT32_MAX;
    case 0xcc:
        return s;
    case 0xf0:
        return p;
    case 0x66:
        return s ^ d;
    case 0x5a:
        return p ^ d;
    case 0x88:
        return s & d;
    case 0xee:
        return s | d;
    }
    for (i = 0; i < 8; i++) {
        if (rop & BIT(i)) {
            r |= (i & 4 ? p : ~p) & (i & 2 ? s : ~s) & (i & 1 ? d : ~d);
        }
    }
    return r;
}

static uint32_t get_pixel(const ATI2DCtx *ctx, const uint8_t *p)
{
    unsigned int bypp = ctx->bpp / 8;
    uint32_t v = ldn_he_p(p, bypp);

    if (ctx->need_swap) {
        v = (bypp == 4 ? bswap32(v) : bypp == 2 ? bswap16(v) : v);
    }
    return v;
}

static void put_pixel(const ATI2DCtx *ctx, uint8_t *p, uint32_t v)
{
    unsigned int bypp = ctx->bpp / 8;

    if (ctx->need_swap) {
        v = (bypp == 4 ? bswap32(v) : bypp == 2 ? bswap16(v) : v);
    }
    stn_he_p(p, bypp, v);
}

static unsigned int brush_width(unsigned int type)
{
    return type == 4 || type == 5 || type == 12 ? 1 :
           type >= 6 && type <= 9 ? 32 : 8;
}

static unsigned int brush_height(unsigned int type)
{
    return type == 2 || type == 3 || type == 6 || type == 7 || type == 11 ?
           1 : type == 8 || type == 9 ? 32 : 8;
}

/*
 * The brush at destination pixel (x, y), false if it is transparent there.
 * BRUSH_Y_X is the destination pixel that brush pixel (0, 0) goes to. Mono
 * brushes have their rows in consecutive bits of BRUSH_DATA, colour brushes
 * their pixels packed in the destination's size.
 */
static bool get_pattern(const ATI2DCtx *ctx, int x, int y, uint32_t *p)
{
    unsigned int type = ctx->brush_type;
    unsigned int width = brush_width(type);
    unsigned int px = (unsigned int)(x - ctx->brush_x) & (width - 1);
    unsigned int py = (unsigned int)(y - ctx->brush_y) &
                      (brush_height(type) - 1);
    unsigned int pixel = py * width + px;

    if (type >= BRUSH_TYPE_SOLID) {
        *p = ctx->frgd_clr & ctx->pix_mask;
    } else if (type < 10) {
        unsigned int bit = py * width +
                           (ctx->lsb_first ? px : width - 1 - px);
        bool fg = ctx->brush_data[bit / 32] & BIT(bit % 32);

        if (!fg && (type & 1)) {
            return false;
        }
        *p = (fg ? ctx->frgd_clr : ctx->bkgd_clr) & ctx->pix_mask;
    } else if (ctx->bpp == 8) {
        *p = extract32(ctx->brush_data[pixel / 4], pixel % 4 * 8, 8);
    } else if (ctx->bpp == 16) {
        *p = extract32(ctx->brush_data[pixel / 2], pixel % 2 * 16, 16);
    } else {
        *p = ctx->brush_data[pixel];
    }
    return true;
}

/* the source comparator; it decides if the pixel is drawn */
static bool color_compare_src(const ATI2DCtx *ctx, uint32_t *src)
{
    uint32_t mask = ctx->clr_cmp_mask & ctx->pix_mask;
    bool equal = !((*src ^ ctx->clr_cmp_clr_src) & mask);

    /* EQUAL drops the pixels that match: a transparency key */
    switch (ctx->clr_cmp_cntl & CLR_CMP_FN_SRC_MASK) {
    case CLR_CMP_FALSE:
        return true;
    case CLR_CMP_EQUAL:
        return !equal;
    case CLR_CMP_NOT_EQUAL:
        return equal;
    case CLR_CMP_EQUAL_FLIP:
        if (equal) {
            *src ^= ctx->src_frgd_clr;
            return true;
        }
        return false;
    default:
        return false;
    }
}

static bool color_compare_dst(const ATI2DCtx *ctx, uint32_t dst)
{
    uint32_t mask = ctx->clr_cmp_mask & ctx->pix_mask;
    bool equal = !((dst ^ ctx->clr_cmp_clr_dst) & mask);

    switch ((ctx->clr_cmp_cntl & CLR_CMP_FN_DST_MASK) >>
            CLR_CMP_FN_DST_SHIFT) {
    case CLR_CMP_FALSE:
        return true;
    case CLR_CMP_EQUAL:
        return !equal;
    case CLR_CMP_NOT_EQUAL:
        return equal;
    default:
        return false;
    }
}

static bool color_compare(const ATI2DCtx *ctx, uint32_t *src, uint32_t dst)
{
    switch ((ctx->clr_cmp_cntl & CLR_CMP_ENABLE_MASK) >>
            CLR_CMP_ENABLE_SHIFT) {
    case CLR_CMP_ENABLE_DST:
        return color_compare_dst(ctx, dst);
    case CLR_CMP_ENABLE_SRC:
        return color_compare_src(ctx, src);
    case CLR_CMP_ENABLE_BOTH:
        return color_compare_src(ctx, src) && color_compare_dst(ctx, dst);
    default:
        return false;
    }
}

/* the source comparator needs a source even when the ROP does not */
static bool radeon_2d_uses_src(const ATI2DCtx *ctx)
{
    unsigned int enable = (ctx->clr_cmp_cntl & CLR_CMP_ENABLE_MASK) >>
                          CLR_CMP_ENABLE_SHIFT;

    return rop3_uses_src(ctx->rop3 >> 16) ||
           ((enable == CLR_CMP_ENABLE_SRC || enable == CLR_CMP_ENABLE_BOTH) &&
            (ctx->clr_cmp_cntl & CLR_CMP_FN_SRC_MASK));
}

/* Any ROP3, brush, colour compare and write mask, for one pixel */
static void rop_pixel_value(const ATI2DCtx *ctx, int x, int y, bool has_src,
                            uint32_t s)
{
    uint8_t rop = ctx->rop3 >> 16;
    uint8_t *dst = NULL;
    uint32_t p = 0, d, r;

    if (rop3_uses_pat(rop) && !get_pattern(ctx, x, y, &p)) {
        return;
    }
    if (ctx->general) {
        d = radeon_2d_px_read(ctx, &ctx->dsurf, x, y);
    } else {
        dst = ctx->dst_bits + y * ctx->dst_stride + x * (ctx->bpp / 8);
        d = get_pixel(ctx, dst);
    }
    if (!has_src) {
        s = 0;
    }
    if (ctx->color_compare && !color_compare(ctx, &s, d)) {
        return;
    }
    r = rop3(rop, p, s, d) & ctx->pix_mask;
    r = (r & ctx->write_mask) | (d & ~ctx->write_mask);
    if (ctx->general) {
        radeon_2d_px_write(ctx, &ctx->dsurf, x, y, r);
    } else {
        put_pixel(ctx, dst, r);
    }
}

static void rop_pixel(const ATI2DCtx *ctx, int x, int y, const uint8_t *src)
{
    rop_pixel_value(ctx, x, y, src != NULL, src ? get_pixel(ctx, src) : 0);
}

/*
 * One pixel at a time, in the order of DST_X_DIR and DST_Y_DIR: an
 * overlapping copy in the wrong direction repeats what it has just drawn,
 * as on the chip.
 */
static void rop_blt(const ATI2DCtx *ctx, const QemuRect *dst,
                    const QemuRect *src, bool use_src)
{
    unsigned int bypp = ctx->bpp / 8;
    bool src_general = use_src && !ctx->host_data_active &&
                       (!ctx->ssurf.vram || ctx->ssurf.tile ||
                        radeon_2d_xm_moves(bypp, ctx->ssurf.xm));
    int i, j, x, y;

    for (j = 0; j < dst->height; j++) {
        y = ctx->top_to_bottom ? j : dst->height - 1 - j;
        for (i = 0; i < dst->width; i++) {
            uint32_t sv = 0;

            x = ctx->left_to_right ? i : dst->width - 1 - i;
            if (use_src) {
                if (ctx->src_mask && !ctx->src_mask[src->x + x]) {
                    continue;
                }
                if (src_general) {
                    sv = radeon_2d_px_read(ctx, &ctx->ssurf, src->x + x,
                                           src->y + y);
                } else {
                    sv = get_pixel(ctx, ctx->src_bits +
                                   (src->y + y) * ctx->src_stride +
                                   (src->x + x) * bypp);
                }
            }
            rop_pixel_value(ctx, dst->x + x, dst->y + y, use_src, sv);
        }
    }
}

/* Clip the destination to the scissor and the source to the source one */
static bool radeon_2d_clip(const ATI2DCtx *ctx, QemuRect *vis_src,
                           QemuRect *vis_dst)
{
    int right, bottom;

    if (!qemu_rect_intersect(&ctx->dst, &ctx->scissor, vis_dst)) {
        return false;
    }
    /*
     * The src must be offset if clipping is applied to the dst.
     * This is so that when the source is blit to a dst clipped
     * on the top or left the src image is not shifted into the
     * clipped region but actually clipped.
     */
    vis_src->x = ctx->src.x + (vis_dst->x - ctx->dst.x);
    vis_src->y = ctx->src.y + (vis_dst->y - ctx->dst.y);
    vis_src->width = vis_dst->width;
    vis_src->height = vis_dst->height;
    /*
     * A blit that takes nothing from the source (a PATCOPY fill with the
     * source still set to a rectangle in memory) is not cut by where the
     * last source was: Windows 98 fills its desktop that way, with
     * SRC_X and SRC_Y left at (48, 28)
     */
    if (!ctx->src_clip || !radeon_2d_uses_src(ctx)) {
        return true;
    }
    /* SRC_SC_BOTTOM_RIGHT is exclusive too */
    right = MIN(vis_src->x + vis_src->width, ctx->src_clip_right);
    bottom = MIN(vis_src->y + vis_src->height, ctx->src_clip_bottom);
    if (right <= vis_src->x || bottom <= vis_src->y) {
        return false;
    }
    vis_src->width = vis_dst->width = right - vis_src->x;
    vis_src->height = vis_dst->height = bottom - vis_src->y;
    return true;
}

/* Is the rectangle at offset in VRAM? */
static bool radeon_2d_in_vram(const ATI2DCtx *ctx, uint32_t offset,
                              int stride, const QemuRect *r,
                              const char *what)
{
    uint64_t bypp = ctx->bpp / 8;

    if (r->x < 0 || r->y < 0 || r->x > 0x3fff || r->y > 0x3fff ||
        offset >= ctx->vga->vram_size ||
        offset + (uint64_t)(r->y + r->height - 1) * stride +
        (uint64_t)(r->x + r->width) * bypp > ctx->vga->vram_size) {
        qemu_log_mask(LOG_UNIMP, "blt outside vram not implemented: %s "
                      "offset 0x%x (%d,%d) %dx%d pitch %d\n", what, offset,
                      r->x, r->y, r->width, r->height, stride);
        return false;
    }
    return true;
}

/* A copy in VRAM, with the overlap of source and destination as the chip */
static void radeon_2d_copy(const ATI2DCtx *ctx, const QemuRect *vis_src,
                           const QemuRect *vis_dst, uint8_t use_pixman)
{
    unsigned int bypp = ctx->bpp / 8;
    size_t row_bytes = (size_t)vis_dst->width * bypp;
    uint64_t src_start = ctx->src_offset +
                         (uint64_t)vis_src->y * ctx->src_stride +
                         vis_src->x * bypp;
    uint64_t src_end = ctx->src_offset +
                       (uint64_t)(vis_src->y + vis_src->height - 1) *
                       ctx->src_stride + vis_src->x * bypp + row_bytes;
    uint64_t dst_start = ctx->dst_offset +
                         (uint64_t)vis_dst->y * ctx->dst_stride +
                         vis_dst->x * bypp;
    uint64_t dst_end = ctx->dst_offset +
                       (uint64_t)(vis_dst->y + vis_dst->height - 1) *
                       ctx->dst_stride + vis_dst->x * bypp + row_bytes;
    bool overlap = !ctx->host_data_active &&
                   src_start < dst_end && dst_start < src_end;
    unsigned int x, y;

#ifdef CONFIG_PIXMAN
    if ((use_pixman & BIT(1)) && !overlap &&
        pixman_blt((uint32_t *)ctx->src_bits, (uint32_t *)ctx->dst_bits,
                   ctx->src_stride / sizeof(uint32_t),
                   ctx->dst_stride / sizeof(uint32_t), ctx->bpp, ctx->bpp,
                   vis_src->x, vis_src->y, vis_dst->x, vis_dst->y,
                   vis_dst->width, vis_dst->height)) {
        return;
    }
#endif
    for (y = 0; y < vis_dst->height; y++) {
        unsigned int row = ctx->top_to_bottom ? y : vis_dst->height - 1 - y;
        uint8_t *d = ctx->dst_bits + (vis_dst->y + row) * ctx->dst_stride +
                     vis_dst->x * bypp;
        const uint8_t *s = ctx->src_bits +
                           (vis_src->y + row) * ctx->src_stride +
                           vis_src->x * bypp;

        /*
         * A row that overlaps itself is copied pixel by pixel in the
         * programmed direction unless that direction gives what memmove
         * does anyway.
         */
        if (!overlap || s + row_bytes <= d || d + row_bytes <= s ||
            (ctx->left_to_right ? d <= s : d >= s)) {
            memmove(d, s, row_bytes);
        } else if (ctx->left_to_right) {
            for (x = 0; x < vis_dst->width; x++) {
                memmove(d + x * bypp, s + x * bypp, bypp);
            }
        } else {
            for (x = vis_dst->width; x-- > 0;) {
                memmove(d + x * bypp, s + x * bypp, bypp);
            }
        }
    }
}

static bool radeon_2d_do_blt(ATI2DCtx *ctx, uint8_t use_pixman,
                             QemuRect *vis_dst)
{
    QemuRect vis_src;
    unsigned int x, y, i, bypp = ctx->bpp / 8;
    bool use_src;
    bool solid;

    if (!ctx->bpp) {
        qemu_log_mask(LOG_GUEST_ERROR, "Invalid bpp\n");
        return false;
    }
    if (!ctx->dst_stride) {
        qemu_log_mask(LOG_GUEST_ERROR, "Zero dest pitch\n");
        return false;
    }
    if (!radeon_2d_clip(ctx, &vis_src, vis_dst)) {
        /* Nothing is visible, completely clipped */
        return false;
    }
    DPRINTF("dst: (%d,%d) %dx%d -> vis_dst: (%d,%d) %dx%d\n",
            ctx->dst.x, ctx->dst.y, ctx->dst.width, ctx->dst.height,
            vis_dst->x, vis_dst->y, vis_dst->width, vis_dst->height);

    use_src = radeon_2d_uses_src(ctx);
    if (use_src && !ctx->src_stride) {
        qemu_log_mask(LOG_GUEST_ERROR, "Zero source pitch\n");
        return false;
    }
    if (use_src && !ctx->host_data_active &&
        (!ctx->ssurf.vram || ctx->ssurf.tile ||
         radeon_2d_xm_moves(bypp, ctx->ssurf.xm))) {
        ctx->general = true;
    }
    if (radeon_2d_xm_moves(bypp, ctx->dsurf.xm)) {
        ctx->general = true;
    }
    if (ctx->general) {
        /* tiled, or through the GART: every pixel finds its own address */
        if (!radeon_2d_check(ctx, &ctx->dsurf, vis_dst, ctx->src_mask,
                             vis_src.x, true) ||
            (use_src && !ctx->host_data_active &&
             !radeon_2d_check(ctx, &ctx->ssurf, &vis_src, NULL, 0, false))) {
            qemu_log_mask(LOG_GUEST_ERROR, "radeon_2d: blit to 0x%x from "
                          "0x%x is not all mapped\n", ctx->dsurf.base,
                          ctx->ssurf.base);
            return false;
        }
        rop_blt(ctx, vis_dst, &vis_src, use_src);
        return true;
    }
    if (!radeon_2d_in_vram(ctx, ctx->dst_offset, ctx->dst_stride, vis_dst,
                           "dst")) {
        return false;
    }
    if (use_src && !ctx->host_data_active &&
        !radeon_2d_in_vram(ctx, ctx->src_offset, ctx->src_stride,
                           &vis_src, "src")) {
        return false;
    }

    solid = ctx->brush_type >= BRUSH_TYPE_SOLID;
    if (ctx->write_mask != ctx->pix_mask || ctx->color_compare ||
        ctx->src_mask || (ctx->rop3 == ROP3_PATCOPY && !solid) ||
        (ctx->rop3 != ROP3_SRCCOPY && ctx->rop3 != ROP3_PATCOPY &&
         ctx->rop3 != ROP3_BLACKNESS && ctx->rop3 != ROP3_WHITENESS)) {
        rop_blt(ctx, vis_dst, &vis_src, use_src);
        return true;
    }

    switch (ctx->rop3) {
    case ROP3_SRCCOPY:
        radeon_2d_copy(ctx, &vis_src, vis_dst, use_pixman);
        break;
    case ROP3_PATCOPY:
    case ROP3_BLACKNESS:
    case ROP3_WHITENESS:
    {
        /* constant ROPs are all zero or all one bits, whatever the DAC */
        uint32_t filler = ctx->rop3 == ROP3_BLACKNESS ? 0 :
                          ctx->rop3 == ROP3_WHITENESS ? UINT32_MAX :
                          make_filler(ctx->bpp, ctx->frgd_clr & ctx->pix_mask);

        DPRINTF("pixman_fill(%p, %ld, %d, %d, %d, %d, %d, %x)\n",
                ctx->dst_bits, ctx->dst_stride / sizeof(uint32_t), ctx->bpp,
                vis_dst->x, vis_dst->y, vis_dst->width, vis_dst->height,
                filler);
        if (ctx->need_swap) {
            bswap32s(&filler);
        }
#ifdef CONFIG_PIXMAN
        if (!(use_pixman & BIT(0)) ||
            !pixman_fill((uint32_t *)ctx->dst_bits,
                         ctx->dst_stride / sizeof(uint32_t), ctx->bpp,
                         vis_dst->x, vis_dst->y, vis_dst->width,
                         vis_dst->height, filler))
#endif
        {
            /* fallback when pixman failed or we don't want to call it */
            for (y = 0; y < vis_dst->height; y++) {
                i = vis_dst->x * bypp + (vis_dst->y + y) * ctx->dst_stride;
                for (x = 0; x < vis_dst->width; x++, i += bypp) {
                    stn_he_p(&ctx->dst_bits[i], bypp, filler);
                }
            }
        }
        break;
    }
    default:
        g_assert_not_reached();
    }

    return true;
}

void radeon_2d_blt(RadeonState *s)
{
    ATI2DCtx ctx;
    QemuRect vis;
    uint32_t src_source = s->regs.dp_mix & DP_SRC_SOURCE;

    /* Finish any active HOST_DATA blits before starting a new blit */
    radeon_host_data_finish(s);

    if (src_source == DP_SRC_HOST || src_source == DP_SRC_HOST_BYTEALIGN) {
        trace_radeon_2d_host_blt((s->regs.dp_mix & GMC_ROP3_MASK) >> 16,
                              src_source >> 8,
                              (s->regs.dp_datatype & DP_SRC_DATATYPE) >> 16,
                              radeon_fb_offset(s, s->regs.dst_offset),
                              s->regs.dst_x, s->regs.dst_y,
                              s->regs.dst_width, s->regs.dst_height,
                              s->regs.dp_src_frgd_clr,
                              s->regs.dp_src_bkgd_clr);
        /* Begin a HOST_DATA blit, unless there is nothing to draw */
        s->host_data.active = s->regs.dst_width && s->regs.dst_height;
        s->host_data.src_source = src_source;
        s->host_data.col = 0;
        s->host_data.row = 0;
        return;
    }
    setup_2d_blt_ctx(s, &ctx);
    trace_radeon_2d_blt(ctx.rop3 >> 16, ctx.bpp, ctx.dst_offset, ctx.dst.x,
                     ctx.dst.y, ctx.dst.width, ctx.dst.height,
                     ctx.scissor.width, ctx.scissor.height);
    trace_radeon_2d_blt_src(src_source >> 8,
                         (s->regs.dp_datatype & DP_SRC_DATATYPE) >> 16,
                         ctx.src_offset, ctx.src.x,
                         ctx.src.y, ctx.src_stride,
                         radeon_vram_xm(s, ctx.src_offset),
                         radeon_vram_xm(s, ctx.dst_offset));
    if (radeon_2d_do_blt(&ctx, s->use_pixman, &vis)) {
        radeon_set_dirty(&ctx, &vis);
        radeon_cp_charge_2d(s, (uint64_t)vis.width * vis.height);
    }
    radeon_2d_complete(s);
}

/* One pixel of a line, if it is in the scissor and in VRAM */
static void radeon_2d_line_pixel(const ATI2DCtx *ctx, int x, int y,
                                 QemuRect *box)
{
    unsigned int bypp = ctx->bpp / 8;
    QemuRect r;

    qemu_rect_init(&r, x, y, 1, 1);
    if (x < ctx->scissor.x || x >= ctx->scissor.x + ctx->scissor.width ||
        y < ctx->scissor.y || y >= ctx->scissor.y + ctx->scissor.height ||
        x < 0 || y < 0) {
        return;
    }
    if (ctx->general) {
        if (!radeon_2d_check(ctx, &ctx->dsurf, &r, NULL, 0, true)) {
            return;
        }
    } else if (ctx->dst_offset >= ctx->vga->vram_size ||
               ctx->dst_offset + (uint64_t)y * ctx->dst_stride +
               (x + 1) * bypp > ctx->vga->vram_size) {
        return;
    }
    rop_pixel(ctx, x, y, NULL);
    if (!box->width) {
        *box = r;
    } else {
        int right = MAX(box->x + box->width, x + 1);
        int bottom = MAX(box->y + box->height, y + 1);

        box->x = MIN(box->x, x);
        box->y = MIN(box->y, y);
        box->width = right - box->x;
        box->height = bottom - box->y;
    }
}

static bool radeon_2d_line_setup(RadeonState *s, ATI2DCtx *ctx)
{
    radeon_host_data_finish(s);
    setup_2d_blt_ctx(s, ctx);
    if (!ctx->bpp || !ctx->dst_stride) {
        qemu_log_mask(LOG_UNIMP, "line: unsupported bpp %d or zero pitch\n",
                      ctx->bpp);
        return false;
    }
    /* lines have no source */
    ctx->clr_cmp_cntl &= ~CLR_CMP_FN_SRC_MASK;
    ctx->color_compare = radeon_color_compare_on(ctx->clr_cmp_cntl);
    return true;
}

/* Draw from DST_LINE_START to end, no last pixel unless DST_LAST_PEL */
void radeon_2d_line(RadeonState *s, uint32_t end)
{
    ATI2DCtx ctx;
    QemuRect box = { 0 };
    int x = (int16_t)s->regs.dst_line_start;
    int y = (int16_t)(s->regs.dst_line_start >> 16);
    int x1 = (int16_t)end, y1 = (int16_t)(end >> 16);
    int dx = abs(x1 - x), dy = abs(y1 - y);
    int sx = x < x1 ? 1 : -1, sy = y < y1 ? 1 : -1;
    int err = (dx > dy ? dx : -dy) / 2, e, n;

    /* a polyline continues from here */
    s->regs.dst_line_start = end;

    if (!radeon_2d_line_setup(s, &ctx)) {
        return;
    }
    n = MAX(dx, dy) + (s->regs.dp_cntl & DST_LAST_PEL ? 1 : 0);
    radeon_cp_charge_2d(s, n);
    while (n--) {
        radeon_2d_line_pixel(&ctx, x, y, &box);
        e = err;
        if (e > -dx) {
            err -= dy;
            x += sx;
        }
        if (e < dy) {
            err += dx;
            y += sy;
        }
    }
    radeon_set_dirty(&ctx, &box);
    radeon_2d_complete(s);
}

/*
 * A line of DST_BRES_LNTH pixels from DST_X, DST_Y with the Bresenham terms
 * in DST_BRES_ERR, _INC and _DEC and the octant in DP_CNTL. The registers
 * are left as they were.
 */
void radeon_2d_bresenham(RadeonState *s, uint32_t err, uint32_t inc,
                         uint32_t dec, unsigned int length)
{
    ATI2DCtx ctx;
    QemuRect box = { 0 };
    int x = s->regs.dst_x, y = s->regs.dst_y;
    int64_t error = (int32_t)err;
    int xdir = s->regs.dp_cntl & DST_X_LEFT_TO_RIGHT ? 1 : -1;
    int ydir = s->regs.dp_cntl & DST_Y_TOP_TO_BOTTOM ? 1 : -1;
    bool major_y = s->regs.dp_cntl & DST_Y_MAJOR;

    if (!radeon_2d_line_setup(s, &ctx)) {
        return;
    }
    radeon_cp_charge_2d(s, length);
    for (unsigned int i = 0; i < length; i++) {
        radeon_2d_line_pixel(&ctx, x, y, &box);
        error += (int32_t)inc;
        if (error >= 0) {
            error += (int32_t)dec;
            if (major_y) {
                x += xdir;
            } else {
                y += ydir;
            }
        }
        if (major_y) {
            y += ydir;
        } else {
            x += xdir;
        }
    }
    radeon_set_dirty(&ctx, &box);
    radeon_2d_complete(s);
}

/*
 * One dword of host data. The pixels of a blit come one after the other,
 * the rows of mono data too unless it is HOST_BYTEALIGN, which starts every
 * row on a byte. The source is that of the blit that started this, not of
 * later register writes, and the pixels stop at the end of the blit.
 */
static void radeon_host_data_word(RadeonState *s, uint32_t data)
{
    ATI2DCtx ctx, chunk;
    QemuRect vis;
    unsigned bypp, pix_count, row, col, idx;
    uint8_t pix_buf[32 * sizeof(uint32_t)];
    uint8_t fg_mask[32];
    uint32_t src_source = s->host_data.src_source;
    uint32_t src_datatype = s->regs.dp_datatype & DP_SRC_DATATYPE;

    if (src_source != DP_SRC_HOST &&
        src_source != DP_SRC_HOST_BYTEALIGN) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "host_data_blt: unsupported src_source %x\n", src_source);
        return;
    }
    if (src_datatype != SRC_MONO_FRGD_BKGD && src_datatype != SRC_MONO_FRGD &&
        src_datatype != SRC_COLOR) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "host_data_blt: undefined src_datatype %x\n",
                      src_datatype);
        return;
    }

    setup_2d_blt_ctx(s, &ctx);

    if (!ctx.bpp) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "host_data_blt: invalid bpp from datatype\n");
        return;
    }
    if (!ctx.dst.width || !ctx.dst.height) {
        s->host_data.active = false;
        return;
    }

    bypp = ctx.bpp / 8;
    if (src_datatype == SRC_COLOR) {
        pix_count = sizeof(uint32_t) / bypp;
        stl_he_p(pix_buf, data);
        /*
         * HOST_BIG_ENDIAN_EN, or a HOST_DATA swap in RBBM_GUICNTL: the
         * words hold the pixels as the engine sees them, which go to memory
         * kept in the order of its swap, as fills do. The HP-UX 11.31 X
         * server (XFree86 4.2 radeon) sets HOST_BIG_ENDIAN_EN; ATI's Mac
         * OS 9 driver the 16 bit RBBM_GUICNTL swap for the 16 bit textures
         * of games (AvP). With neither, the words go to a big endian frame
         * buffer as raw bytes: AIX has swapped them already.
         */
        if (ctx.need_swap &&
            ((s->regs.dp_datatype & DP_HOST_BIG_ENDIAN_EN) ||
             (s->regs.rbbm_guicntl & HOST_DATA_SWAP_MASK))) {
            if (bypp == 4) {
                stl_he_p(pix_buf, bswap32(ldl_he_p(pix_buf)));
            } else if (bypp == 2) {
                stw_he_p(pix_buf, bswap16(lduw_he_p(pix_buf)));
                stw_he_p(pix_buf + 2, bswap16(lduw_he_p(pix_buf + 2)));
            }
        }
    } else {
        /* Expand monochrome bits to color pixels */
        uint32_t byte_pix_order = s->regs.dp_datatype & DP_BYTE_PIX_ORDER;
        uint32_t fg = make_filler(ctx.bpp,
                                  s->regs.dp_src_frgd_clr & ctx.pix_mask);
        uint32_t bg = make_filler(ctx.bpp,
                                  s->regs.dp_src_bkgd_clr & ctx.pix_mask);
        /*
         * With HOST_BYTEALIGN the bits left in the byte that ends a
         * scanline are padding.
         */
        bool byte_align = src_source == DP_SRC_HOST_BYTEALIGN;
        unsigned c = s->host_data.col, r = s->host_data.row;

        if (ctx.need_swap) {
            bswap32s(&fg);
            bswap32s(&bg);
        }
        idx = 0;
        pix_count = 0;
        for (int byte = 0; byte < 4; byte++) {
            uint8_t byte_val = data >> (byte * 8);

            for (int i = 0; i < 8; i++) {
                bool is_fg = byte_val & BIT(byte_pix_order ? i : 7 - i);

                if (r >= ctx.dst.height) {
                    break;
                }
                stn_he_p(&pix_buf[idx], bypp, is_fg ? fg : bg);
                fg_mask[idx / bypp] = is_fg;
                idx += bypp;
                pix_count++;
                if (++c >= ctx.dst.width) {
                    c = 0;
                    r++;
                    if (byte_align) {
                        break;
                    }
                }
            }
        }
    }

    /* Copy and then modify blit ctx for use in a chunked blit */
    chunk = ctx;
    chunk.src_bits = pix_buf;
    if (src_datatype == SRC_MONO_FRGD) {
        /* the background is transparent */
        chunk.src_mask = fg_mask;
    }
    chunk.src.y = 0;
    chunk.src_stride = sizeof(pix_buf);
    chunk.src_clip = false;

    /* Blit one scanline chunk at a time */
    row = s->host_data.row;
    col = s->host_data.col;
    idx = 0;
    DPRINTF("blt %dpx @ row: %d, col: %d\n", pix_count, row, col);
    while (idx < pix_count && row < ctx.dst.height) {
        unsigned pix_in_scanline = MIN(pix_count - idx,
                                       ctx.dst.width - col);
        chunk.src.x = idx;
        /* Build a rect for this scanline chunk */
        chunk.dst.x = ctx.dst.x + col;
        chunk.dst.y = ctx.dst.y + (ctx.top_to_bottom ? row :
                                   ctx.dst.height - 1 - row);
        chunk.dst.width = pix_in_scanline;
        chunk.dst.height = 1;
        DPRINTF("blt %dpx span @ row: %d, col: %d to dst (%d,%d)\n",
                pix_in_scanline, row, col, chunk.dst.x, chunk.dst.y);
        if (radeon_2d_do_blt(&chunk, s->use_pixman, &vis)) {
            radeon_set_dirty(&chunk, &vis);
        }
        idx += pix_in_scanline;
        col += pix_in_scanline;
        if (col >= ctx.dst.width) {
            col = 0;
            row += 1;
        }
    }

    /* Track state of the overall blit for use by the next word */
    s->host_data.row = row;
    s->host_data.col = col;
    if (s->host_data.row >= ctx.dst.height) {
        s->host_data.active = false;
    }
}

/*
 * A HOST_DATA register write (after the RBBM_GUICNTL swap): the pixels in
 * it are drawn at once, so a blit ends with its last pixel even without
 * HOST_DATA_LAST, which ends it in any case.
 */
void radeon_host_data_write(RadeonState *s, uint32_t data, bool last)
{
    if (!s->host_data.active) {
        return;
    }
    radeon_host_data_word(s, data);
    if (last) {
        radeon_host_data_finish(s);
    }
    if (!s->host_data.active) {
        radeon_2d_complete(s);
    }
}

void radeon_host_data_finish(RadeonState *s)
{
    if (s->host_data.active) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "HOST_DATA blit ended before all data was written\n");
    }
    s->host_data.active = false;
}

/* a reset clears the registers of the 2D engine */
void radeon_2d_reset(RadeonState *s)
{
    RadeonRegs *r = &s->regs;

    memset(&r->dst_offset, 0,
           offsetof(RadeonRegs, rbbm_guicntl) -
           offsetof(RadeonRegs, dst_offset));
    /*
     * The engine starts left to right and top to bottom: ATI's Mac OS X
     * driver never writes DP_CNTL and blits with that.
     */
    r->dp_cntl = DST_X_LEFT_TO_RIGHT | DST_Y_TOP_TO_BOTTOM;
    /* colour compare looks at every bit until a driver says otherwise */
    r->clr_cmp_mask = UINT32_MAX;
}

/* the state of the 2D engine, a subsection of the device's */
const VMStateDescription vmstate_radeon_2d = {
    .name = "radeon/2d",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(regs.dst_offset, RadeonState),
        VMSTATE_UINT32(regs.dst_pitch, RadeonState),
        VMSTATE_UINT32(regs.dst_tile, RadeonState),
        VMSTATE_UINT32(regs.dst_width, RadeonState),
        VMSTATE_UINT32(regs.dst_height, RadeonState),
        VMSTATE_UINT32(regs.src_offset, RadeonState),
        VMSTATE_UINT32(regs.src_pitch, RadeonState),
        VMSTATE_UINT32(regs.src_tile, RadeonState),
        VMSTATE_UINT32(regs.src_x, RadeonState),
        VMSTATE_UINT32(regs.src_y, RadeonState),
        VMSTATE_UINT32(regs.dst_x, RadeonState),
        VMSTATE_UINT32(regs.dst_y, RadeonState),
        VMSTATE_UINT32(regs.dst_line_start, RadeonState),
        VMSTATE_UINT32(regs.dp_gui_master_cntl, RadeonState),
        VMSTATE_UINT32(regs.brush_y_x, RadeonState),
        VMSTATE_UINT32(regs.dp_brush_bkgd_clr, RadeonState),
        VMSTATE_UINT32(regs.dp_brush_frgd_clr, RadeonState),
        VMSTATE_UINT32_ARRAY(regs.brush_data, RadeonState, 64),
        VMSTATE_UINT32(regs.dp_src_frgd_clr, RadeonState),
        VMSTATE_UINT32(regs.dp_src_bkgd_clr, RadeonState),
        VMSTATE_UINT16(regs.sc_top, RadeonState),
        VMSTATE_UINT16(regs.sc_left, RadeonState),
        VMSTATE_UINT16(regs.sc_bottom, RadeonState),
        VMSTATE_UINT16(regs.sc_right, RadeonState),
        VMSTATE_UINT16(regs.src_sc_bottom, RadeonState),
        VMSTATE_UINT16(regs.src_sc_right, RadeonState),
        VMSTATE_UINT32(regs.dp_cntl, RadeonState),
        VMSTATE_UINT32(regs.dp_datatype, RadeonState),
        VMSTATE_UINT32(regs.dp_mix, RadeonState),
        VMSTATE_UINT32(regs.dp_write_mask, RadeonState),
        VMSTATE_UINT32(regs.clr_cmp_cntl, RadeonState),
        VMSTATE_UINT32(regs.clr_cmp_clr_src, RadeonState),
        VMSTATE_UINT32(regs.clr_cmp_clr_dst, RadeonState),
        VMSTATE_UINT32(regs.clr_cmp_mask, RadeonState),
        VMSTATE_UINT32(regs.default_offset, RadeonState),
        VMSTATE_UINT32(regs.default_pitch, RadeonState),
        VMSTATE_UINT16(regs.default_sc_bottom, RadeonState),
        VMSTATE_UINT16(regs.default_sc_right, RadeonState),
        VMSTATE_UINT32(regs.default_tile, RadeonState),
        VMSTATE_UINT32(regs.rbbm_guicntl, RadeonState),
        VMSTATE_BOOL(host_data.active, RadeonState),
        VMSTATE_UINT32(host_data.src_source, RadeonState),
        VMSTATE_UINT32(host_data.row, RadeonState),
        VMSTATE_UINT32(host_data.col, RadeonState),
        VMSTATE_END_OF_LIST()
    },
};
