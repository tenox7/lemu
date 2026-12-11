/*
 * ATI Rage128 Concurrent Command Engine
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Register and command interfaces follow the public Linux and X.Org drivers.
 * Technical references are listed in docs/devel/gpu-emulation-provenance.rst.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "ati_int.h"
#include "ati_regs.h"
#include "trace.h"

#define CCE_GART_BASE (32 * MiB)
#define CCE_GART_SIZE (32 * MiB)
#define CCE_AGP_SIZE (256 * MiB)    /* the largest AGP_CNTL aperture */
#define CCE_MAX_WORDS (1U << 20)
#define CCE_MAX_BLIT_WORK (2ULL * ATI_2D_MAX_PIXELS)
#define CCE_SLICE_DELAY_NS 1000
#define CCE_SCRATCH0 0x15e0

static uint32_t *cce_register(ATICCEState *c, hwaddr addr)
{
    switch (addr) {
    case PCI_GART_PAGE: return &c->pci_gart_page;
    case AGP_BASE: return &c->agp_base;
    case AGP_CNTL: return &c->agp_cntl;
    case PM4_BUFFER_OFFSET: return &c->buffer_offset;
    case PM4_BUFFER_CNTL: return &c->buffer_cntl;
    case PM4_BUFFER_WM_CNTL: return &c->buffer_wm_cntl;
    case PM4_BUFFER_DL_RPTR_ADDR: return &c->rptr_addr;
    case PM4_BUFFER_DL_RPTR: return &c->rptr;
    case PM4_BUFFER_DL_WPTR: return &c->wptr;
    case PM4_IW_INDOFF: return &c->ind_offset;
    case PM4_IW_INDSIZE: return &c->ind_size;
    case PM4_MICRO_CNTL: return &c->micro_cntl;
    case GEN_RESET_CNTL: return &c->gen_reset_cntl;
    case CCE_SCRATCH0 ... CCE_SCRATCH0 + 5 * 4:
        return &c->scratch[(addr - CCE_SCRATCH0) / 4];
    default: return NULL;
    }
}

static uint32_t cce_status(const ATIVGAState *s)
{
    const ATICCEState *c = &s->cce;
    uint32_t status;

    switch (c->buffer_cntl >> 28) {
    case 1:
    case 2:
        status = 192;
        break;
    case 3:
    case 4:
        status = 128;
        break;
    case 5:
    case 6:
    case 7:
    case 8:
    case 15:
        status = 64;
        break;
    default:
        status = 0;
        break;
    }
    /* The end-of-stream flag is not part of the producer index. */
    if (c->processing || c->stream_count ||
        c->rptr != (c->wptr & ~PM4_BUFFER_DL_DONE)) {
        status |= PM4_STAT_BUSY;
    }
    if (s->host_data.active) {
        status |= BIT(31);
    }
    return status;
}

bool ati_cce_consume_work(ATIVGAState *s, uint64_t work, bool blit)
{
    ATICCEState *c = &s->cce;
    uint64_t *budget = blit ? &c->blit_budget : &c->command_budget;

    if (!c->processing) {
        return true;
    }
    if (work > *budget) {
        *budget = 0;
        c->budget_exhausted = true;
        return false;
    }
    *budget -= work;
    return true;
}

/* AGP is on: a driver set AGP_ENABLE in the card's AGP command register */
static bool ati_agp_enabled(ATIVGAState *s)
{
    return s->agp && (pci_get_long(s->dev.config + ATI_AGP_CAP +
                                   PCI_AGP_COMMAND) & PCI_AGP_COMMAND_AGP);
}

/*
 * A dword of the AGP aperture, at bus address bus: through the AGP bridge's
 * GART when the card is on an AGP bus with one, onto the bus otherwise
 */
static bool cce_agp_read(ATIVGAState *s, hwaddr bus, uint32_t *value)
{
    uint32_t raw;

    if (s->agp_gart) {
        if (address_space_read(&s->agp_as, bus, MEMTXATTRS_UNSPECIFIED,
                               &raw, sizeof(raw)) != MEMTX_OK) {
            return false;
        }
    } else if (pci_dma_read(&s->dev, bus, &raw, sizeof(raw)) != MEMTX_OK) {
        return false;
    }
    *value = le32_to_cpu(raw);
    return true;
}

static bool cce_read_word_at(ATIVGAState *s, uint64_t addr, uint32_t *value);

/* a dword of a command stream, at card address addr */
static bool cce_read_word(ATIVGAState *s, uint64_t addr, uint32_t *value)
{
    bool ok = cce_read_word_at(s, addr, value);

    trace_ati_cce_read(addr, ok, ok ? *value : 0);
    return ok;
}

static bool cce_read_word_at(ATIVGAState *s, uint64_t addr, uint32_t *value)
{
    uint32_t entry, raw;
    uint64_t table;

    if ((addr & 3) || !ati_cce_consume_work(s, 1, false)) {
        return false;
    }
    if (addr < CCE_GART_BASE) {
        if (addr + 4 > s->vga.vram_size) {
            return false;
        }
        *value = ldl_le_p(s->vga.vram_ptr + addr);
        return true;
    }
    if ((s->cce.pci_gart_page & 1) || ati_agp_enabled(s)) {
        /*
         * With AGP on, or the PCI GART off, what the card has above its
         * video memory is the AGP aperture from AGP_BASE, as the r128
         * drivers lay it out. ATI's Mac OS 9 drivers keep their indirect
         * buffers there once the system's AGP services give them AGP
         * memory, and leave PCI_GART_PAGE and AGP_BASE at 0: the Power
         * Mac's AGP aperture starts at bus address 0.
         */
        if (!s->agp || addr >= CCE_GART_BASE + CCE_AGP_SIZE) {
            return false;
        }
        return cce_agp_read(s, (hwaddr)s->cce.agp_base +
                               (addr - CCE_GART_BASE), value);
    }
    if (addr >= CCE_GART_BASE + CCE_GART_SIZE) {
        return false;
    }
    addr -= CCE_GART_BASE;
    table = s->cce.pci_gart_page & ~0xfffU;
    if (pci_dma_read(&s->dev, table + (addr >> 12) * 4,
                     &entry, sizeof(entry)) != MEMTX_OK) {
        return false;
    }
    addr = (le32_to_cpu(entry) & ~0xfffU) | (addr & 0xfff);
    if (pci_dma_read(&s->dev, addr, &raw, sizeof(raw)) != MEMTX_OK) {
        return false;
    }
    *value = le32_to_cpu(raw);
    return true;
}

static bool cce_stream_read(ATIVGAState *s, ATICCEStream *stream,
                            uint32_t *value)
{
    if (!stream->remaining ||
        !cce_read_word(s, stream->base + (uint64_t)stream->pos * 4, value)) {
        return false;
    }
    stream->pos = (stream->pos + 1) & stream->mask;
    stream->remaining--;
    return true;
}

static unsigned int cce_packet_count(uint32_t header)
{
    unsigned int type = header >> 30;

    return type == 2 ? 0 : type == 1 ? 2 : extract32(header, 16, 14) + 1;
}

/*
 * Type 3 packets: the 2D ones that Apple's Rage 128 drivers and the X.Org
 * r128 driver send, laid out as on the Radeon. The packet is gathered in
 * pkt3[] and runs when its last dword arrives.
 */
#define CP3_NOP                 0x10
#define CP3_CNTL_PAINT          0x91
#define CP3_CNTL_BITBLT         0x92
#define CP3_CNTL_HOSTDATA_BLT   0x94
#define CP3_CNTL_PAINT_MULTI    0x9a
#define CP3_CNTL_BITBLT_MULTI   0x9b
#define CP3_CNTL_TRANS_BITBLT   0x9c

#define GMC_BRUSH(g)            (((g) >> 4) & 0xf)
#define GMC_DST_TYPE(g)         (((g) >> 8) & 0xf)
#define GMC_SRC_DT(g)           (((g) >> 12) & 3)
#define GMC_LD_BRUSH_YX         BIT(31)

static bool cce_pkt3_known(uint32_t header)
{
    switch (extract32(header, 8, 8)) {
    case CP3_NOP:
    case CP3_CNTL_PAINT:
    case CP3_CNTL_BITBLT:
    case CP3_CNTL_PAINT_MULTI:
    case CP3_CNTL_BITBLT_MULTI:
    case CP3_CNTL_TRANS_BITBLT:
        return cce_packet_count(header) <= ATI_CCE_PKT3_MAX;
    case CP3_CNTL_HOSTDATA_BLT:
        return true;    /* its data goes to the blit as it comes */
    default:
        return false;
    }
}

/* the dwords of the DP_GUI_MASTER_CNTL settings at the start of d */
static uint32_t cce_settings_dwords(const uint32_t *d, uint32_t n)
{
    uint32_t gui, brush, dst;

    if (!n) {
        return 0;
    }
    gui = d[0];
    dst = GMC_DST_TYPE(gui);
    if (dst < DST_8BPP || dst > DST_32BPP) {
        return 0;
    }
    switch (GMC_BRUSH(gui)) {
    case 0:     /* 8x8 mono: background, foreground, bitmap */
        brush = 4;
        break;
    case 1:     /* 8x8 mono, transparent background */
        brush = 3;
        break;
    case 10:    /* 8x8 colour */
        if (dst == DST_24BPP) {
            return 0;
        }
        brush = 16 * (dst == DST_8BPP ? 1 : dst == DST_32BPP ? 4 : 2);
        break;
    case 13:    /* solid colour */
    case 14:    /* solid line */
        brush = 1;
        break;
    case 15:    /* none */
        brush = 0;
        break;
    default:
        return 0;
    }
    n = 1 + !!(gui & GMC_SRC_PITCH_OFFSET_CNTL) +
        !!(gui & GMC_DST_PITCH_OFFSET_CNTL) + !!(gui & GMC_SRC_CLIPPING) +
        2 * !!(gui & GMC_DST_CLIPPING) + brush + !!(gui & GMC_LD_BRUSH_YX);
    return n;
}

static void cce_settings_apply(ATIVGAState *s, const uint32_t *d)
{
    uint32_t gui = d[0], i = 1, k, brush = 0;

    ati_mmio_write(s, DP_GUI_MASTER_CNTL, gui, 4);
    if (gui & GMC_SRC_PITCH_OFFSET_CNTL) {
        ati_mmio_write(s, SRC_PITCH_OFFSET, d[i++], 4);
    }
    if (gui & GMC_DST_PITCH_OFFSET_CNTL) {
        ati_mmio_write(s, DST_PITCH_OFFSET, d[i++], 4);
    }
    if (gui & GMC_SRC_CLIPPING) {
        ati_mmio_write(s, SRC_SC_BOTTOM_RIGHT, d[i++], 4);
    }
    if (gui & GMC_DST_CLIPPING) {
        ati_mmio_write(s, SC_TOP_LEFT, d[i++], 4);
        ati_mmio_write(s, SC_BOTTOM_RIGHT, d[i++], 4);
    }
    switch (GMC_BRUSH(gui)) {
    case 0:
        ati_mmio_write(s, DP_BRUSH_BKGD_CLR, d[i], 4);
        ati_mmio_write(s, DP_BRUSH_FRGD_CLR, d[i + 1], 4);
        ati_mmio_write(s, BRUSH_DATA0, d[i + 2], 4);
        ati_mmio_write(s, BRUSH_DATA0 + 4, d[i + 3], 4);
        brush = 4;
        break;
    case 1:
        ati_mmio_write(s, DP_BRUSH_FRGD_CLR, d[i], 4);
        ati_mmio_write(s, BRUSH_DATA0, d[i + 1], 4);
        ati_mmio_write(s, BRUSH_DATA0 + 4, d[i + 2], 4);
        brush = 3;
        break;
    case 10:
        brush = cce_settings_dwords(d, UINT32_MAX) - i -
                !!(gui & GMC_LD_BRUSH_YX);
        for (k = 0; k < brush; k++) {
            ati_mmio_write(s, BRUSH_DATA0 + k * 4, d[i + k], 4);
        }
        break;
    case 13:
    case 14:
        ati_mmio_write(s, DP_BRUSH_FRGD_CLR, d[i], 4);
        brush = 1;
        break;
    }
    i += brush;
    if (gui & GMC_LD_BRUSH_YX) {
        ati_mmio_write(s, BRUSH_Y_X, d[i], 4);
    }
}

/* the colours of a monochrome source follow the settings */
static uint32_t cce_mono_dwords(uint32_t gui)
{
    return GMC_SRC_DT(gui) < 2 ? 2 : 0;
}

static void cce_mono_apply(ATIVGAState *s, uint32_t gui, const uint32_t *d)
{
    if (cce_mono_dwords(gui)) {
        ati_mmio_write(s, DP_SRC_FRGD_CLR, d[0], 4);
        ati_mmio_write(s, DP_SRC_BKGD_CLR, d[1], 4);
    }
}

/* the first pixel drawn of a rectangle whose top left corner is xy */
static uint32_t cce_xy(ATIVGAState *s, uint32_t xy, uint32_t wh)
{
    int x = sextract32(xy, 16, 14);
    int y = sextract32(xy, 0, 14);
    unsigned int w = extract32(wh, 16, 14);
    unsigned int h = extract32(wh, 0, 14);

    if (!(s->regs.dp_cntl & DST_X_LEFT_TO_RIGHT) && w) {
        x += w - 1;
    }
    if (!(s->regs.dp_cntl & DST_Y_TOP_TO_BOTTOM) && h) {
        y += h - 1;
    }
    return ((uint32_t)x & 0x3fff) << 16 | ((uint32_t)y & 0x3fff);
}

/*
 * CNTL_PAINT_MULTI gives each rectangle as X:Y and W:H; CNTL_PAINT gives
 * its top left and bottom right (not drawn) corners as Y:X.
 */
static void cce_paint(ATIVGAState *s, uint8_t op, const uint32_t *d,
                      uint32_t n)
{
    uint32_t st = cce_settings_dwords(d, n), i;

    if (!st || st > n) {
        return;
    }
    if (n == st) {
        cce_settings_apply(s, d);
        return;
    }
    i = st + cce_mono_dwords(d[0]);
    if (n < i + 2 || (n - i) % 2) {
        return;
    }
    cce_settings_apply(s, d);
    cce_mono_apply(s, d[0], d + st);
    for (; i < n; i += 2) {
        uint32_t xy = d[i], wh = d[i + 1];

        if (op == CP3_CNTL_PAINT) {
            int y1 = sextract32(xy, 16, 16), x1 = sextract32(xy, 0, 16);
            int y2 = sextract32(wh, 16, 16), x2 = sextract32(wh, 0, 16);

            if (x2 <= x1 || y2 <= y1) {
                continue;
            }
            xy = (uint32_t)(x1 & 0xffff) << 16 | (y1 & 0xffff);
            wh = (uint32_t)(x2 - x1) << 16 | (y2 - y1);
        }
        ati_mmio_write(s, DST_X_Y, cce_xy(s, xy, wh), 4);
        ati_mmio_write(s, DST_WIDTH_HEIGHT, wh, 4);
    }
}

/*
 * Each rectangle of a BITBLT packet: the top left corners of the source
 * and the destination, then the size. The blit picks its directions, so
 * that an overlapping source and destination copy as a whole.
 */
static void cce_bitblt(ATIVGAState *s, uint8_t op, const uint32_t *d,
                       uint32_t n)
{
    uint32_t st = cce_settings_dwords(d, n), i, mono;
    uint32_t extra = op == CP3_CNTL_TRANS_BITBLT ? 3 : 0;

    if (!st || st > n) {
        return;
    }
    mono = cce_mono_dwords(d[0]);
    if (mono && n >= st + extra + 3 && !((n - st - extra) % 3)) {
        mono = 0;
    }
    i = st + mono;
    if (n < i + extra + 3 || (n - i - extra) % 3) {
        return;
    }
    cce_settings_apply(s, d);
    if (mono) {
        cce_mono_apply(s, d[0], d + st);
    }
    if (extra) {
        ati_mmio_write(s, CLR_CMP_CNTL, d[i++], 4);
        ati_mmio_write(s, CLR_CMP_CLR_SRC, d[i++], 4);
        ati_mmio_write(s, CLR_CMP_CLR_DST, d[i++], 4);
    }
    for (; i < n; i += 3) {
        uint32_t dp_cntl = s->regs.dp_cntl;
        int sx = sextract32(d[i], 16, 14), sy = sextract32(d[i], 0, 14);
        int dx = sextract32(d[i + 1], 16, 14);
        int dy = sextract32(d[i + 1], 0, 14);

        s->regs.dp_cntl &= ~(DST_X_LEFT_TO_RIGHT | DST_Y_TOP_TO_BOTTOM);
        s->regs.dp_cntl |= (dx > sx ? 0 : DST_X_LEFT_TO_RIGHT) |
                           (dy > sy ? 0 : DST_Y_TOP_TO_BOTTOM);
        ati_mmio_write(s, SRC_X_Y, cce_xy(s, d[i], d[i + 2]), 4);
        ati_mmio_write(s, DST_X_Y, cce_xy(s, d[i + 1], d[i + 2]), 4);
        ati_mmio_write(s, DST_WIDTH_HEIGHT, d[i + 2], 4);
        s->regs.dp_cntl = dp_cntl;
    }
}

/*
 * A dword of a CNTL_HOSTDATA_BLT packet: the settings, the source's
 * foreground and background colours, the destination's Y:X and H:W and a
 * count of the data dwords, as the Linux radeon driver lays it out; then
 * the data, which goes to the host data blit that the destination starts.
 * ATI's Mac OS 9 drivers draw their text with it.
 */
static void cce_hostdata_word(ATIVGAState *s, uint32_t n, uint32_t index,
                              uint32_t value)
{
    ATICCEState *c = &s->cce;
    uint32_t st, hdr;

    if (index < ATI_CCE_PKT3_MAX) {
        c->pkt3[index] = value;
    }
    st = cce_settings_dwords(c->pkt3, 1);
    hdr = st + 5;
    if (!st || hdr >= ATI_CCE_PKT3_MAX || hdr > n) {
        return;
    }
    if (index + 1 == hdr) {
        const uint32_t *d = c->pkt3 + st;
        uint32_t xy = (d[2] & 0xffff) << 16 | d[2] >> 16;
        uint32_t wh = (d[3] & 0xffff) << 16 | d[3] >> 16;

        cce_settings_apply(s, c->pkt3);
        ati_mmio_write(s, DP_SRC_FRGD_CLR, d[0], 4);
        ati_mmio_write(s, DP_SRC_BKGD_CLR, d[1], 4);
        ati_mmio_write(s, DST_X_Y, cce_xy(s, xy, wh), 4);
        ati_mmio_write(s, DST_WIDTH_HEIGHT, wh, 4);
    } else if (index >= hdr) {
        ati_host_data_write(s, value, index + 1 == n);
    }
}

/* a dword of a type 3 packet; the packet runs after its last one */
static void cce_pkt3_word(ATIVGAState *s, uint32_t header, uint32_t index,
                          uint32_t value)
{
    ATICCEState *c = &s->cce;
    uint32_t n = cce_packet_count(header);
    uint8_t op = extract32(header, 8, 8);

    if (op == CP3_CNTL_HOSTDATA_BLT) {
        cce_hostdata_word(s, n, index, value);
        return;
    }
    if (index >= ATI_CCE_PKT3_MAX) {
        return;
    }
    c->pkt3[index] = value;
    if (index + 1 != n) {
        return;
    }
    switch (op) {
    case CP3_CNTL_PAINT:
    case CP3_CNTL_PAINT_MULTI:
        cce_paint(s, op, c->pkt3, n);
        break;
    case CP3_CNTL_BITBLT:
    case CP3_CNTL_BITBLT_MULTI:
    case CP3_CNTL_TRANS_BITBLT:
        cce_bitblt(s, op, c->pkt3, n);
        break;
    }
}

/*
 * Registers a packet may not write: PM4_FIFO_DATA would feed the CCE from
 * inside the CCE, and MM_INDEX and MM_DATA reach it the same way (MM_DATA
 * with MM_INDEX at PM4_FIFO_DATA_EVEN), each word one level deeper, as many
 * as the guest likes.
 */
static bool cce_reg_forbidden(hwaddr reg)
{
    return reg >= ATI_RAGE128_MMIO_SIZE ||
           (reg >= PM4_FIFO_DATA_EVEN && reg <= PM4_FIFO_DATA_ODD + 3) ||
           reg <= MM_DATA + 3;
}

static bool cce_process_word(ATIVGAState *s, ATICCEStream *stream)
{
    ATICCEState *c = &s->cce;
    ATICCEStream next = *stream;
    uint64_t generation = s->cce_generation;
    uint32_t value;
    unsigned int type;
    hwaddr reg;

    if (!cce_stream_read(s, &next, &value) ||
        generation != s->cce_generation) {
        return false;
    }
    if (!stream->packet_count) {
        type = value >> 30;
        next.header = value;
        next.packet_count = cce_packet_count(value);
        next.packet_index = 0;
        if (next.packet_count > next.remaining) {
            return false;
        }
        if (type == 3 && !cce_pkt3_known(value)) {
            qemu_log_mask(LOG_UNIMP, "ati: unsupported CCE packet 0x%08x\n",
                          value);
            return false;
        }
        *stream = next;
        if (!next.packet_count && c->stream_count == 1 && !c->pio_run) {
            c->rptr = next.pos;
        }
        return true;
    }

    next.packet_index++;
    type = stream->header >> 30;
    if (type == 3) {
        *stream = next;
        cce_pkt3_word(s, stream->header, stream->packet_index - 1, value);
        return generation == s->cce_generation;
    }
    if (type == 1) {
        reg = extract32(stream->header, stream->packet_index * 11, 11) * 4;
    } else {
        reg = (stream->header & 0x7ffU) * 4;
        if (!(stream->header & BIT(15))) {
            reg += stream->packet_index * 4;
        }
    }
    if (cce_reg_forbidden(reg) || !ati_cce_consume_work(s, 1, false)) {
        return false;
    }
    if (reg == PM4_IW_INDSIZE) {
        unsigned int mode = c->buffer_cntl >> 28;

        if (mode < 3 || mode > 8 || value > CCE_MAX_WORDS ||
            c->stream_count == ARRAY_SIZE(c->streams)) {
            return false;
        }
        c->ind_size = value;
        *stream = next;
        c->streams[c->stream_count++] = (ATICCEStream) {
            .base = CCE_GART_BASE + (uint64_t)c->ind_offset,
            .remaining = value,
            .mask = UINT32_MAX,
        };
        return true;
    }

    ati_mmio_write(s, reg, value, 4);
    if (generation != s->cce_generation) {
        return false;
    }
    *stream = next;
    /* An operation that exceeded its own limit must not be replayed. */
    c->halted = c->budget_exhausted;
    return !c->halted;
}

static bool cce_enabled(const ATICCEState *c)
{
    unsigned int mode = c->buffer_cntl >> 28;

    return !c->halted && (c->micro_cntl & PM4_MICRO_FREERUN) &&
           mode >= 2 && mode <= 8 && !(mode & 1) &&
           (c->buffer_cntl & 0x07ffffff) < 20;
}

static void cce_schedule(ATIVGAState *s)
{
    if (cce_enabled(&s->cce)) {
        timer_mod(&s->cce_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + CCE_SLICE_DELAY_NS);
    }
}

static void cce_process_ring(ATIVGAState *s)
{
    ATICCEState *c = &s->cce;
    unsigned int order = c->buffer_cntl & 0x07ffffff;
    uint32_t wptr = c->wptr & ~PM4_BUFFER_DL_DONE;
    uint64_t generation = s->cce_generation;
    uint64_t command_work = CCE_MAX_WORDS;
    uint64_t blit_work = ATI_2D_MAX_PIXELS;
    uint32_t mask;

    if (c->processing) {
        return;
    }
    timer_del(&s->cce_timer);
    if (!cce_enabled(c)) {
        return;
    }
    mask = (1U << (order + 1)) - 1;
    if (c->rptr > mask || wptr > mask) {
        return;
    }
    if (!c->stream_count) {
        c->streams[0] = (ATICCEStream) {
            .base = c->buffer_offset,
            .pos = c->rptr,
            .mask = mask,
        };
        c->stream_count = 1;
    }
    c->processing = true;
    while (c->stream_count && generation == s->cce_generation) {
        ATICCEStream *stream = &c->streams[c->stream_count - 1];

        if (stream->packet_count &&
            stream->packet_index == stream->packet_count) {
            stream->packet_count = 0;
            stream->packet_index = 0;
            if (c->stream_count == 1) {
                c->rptr = stream->pos;
            }
        }
        if (c->stream_count == 1) {
            wptr = c->wptr & ~PM4_BUFFER_DL_DONE;
            if (wptr > mask) {
                break;
            }
            stream->remaining = (wptr - stream->pos) & mask;
        }
        if (!stream->remaining) {
            if (stream->packet_count) {
                break;
            }
            c->stream_count--;
            continue;
        }
        if (!cce_enabled(c)) {
            break;
        }
        if (!command_work || !blit_work) {
            cce_schedule(s);
            break;
        }
        /* Allow a pending HOST_DATA flush and a new draw in one write. */
        c->command_budget = CCE_MAX_WORDS;
        c->blit_budget = CCE_MAX_BLIT_WORK;
        c->budget_exhausted = false;
        if (!cce_process_word(s, stream)) {
            break;
        }
        command_work -= MIN(command_work, CCE_MAX_WORDS - c->command_budget);
        blit_work -= MIN(blit_work, CCE_MAX_BLIT_WORK - c->blit_budget);
    }
    c->processing = false;
    c->command_budget = 0;
    c->blit_budget = 0;
}

/*
 * The PIO modes (1, 3, 5, 7 and 15) take the packets of the primary
 * stream through PM4_FIFO_DATA_EVEN and _ODD; the indirect buffers that
 * they start (PM4_IW_INDOFF and PM4_IW_INDSIZE) are read from the GART
 * as in the bus master modes. Apple's Rage 128 drivers use mode 7.
 */
static bool cce_pio_mode(const ATICCEState *c)
{
    unsigned int mode = c->buffer_cntl >> 28;

    return mode == 15 || (mode <= 7 && (mode & 1));
}

/* run the indirect buffer a PIO packet started, and any that it starts */
static void cce_run_indirect(ATIVGAState *s)
{
    ATICCEState *c = &s->cce;
    uint64_t generation = s->cce_generation;
    uint64_t command_work = CCE_MAX_WORDS;
    uint64_t blit_work = ATI_2D_MAX_PIXELS;

    c->processing = true;
    c->pio_run = true;
    while (c->stream_count && generation == s->cce_generation) {
        ATICCEStream *stream = &c->streams[c->stream_count - 1];

        if (stream->packet_count &&
            stream->packet_index == stream->packet_count) {
            stream->packet_count = 0;
            stream->packet_index = 0;
        }
        if (!stream->remaining) {
            if (stream->packet_count) {
                break;
            }
            c->stream_count--;
            continue;
        }
        /*
         * As in the ring: the words and the pixels of all the buffers
         * together are limited, not only those of one word, or nested
         * buffers of big blits would hold the BQL for as long as they like
         */
        if (!command_work || !blit_work) {
            break;
        }
        c->command_budget = CCE_MAX_WORDS;
        c->blit_budget = CCE_MAX_BLIT_WORK;
        c->budget_exhausted = false;
        if (!cce_process_word(s, stream)) {
            break;
        }
        command_work -= MIN(command_work, CCE_MAX_WORDS - c->command_budget);
        blit_work -= MIN(blit_work, CCE_MAX_BLIT_WORK - c->blit_budget);
    }
    if (generation == s->cce_generation && c->stream_count) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "ati: CCE indirect buffer stopped early\n");
        memset(c->streams, 0, sizeof(c->streams));
        c->stream_count = 0;
    }
    c->halted = false;
    c->processing = false;
    c->pio_run = false;
    c->command_budget = 0;
    c->blit_budget = 0;
}

static void cce_pio_word(ATIVGAState *s, uint32_t value)
{
    ATICCEState *c = &s->cce;
    unsigned int type, index, mode;
    hwaddr reg;

    if (!c->pio_count) {
        type = value >> 30;
        if (type == 2) {
            return;
        }
        c->pio_header = value;
        c->pio_count = cce_packet_count(value);
        c->pio_index = 0;
        if (type == 3 && !cce_pkt3_known(value)) {
            qemu_log_mask(LOG_UNIMP, "ati: unsupported CCE packet 0x%08x\n",
                          value);
        }
        return;
    }
    type = c->pio_header >> 30;
    index = c->pio_index++;
    if (c->pio_index == c->pio_count) {
        c->pio_count = 0;
    }
    if (type == 3) {
        if (cce_pkt3_known(c->pio_header)) {
            cce_pkt3_word(s, c->pio_header, index, value);
        }
        return;
    }
    if (type == 1) {
        reg = extract32(c->pio_header, index * 11, 11) * 4;
    } else {
        reg = (c->pio_header & 0x7ffU) * 4;
        if (!(c->pio_header & BIT(15))) {
            reg += index * 4;
        }
    }
    if (cce_reg_forbidden(reg)) {
        return;
    }
    if (reg == PM4_IW_INDSIZE) {
        mode = c->buffer_cntl >> 28;
        if (mode < 3 || mode > 8 || value > CCE_MAX_WORDS || c->processing) {
            return;
        }
        c->ind_size = value;
        c->streams[0] = (ATICCEStream) {
            .base = CCE_GART_BASE + (uint64_t)c->ind_offset,
            .remaining = value,
            .mask = UINT32_MAX,
        };
        c->stream_count = 1;
        cce_run_indirect(s);
        return;
    }
    ati_mmio_write(s, reg, value, 4);
}

static void cce_resume(void *opaque)
{
    ATIVGAState *s = opaque;
    MemReentrancyGuard *guard = &DEVICE(s)->mem_reentrancy_guard;
    bool engaged = guard->engaged_in_io;

    guard->engaged_in_io = true;
    cce_process_ring(s);
    guard->engaged_in_io = engaged;
}

static void cce_discard_streams(ATIVGAState *s)
{
    timer_del(&s->cce_timer);
    memset(s->cce.streams, 0, sizeof(s->cce.streams));
    s->cce.stream_count = 0;
    s->cce.pio_count = 0;
    s->cce.halted = false;
    s->cce_generation++;
}

bool ati_cce_read(ATIVGAState *s, hwaddr addr, uint64_t *data,
                  unsigned int size)
{
    hwaddr base = addr & ~3ULL;
    uint32_t *reg, value;

    if ((addr & 3) + size > 4) {
        return false;
    }
    reg = cce_register(&s->cce, base);
    if (base == PM4_STAT) {
        value = cce_status(s);
    } else if (reg) {
        value = *reg;
    } else {
        return false;
    }
    *data = extract32(value, (addr & 3) * 8, size * 8);
    return true;
}

bool ati_cce_write(ATIVGAState *s, hwaddr addr, uint64_t data,
                   unsigned int size)
{
    hwaddr base = addr & ~3ULL;
    ATICCEState *c = &s->cce;
    uint32_t *reg;
    uint32_t old;

    if ((addr & 3) + size > 4) {
        return false;
    }
    if (base == PM4_FIFO_DATA_EVEN || base == PM4_FIFO_DATA_ODD) {
        if (size == 4 && cce_pio_mode(c)) {
            cce_pio_word(s, data);
        }
        return true;
    }
    reg = cce_register(c, base);
    if (!reg) {
        return base == PM4_STAT;
    }
    old = *reg;
    *reg = deposit32(old, (addr & 3) * 8, size * 8, data);
    if (base == GEN_RESET_CNTL && (c->gen_reset_cntl & SOFT_RESET_GUI)) {
        c->micro_cntl = 0;
        cce_discard_streams(s);
        memset(&s->host_data, 0, sizeof(s->host_data));
    } else {
        if (*reg != old && (base == PM4_BUFFER_OFFSET ||
                            base == PM4_BUFFER_CNTL ||
                            base == PM4_BUFFER_DL_RPTR)) {
            cce_discard_streams(s);
        }
        if (base == PM4_BUFFER_DL_WPTR || base == PM4_MICRO_CNTL ||
            base == PM4_BUFFER_CNTL || base == PM4_BUFFER_OFFSET ||
            base == PM4_BUFFER_DL_RPTR) {
            if (c->processing) {
                cce_schedule(s);
            } else {
                cce_process_ring(s);
            }
        }
    }
    return true;
}

void ati_cce_reset(ATIVGAState *s)
{
    timer_del(&s->cce_timer);
    memset(&s->cce, 0, sizeof(s->cce));
    s->cce_generation++;
}

void ati_cce_init(ATIVGAState *s)
{
    timer_init_ns(&s->cce_timer, QEMU_CLOCK_VIRTUAL, cce_resume, s);
}

int ati_cce_post_load(ATIVGAState *s)
{
    ATICCEState *c = &s->cce;
    unsigned int order = c->buffer_cntl & 0x07ffffff;

    s->cce_generation++;
    c->processing = false;
    c->command_budget = c->blit_budget = 0;
    c->budget_exhausted = false;
    c->pio_run = false;
    if (c->pio_count && (c->pio_index >= c->pio_count ||
                         c->pio_count != cce_packet_count(c->pio_header))) {
        return -EINVAL;
    }
    if (c->stream_count > ARRAY_SIZE(c->streams) ||
        (c->stream_count && order >= 20)) {
        return -EINVAL;
    }
    for (unsigned int i = 0; i < c->stream_count; i++) {
        const ATICCEStream *stream = &c->streams[i];
        uint32_t mask = i ? UINT32_MAX : (1U << (order + 1)) - 1;

        if (stream->mask != mask ||
            stream->pos > mask || stream->remaining > mask ||
            stream->packet_index > stream->packet_count ||
            (stream->packet_count &&
             (stream->packet_count != cce_packet_count(stream->header) ||
              ((stream->header >> 30) == 3 &&
               !cce_pkt3_known(stream->header)))) ||
            (i && (stream->pos > CCE_MAX_WORDS ||
                   stream->remaining > CCE_MAX_WORDS - stream->pos)) ||
            (!i && (stream->base != c->buffer_offset || c->rptr > mask))) {
            return -EINVAL;
        }
    }
    return 0;
}

static const VMStateDescription vmstate_ati_cce_stream = {
    .name = "ati-vga/cce/stream",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(base, ATICCEStream),
        VMSTATE_UINT32(pos, ATICCEStream),
        VMSTATE_UINT32(remaining, ATICCEStream),
        VMSTATE_UINT32(mask, ATICCEStream),
        VMSTATE_UINT32(header, ATICCEStream),
        VMSTATE_UINT32(packet_count, ATICCEStream),
        VMSTATE_UINT32(packet_index, ATICCEStream),
        VMSTATE_END_OF_LIST()
    },
};

static bool ati_cce_agp_needed(void *opaque)
{
    ATICCEState *c = opaque;

    return c->agp_base || c->agp_cntl;
}

static const VMStateDescription vmstate_ati_cce_agp = {
    .name = "ati-vga/cce/agp",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = ati_cce_agp_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(agp_base, ATICCEState),
        VMSTATE_UINT32(agp_cntl, ATICCEState),
        VMSTATE_END_OF_LIST()
    },
};

/*
 * The PIO packet coming through PM4_FIFO_DATA, and the dwords so far of a
 * type 3 packet: after the version 10 stream, so in a subsection
 */
static bool ati_cce_pio_needed(void *opaque)
{
    return true;
}

static const VMStateDescription vmstate_ati_cce_pio = {
    .name = "ati-vga/cce/pio",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = ati_cce_pio_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(pio_header, ATICCEState),
        VMSTATE_UINT32(pio_count, ATICCEState),
        VMSTATE_UINT32(pio_index, ATICCEState),
        VMSTATE_UINT32_ARRAY(pkt3, ATICCEState, ATI_CCE_PKT3_MAX),
        VMSTATE_END_OF_LIST()
    },
};

const VMStateDescription vmstate_ati_cce = {
    .name = "ati-vga/cce",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(pci_gart_page, ATICCEState),
        VMSTATE_UINT32(buffer_offset, ATICCEState),
        VMSTATE_UINT32(buffer_cntl, ATICCEState),
        VMSTATE_UINT32(buffer_wm_cntl, ATICCEState),
        VMSTATE_UINT32(rptr_addr, ATICCEState),
        VMSTATE_UINT32(rptr, ATICCEState),
        VMSTATE_UINT32(wptr, ATICCEState),
        VMSTATE_UINT32(ind_offset, ATICCEState),
        VMSTATE_UINT32(ind_size, ATICCEState),
        VMSTATE_UINT32(micro_cntl, ATICCEState),
        VMSTATE_UINT32_ARRAY(scratch, ATICCEState, 6),
        VMSTATE_UINT32(gen_reset_cntl, ATICCEState),
        VMSTATE_STRUCT_ARRAY(streams, ATICCEState, ATI_CCE_MAX_DEPTH + 1, 0,
                             vmstate_ati_cce_stream, ATICCEStream),
        VMSTATE_UINT32(stream_count, ATICCEState),
        VMSTATE_BOOL(halted, ATICCEState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_ati_cce_agp,
        &vmstate_ati_cce_pio,
        NULL
    },
};
