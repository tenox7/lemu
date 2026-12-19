/*
 * QEMU ATI SVGA emulation
 *
 * Copyright (c) 2019 BALATON Zoltan
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * This work is licensed under the GNU GPL license version 2 or later.
 */

/*
 * Rage 128 Pro VGA, display, cursor, 2D and CCE emulation.
 * The Radeon R100 generation (RV100, Radeon 7500 and ES1000) is the radeon
 * device (radeon*.c), which ati-vga does not share code with.
 * Technical references are listed in docs/devel/gpu-emulation-provenance.rst.
 */

/*
 * The viewport and PLL programming follow Linux's radeon_legacy_crtc.c and
 * r100.c:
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
#include "ati_int.h"
#include "ati_regs.h"
#include "vga-access.h"
#include "hw/core/qdev-properties.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_regs.h"
#include "vga_regs.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "migration/vmstate.h"
#include "ui/console.h"
#include "trace.h"

#define ATI_DEBUG_HW_CURSOR 0

#define ATI_RAGE128_GEN_INT_STATUS_RESET       0x00080000U
#define ATI_CRTC_GEN_CNTL_RESET                0x04000000U
#define ATI_RAGE128_CRTC_EXT_CNTL_RESET        0x00200000U
#define ATI_RAGE128_DAC_CNTL_RESET             0xff00000aU
/* Fallback until valid PLL dividers and CRTC timings are programmed. */
#define ATI_CRTC_FRAME_NS                       (NANOSECONDS_PER_SECOND / 60)
#define ATI_CRTC_FRAME_MASK                     0x001fffffU
#define ATI_CRTC_LINE_MASK                      0x7ffU
/* The PLL reference clock of the Rage 128 BIOS tables */
#define ATI_RAGE128_REF_KHZ                     29500

#ifdef CONFIG_PIXMAN
#define DEFAULT_X_PIXMAN 3
#else
#define DEFAULT_X_PIXMAN 0
#endif

static const struct {
    const char *name;
    uint16_t dev_id;
} ati_model_aliases[] = {
    { "rage128p", PCI_DEVICE_ID_ATI_RAGE128_PF },
};

/*
 * The R100 generation (RV100, RV200 and ES1000) went to the radeon device.
 * Name them, so that a request for one says where it went.
 */
static bool ati_is_radeon_model(const char *model)
{
    return !strcmp(model, "rv100") || !strcmp(model, "rv200") ||
           !strcmp(model, "es1000");
}

static bool ati_is_radeon_device_id(uint16_t dev_id)
{
    return dev_id == 0x5159 || dev_id == 0x5157 || dev_id == 0x515e;
}

enum { VGA_MODE, EXT_MODE };

static void ati_vga_set_offset(VGACommonState *vga, uint32_t offs)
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

static bool ati_big_endian_fb(ATIVGAState *s)
{
    return s->regs.config_cntl & (APER_0_ENDIAN | APER_1_ENDIAN);
}

static bool ati_crtc_enabled(const ATIVGAState *s)
{
    return (s->regs.crtc_gen_cntl & (CRTC2_EXT_DISP_EN | CRTC2_EN)) ==
           (CRTC2_EXT_DISP_EN | CRTC2_EN);
}

static void ati_vga_switch_mode(ATIVGAState *s);

static void ati_crtc_commit_offset(ATIVGAState *s)
{
    bool pitch_changed;

    if (!(s->regs.crtc_offset & CRTC_OFFSET_GUI_TRIG_OFFSET) ||
        (s->regs.crtc_offset & CRTC_OFFSET_LOCK)) {
        return;
    }

    pitch_changed = s->crtc_pitch_active != s->regs.crtc_pitch;
    s->crtc_offset_active = s->regs.crtc_offset & CRTC_OFFSET_MASK;
    s->crtc_pitch_active = s->regs.crtc_pitch;
    s->crtc_tile_line_active = s->regs.crtc_offset_cntl & CRTC_TILE_LINE_MASK;
    s->regs.crtc_offset &= ~CRTC_OFFSET_GUI_TRIG_OFFSET;
    if (ati_crtc_enabled(s)) {
        if (pitch_changed) {
            ati_vga_switch_mode(s);
        } else {
            ati_vga_set_offset(&s->vga, s->crtc_offset_active);
        }
        qemu_console_hw_invalidate(s->vga.con);
    }
}

static void ati_vga_switch_mode(ATIVGAState *s)
{
    /* TODO: Render overlay/scaler planes; only primary scanout is exposed. */
    DPRINTF("%d -> %d\n",
            s->mode, !!(s->regs.crtc_gen_cntl & CRTC2_EXT_DISP_EN));
    if (s->regs.crtc_gen_cntl & CRTC2_EXT_DISP_EN) {
        /* Extended mode enabled */
        s->mode = EXT_MODE;
        if (s->regs.crtc_gen_cntl & CRTC2_EN) {
            /* CRT controller enabled, use CRTC values */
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
            s->vga.big_endian_fb = ati_big_endian_fb(s);
            /* reset VBE regs then set up mode */
            s->vga.vbe_regs[VBE_DISPI_INDEX_XRES] = h;
            s->vga.vbe_regs[VBE_DISPI_INDEX_YRES] = v;
            s->vga.vbe_regs[VBE_DISPI_INDEX_BPP] = bpp;
            /* Enable the common scanout without changing legacy VGA regs. */
            vbe_ioport_write_index(&s->vga, 0, VBE_DISPI_INDEX_ENABLE);
            vbe_ioport_write_data(&s->vga, 0, VBE_DISPI_ENABLED |
                VBE_DISPI_LFB_ENABLED | VBE_DISPI_NOCLEARMEM |
                (s->regs.dac_cntl & DAC_8BIT_EN ? VBE_DISPI_8BIT_DAC : 0));
            /* now set offset and stride because enable resets these */
            if (stride) {
                vbe_ioport_write_index(&s->vga, 0, VBE_DISPI_INDEX_VIRT_WIDTH);
                vbe_ioport_write_data(&s->vga, 0, stride);
            }
            ati_vga_set_offset(&s->vga, offs);
        }
    } else {
        /* VGA mode enabled */
        s->mode = VGA_MODE;
        vbe_ioport_write_index(&s->vga, 0, VBE_DISPI_INDEX_ENABLE);
        vbe_ioport_write_data(&s->vga, 0, VBE_DISPI_DISABLED);
    }
}

#define ATI_CURSOR_DIMENSION 64
#define ATI_MONO_CURSOR_STRIDE 16

typedef struct ATICursorParams {
    uint32_t offset;
    uint16_t stride;
    uint8_t x_offset;
    uint8_t width;
    uint8_t height;
    int x;
    int y;
    bool enabled;
} ATICursorParams;

static void ati_cursor_commit(ATIVGAState *s)
{
    s->cursor_active.offset = s->regs.cur_offset & 0x07fffff0;
    s->cursor_active.hv_pos = s->regs.cur_hv_pos;
    s->cursor_active.hv_offs = s->regs.cur_hv_offs;
}

/*
 * The Rage 128 cursor is a 64x64 mono cursor of two bit planes.
 *
 * At the left and top edges of the screen the guest puts the cursor at 0
 * and writes the hidden part to CUR_HORZ_VERT_OFF. The hardware skips that
 * many pixels at the start of each line. For the hidden lines the guest
 * moves CUR_OFFSET down itself (Linux and X.org both do), so the
 * hardware only shows 64 minus that many lines.
 */
static bool ati_cursor_get_params(ATIVGAState *s, ATICursorParams *params)
{
    const ATICursorState *cursor = &s->cursor_active;
    uint32_t x_offset = extract32(cursor->hv_offs, 16, 6);
    uint32_t y_offset = extract32(cursor->hv_offs, 0, 6);
    uint64_t bytes;

    memset(params, 0, sizeof(*params));
    params->stride = ATI_MONO_CURSOR_STRIDE;
    params->offset = cursor->offset;
    params->x_offset = x_offset;
    params->width = ATI_CURSOR_DIMENSION - x_offset;
    params->height = ATI_CURSOR_DIMENSION - y_offset;
    params->x = extract32(cursor->hv_pos, 16, 14);
    params->y = extract32(cursor->hv_pos, 0, 12);
    params->enabled = ati_crtc_enabled(s) &&
                      (s->vga.vbe_regs[VBE_DISPI_INDEX_ENABLE] &
                       VBE_DISPI_ENABLED) &&
                      (s->regs.crtc_gen_cntl & CRTC2_CUR_EN);

    bytes = (uint64_t)params->height * params->stride;
    return params->offset <= s->vga.vram_size &&
           bytes <= s->vga.vram_size - params->offset;
}

/*
 * The cursor engine reads the frame buffer as the card stores it. When the
 * aperture swaps bytes, LEMU keeps the frame buffer in the guest's byte
 * order (big_endian_fb), so a read by the card swaps them back: byte n as
 * the card sees it is byte n ^ 3 here (32 bpp swap) or n ^ 1 (16 bpp swap).
 *
 * The cursor image comes through aperture 0, so its swap counts: Mac OS
 * X, which puts the frame buffer in the swapped aperture 1, writes the
 * cursor through aperture 0 unswapped.
 */
static unsigned ati_fb_swap_xor(ATIVGAState *s)
{
    if (!s->vga.big_endian_fb) {
        return 0;
    }
    switch (s->regs.config_cntl & APER_0_ENDIAN) {
    case 1:
        return 1;
    case 2:
        return 3;
    default:
        return 0;
    }
}

/* One line of a mono cursor plane: 64 pixels, the leftmost in the top bit */
static uint64_t ati_cursor_bits(ATIVGAState *s, uint32_t off)
{
    unsigned x = ati_fb_swap_xor(s);
    uint64_t v = 0;

    for (int i = 0; i < 8; i++) {
        v = v << 8 | s->vga.vram_ptr[(off + i) ^ x];
    }
    return v;
}

/*
 * Used by host side hardware cursor. Each new image goes into a new
 * QEMUCursor: a display (cocoa) may still draw from the old one. An
 * unchanged image is not sent again, as the guest may rewrite CUR_OFFSET
 * at every move.
 */
static bool ati_cursor_define(ATIVGAState *s, const ATICursorParams *params)
{
    uint8_t and_mask[ATI_CURSOR_DIMENSION *
                     DIV_ROUND_UP(ATI_CURSOR_DIMENSION, 8)] = { 0 };
    uint8_t xor_mask[ATI_CURSOR_DIMENSION *
                     DIV_ROUND_UP(ATI_CURSOR_DIMENSION, 8)] = { 0 };
    unsigned int bpl = DIV_ROUND_UP(params->width, 8);
    QEMUCursor *c;
    unsigned int x;
    unsigned int y;

    if (!ati_cce_consume_work(s, params->width * params->height, false)) {
        return false;
    }
    c = cursor_alloc(params->width, params->height);
    if (!c) {
        return false;
    }
    c->hot_x = 0;
    c->hot_y = 0;

    for (y = 0; y < params->height; y++) {
        uint32_t row = params->offset + y * params->stride;
        uint64_t abits = ati_cursor_bits(s, row);
        uint64_t xbits = ati_cursor_bits(s, row + 8);

        for (x = 0; x < params->width; x++) {
            uint64_t bit = BIT_ULL(63 - params->x_offset - x);
            uint8_t out_bit = 0x80U >> (x & 7);
            size_t out = y * bpl + x / 8;

            if (abits & bit) {
                and_mask[out] |= out_bit;
            }
            if (xbits & bit) {
                xor_mask[out] |= out_bit;
            }
        }
    }
    cursor_set_mono(c, s->regs.cur_color1, s->regs.cur_color0,
                    xor_mask, 1, and_mask);
    if (s->cursor && s->cursor->width == c->width &&
        s->cursor->height == c->height &&
        !memcmp(c->data, s->cursor->data,
                c->width * c->height * sizeof(uint32_t))) {
        cursor_unref(c);
        return true;
    }
    cursor_unref(s->cursor);
    s->cursor = c;
    qemu_console_set_cursor(s->vga.con, s->cursor);
    return true;
}

static void ati_cursor_hide_host(ATIVGAState *s)
{
    QEMUCursor *hidden = cursor_builtin_hidden();

    qemu_console_set_cursor(s->vga.con, hidden);
    cursor_unref(hidden);
    /* the next image must be sent again, even if it is the same */
    cursor_unref(s->cursor);
    s->cursor = NULL;
}

static void ati_cursor_update_host_dirty(ATIVGAState *s, bool redefine,
                                          bool check_image)
{
    ATICursorParams params;
    const uint8_t *source;
    uint32_t image_size;
    bool shape_changed;

    if (s->cursor_guest_mode) {
        return;
    }
    if (!ati_cursor_get_params(s, &params) || !params.enabled) {
        s->cursor_image_valid = false;
        if (s->cursor_host_visible) {
            ati_cursor_hide_host(s);
            qemu_console_set_mouse(s->vga.con, 0, 0, false);
            s->cursor_host_visible = false;
        }
        return;
    }

    image_size = params.height * params.stride;
    source = s->vga.vram_ptr + params.offset;
    shape_changed = redefine || !s->cursor_image_valid ||
                    s->cursor_image_offset != params.offset ||
                    s->cursor_image_size != image_size ||
                    s->cursor_image_stride != params.stride ||
                    s->cursor_image_x_offset != params.x_offset ||
                    s->cursor_image_width != params.width ||
                    s->cursor_image_height != params.height ||
                    (check_image &&
                     memcmp(s->cursor_image, source, image_size));
    if (shape_changed) {
        if (!ati_cursor_define(s, &params)) {
            s->cursor_image_valid = false;
            if (s->cursor_host_visible) {
                ati_cursor_hide_host(s);
                qemu_console_set_mouse(s->vga.con, 0, 0, false);
                s->cursor_host_visible = false;
            }
            return;
        }
        memcpy(s->cursor_image, source, image_size);
        s->cursor_image_offset = params.offset;
        s->cursor_image_size = image_size;
        s->cursor_image_stride = params.stride;
        s->cursor_image_x_offset = params.x_offset;
        s->cursor_image_width = params.width;
        s->cursor_image_height = params.height;
        s->cursor_image_valid = true;
    }
    if (!s->cursor_host_visible || s->cursor_host_x != params.x ||
        s->cursor_host_y != params.y) {
        qemu_console_set_mouse(s->vga.con, params.x, params.y, true);
        s->cursor_host_visible = true;
        s->cursor_host_x = params.x;
        s->cursor_host_y = params.y;
    }
}

static void ati_cursor_update_host(ATIVGAState *s, bool redefine)
{
    ati_cursor_update_host_dirty(s, redefine, true);
}

static void ati_cursor_update_guest_mode(ATIVGAState *s)
{
    ATICursorParams params;
    bool enabled = ati_cursor_get_params(s, &params) && params.enabled;

    if (s->vga.force_shadow != enabled) {
        s->vga.force_shadow = enabled;
        s->vga.graphic_mode = -1;
        qemu_console_hw_invalidate(s->vga.con);
    }
}

static void ati_cursor_changed(ATIVGAState *s, bool redefine)
{
    if (s->cursor_guest_mode) {
        if (redefine) {
            s->cursor_image_valid = false;
        }
        ati_cursor_update_guest_mode(s);
    } else {
        ati_cursor_update_host(s, redefine);
    }
}

static void ati_cursor_invalidate_range(VGACommonState *vga, int y,
                                        unsigned int height)
{
    int first = MAX(y, 0);
    int last = MIN(y + (int)height, VGA_MAX_HEIGHT);

    if (first < last) {
        vga_invalidate_scanlines(vga, first, last);
    }
}

static void ati_cursor_invalidate(VGACommonState *vga)
{
    ATIVGAState *s = container_of(vga, ATIVGAState, vga);
    ATICursorParams params;
    const uint8_t *source = NULL;
    uint32_t image_size = 0;
    bool changed;
    bool valid;
    uint8_t width;
    uint8_t height;

    valid = ati_cursor_get_params(s, &params) && params.enabled;
    width = valid ? params.width : 0;
    height = valid ? params.height : 0;
    changed = s->cursor_width != width || s->cursor_height != height ||
              s->cursor_x_offset != (valid ? params.x_offset : 0) ||
              vga->hw_cursor_x != (valid ? params.x : 0) ||
              vga->hw_cursor_y != (valid ? params.y : 0) ||
              s->cursor_offset != (valid ? params.offset : 0);
    if (valid) {
        image_size = params.height * params.stride;
        source = vga->vram_ptr + params.offset;
        changed |= !s->cursor_image_valid ||
                   s->cursor_image_offset != params.offset ||
                   s->cursor_image_size != image_size ||
                   s->cursor_image_stride != params.stride ||
                   s->cursor_image_x_offset != params.x_offset ||
                   s->cursor_image_width != params.width ||
                   s->cursor_image_height != params.height ||
                   memcmp(s->cursor_image, source, image_size);
    } else {
        changed |= s->cursor_image_valid;
    }
    if (!changed) {
        return;
    }

    ati_cursor_invalidate_range(vga, vga->hw_cursor_y,
                                s->cursor_height);
    vga->hw_cursor_x = valid ? params.x : 0;
    vga->hw_cursor_y = valid ? params.y : 0;
    s->cursor_offset = valid ? params.offset : 0;
    s->cursor_width = width;
    s->cursor_height = height;
    s->cursor_x_offset = valid ? params.x_offset : 0;
    if (valid) {
        memcpy(s->cursor_image, source, image_size);
        s->cursor_image_offset = params.offset;
        s->cursor_image_size = image_size;
        s->cursor_image_stride = params.stride;
        s->cursor_image_x_offset = params.x_offset;
        s->cursor_image_width = params.width;
        s->cursor_image_height = params.height;
        s->cursor_image_valid = true;
        ati_cursor_invalidate_range(vga, vga->hw_cursor_y,
                                    s->cursor_height);
    } else {
        s->cursor_image_valid = false;
    }
}

static void ati_cursor_draw_line(VGACommonState *vga, uint8_t *d, int scr_y)
{
    ATIVGAState *s = container_of(vga, ATIVGAState, vga);
    uint32_t *dp = (uint32_t *)d;
    uint32_t stride = ATI_MONO_CURSOR_STRIDE;
    uint32_t srcoff;
    uint64_t abits;
    uint64_t xbits;
    int first_x;
    int last_x;
    int screen_x;

    if (!s->cursor_width || !s->cursor_height ||
        scr_y < vga->hw_cursor_y ||
        scr_y >= vga->hw_cursor_y + s->cursor_height ||
        scr_y > s->regs.crtc_v_total_disp >> 16) {
        return;
    }
    srcoff = s->cursor_offset +
             (scr_y - vga->hw_cursor_y) * stride;
    first_x = MAX(vga->hw_cursor_x, 0);
    last_x = MIN(vga->hw_cursor_x + s->cursor_width,
                 vga->last_scr_width);
    if (first_x >= last_x || srcoff > s->vga.vram_size - stride) {
        return;
    }

    abits = ati_cursor_bits(s, srcoff);
    xbits = ati_cursor_bits(s, srcoff + 8);
    for (screen_x = first_x; screen_x < last_x; screen_x++) {
        unsigned int source_x = s->cursor_x_offset +
                                screen_x - vga->hw_cursor_x;
        uint64_t mask = BIT_ULL(63 - source_x);
        uint32_t color;

        if (abits & mask) {
            if (xbits & mask) {
                color = dp[screen_x] ^ 0xffffffff;
            } else {
                continue;
            }
        } else {
            color = (xbits & mask ? s->regs.cur_color1 :
                                    s->regs.cur_color0) |
                    0xff000000;
        }
        dp[screen_x] = color;
    }
}

/* Where the cursor image is, as the card shows it (for the MCP pointer) */
static bool ati_cursor_state(void *opaque, QemuCursorState *cs)
{
    ATIVGAState *s = opaque;
    const ATICursorState *cursor = &s->cursor_active;
    uint32_t len = ATI_CURSOR_DIMENSION * ATI_MONO_CURSOR_STRIDE;

    cs->visible = s->regs.crtc_gen_cntl & CRTC2_CUR_EN;
    /* less the part hidden beyond the left and top edges */
    cs->x = (int)extract32(cursor->hv_pos, 16, 14) -
            (int)extract32(cursor->hv_offs, 16, 6);
    cs->y = (int)extract32(cursor->hv_pos, 0, 12) -
            (int)extract32(cursor->hv_offs, 0, 6);
    cs->w = ATI_CURSOR_DIMENSION;
    cs->h = ATI_CURSOR_DIMENSION;
    if (cursor->offset + len <= s->vga.vram_size) {
        cs->shape = qemu_cursor_shape(0, s->vga.vram_ptr + cursor->offset,
                                      len);
    }
    return true;
}

static void ati_graphic_invalidate(void *opaque)
{
    ATIVGAState *s = opaque;

    s->vga.hw_ops->invalidate(&s->vga);
}

/* Rage 128 tiled scanout is not emulated: the screen shows black. */
static uint64_t ati_scanout_map(VGACommonState *vga, uint32_t address,
                                uint32_t *length)
{
    return UINT64_MAX;
}

static bool ati_graphic_update(void *opaque)
{
    ATIVGAState *s = opaque;
    bool complete;

    s->vga.scanout_map = (s->regs.crtc_offset_cntl & CRTC_TILE_EN) &&
                          s->mode && s->vga.get_bpp(&s->vga) >= 8 ?
                         ati_scanout_map : NULL;
    if (s->cursor_guest_mode) {
        ati_cursor_update_guest_mode(s);
    }
    s->vga.cursor_dirty_size = !s->cursor_guest_mode && s->cursor_image_valid ?
                              s->cursor_image_size : 0;
    s->vga.cursor_dirty_offset = s->cursor_image_offset;
    s->vga.cursor_dirty_valid = false;
    complete = s->vga.hw_ops->gfx_update(&s->vga);
    s->vga.scanout_map = NULL;
    ati_cursor_update_host_dirty(s, false, !s->vga.cursor_dirty_valid ||
                                           s->vga.cursor_image_dirty);
    return complete;
}

static void ati_graphic_text_update(void *opaque, uint32_t *text)
{
    ATIVGAState *s = opaque;

    s->vga.hw_ops->text_update(&s->vga, text);
}

static const GraphicHwOps ati_graphic_ops = {
    .invalidate = ati_graphic_invalidate,
    .gfx_update = ati_graphic_update,
    .text_update = ati_graphic_text_update,
    .cursor_state = ati_cursor_state,
};

static uint64_t ati_i2c(bitbang_i2c_interface *i2c, uint64_t data, int base)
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

static void ati_vga_update_irq(ATIVGAState *s)
{
    pci_set_irq(&s->dev, !!(s->regs.gen_int_status & s->regs.gen_int_cntl));
}

void ati_2d_complete(ATIVGAState *s)
{
    s->regs.gen_int_status |= BIT(19); /* GUI_IDLE_INT */
    ati_vga_update_irq(s);
}

static void ati_pll_commit(ATIVGAState *s)
{
    for (unsigned int i = 0; i < 5; i++) {
        s->regs.pll[PPLL_REF_DIV + i] &= ~PPLL_ATOMIC_UPDATE_R;
        s->regs.pll_active[i] = s->regs.pll[PPLL_REF_DIV + i];
    }
    s->regs.pll_pending = false;
}

static uint64_t ati_crtc_frame_ns(const ATIVGAState *s)
{
    static const unsigned int postdiv[] = { 1, 2, 4, 8, 3, 16, 6, 12 };
    uint32_t div = s->regs.pll_active[1 +
                   extract32(s->regs.clock_cntl_index, 8, 2)];
    unsigned int ref = s->regs.pll_active[0] & PPLL_REF_DIV_MASK;
    unsigned int fb = div & PPLL_FB3_DIV_MASK;
    unsigned int post = postdiv[extract32(div, 16, 3)];
    uint64_t pixels, period;

    if (!ref || !fb || post == 16 ||
        (s->regs.pll[PPLL_CNTL] & PPLL_RESET)) {
        return ATI_CRTC_FRAME_NS;
    }
    pixels = ((s->regs.crtc_h_total_disp & 0x3ff) + 1) * 8ULL *
             ((s->regs.crtc_v_total_disp & 0xfff) + 1);
    /*
     * Reference clocks match the legacy BIOS PLL tables. Use kHz to keep
     * muldiv64's divisor within 32 bits while converting the period to ns.
     */
    period = muldiv64(pixels * ref * post, 1000000,
                      ATI_RAGE128_REF_KHZ * fb);
    return period >= 1000000 && period <= NANOSECONDS_PER_SECOND ?
           period : ATI_CRTC_FRAME_NS;
}

static uint32_t ati_crtc_line_mask(const ATIVGAState *s)
{
    return ATI_CRTC_LINE_MASK;
}

static uint32_t ati_crtc_vtotal(const ATIVGAState *s)
{
    return (s->regs.crtc_v_total_disp & ati_crtc_line_mask(s)) + 1;
}

static bool ati_crtc_vblank_line(const ATIVGAState *s, uint32_t *line)
{
    uint32_t value = ((s->regs.crtc_v_total_disp >> 16) &
                      ati_crtc_line_mask(s)) + 1;

    if (value >= ati_crtc_vtotal(s)) {
        return false;
    }
    *line = value;
    return true;
}

static bool ati_crtc_vsync_line(const ATIVGAState *s, uint32_t *line)
{
    uint32_t value = (s->regs.crtc_v_sync_strt_wid &
                      ati_crtc_line_mask(s)) + 1;

    if (value >= ati_crtc_vtotal(s)) {
        return false;
    }
    *line = value;
    return true;
}

static uint32_t ati_crtc_current_line(const ATIVGAState *s)
{
    int64_t now, elapsed;

    if (!ati_crtc_enabled(s)) {
        return 0;
    }
    now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    elapsed = now - s->crtc_frame_start_ns;
    if (elapsed <= 0) {
        return 0;
    }
    return muldiv64(elapsed % ati_crtc_frame_ns(s),
                    ati_crtc_vtotal(s), ati_crtc_frame_ns(s));
}

static uint32_t ati_crtc_next_event_line(const ATIVGAState *s,
                                         uint32_t current)
{
    uint32_t next = ati_crtc_vtotal(s);
    uint32_t line;

    if (ati_crtc_vblank_line(s, &line) && line > current) {
        next = MIN(next, line);
    }
    if (ati_crtc_vsync_line(s, &line) && line > current) {
        next = MIN(next, line);
    }
    line = s->crtc_vline & ati_crtc_line_mask(s);
    if (line < ati_crtc_vtotal(s) && line > current) {
        next = MIN(next, line);
    }
    return next;
}

static void ati_crtc_schedule_from_line(ATIVGAState *s, uint32_t current)
{
    uint32_t total = ati_crtc_vtotal(s);

    s->crtc_event_line = ati_crtc_next_event_line(s, current);
    timer_mod(&s->vblank_timer,
              s->crtc_frame_start_ns +
              DIV_ROUND_UP((uint64_t)ati_crtc_frame_ns(s) *
                           s->crtc_event_line, total));
}

static void ati_crtc_start(ATIVGAState *s)
{
    timer_del(&s->vblank_timer);
    if (!ati_crtc_enabled(s)) {
        return;
    }
    s->crtc_frame_start_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    if (!(s->crtc_vline & ati_crtc_line_mask(s))) {
        s->regs.gen_int_status |= CRTC_VLINE_INT;
    }
    ati_crtc_schedule_from_line(s, 0);
    ati_vga_update_irq(s);
}

static void ati_crtc_reschedule(ATIVGAState *s)
{
    uint32_t line;

    if (!ati_crtc_enabled(s)) {
        timer_del(&s->vblank_timer);
        return;
    }
    line = ati_crtc_current_line(s);
    timer_del(&s->vblank_timer);
    ati_crtc_schedule_from_line(s, line);
}

static uint32_t ati_crtc_status(const ATIVGAState *s)
{
    uint32_t status = s->crtc_vblank_save ? CRTC_VBLANK_SAVE : 0;
    uint32_t line = ati_crtc_current_line(s);
    uint32_t vblank;

    if (ati_crtc_enabled(s)) {
        if (ati_crtc_vblank_line(s, &vblank) && line >= vblank) {
            status |= CRTC_VBLANK_CUR;
        }
        if (line & 1) {
            status |= CRTC_VLINE_SYNC;
        }
    }
    if (s->crtc_frame & 1) {
        status |= CRTC_FRAME;
    }
    if (s->crtc_fix_vsync_timing) {
        status |= CRTC_FIX_VSYNC_TIMING;
    }
    return status;
}

static void ati_crtc_event(void *opaque)
{
    ATIVGAState *s = opaque;
    uint32_t line = s->crtc_event_line;
    uint32_t event_line;

    if (!ati_crtc_enabled(s)) {
        return;
    }
    if (line == ati_crtc_vtotal(s)) {
        s->crtc_frame_start_ns += ati_crtc_frame_ns(s);
        if (!(s->crtc_vline & ati_crtc_line_mask(s))) {
            s->regs.gen_int_status |= CRTC_VLINE_INT;
        }
        ati_crtc_schedule_from_line(s, 0);
        ati_vga_update_irq(s);
        return;
    }

    if (ati_crtc_vblank_line(s, &event_line) && line == event_line) {
        ati_crtc_commit_offset(s);
        s->crtc_vblank_save = true;
        s->regs.gen_int_status |= CRTC_VBLANK_INT;
    }
    if ((s->crtc_vline & ati_crtc_line_mask(s)) == line) {
        s->regs.gen_int_status |= CRTC_VLINE_INT;
    }
    if (ati_crtc_vsync_line(s, &event_line) && line == event_line) {
        s->crtc_frame = (s->crtc_frame + 1) & ATI_CRTC_FRAME_MASK;
        s->regs.gen_int_status |= CRTC_VSYNC_INT;
    }
    ati_crtc_schedule_from_line(s, line);
    ati_vga_update_irq(s);
}

static inline uint32_t ati_reg_read_offs(uint32_t reg, int offs,
                                         unsigned int size)
{
    if (offs == 0 && size == 4) {
        return reg;
    } else {
        return extract32(reg, offs * BITS_PER_BYTE, size * BITS_PER_BYTE);
    }
}

static inline void ati_reg_write_offs(uint32_t *reg, int offs,
                                      uint64_t data, unsigned int size)
{
    if (offs == 0 && size == 4) {
        *reg = data;
    } else {
        *reg = deposit32(*reg, offs * BITS_PER_BYTE, size * BITS_PER_BYTE,
                         data);
    }
}

static uint32_t ati_pll_read(ATIVGAState *s, hwaddr addr,
                             unsigned int size)
{
    unsigned int index = s->regs.clock_cntl_index & PLL_INDEX_MASK;

    return ati_reg_read_offs(s->regs.pll[index], addr - CLOCK_CNTL_DATA,
                             size);
}

static void ati_pll_write(ATIVGAState *s, hwaddr addr, uint64_t data,
                          unsigned int size)
{
    unsigned int index = s->regs.clock_cntl_index & PLL_INDEX_MASK;

    /*
     * Writes are taken without PLL_WR_EN too: the HP-UX X server writes
     * the data when the index is already right, and may not have set
     * PLL_WR_EN.
     */
    ati_reg_write_offs(&s->regs.pll[index], addr - CLOCK_CNTL_DATA,
                       data, size);
    if (index >= PPLL_REF_DIV && index <= PPLL_DIV_3) {
        bool atomic = s->regs.pll[PPLL_CNTL] &
                      (PPLL_ATOMIC_UPDATE_EN | PPLL_VGA_ATOMIC_UPDATE_EN);
        bool request = ((data << ((addr - CLOCK_CNTL_DATA) * 8)) &
                        PPLL_ATOMIC_UPDATE_W) != 0;

        s->regs.pll[index] &= ~PPLL_ATOMIC_UPDATE_R;
        /* Complete updates synchronously; PLL settling is not modeled. */
        if (!atomic || request) {
            ati_pll_commit(s);
            ati_crtc_start(s);
        }
    } else if (index == P2PLL_REF_DIV) {
        /* the second PLL takes the new dividers at once */
        s->regs.pll[index] &= ~PPLL_ATOMIC_UPDATE_R;
    } else if (index == PPLL_CNTL &&
               !(s->regs.pll[index] &
                 (PPLL_ATOMIC_UPDATE_EN | PPLL_VGA_ATOMIC_UPDATE_EN))) {
        ati_pll_commit(s);
        ati_crtc_start(s);
    }
}

static uint32_t ati_mm_aper_offset(const ATIVGAState *s, hwaddr addr)
{
    uint32_t offset = (s->regs.mm_index & ~BIT(31)) + addr - MM_DATA;

    /* MM_APER (bit 31) selects Linear Aperture 0; physical VRAM aliases. */
    return offset & (s->vga.vram_size - 1);
}

static uint32_t ati_dp_cntl_directions(const ATIVGAState *s)
{
    return (s->regs.dp_cntl & DST_X_LEFT_TO_RIGHT ?
            DST_X_DIR_LEFT_TO_RIGHT : 0) |
           (s->regs.dp_cntl & DST_Y_TOP_TO_BOTTOM ?
            DST_Y_DIR_TOP_TO_BOTTOM : 0) |
           (s->regs.dp_cntl & DST_Y_MAJOR);
}

static uint64_t ati_reg_read(void *opaque, hwaddr addr, unsigned int size)
{
    ATIVGAState *s = opaque;
    uint32_t val = 0;
    uint64_t engine_val;

    if (ati_2d_reg_read(s, addr, &engine_val, size) ||
        ati_cce_read(s, addr, &engine_val, size)) {
        trace_ati_mm_read(size, addr, ati_reg_name(addr & ~3ULL), engine_val);
        return engine_val;
    }

    switch (addr) {
    case MM_INDEX:
        val = s->regs.mm_index;
        break;
    case MM_DATA ... MM_DATA + 3:
        /* indexed access to regs or memory */
        if (s->regs.mm_index & BIT(31)) {
            uint32_t idx = ati_mm_aper_offset(s, addr);

            val = ldn_le_p(s->vga.vram_ptr + idx, size);
        } else if (s->regs.mm_index > MM_DATA + 3) {
            val = ati_reg_read(s, s->regs.mm_index + addr - MM_DATA, size);
        } else {
            qemu_log_mask(LOG_GUEST_ERROR,
                "ati_mm_read: mm_index too small: %u\n", s->regs.mm_index);
        }
        break;
    case CLOCK_CNTL_INDEX ... CLOCK_CNTL_INDEX + 3:
        val = ati_reg_read_offs(s->regs.clock_cntl_index,
                                addr - CLOCK_CNTL_INDEX, size);
        break;
    case CLOCK_CNTL_DATA ... CLOCK_CNTL_DATA + 3:
        val = ati_pll_read(s, addr, size);
        break;
    case BIOS_0_SCRATCH ... BUS_CNTL - 1:
    {
        int i = (addr - BIOS_0_SCRATCH) / 4;
        if (i > 3) {
            break;
        }
        val = ati_reg_read_offs(s->regs.bios_scratch[i],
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
        val = ati_reg_read_offs(s->regs.crtc_gen_cntl,
                                addr - CRTC_GEN_CNTL, size);
        break;
    case CRTC_EXT_CNTL ... CRTC_EXT_CNTL + 3:
        val = ati_reg_read_offs(s->regs.crtc_ext_cntl,
                                addr - CRTC_EXT_CNTL, size);
        break;
    case DAC_CNTL ... DAC_CNTL + 3:
        val = ati_reg_read_offs(s->regs.dac_cntl, addr - DAC_CNTL, size);
        break;
    case CRTC_STATUS ... CRTC_STATUS + 3:
        val = ati_reg_read_offs(ati_crtc_status(s), addr - CRTC_STATUS,
                                size);
        break;
    case GPIO_VGA_DDC ... GPIO_VGA_DDC + 3:
        val = ati_reg_read_offs(s->regs.gpio_vga_ddc,
                                addr - GPIO_VGA_DDC, size);
        break;
    case GPIO_DVI_DDC ... GPIO_DVI_DDC + 3:
        val = ati_reg_read_offs(s->regs.gpio_dvi_ddc,
                                addr - GPIO_DVI_DDC, size);
        break;
    case GPIO_MONID ... GPIO_MONID + 3:
        val = ati_reg_read_offs(s->regs.gpio_monid,
                                addr - GPIO_MONID, size);
        break;
    case AMCGPIO_MASK_MIR ... AMCGPIO_MASK_MIR + 3:
        val = ati_reg_read_offs(s->regs.amcgpio_mask,
                                addr - AMCGPIO_MASK_MIR, size);
        break;
    case AMCGPIO_A_MIR ... AMCGPIO_A_MIR + 3:
        val = ati_reg_read_offs(s->regs.amcgpio_a,
                                addr - AMCGPIO_A_MIR, size);
        break;
    case AMCGPIO_Y_MIR ... AMCGPIO_Y_MIR + 3:
        /*
         * The AMC GPIO lines read high unless the card drives them low:
         * nothing is on them. Mac OS 9's ATI driver bit-bangs I2C on two
         * of them and waits for the clock to go high.
         */
        val = ati_reg_read_offs(s->regs.amcgpio_a | ~s->regs.amcgpio_en,
                                addr - AMCGPIO_Y_MIR, size);
        break;
    case AMCGPIO_EN_MIR ... AMCGPIO_EN_MIR + 3:
        val = ati_reg_read_offs(s->regs.amcgpio_en,
                                addr - AMCGPIO_EN_MIR, size);
        break;
    case PALETTE_INDEX ... PALETTE_INDEX + 3:
        /* VGA_PEL_IR reads DAC state, not the palette read index. */
        val = s->vga.dac_read_index << 16 | s->vga.dac_write_index;
        val = ati_reg_read_offs(val, addr - PALETTE_INDEX, size);
        break;
    case PALETTE_DATA ... PALETTE_DATA + 3:
        /* One MMIO access transfers an RGB entry, not a VGA component. */
        s->vga.dac_sub_index = 0;
        val = vga_ioport_read(&s->vga, VGA_PEL_D) << 16;
        val |= vga_ioport_read(&s->vga, VGA_PEL_D) << 8;
        val |= vga_ioport_read(&s->vga, VGA_PEL_D);
        val = ati_reg_read_offs(val, addr - PALETTE_DATA, size);
        break;
    case PALETTE_30_DATA:
    {
        unsigned int index = s->vga.dac_read_index++;
        uint8_t *rgb = &s->vga.palette[index * 3];

        val = (s->regs.palette[index] & 0x00300c03) |
              ((uint32_t)rgb[0] << 22) | (rgb[1] << 12) | (rgb[2] << 2);
        s->vga.dac_sub_index = 0;
        break;
    }
    case CNFG_CNTL ... CNFG_CNTL + 3:
        val = ati_reg_read_offs(s->regs.config_cntl, addr - CNFG_CNTL, size);
        break;
    case CNFG_MEMSIZE:
        val = s->vga.vram_size;
        break;
    case CONFIG_APER_0_BASE:
        val = pci_default_read_config(&s->dev,
                                      PCI_BASE_ADDRESS_0, size) & 0xfffffff0;
        break;
    case CONFIG_APER_1_BASE:
        /* aperture 1 is the upper half of the linear aperture */
        val = (pci_default_read_config(&s->dev,
                                       PCI_BASE_ADDRESS_0, size) &
               0xfffffff0) + memory_region_size(&s->linear_aper) / 2;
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
    case RBBM_STATUS:
    case GUI_STAT:
        val = 64; /* free CMDFIFO entries */
        break;
    case CRTC_H_TOTAL_DISP ... CRTC_H_TOTAL_DISP + 3:
        val = ati_reg_read_offs(s->regs.crtc_h_total_disp,
                                addr - CRTC_H_TOTAL_DISP, size);
        break;
    case CRTC_H_SYNC_STRT_WID ... CRTC_H_SYNC_STRT_WID + 3:
        val = ati_reg_read_offs(s->regs.crtc_h_sync_strt_wid,
                                addr - CRTC_H_SYNC_STRT_WID, size);
        break;
    case CRTC_V_TOTAL_DISP ... CRTC_V_TOTAL_DISP + 3:
        val = ati_reg_read_offs(s->regs.crtc_v_total_disp,
                                addr - CRTC_V_TOTAL_DISP, size);
        break;
    case CRTC_V_SYNC_STRT_WID ... CRTC_V_SYNC_STRT_WID + 3:
        val = ati_reg_read_offs(s->regs.crtc_v_sync_strt_wid,
                                addr - CRTC_V_SYNC_STRT_WID, size);
        break;
    case CRTC_VLINE_CRNT_VLINE ... CRTC_VLINE_CRNT_VLINE + 3:
        val = ati_reg_read_offs(s->crtc_vline |
                                (ati_crtc_current_line(s) << 16),
                                addr - CRTC_VLINE_CRNT_VLINE, size);
        break;
    case CRTC_CRNT_FRAME ... CRTC_CRNT_FRAME + 3:
        val = ati_reg_read_offs(s->crtc_frame, addr - CRTC_CRNT_FRAME,
                                size);
        break;
    case CRTC_OFFSET:
        val = s->regs.crtc_offset;
        break;
    case CRTC_OFFSET_CNTL ... CRTC_OFFSET_CNTL + 3:
        val = ati_reg_read_offs(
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
        val = ati_reg_read_offs(s->regs.cur_offset, addr - CUR_OFFSET, size);
        break;
    case CUR_HORZ_VERT_POSN ... CUR_HORZ_VERT_POSN + 3:
        val = ati_reg_read_offs(s->regs.cur_hv_pos |
                                (s->regs.cur_offset & BIT(31)),
                                addr - CUR_HORZ_VERT_POSN, size);
        break;
    case CUR_HORZ_VERT_OFF ... CUR_HORZ_VERT_OFF + 3:
        val = ati_reg_read_offs(s->regs.cur_hv_offs |
                                (s->regs.cur_offset & BIT(31)),
                                addr - CUR_HORZ_VERT_OFF, size);
        break;
    case CUR_CLR0 ... CUR_CLR0 + 3:
        val = ati_reg_read_offs(s->regs.cur_color0, addr - CUR_CLR0, size);
        break;
    case CUR_CLR1 ... CUR_CLR1 + 3:
        val = ati_reg_read_offs(s->regs.cur_color1, addr - CUR_CLR1, size);
        break;
    case DST_OFFSET:
        val = s->regs.dst_offset;
        break;
    case DST_PITCH:
        val = s->regs.dst_pitch | s->regs.dst_tile << 16;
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
        break;
    case BRUSH_Y_X ... BRUSH_Y_X + 3:
        val = ati_reg_read_offs(s->regs.brush_y_x,
                                addr - BRUSH_Y_X, size);
        break;
    case SRC_OFFSET:
        val = s->regs.src_offset;
        break;
    case SRC_PITCH:
        val = s->regs.src_pitch | s->regs.src_tile << 16;
        break;
    case DP_BRUSH_BKGD_CLR:
        val = s->regs.dp_brush_bkgd_clr;
        break;
    case DP_BRUSH_FRGD_CLR:
        val = s->regs.dp_brush_frgd_clr;
        break;
    case BRUSH_DATA0 ... BRUSH_DATA63 + 3:
    {
        unsigned int i = (addr - BRUSH_DATA0) / sizeof(uint32_t);

        val = ati_reg_read_offs(s->regs.brush_data[i],
                                (addr - BRUSH_DATA0) % sizeof(uint32_t),
                                size);
        break;
    }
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
        val = ati_reg_read_offs(ati_dp_cntl_directions(s),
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
        val = s->regs.default_offset;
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
        break;
    }
    if (addr < CUR_OFFSET || addr > CUR_CLR1 || ATI_DEBUG_HW_CURSOR) {
        trace_ati_mm_read(size, addr, ati_reg_name(addr & ~3ULL), val);
    }
    return val;
}

static uint16_t ati_scissor_value(const ATIVGAState *s, uint32_t value)
{
    return value & 0x3fff;
}

static uint32_t ati_brush_y_x_mask(const ATIVGAState *s)
{
    return 0x1f1f;
}

/*
 * With GMC_SRC/DST_PITCH_OFFSET_CNTL clear the engine uses the default pitch
 * and offset, which may also be set after DP_GUI_MASTER_CNTL (AIX does).
 */
static void ati_update_default_pitch_offset(ATIVGAState *s)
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

void ati_mmio_write(ATIVGAState *s, hwaddr addr, uint64_t data,
                    unsigned int size)
{
    if (addr < CUR_OFFSET || addr > CUR_CLR1 || ATI_DEBUG_HW_CURSOR) {
        trace_ati_mm_write(size, addr, ati_reg_name(addr & ~3ULL), data);
    }
    /*
     * The _C copies of the destination settings, which Apple's Rage 128
     * drivers set in their command streams, set the registers themselves
     */
    switch (addr) {
    case DST_PITCH_OFFSET_C:
        addr = DST_PITCH_OFFSET;
        break;
    case DP_GUI_MASTER_CNTL_C:
        addr = DP_GUI_MASTER_CNTL;
        break;
    case SC_TOP_LEFT_C:
        addr = SC_TOP_LEFT;
        break;
    case SC_BOTTOM_RIGHT_C:
        addr = SC_BOTTOM_RIGHT;
        break;
    }
    if (ati_2d_reg_write(s, addr, data, size) ||
        ati_cce_write(s, addr, data, size)) {
        return;
    }
    switch (addr) {
    case MM_INDEX:
        s->regs.mm_index = data & ~3;
        break;
    case MM_DATA ... MM_DATA + 3:
        /* indexed access to regs or memory */
        if (s->regs.mm_index & BIT(31)) {
            uint32_t idx = ati_mm_aper_offset(s, addr);

            stn_le_p(s->vga.vram_ptr + idx, size, data);
        } else if (s->regs.mm_index > MM_DATA + 3) {
            ati_mmio_write(s, s->regs.mm_index + addr - MM_DATA, data, size);
        } else {
            qemu_log_mask(LOG_GUEST_ERROR,
                "ati_mm_write: mm_index too small: %u\n", s->regs.mm_index);
        }
        break;
    case CLOCK_CNTL_INDEX ... CLOCK_CNTL_INDEX + 3:
    {
        uint32_t old_index = s->regs.clock_cntl_index;

        ati_reg_write_offs(&s->regs.clock_cntl_index,
                           addr - CLOCK_CNTL_INDEX, data, size);
        s->regs.clock_cntl_index &= PLL_INDEX_CNTL_MASK;
        if ((old_index ^ s->regs.clock_cntl_index) & PLL_DIV_SEL_MASK) {
            ati_crtc_start(s);
        }
        break;
    }
    case CLOCK_CNTL_DATA ... CLOCK_CNTL_DATA + 3:
        ati_pll_write(s, addr, data, size);
        break;
    case BIOS_0_SCRATCH ... BUS_CNTL - 1:
    {
        int i = (addr - BIOS_0_SCRATCH) / 4;
        if (i > 3) {
            break;
        }
        ati_reg_write_offs(&s->regs.bios_scratch[i],
                           addr - (BIOS_0_SCRATCH + i * 4), data, size);
        break;
    }
    case GEN_INT_CNTL:
        s->regs.gen_int_cntl = data;
        ati_vga_update_irq(s);
        break;
    case GEN_INT_STATUS:
        s->regs.gen_int_status &= ~(data & 0x000f040fUL);
        ati_vga_update_irq(s);
        break;
    case CRTC_STATUS ... CRTC_STATUS + 3:
    {
        uint32_t value = s->crtc_fix_vsync_timing ?
                         CRTC_FIX_VSYNC_TIMING : 0;

        ati_reg_write_offs(&value, addr - CRTC_STATUS, data, size);
        if (value & CRTC_VBLANK_SAVE) {
            s->crtc_vblank_save = false;
        }
        s->crtc_fix_vsync_timing = value & CRTC_FIX_VSYNC_TIMING;
        break;
    }
    case CRTC_GEN_CNTL ... CRTC_GEN_CNTL + 3:
    {
        uint32_t val = s->regs.crtc_gen_cntl;
        uint32_t cursor_mask = CRTC2_CUR_EN | CRTC2_EXT_DISP_EN | CRTC2_EN;
        bool was_enabled = ati_crtc_enabled(s);

        ati_reg_write_offs(&s->regs.crtc_gen_cntl,
                           addr - CRTC_GEN_CNTL, data, size);
        if ((val ^ s->regs.crtc_gen_cntl) &
            (CRTC2_EXT_DISP_EN | CRTC2_EN | CRTC_PIX_WIDTH_MASK)) {
            ati_vga_switch_mode(s);
        }
        if ((val & cursor_mask) !=
            (s->regs.crtc_gen_cntl & cursor_mask)) {
            if (s->cursor_guest_mode) {
                ati_cursor_update_guest_mode(s);
            } else {
                ati_cursor_update_host(s, true);
            }
        }
        if (was_enabled != ati_crtc_enabled(s)) {
            if (ati_crtc_enabled(s)) {
                ati_crtc_start(s);
            } else {
                timer_del(&s->vblank_timer);
            }
        }
        break;
    }
    case CRTC_EXT_CNTL ... CRTC_EXT_CNTL + 3:
    {
        ati_reg_write_offs(&s->regs.crtc_ext_cntl,
                           addr - CRTC_EXT_CNTL, data, size);
        /* Blanking changes visibility, not the programmed display mode. */
        if (s->regs.crtc_ext_cntl & CRT_CRTC_DISPLAY_DIS) {
            DPRINTF("Display disabled\n");
            s->vga.ar_index &= ~BIT(5);
        } else {
            DPRINTF("Display enabled\n");
            s->vga.ar_index |= BIT(5);
        }
        break;
    }
    case DAC_CNTL ... DAC_CNTL + 3:
        ati_reg_write_offs(&s->regs.dac_cntl, addr - DAC_CNTL, data, size);
        s->regs.dac_cntl &= 0xffffe3ff;
        s->vga.dac_8bit = !!(s->regs.dac_cntl & DAC_8BIT_EN);
        break;
    case AMCGPIO_MASK_MIR ... AMCGPIO_MASK_MIR + 3:
        ati_reg_write_offs(&s->regs.amcgpio_mask, addr - AMCGPIO_MASK_MIR,
                           data, size);
        break;
    case AMCGPIO_A_MIR ... AMCGPIO_A_MIR + 3:
        ati_reg_write_offs(&s->regs.amcgpio_a, addr - AMCGPIO_A_MIR,
                           data, size);
        break;
    case AMCGPIO_EN_MIR ... AMCGPIO_EN_MIR + 3:
        ati_reg_write_offs(&s->regs.amcgpio_en, addr - AMCGPIO_EN_MIR,
                           data, size);
        break;
    /*
     * The Rage 128 has its DDC lines on GPIO_MONID. Because some drivers
     * access it via multiple byte writes we have to be careful when we send
     * bits to avoid spurious changes in bitbang_i2c state. Only do it when
     * either the enable bits are changed or output bits changed while
     * enabled.
     */
    case GPIO_MONID ... GPIO_MONID + 3:
        ati_reg_write_offs(&s->regs.gpio_monid, addr - GPIO_MONID,
                           data, size);
        if (((addr <= GPIO_MONID + 2 && addr + size > GPIO_MONID + 2) ||
             (addr == GPIO_MONID && (s->regs.gpio_monid & 0x70000))) &&
            (s->regs.gpio_monid & BIT(25))) {
            s->regs.gpio_monid = ati_i2c(&s->bbi2c, s->regs.gpio_monid, 1);
        }
        break;
    case PALETTE_INDEX ... PALETTE_INDEX + 3:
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
        unsigned int index = s->vga.dac_write_index;
        uint8_t *rgb = &s->vga.palette[index * 3];
        uint32_t color = rgb[0] << 16 | rgb[1] << 8 | rgb[2];

        ati_reg_write_offs(&color, addr - PALETTE_DATA, data, size);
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
        s->regs.palette[vga_ioport_read(&s->vga, VGA_PEL_IW)] = data;
        s->vga.dac_sub_index = 0;
        vga_ioport_write(&s->vga, VGA_PEL_D, (data >> 22) & 0xff);
        vga_ioport_write(&s->vga, VGA_PEL_D, (data >> 12) & 0xff);
        vga_ioport_write(&s->vga, VGA_PEL_D, (data >> 2) & 0xff);
        break;
    case CNFG_CNTL ... CNFG_CNTL + 3:
        ati_reg_write_offs(&s->regs.config_cntl, addr - CNFG_CNTL, data, size);
        /*
         * Mac OS X sets the swap of the apertures after the depth of a new
         * mode: the display reads the frame buffer as it swaps now
         */
        if (s->mode == EXT_MODE &&
            s->vga.big_endian_fb != ati_big_endian_fb(s)) {
            s->vga.big_endian_fb = ati_big_endian_fb(s);
            qemu_console_hw_invalidate(s->vga.con);
        }
        break;
    case CRTC_H_TOTAL_DISP ... CRTC_H_TOTAL_DISP + 3:
    {
        uint32_t old = s->regs.crtc_h_total_disp;
        uint32_t value = s->regs.crtc_h_total_disp;

        ati_reg_write_offs(&value, addr - CRTC_H_TOTAL_DISP, data, size);
        s->regs.crtc_h_total_disp = value & 0x00ff01ff;
        if (ati_crtc_enabled(s) &&
            ((old ^ s->regs.crtc_h_total_disp) & 0xffff0000)) {
            ati_vga_switch_mode(s);
        }
        break;
    }
    case CRTC_H_SYNC_STRT_WID ... CRTC_H_SYNC_STRT_WID + 3:
    {
        uint32_t value = s->regs.crtc_h_sync_strt_wid;

        ati_reg_write_offs(&value, addr - CRTC_H_SYNC_STRT_WID, data,
                           size);
        s->regs.crtc_h_sync_strt_wid = value & 0x00bf0fff;
        break;
    }
    case CRTC_V_TOTAL_DISP ... CRTC_V_TOTAL_DISP + 3:
    {
        uint32_t old = s->regs.crtc_v_total_disp;
        uint32_t value = s->regs.crtc_v_total_disp;

        ati_reg_write_offs(&value, addr - CRTC_V_TOTAL_DISP, data, size);
        s->regs.crtc_v_total_disp = value & 0x07ff07ff;
        if (ati_crtc_enabled(s) &&
            ((old ^ s->regs.crtc_v_total_disp) & 0xffff0000)) {
            ati_vga_switch_mode(s);
        }
        ati_crtc_reschedule(s);
        break;
    }
    case CRTC_V_SYNC_STRT_WID ... CRTC_V_SYNC_STRT_WID + 3:
    {
        uint32_t value = s->regs.crtc_v_sync_strt_wid;

        ati_reg_write_offs(&value, addr - CRTC_V_SYNC_STRT_WID, data,
                           size);
        s->regs.crtc_v_sync_strt_wid = value & 0x009f07ff;
        ati_crtc_reschedule(s);
        break;
    }
    case CRTC_VLINE_CRNT_VLINE ... CRTC_VLINE_CRNT_VLINE + 3:
    {
        uint32_t value = s->crtc_vline;

        ati_reg_write_offs(&value, addr - CRTC_VLINE_CRNT_VLINE,
                           data, size);
        s->crtc_vline = value & ati_crtc_line_mask(s);
        ati_crtc_reschedule(s);
        break;
    }
    case CRTC_OFFSET:
    {
        uint32_t old = s->regs.crtc_offset;
        uint32_t value = data & (CRTC_OFFSET_MASK | CRTC_OFFSET_LOCK);

        if (!ati_crtc_enabled(s)) {
            s->regs.crtc_offset = value;
            s->crtc_offset_active = value & CRTC_OFFSET_MASK;
            s->crtc_pitch_active = s->regs.crtc_pitch;
            s->crtc_tile_line_active =
                s->regs.crtc_offset_cntl & CRTC_TILE_LINE_MASK;
            ati_vga_set_offset(&s->vga, s->crtc_offset_active);
        } else if (value & CRTC_OFFSET_LOCK) {
            s->regs.crtc_offset = value | CRTC_OFFSET_GUI_TRIG_OFFSET;
        } else if (old & (CRTC_OFFSET_LOCK |
                          CRTC_OFFSET_GUI_TRIG_OFFSET)) {
            s->regs.crtc_offset = value | CRTC_OFFSET_GUI_TRIG_OFFSET;
            if (!timer_pending(&s->vblank_timer)) {
                ati_crtc_reschedule(s);
            }
        } else {
            s->regs.crtc_offset = value;
            s->crtc_offset_active = value & CRTC_OFFSET_MASK;
            s->crtc_tile_line_active =
                s->regs.crtc_offset_cntl & CRTC_TILE_LINE_MASK;
            ati_vga_set_offset(&s->vga, s->crtc_offset_active);
            qemu_console_hw_invalidate(s->vga.con);
        }
        break;
    }
    case CRTC_OFFSET_CNTL ... CRTC_OFFSET_CNTL + 3:
    {
        uint32_t old = s->regs.crtc_offset_cntl;
        uint32_t value = (old &
                          ~(CRTC_OFFSET_LOCK | CRTC_OFFSET_GUI_TRIG_OFFSET)) |
                         (s->regs.crtc_offset & CRTC_OFFSET_LOCK);

        ati_reg_write_offs(&value, addr - CRTC_OFFSET_CNTL, data, size);
        s->regs.crtc_offset_cntl = value &
                                  ~(CRTC_OFFSET_LOCK |
                                    CRTC_OFFSET_GUI_TRIG_OFFSET);
        if ((old ^ value) & CRTC_TILE_EN) {
            if (value & CRTC_TILE_EN) {
                qemu_log_mask(LOG_UNIMP,
                              "ATI Rage128 tiled scanout is not implemented\n");
            }
            qemu_console_hw_invalidate(s->vga.con);
        }
        /* Shared OFFSET_LOCK is writable; GUI_TRIG_OFFSET is read-only. */
        s->regs.crtc_offset = (s->regs.crtc_offset & ~CRTC_OFFSET_LOCK) |
                              (value & CRTC_OFFSET_LOCK);
        if (!(value & CRTC_OFFSET_LOCK) &&
            (s->regs.crtc_offset & CRTC_OFFSET_GUI_TRIG_OFFSET)) {
            if (!ati_crtc_enabled(s)) {
                ati_crtc_commit_offset(s);
            } else if (!timer_pending(&s->vblank_timer)) {
                ati_crtc_reschedule(s);
            }
        }
        break;
    }
    case CRTC_PITCH:
        data &= 0x07ff07ff;
        if (s->regs.crtc_pitch != data) {
            s->regs.crtc_pitch = data;
            if (!(s->regs.crtc_offset & CRTC_OFFSET_GUI_TRIG_OFFSET)) {
                s->crtc_pitch_active = data;
                ati_vga_switch_mode(s);
            }
        }
        break;
    case 0xf00 ... 0xfff:
        /* read-only copy of PCI config space so ignore writes */
        break;
    case CUR_OFFSET ... CUR_OFFSET + 3:
    {
        uint32_t t = s->regs.cur_offset;

        ati_reg_write_offs(&t, addr - CUR_OFFSET, data, size);
        t &= 0x87fffff0;
        if (s->regs.cur_offset != t) {
            s->regs.cur_offset = t;
            if (!(t & BIT(31))) {
                ati_cursor_commit(s);
                ati_cursor_changed(s, true);
            }
        }
        break;
    }
    case CUR_HORZ_VERT_POSN ... CUR_HORZ_VERT_POSN + 3:
    {
        bool was_locked = s->regs.cur_offset & BIT(31);
        uint32_t t = s->regs.cur_hv_pos | (s->regs.cur_offset & BIT(31));

        ati_reg_write_offs(&t, addr - CUR_HORZ_VERT_POSN, data, size);
        s->regs.cur_hv_pos = t & 0x3fff0fff;
        if (t & BIT(31)) {
            s->regs.cur_offset |= t & BIT(31);
        } else if (s->regs.cur_offset & BIT(31)) {
            s->regs.cur_offset &= ~BIT(31);
        }
        if (!(t & BIT(31))) {
            ati_cursor_commit(s);
            ati_cursor_changed(s, was_locked);
        }
        break;
    }
    case CUR_HORZ_VERT_OFF ... CUR_HORZ_VERT_OFF + 3:
    {
        uint32_t t = s->regs.cur_hv_offs | (s->regs.cur_offset & BIT(31));

        ati_reg_write_offs(&t, addr - CUR_HORZ_VERT_OFF, data, size);
        s->regs.cur_hv_offs = t & 0x3f003f;
        if (t & BIT(31)) {
            s->regs.cur_offset |= t & BIT(31);
        } else if (s->regs.cur_offset & BIT(31)) {
            s->regs.cur_offset &= ~BIT(31);
        }
        if (!(t & BIT(31))) {
            ati_cursor_commit(s);
            ati_cursor_changed(s, true);
        }
        break;
    }
    case CUR_CLR0 ... CUR_CLR0 + 3:
    {
        uint32_t t = s->regs.cur_color0;

        ati_reg_write_offs(&t, addr - CUR_CLR0, data, size);
        t &= 0xffffff;
        if (s->regs.cur_color0 != t) {
            s->regs.cur_color0 = t;
            ati_cursor_changed(s, true);
        }
        break;
    }
    case CUR_CLR1 ... CUR_CLR1 + 3:
        /*
         * Update cursor unconditionally here because some clients set up
         * other registers before actually writing cursor data to memory at
         * offset so we would miss cursor change unless always updating here
         */
        ati_reg_write_offs(&s->regs.cur_color1, addr - CUR_CLR1, data, size);
        s->regs.cur_color1 &= 0xffffff;
        ati_cursor_changed(s, true);
        break;
    case DST_OFFSET:
        s->regs.dst_offset = data & 0xfffffff0;
        break;
    case DST_PITCH:
        s->regs.dst_pitch = data & 0x3fff;
        s->regs.dst_tile = (data >> 16) & 1;
        break;
    case DST_WIDTH:
        s->regs.dst_width = data & 0x3fff;
        ati_2d_blt(s);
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
        s->regs.src_offset = (data & 0x1fffff) << 5;
        s->regs.src_pitch = (data & 0x7fe00000) >> 21;
        s->regs.src_tile = data >> 31;
        break;
    case DST_PITCH_OFFSET:
        s->regs.dst_offset = (data & 0x1fffff) << 5;
        s->regs.dst_pitch = (data & 0x7fe00000) >> 21;
        s->regs.dst_tile = data >> 31;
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
        ati_2d_blt(s);
        break;
    case DP_GUI_MASTER_CNTL:
        s->regs.dp_gui_master_cntl = data & 0xf800000f;
        s->regs.dp_datatype = (data & 0x0f00) >> 8 | (data & 0x30f0) << 4 |
                              (data & 0x4000) << 16 |
                              (s->regs.dp_datatype & HOST_BIG_ENDIAN_EN);
        s->regs.dp_mix = (data & GMC_ROP3_MASK) | (data & 0x7000000) >> 16;
        s->regs.dp_cntl |= DST_Y_TOP_TO_BOTTOM | DST_X_LEFT_TO_RIGHT;
        /* only the write mask, as on the Radeon (see radeon.c) */
        if (data & GMC_WRITE_MASK_SET) {
            s->regs.dp_write_mask = UINT32_MAX;
        }
        if (data & GMC_DST_CLR_CMP_FCN_CLEAR) {
            s->regs.clr_cmp_cntl &=
                ~(CLR_CMP_FN_SRC_MASK | CLR_CMP_FN_DST_MASK);
        }

        ati_update_default_pitch_offset(s);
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
        ati_reg_write_offs(&s->regs.brush_y_x, addr - BRUSH_Y_X, data, size);
        s->regs.brush_y_x &= ati_brush_y_x_mask(s);
        break;
    case DST_WIDTH_X:
        s->regs.dst_x = data & 0x3fff;
        s->regs.dst_width = (data >> 16) & 0x3fff;
        ati_2d_blt(s);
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
        ati_2d_blt(s);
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
        s->regs.src_tile = (data >> 16) & 1;
        break;
    case DP_BRUSH_BKGD_CLR:
        s->regs.dp_brush_bkgd_clr = data;
        break;
    case DP_BRUSH_FRGD_CLR:
        s->regs.dp_brush_frgd_clr = data;
        break;
    case BRUSH_DATA0 ... BRUSH_DATA63 + 3:
    {
        unsigned int i = (addr - BRUSH_DATA0) / sizeof(uint32_t);

        ati_reg_write_offs(&s->regs.brush_data[i],
                           (addr - BRUSH_DATA0) % sizeof(uint32_t), data, size);
        break;
    }
    case DP_CNTL:
        s->regs.dp_cntl = data;
        break;
    case DP_CNTL_XDIR_YDIR_YMAJOR ... DP_CNTL_XDIR_YDIR_YMAJOR + 3:
    {
        uint32_t val = ati_dp_cntl_directions(s);

        ati_reg_write_offs(&val, addr - DP_CNTL_XDIR_YDIR_YMAJOR, data, size);
        s->regs.dp_cntl &= ~(DST_X_LEFT_TO_RIGHT | DST_Y_TOP_TO_BOTTOM |
                             DST_Y_MAJOR);
        s->regs.dp_cntl |=
            (val & DST_X_DIR_LEFT_TO_RIGHT ? DST_X_LEFT_TO_RIGHT : 0) |
            (val & DST_Y_DIR_TOP_TO_BOTTOM ? DST_Y_TOP_TO_BOTTOM : 0) |
            (val & DST_Y_MAJOR);
        break;
    }
    case DP_SRC_FRGD_CLR:
        s->regs.dp_src_frgd_clr = data;
        break;
    case DP_SRC_BKGD_CLR:
        s->regs.dp_src_bkgd_clr = data;
        break;
    case DP_DATATYPE:
        /* HOST_BIG_ENDIAN_EN is kept too */
        s->regs.dp_datatype = data & 0xe0070f0f;
        break;
    case DP_MIX:
        s->regs.dp_mix = data & 0x00ff0700;
        break;
    case DP_WRITE_MASK:
        s->regs.dp_write_mask = data;
        break;
    case CLR_CMP_CNTL:
        s->regs.clr_cmp_cntl = data &
            (CLR_CMP_FN_SRC_MASK | CLR_CMP_FN_DST_MASK |
             CLR_CMP_ENABLE_MASK);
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
    case DEFAULT_OFFSET:
        s->regs.default_offset = data & 0xfffffff0;
        ati_update_default_pitch_offset(s);
        break;
    case DEFAULT_PITCH:
        s->regs.default_pitch = data & 0x3fff;
        s->regs.default_tile = (data >> 16) & 1;
        ati_update_default_pitch_offset(s);
        break;
    case DEFAULT_SC_BOTTOM_RIGHT:
        s->regs.default_sc_right = data & 0x3fff;
        s->regs.default_sc_bottom = (data >> 16) & 0x3fff;
        break;
    case SC_TOP_LEFT:
        s->regs.sc_left = ati_scissor_value(s, data);
        s->regs.sc_top = ati_scissor_value(s, data >> 16);
        break;
    case SC_LEFT:
        s->regs.sc_left = ati_scissor_value(s, data);
        break;
    case SC_TOP:
        s->regs.sc_top = ati_scissor_value(s, data);
        break;
    case SC_BOTTOM_RIGHT:
        s->regs.sc_right = ati_scissor_value(s, data);
        s->regs.sc_bottom = ati_scissor_value(s, data >> 16);
        break;
    case SC_RIGHT:
        s->regs.sc_right = ati_scissor_value(s, data);
        break;
    case SC_BOTTOM:
        s->regs.sc_bottom = ati_scissor_value(s, data);
        break;
    case SRC_SC_BOTTOM_RIGHT:
        s->regs.src_sc_right = ati_scissor_value(s, data);
        s->regs.src_sc_bottom = ati_scissor_value(s, data >> 16);
        break;
    case SRC_SC_RIGHT:
        s->regs.src_sc_right = ati_scissor_value(s, data);
        break;
    case SRC_SC_BOTTOM:
        s->regs.src_sc_bottom = ati_scissor_value(s, data);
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
        ati_host_data_write(s, data, addr == HOST_DATA_LAST);
        break;
    default:
        break;
    }
}

/*
 * With APER_REG_ENDIAN set the register aperture swaps the bytes of each
 * 32-bit word, so a big endian host can use plain loads and stores.
 */
static bool ati_mm_swap(ATIVGAState *s, hwaddr addr)
{
    return s->regs.config_cntl & APER_REG_ENDIAN;
}

static uint64_t ati_mm_swap_value(uint64_t value, unsigned int size)
{
    switch (size) {
    case 2:
        return bswap16(value);
    case 4:
        return bswap32(value);
    default:
        return value;
    }
}

static uint64_t ati_mm_read(void *opaque, hwaddr addr, unsigned int size)
{
    ATIVGAState *s = opaque;
    bool swap = ati_mm_swap(s, addr);
    uint64_t value;

    if (swap) {
        addr ^= 4 - size;
    }
    value = ati_reg_read(s, addr, size);
    return swap ? ati_mm_swap_value(value, size) : value;
}

static void ati_mm_write(void *opaque, hwaddr addr, uint64_t data,
                         unsigned int size)
{
    ATIVGAState *s = opaque;

    if (ati_mm_swap(s, addr)) {
        addr ^= 4 - size;
        data = ati_mm_swap_value(data, size);
    }
    ati_mmio_write(s, addr, data, size);
}

static const MemoryRegionOps ati_mm_ops = {
    .read = ati_mm_read,
    .write = ati_mm_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static const VMStateDescription vmstate_ati_vga_regs = {
    .name = "ati-vga/regs",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(mm_index, ATIVGARegs),
        VMSTATE_UINT32_ARRAY(bios_scratch, ATIVGARegs, 8),
        VMSTATE_UINT32(gen_int_cntl, ATIVGARegs),
        VMSTATE_UINT32(gen_int_status, ATIVGARegs),
        VMSTATE_UINT32(crtc_gen_cntl, ATIVGARegs),
        VMSTATE_UINT32(crtc_ext_cntl, ATIVGARegs),
        VMSTATE_UINT32(dac_cntl, ATIVGARegs),
        VMSTATE_UINT32(gpio_vga_ddc, ATIVGARegs),
        VMSTATE_UINT32(gpio_dvi_ddc, ATIVGARegs),
        VMSTATE_UINT32(gpio_monid, ATIVGARegs),
        VMSTATE_UINT32(config_cntl, ATIVGARegs),
        VMSTATE_UINT32_ARRAY(palette, ATIVGARegs, 256),
        VMSTATE_UINT32(crtc_h_total_disp, ATIVGARegs),
        VMSTATE_UINT32(crtc_h_sync_strt_wid, ATIVGARegs),
        VMSTATE_UINT32(crtc_v_total_disp, ATIVGARegs),
        VMSTATE_UINT32(crtc_v_sync_strt_wid, ATIVGARegs),
        VMSTATE_UINT32(crtc_offset, ATIVGARegs),
        VMSTATE_UINT32(crtc_offset_cntl, ATIVGARegs),
        VMSTATE_UINT32(crtc_pitch, ATIVGARegs),
        VMSTATE_UINT32(cur_offset, ATIVGARegs),
        VMSTATE_UINT32(cur_hv_pos, ATIVGARegs),
        VMSTATE_UINT32(cur_hv_offs, ATIVGARegs),
        VMSTATE_UINT32(cur_color0, ATIVGARegs),
        VMSTATE_UINT32(cur_color1, ATIVGARegs),
        VMSTATE_UINT32(dst_offset, ATIVGARegs),
        VMSTATE_UINT32(dst_pitch, ATIVGARegs),
        VMSTATE_UINT32(dst_tile, ATIVGARegs),
        VMSTATE_UINT32(dst_width, ATIVGARegs),
        VMSTATE_UINT32(dst_height, ATIVGARegs),
        VMSTATE_UINT32(src_offset, ATIVGARegs),
        VMSTATE_UINT32(src_pitch, ATIVGARegs),
        VMSTATE_UINT32(src_tile, ATIVGARegs),
        VMSTATE_UINT32(src_x, ATIVGARegs),
        VMSTATE_UINT32(src_y, ATIVGARegs),
        VMSTATE_UINT32(dst_x, ATIVGARegs),
        VMSTATE_UINT32(dst_y, ATIVGARegs),
        VMSTATE_UINT32(dp_gui_master_cntl, ATIVGARegs),
        VMSTATE_UINT32(dp_brush_bkgd_clr, ATIVGARegs),
        VMSTATE_UINT32(dp_brush_frgd_clr, ATIVGARegs),
        VMSTATE_UINT32(dp_src_frgd_clr, ATIVGARegs),
        VMSTATE_UINT32(dp_src_bkgd_clr, ATIVGARegs),
        VMSTATE_UINT16(sc_top, ATIVGARegs),
        VMSTATE_UINT16(sc_left, ATIVGARegs),
        VMSTATE_UINT16(sc_bottom, ATIVGARegs),
        VMSTATE_UINT16(sc_right, ATIVGARegs),
        VMSTATE_UINT16(src_sc_bottom, ATIVGARegs),
        VMSTATE_UINT16(src_sc_right, ATIVGARegs),
        VMSTATE_UINT32(dp_cntl, ATIVGARegs),
        VMSTATE_UINT32(dp_datatype, ATIVGARegs),
        VMSTATE_UINT32(dp_mix, ATIVGARegs),
        VMSTATE_UINT32(dp_write_mask, ATIVGARegs),
        VMSTATE_UINT32(default_offset, ATIVGARegs),
        VMSTATE_UINT32(default_pitch, ATIVGARegs),
        VMSTATE_UINT16(default_sc_bottom, ATIVGARegs),
        VMSTATE_UINT16(default_sc_right, ATIVGARegs),
        VMSTATE_UINT32(default_tile, ATIVGARegs),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_ati_host_data = {
    .name = "ati-vga/host-data",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(active, ATIHostDataState),
        VMSTATE_UINT32(row, ATIHostDataState),
        VMSTATE_UINT32(col, ATIHostDataState),
        VMSTATE_UINT32(next, ATIHostDataState),
        VMSTATE_UINT32_ARRAY(acc, ATIHostDataState,
                             ATI_HOST_DATA_BANK_DWORDS),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_ati_cursor = {
    .name = "ati-vga/cursor",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(offset, ATICursorState),
        VMSTATE_UINT32(hv_pos, ATICursorState),
        VMSTATE_UINT32(hv_offs, ATICursorState),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_ati_bitbang_i2c = {
    .name = "ati-vga/bitbang-i2c",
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

static int ati_vga_pre_save(void *opaque)
{
    ATIVGAState *s = opaque;
    int64_t elapsed;

    if (!ati_crtc_enabled(s)) {
        s->crtc_frame_elapsed_ns = 0;
        return 0;
    }
    elapsed = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) -
              s->crtc_frame_start_ns;
    s->crtc_frame_elapsed_ns = elapsed > 0 ?
                               elapsed % ati_crtc_frame_ns(s) : 0;
    return 0;
}

static int ati_vga_post_load(void *opaque, int version_id)
{
    ATIVGAState *s = opaque;

    if (ati_cce_post_load(s) < 0) {
        return -EINVAL;
    }
    if (s->crtc_tile_line_active & ~CRTC_TILE_LINE_MASK ||
        s->host_data.next >= ATI_HOST_DATA_BANK_DWORDS ||
        s->regs.brush_y_x & ~ati_brush_y_x_mask(s) ||
        s->host_data.pending_count > 3 ||
        s->regs.clr_cmp_cntl &
        ~(CLR_CMP_FN_SRC_MASK | CLR_CMP_FN_DST_MASK | CLR_CMP_ENABLE_MASK) ||
        ((s->regs.cur_offset & BIT(31)) &&
         (s->cursor_active.offset & ~0x07fffff0U ||
          s->cursor_active.hv_pos & ~0x3fff0fffU ||
          s->cursor_active.hv_offs & ~0x003f003fU)) ||
        s->crtc_frame & ~ATI_CRTC_FRAME_MASK ||
        s->crtc_frame_elapsed_ns < 0 ||
        s->crtc_frame_elapsed_ns >= ati_crtc_frame_ns(s) ||
        s->crtc_vline & ~ati_crtc_line_mask(s) ||
        s->regs.clock_cntl_index & ~PLL_INDEX_CNTL_MASK ||
        s->bbi2c.state < STOPPED || s->bbi2c.state > SENT_NACK ||
        s->bbi2c.last_data < 0 || s->bbi2c.last_data > 1 ||
        s->bbi2c.last_clock < 0 || s->bbi2c.last_clock > 1 ||
        s->bbi2c.device_out < 0 || s->bbi2c.device_out > 1 ||
        s->bbi2c.current_addr < -1 ||
        s->bbi2c.current_addr > UINT8_MAX) {
        return -EINVAL;
    }
    if (!(s->regs.cur_offset & BIT(31))) {
        ati_cursor_commit(s);
    }
    if (s->regs.pll_pending) {
        ati_pll_commit(s);
        s->crtc_frame_elapsed_ns %= ati_crtc_frame_ns(s);
    }
    if (!ati_crtc_enabled(s)) {
        s->crtc_frame_start_ns = 0;
        timer_del(&s->vblank_timer);
    } else {
        s->crtc_frame_start_ns =
            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) -
            s->crtc_frame_elapsed_ns;
        timer_del(&s->vblank_timer);
        ati_crtc_reschedule(s);
    }
    s->mode = s->regs.crtc_gen_cntl & CRTC2_EXT_DISP_EN ?
              EXT_MODE : VGA_MODE;
    s->vga.graphic_mode = -1;
    s->cursor_width = 0;
    s->cursor_height = 0;
    s->cursor_x_offset = 0;
    s->cursor_offset = 0;
    s->cursor_image_valid = false;
    s->cursor_host_visible = false;
    s->cursor_host_x = 0;
    s->cursor_host_y = 0;
    ati_cursor_hide_host(s);
    if (s->cursor_guest_mode) {
        s->vga.force_shadow = false;
        ati_cursor_update_guest_mode(s);
    } else {
        s->vga.force_shadow = false;
        ati_cursor_update_host(s, true);
    }
    ati_vga_update_irq(s);
    qemu_console_hw_invalidate(s->vga.con);
    return 0;
}

/* the AMC GPIO lines of the Rage 128 Pro, which came after version 10 */
static bool ati_vga_amcgpio_needed(void *opaque)
{
    return true;
}

static const VMStateDescription vmstate_ati_vga_amcgpio = {
    .name = "ati-vga/amcgpio",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = ati_vga_amcgpio_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(regs.amcgpio_mask, ATIVGAState),
        VMSTATE_UINT32(regs.amcgpio_a, ATIVGAState),
        VMSTATE_UINT32(regs.amcgpio_en, ATIVGAState),
        VMSTATE_END_OF_LIST()
    },
};

/*
 * Version 10 as it was when ati-vga was also the Radeon: the Radeon's
 * fields stay in the stream as unused bytes, so that the snapshots of a
 * Rage 128 from before still load. What came after is in subsections.
 */
#define ATI_VGA_V10_R100_3D_BYTES   17164   /* ati-vga/r100-3d */
#define ATI_VGA_V10_FOG_BYTES       (256 + 1)
#define ATI_VGA_V10_SCALER_BYTES    (256 * 4 + 1 + 1)
#define ATI_VGA_V10_SURFACE_BYTES   (4 + 3 * 8 * 4)

static const VMStateDescription vmstate_ati_vga = {
    .name = "ati-vga",
    .version_id = 10,
    .minimum_version_id = 1,
    .pre_save = ati_vga_pre_save,
    .post_load = ati_vga_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(dev, ATIVGAState),
        VMSTATE_STRUCT(vga, ATIVGAState, 0,
                       vmstate_vga_common, VGACommonState),
        VMSTATE_STRUCT(regs, ATIVGAState, 0,
                       vmstate_ati_vga_regs, ATIVGARegs),
        VMSTATE_STRUCT(cursor_active, ATIVGAState, 0,
                       vmstate_ati_cursor, ATICursorState),
        VMSTATE_STRUCT(host_data, ATIVGAState, 0,
                       vmstate_ati_host_data, ATIHostDataState),
        VMSTATE_UINT8_ARRAY(host_data.pending, ATIVGAState, 3),
        VMSTATE_UINT8(host_data.pending_count, ATIVGAState),
        VMSTATE_UNUSED(4),                      /* rbbm_guicntl */
        VMSTATE_UINT32(regs.clr_cmp_cntl, ATIVGAState),
        VMSTATE_UINT32(regs.clr_cmp_clr_src, ATIVGAState),
        VMSTATE_UINT32(regs.clr_cmp_clr_dst, ATIVGAState),
        VMSTATE_UINT32(regs.clr_cmp_mask, ATIVGAState),
        VMSTATE_UINT32(regs.brush_y_x, ATIVGAState),
        VMSTATE_UINT32_ARRAY(regs.brush_data, ATIVGAState, 64),
        VMSTATE_UNUSED(ATI_VGA_V10_R100_3D_BYTES),
        VMSTATE_UNUSED(ATI_VGA_V10_FOG_BYTES),
        VMSTATE_UINT32(crtc_offset_active, ATIVGAState),
        VMSTATE_UINT32(crtc_pitch_active, ATIVGAState),
        VMSTATE_INT64(crtc_frame_elapsed_ns, ATIVGAState),
        VMSTATE_UINT32(crtc_frame, ATIVGAState),
        VMSTATE_UINT16(crtc_vline, ATIVGAState),
        VMSTATE_BOOL(crtc_vblank_save, ATIVGAState),
        VMSTATE_BOOL(crtc_fix_vsync_timing, ATIVGAState),
        VMSTATE_UINT32(regs.clock_cntl_index, ATIVGAState),
        VMSTATE_UINT32_ARRAY(regs.pll, ATIVGAState, ATI_PLL_REG_COUNT),
        VMSTATE_UNUSED(8),                      /* DAC_EXT_CNTL, _MACRO_CNTL */
        VMSTATE_UNUSED(ATI_VGA_V10_SCALER_BYTES),
        VMSTATE_UINT32_ARRAY(regs.pll_active, ATIVGAState, 5),
        VMSTATE_BOOL(regs.pll_pending, ATIVGAState),
        VMSTATE_UINT32_ARRAY(regs.bres, ATIVGAState, 3),
        VMSTATE_UINT32_ARRAY(regs.trail, ATIVGAState, 4),
        VMSTATE_UINT32_ARRAY(regs.scale, ATIVGAState, 9),
        VMSTATE_UINT32(regs.scale_3d_cntl, ATIVGAState),
        VMSTATE_UINT32(regs.scale_3d_datatype, ATIVGAState),
        VMSTATE_UINT8(crtc_tile_line_active, ATIVGAState),
        VMSTATE_UNUSED(ATI_VGA_V10_SURFACE_BYTES),
        VMSTATE_STRUCT(cce, ATIVGAState, 0, vmstate_ati_cce, ATICCEState),
        VMSTATE_TIMER(cce_timer, ATIVGAState),
        VMSTATE_STRUCT(bbi2c, ATIVGAState, 0,
                       vmstate_ati_bitbang_i2c, bitbang_i2c_interface),
        VMSTATE_TIMER(vblank_timer, ATIVGAState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_ati_vga_amcgpio,
        NULL
    },
};

static void ati_vga_realize(PCIDevice *dev, Error **errp)
{
    ERRP_GUARD();
    ATIVGAState *s = ATI_VGA(dev);
    VGACommonState *vga = &s->vga;
    I2CBus *i2cbus;

    /* PCI core fills in the class default after the device realizes. */
    s->default_rom = dev->romfile == NULL;

#ifndef CONFIG_PIXMAN
    if (s->use_pixman != 0) {
        warn_report("x-pixman != 0, not effective without PIXMAN");
    }
#endif

    if (s->model) {
        int i;
        for (i = 0; i < ARRAY_SIZE(ati_model_aliases); i++) {
            if (!strcmp(s->model, ati_model_aliases[i].name)) {
                s->dev_id = ati_model_aliases[i].dev_id;
                break;
            }
        }
        if (i >= ARRAY_SIZE(ati_model_aliases)) {
            if (ati_is_radeon_model(s->model)) {
                error_setg(errp, "ati-vga model %s is a Radeon, which is the "
                           "radeon device now", s->model);
                error_append_hint(errp, "Use -device radeon,model=%s or "
                                  "-vga radeon instead.\n", s->model);
                return;
            }
            warn_report("Unknown ATI VGA model name, "
                        "using default rage128p");
        }
    }
    if (s->dev_id != PCI_DEVICE_ID_ATI_RAGE128_PF) {
        if (ati_is_radeon_device_id(s->dev_id)) {
            error_setg(errp, "ati-vga device id 0x%04x is a Radeon, which is "
                       "the radeon device now", s->dev_id);
            error_append_hint(errp, "Use -device radeon or -vga radeon "
                              "instead.\n");
        } else {
            error_setg(errp, "Unknown ATI VGA device id, "
                       "only 0x5046 is supported");
        }
        return;
    }
    pci_set_word(dev->config + PCI_DEVICE_ID, s->dev_id);

    /* init vga bits */
    if (!vga_common_init(vga, OBJECT(s), errp)) {
        return;
    }
    vga->vbe_legacy_mode_switch = true;
    vga->vbe_keep_legacy_regs = true;
    vga_init(vga, OBJECT(s), pci_address_space(dev),
             pci_address_space_io(dev), true);
    vga->con = qemu_graphic_console_create(DEVICE(s), 0, &ati_graphic_ops, s);
    if (s->cursor_guest_mode) {
        vga->cursor_invalidate = ati_cursor_invalidate;
        vga->cursor_draw_line = ati_cursor_draw_line;
        ati_cursor_hide_host(s);
    }

    /* ddc, edid */
    i2cbus = i2c_init_bus(DEVICE(s), "ati-vga.ddc");
    bitbang_i2c_init(&s->bbi2c, i2cbus);
    i2c_slave_set_address(I2C_SLAVE(&s->i2cddc), 0x50);
    qdev_realize(DEVICE(&s->i2cddc), BUS(i2cbus), &error_abort);

    /* mmio register space */
    memory_region_init_io(&s->mm, OBJECT(s), &ati_mm_ops, s,
                          "ati.mmregs", ATI_RAGE128_MMIO_SIZE);
    /* io space is alias to beginning of mmregs */
    memory_region_init_alias(&s->io, OBJECT(s), "ati.io", &s->mm, 0, 0x100);

    /*
     * The framebuffer is at the beginning of the linear aperture, aperture
     * 0, and again in its upper half, aperture 1, when it fits there. The
     * Open Firmware FCode of Apple's Rage 128 cards and Mac OS X put the
     * frame buffer in aperture 1, which swaps bytes as APER_1_ENDIAN says.
     */
    if (!s->linear_aper_sz) {
        s->linear_aper_sz = ATI_RAGE128_LINEAR_APER_SIZE;
    }
    if (s->linear_aper_sz > 256 * MiB) {
        error_setg(errp, "x-linear-aper-size is too large (maximum 256 MiB)");
        return;
    }
    if (s->linear_aper_sz < 16 * MiB) {
        error_setg(errp, "x-linear-aper-size is too small (minimum 16 MiB)");
        return;
    }
    if (!is_power_of_2(s->linear_aper_sz)) {
        error_setg(errp, "x-linear-aper-size must be a power of two");
        return;
    }
    memory_region_init(&s->linear_aper, OBJECT(dev), "ati-linear-aperture0",
                       s->linear_aper_sz);
    memory_region_add_subregion(&s->linear_aper, 0, &vga->vram);
    if (vga->vram_size <= s->linear_aper_sz / 2) {
        memory_region_init_alias(&s->aper1, OBJECT(dev), "ati-aperture1",
                                 &vga->vram, 0, vga->vram_size);
        memory_region_add_subregion(&s->linear_aper, s->linear_aper_sz / 2,
                                    &s->aper1);
    }

    pci_register_bar(dev, 0, PCI_BASE_ADDRESS_MEM_PREFETCH, &s->linear_aper);
    pci_register_bar(dev, 1, PCI_BASE_ADDRESS_SPACE_IO, &s->io);
    pci_register_bar(dev, 2, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->mm);

    /*
     * On an AGP bus, such as mac99's, the card is an AGP one unless
     * agp=off: the Rage 128 Pro's AGP capability, at 0x50 as on the real
     * card, and the bridge's GART (its "agp-aperture" link) for its AGP
     * transfers. Mac OS 9's ATI drivers take the AGP memory of an AGP card
     * from the system's AGP services.
     */
    {
        Object *host = OBJECT(BUS(pci_get_bus(dev))->parent);
        Object *gart = object_property_get_link(host, "agp-aperture", NULL);

        s->agp = s->agp_mode == ON_OFF_AUTO_ON ||
                 (s->agp_mode == ON_OFF_AUTO_AUTO && gart);
        if (s->agp && gart) {
            address_space_init(&s->agp_as, MEMORY_REGION(gart), "ati-agp");
            s->agp_gart = true;
        }
    }
    if (s->agp) {
        int cap = pci_add_capability(dev, PCI_CAP_ID_AGP, ATI_AGP_CAP,
                                     PCI_AGP_SIZEOF, errp);
        if (cap < 0) {
            return;
        }
        /* AGP 2.0: 1x, 2x and 4x, side band addressing, 32 requests */
        pci_set_byte(dev->config + cap + PCI_AGP_VERSION, 0x20);
        pci_set_long(dev->config + cap + PCI_AGP_STATUS,
                     (31u << 24) | PCI_AGP_STATUS_SBA | PCI_AGP_STATUS_RATE4 |
                     PCI_AGP_STATUS_RATE2 | PCI_AGP_STATUS_RATE1);
        pci_set_long(dev->wmask + cap + PCI_AGP_COMMAND,
                     PCI_AGP_COMMAND_RQ_MASK | PCI_AGP_COMMAND_SBA |
                     PCI_AGP_COMMAND_AGP | PCI_AGP_COMMAND_FW |
                     PCI_AGP_COMMAND_RATE4 | PCI_AGP_COMMAND_RATE2 |
                     PCI_AGP_COMMAND_RATE1);
    }

    /* Primary CRTC, software and GUI-idle interrupt sources are modeled. */
    dev->config[PCI_INTERRUPT_PIN] = 1;
    timer_init_ns(&s->vblank_timer, QEMU_CLOCK_VIRTUAL, ati_crtc_event, s);
    ati_cce_init(s);
}

static void ati_vga_reset(DeviceState *dev)
{
    ATIVGAState *s = ATI_VGA(dev);

    timer_del(&s->vblank_timer);
    i2c_end_transfer(s->bbi2c.bus);
    bitbang_i2c_init(&s->bbi2c, s->bbi2c.bus);
    s->bbi2c.state = STOPPED;
    s->bbi2c.buffer = 0;
    s->bbi2c.current_addr = -1;

    /* Reset mutable MMIO state, then apply the modeled device defaults. */
    memset(&s->regs, 0, sizeof(s->regs));
    /* colour compare looks at every bit until a driver says otherwise */
    s->regs.clr_cmp_mask = UINT32_MAX;
    /*
     * Reset PLL dividers, so drivers that work out the clocks from them
     * don't divide by zero. They are not active until the guest programs
     * the PLL.
     */
    s->regs.pll[PPLL_REF_DIV] = 12;
    s->regs.pll[PPLL_DIV_3] = 0x00030060;
    s->regs.pll[P2PLL_REF_DIV] = 12;
    s->regs.pll[X_MPLL_REF_FB_DIV] = 0x0058580c;
    s->crtc_frame_start_ns = 0;
    s->crtc_frame_elapsed_ns = 0;
    s->crtc_frame = 0;
    s->crtc_event_line = 0;
    s->crtc_vline = 0;
    s->crtc_vblank_save = false;
    s->crtc_fix_vsync_timing = true;
    s->crtc_offset_active = 0;
    s->crtc_pitch_active = 0;
    s->crtc_tile_line_active = 0;
    s->regs.crtc_gen_cntl = ATI_CRTC_GEN_CNTL_RESET;
    s->regs.gen_int_status = ATI_RAGE128_GEN_INT_STATUS_RESET;
    s->regs.crtc_ext_cntl = ATI_RAGE128_CRTC_EXT_CNTL_RESET;
    s->regs.dac_cntl = ATI_RAGE128_DAC_CNTL_RESET;
    s->regs.gpio_vga_ddc = BIT(8) | BIT(9);
    s->regs.gpio_dvi_ddc = BIT(8) | BIT(9);
    s->regs.gpio_monid = BIT(9) | BIT(10);
    ati_cursor_commit(s);
    ati_vga_update_irq(s);

    /* a reset turns AGP off until a driver enables it again */
    if (s->agp) {
        pci_set_long(s->dev.config + ATI_AGP_CAP + PCI_AGP_COMMAND, 0);
    }

    /* reset vga */
    vga_common_reset(&s->vga);
    s->mode = VGA_MODE;
    s->vga.big_endian_fb = s->vga.default_endian_fb;
    s->vga.force_shadow = false;
    s->cursor_width = 0;
    s->cursor_height = 0;
    s->cursor_x_offset = 0;
    s->cursor_offset = 0;
    s->cursor_image_valid = false;
    s->cursor_host_visible = false;
    s->cursor_host_x = 0;
    s->cursor_host_y = 0;
    ati_cursor_hide_host(s);
    if (!s->cursor_guest_mode) {
        qemu_console_set_mouse(s->vga.con, 0, 0, false);
    }

    memset(&s->host_data, 0, sizeof(s->host_data));
    if (!s->blt_row_buffer_busy) {
        g_clear_pointer(&s->blt_row_buffer, g_free);
        s->blt_row_buffer_size = 0;
    }
    ati_cce_reset(s);
    qemu_console_hw_invalidate(s->vga.con);
}

static void ati_vga_exit(PCIDevice *dev)
{
    ATIVGAState *s = ATI_VGA(dev);

    timer_del(&s->vblank_timer);
    timer_del(&s->cce_timer);
    qemu_graphic_console_close(s->vga.con);
    cursor_unref(s->cursor);
    s->cursor = NULL;
    g_clear_pointer(&s->blt_row_buffer, g_free);
    s->blt_row_buffer_size = 0;
}

static const Property ati_vga_properties[] = {
    DEFINE_PROP_UINT32("vgamem_mb", ATIVGAState, vga.vram_size_mb, 16),
    DEFINE_PROP_STRING("model", ATIVGAState, model),
    DEFINE_PROP_UINT16("x-device-id", ATIVGAState, dev_id,
                       PCI_DEVICE_ID_ATI_RAGE128_PF),
    DEFINE_PROP_BOOL("guest_hwcursor", ATIVGAState, cursor_guest_mode, false),
    /* this is a debug option, prefer PROP_UINT over PROP_BIT for simplicity */
    DEFINE_PROP_UINT8("x-pixman", ATIVGAState, use_pixman, DEFAULT_X_PIXMAN),
    DEFINE_PROP_UINT64("x-linear-aper-size", ATIVGAState, linear_aper_sz, 0),
    DEFINE_PROP_ON_OFF_AUTO("agp", ATIVGAState, agp_mode, ON_OFF_AUTO_AUTO),
    DEFINE_EDID_PROPERTIES(ATIVGAState, i2cddc.edid_info),
};

static void ati_vga_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);

    device_class_set_legacy_reset(dc, ati_vga_reset);
    device_class_set_props(dc, ati_vga_properties);
    dc->vmsd = &vmstate_ati_vga;
    dc->hotpluggable = false;
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);

    k->class_id = PCI_CLASS_DISPLAY_VGA;
    k->vendor_id = PCI_VENDOR_ID_ATI;
    k->device_id = PCI_DEVICE_ID_ATI_RAGE128_PF;
    k->romfile = "vgabios-ati.bin";
    k->realize = ati_vga_realize;
    k->exit = ati_vga_exit;
}

static void ati_vga_init(Object *o)
{
    ATIVGAState *s = ATI_VGA(o);

    object_initialize_child(o, "edid", &s->i2cddc, TYPE_I2CDDC);
    object_property_set_description(o, "x-pixman", "Use pixman for: "
                                    "1: fill, 2: blit");
}

static const TypeInfo ati_vga_info = {
    .name = TYPE_ATI_VGA,
    .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(ATIVGAState),
    .class_init = ati_vga_class_init,
    .instance_init = ati_vga_init,
    .interfaces = (const InterfaceInfo[]) {
          { INTERFACE_CONVENTIONAL_PCI_DEVICE },
          { },
    },
};

static void ati_vga_register_types(void)
{
    type_register_static(&ati_vga_info);
}

type_init(ati_vga_register_types)
