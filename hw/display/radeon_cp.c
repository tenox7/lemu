/*
 * QEMU ATI SVGA emulation
 * Radeon command processor (CP/CCE), PCI GART and GPU address space
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * This work is licensed under the GNU GPL license version 2 or later.
 */

/*
 * The CP reads command packets from a ring buffer, from indirect buffers or
 * from writes to the CSQ aperture (PIO mode) and executes them. Packets of
 * type 0 and 1 write registers, type 2 is a filler and type 3 carries an
 * opcode. The 2D type 3 packets are turned into the register writes the
 * MMIO path already knows, so they share the 2D engine; the 3D ones go to
 * radeon_3d_packet().
 *
 * The ring is read ahead into a FIFO, as the CSQ of the chip does: CP_RB_RPTR
 * runs ahead of the packets that are executed. Indirect buffers, up to
 * RADEON_CP_IB_DEPTH of them nested, are read as they are run. A guest can
 * queue far more work than one MMIO write should do, so a slice of work runs
 * at once, and the rest a moment later from a timer, as a busy engine would.
 *
 * A 2D packet whose dwords do not add up is rejected before it changes any
 * register, and with it the rest of the stream it came in, as on the chip.
 *
 * The CP sees the GPU address space: the frame buffer at MC_FB_LOCATION,
 * the AGP aperture at MC_AGP_LOCATION (bus address AGP_BASE) and the PCI
 * GART between AIC_LO_ADDR and AIC_HI_ADDR, whose page table is in system
 * memory at AIC_PT_BASE. Other addresses go out to the PCI bus untranslated,
 * unless AIC_CNTL forbids it.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/mem-reentrancy.h"
#include "migration/vmstate.h"
#include "radeon_int.h"
#include "radeon_regs.h"
#include "trace.h"

#define CP_PKT_TYPE(h)          (((h) >> 30) & 3)
#define CP_PKT_COUNT(h)         (((h) >> 16) & 0x3fff)
#define CP_PKT0_REG(h)          (((h) & 0x1fff) << 2)
#define CP_PKT0_ONE_REG_WR      BIT(15)
#define CP_PKT1_REG0(h)         (((h) & 0x7ff) << 2)
#define CP_PKT1_REG1(h)         ((((h) >> 11) & 0x7ff) << 2)
#define CP_PKT3_OPCODE(h)       (((h) >> 8) & 0xff)

/* type 3 opcodes */
#define CP3_NOP                 0x10
#define CP3_NEXT_CHAR           0x19
#define CP3_PLY_NEXTSCAN        0x1d
#define CP3_SET_SCISSORS        0x1e
#define CP3_LOAD_MICROCODE      0x24
#define CP3_WAIT_FOR_IDLE       0x26
#define CP3_LOAD_PALETTE        0x2c
#define CP3_CNTL_PAINT          0x91
#define CP3_CNTL_BITBLT         0x92
#define CP3_CNTL_SMALLTEXT      0x93
#define CP3_CNTL_HOSTDATA_BLT   0x94
#define CP3_CNTL_POLYLINE       0x95
#define CP3_CNTL_POLYSCANLINES  0x98
#define CP3_CNTL_PAINT_MULTI    0x9a
#define CP3_CNTL_BITBLT_MULTI   0x9b
#define CP3_CNTL_TRANS_BITBLT   0x9c

/* DP_GUI_MASTER_CNTL fields that select optional packet data */
#define GMC_SRC_PITCH_OFFSET    BIT(0)
#define GMC_DST_PITCH_OFFSET    BIT(1)
#define GMC_SRC_CLIP            BIT(2)
#define GMC_DST_CLIP            BIT(3)
#define GMC_BRUSH(g)            (((g) >> 4) & 0xf)
#define GMC_DST_TYPE(g)         (((g) >> 8) & 0xf)
#define GMC_SRC_DT(g)           (((g) >> 12) & 3)
#define GMC_SRC_SOURCE(g)       (((g) >> 24) & 7)
#define GMC_LD_BRUSH_YX         BIT(31)

#define CSQ_MODE(c)             (((c) >> 28) & 0xf)
#define RB_BUFSZ(c)             ((c) & 0x3f)
#define RB_SWAP(c)              (((c) >> 16) & 3)
#define RB_NO_UPDATE            BIT(27)
#define RB_RPTR_WR_ENA          BIT(31)
#define RADEON_CP_RB_RPTR_WR    0x071c

#define AIC_GART_EN             BIT(0)
#define AIC_DIS_OUT_OF_GART     BIT(1)
#define ATI_GPU_PAGE            4096

/* how much is run at once: dwords read, plus the cost of what they do */
#define CP_WORK_SLICE           (2 << 20)
/*
 * A drain runs everything queued at once, but not without end: a ring
 * packet that writes CP_RB_RPTR back would loop for ever with the BQL held.
 * What is left past this goes on from the timer.
 */
#define CP_DRAIN_WORK           (64 * CP_WORK_SLICE)
/* pixels drawn by the 2D engine for one unit of work */
#define CP_2D_PIXELS_PER_WORK   4
#define CP_VERTEX_WORK          8           /* per vertex, besides its data */
#define CP_CURSOR_WORK          (64 * 64)   /* a host cursor rebuilt */
#define CP_RESUME_NS            1000
#define CP_FIFO_DWORDS          0x10000
#define CP_MAX_2D_PIXELS        (16 * 1024 * 1024)

/* GPU address space */

static bool radeon_range(uint32_t loc, uint32_t addr, uint32_t *start)
{
    uint32_t lo = (loc & 0xffff) << 16;
    uint32_t hi = (loc & 0xffff0000) | 0xffff;

    if (lo > hi || addr < lo || addr > hi) {
        return false;
    }
    *start = lo;
    return true;
}

/*
 * The video BIOS puts the frame buffer where BAR 0 is in the GPU address
 * space. Without a BIOS, or until a driver sets it, we do the same.
 */
static uint32_t radeon_mc_fb_location(RadeonState *s)
{
    pcibus_t bar;

    if (s->cp.mc_fb_location_set) {
        return s->cp.mc_fb_location;
    }
    bar = pci_get_bar_addr(&s->dev, 0);
    if (bar == PCI_BAR_UNMAPPED) {
        bar = 0;
    }
    return (bar >> 16) | ((bar + s->vga.vram_size - 1) & 0xffff0000);
}

/*
 * The memory controller ignores the address bits above the size of the
 * video memory, so a frame buffer range larger than the memory wraps around
 * (MorphOS sets the range from 0 and uses the BAR address as base).
 */
static uint32_t radeon_vram_wrap(RadeonState *s, uint32_t offset)
{
    return offset & (pow2ceil(s->vga.vram_size) - 1);
}

uint32_t radeon_fb_offset(RadeonState *s, uint32_t gpu_addr)
{
    uint32_t start;

    if (radeon_range(radeon_mc_fb_location(s), gpu_addr, &start)) {
        return radeon_vram_wrap(s, gpu_addr - start);
    }
    return gpu_addr;
}

bool radeon_gpu_vram_offset(RadeonState *s, uint32_t gpu_addr, uint32_t *off)
{
    uint32_t start;

    if (!radeon_range(radeon_mc_fb_location(s), gpu_addr, &start)) {
        return false;
    }
    *off = radeon_vram_wrap(s, gpu_addr - start);
    return true;
}

/*
 * The translations of GPU pages outside the video memory hold while the
 * guest does not run: it can rewrite a GART table, or the registers that
 * place it, only between the device's callbacks (MMIO, which a packet's
 * register writes do not count as, and the CP's timer). Each callback that
 * the guest's CPU starts begins with no translations, so the GART table is
 * read once a page, not once an access.
 */
void radeon_tlb_flush(RadeonState *s)
{
    if (!++s->tlb_gen) {
        memset(s->tlb, 0, sizeof(s->tlb));
        s->tlb_gen = 1;
    }
}

static RadeonTlbEntry *radeon_tlb_lookup(RadeonState *s, uint32_t page)
{
    RadeonTlbEntry *e = &s->tlb[page % RADEON_TLB_SIZE];

    return e->gen == s->tlb_gen && e->page == page ? e : NULL;
}

static void radeon_tlb_fill(RadeonState *s, uint32_t page, hwaddr bus,
                            AddressSpace *as)
{
    RadeonTlbEntry *e = &s->tlb[page % RADEON_TLB_SIZE];

    e->gen = s->tlb_gen;
    e->page = page;
    e->bus = bus;
    e->as = as;
}

/*
 * The page of an AGP transfer at bus address bus: through the AGP
 * bridge's GART when the card is on an AGP bus, onto the PCI bus otherwise.
 * Returns false if the GART leaves the page out.
 */
static bool radeon_agp_page(RadeonState *s, hwaddr bus, hwaddr *out,
                            AddressSpace **as)
{
    IOMMUTLBEntry e;

    if (!s->agp_gart) {
        *out = bus & ~(hwaddr)(ATI_GPU_PAGE - 1);
        *as = pci_get_address_space(&s->dev);
        return true;
    }
    e = address_space_get_iotlb_entry(&s->agp_as, bus, false,
                                      MEMTXATTRS_UNSPECIFIED);
    if (e.perm == IOMMU_NONE || !e.target_as) {
        return false;
    }
    *out = (e.translated_addr & ~e.addr_mask) |
           (bus & e.addr_mask & ~(hwaddr)(ATI_GPU_PAGE - 1));
    *as = e.target_as;
    return true;
}

/*
 * Translate one GPU address to either a VRAM offset (*as NULL) or an
 * address in the address space *as. Returns the number of bytes up to the
 * end of the page, 0 if unmapped.
 */
static uint32_t radeon_gpu_translate(RadeonState *s, uint32_t addr,
                                     dma_addr_t *out, AddressSpace **as)
{
    uint32_t start, page = addr / ATI_GPU_PAGE;
    uint32_t off = addr & (ATI_GPU_PAGE - 1);
    uint32_t left = ATI_GPU_PAGE - off;
    RadeonTlbEntry *e;
    hwaddr bus;

    *as = NULL;
    if (radeon_range(radeon_mc_fb_location(s), addr, &start)) {
        *out = radeon_vram_wrap(s, addr - start);
        if (*out >= s->vga.vram_size) {
            return 0;
        }
        return left;
    }
    e = radeon_tlb_lookup(s, page);
    if (e) {
        *out = e->bus | off;
        *as = e->as;
        return left;
    }
    if ((s->cp.aic_cntl & AIC_GART_EN) &&
        addr >= s->cp.aic_lo_addr && addr <= s->cp.aic_hi_addr) {
        uint32_t idx = (addr - s->cp.aic_lo_addr) / ATI_GPU_PAGE;
        uint32_t ent = 0;

        if (pci_dma_read(&s->dev, s->cp.aic_pt_base + idx * 4, &ent, 4) !=
            MEMTX_OK) {
            return 0;
        }
        ent = le32_to_cpu(ent);
        /*
         * A page the driver left out of the table: going to page 0 with
         * it would overwrite the interrupt vectors (ATI's Windows 98
         * driver maps 4 MB of its 32 MB of GART)
         */
        if (!(ent & ~(ATI_GPU_PAGE - 1))) {
            return 0;
        }
        bus = ent & ~(ATI_GPU_PAGE - 1);
        *as = pci_get_address_space(&s->dev);
    } else if (radeon_range(s->cp.mc_agp_location, addr, &start)) {
        /* the AGP aperture's pages are those of AGP_BASE */
        bus = s->cp.agp_base + (addr - start);
        if (s->cp.agp_base & (ATI_GPU_PAGE - 1)) {
            /* AGP_BASE off a page: no translation to keep */
            if (!radeon_agp_page(s, bus, out, as)) {
                return 0;
            }
            *out |= bus & (ATI_GPU_PAGE - 1);
            return MIN(left, ATI_GPU_PAGE - (bus & (ATI_GPU_PAGE - 1)));
        }
        if (!radeon_agp_page(s, bus & ~(hwaddr)(ATI_GPU_PAGE - 1), &bus,
                             as)) {
            return 0;
        }
    } else if (!s->cp.mc_fb_location_set && addr < s->vga.vram_size) {
        /*
         * Until a driver places the frame buffer, the video memory is also
         * seen from GPU address 0, as the 2D engine sees it
         * (radeon_fb_offset).
         */
        *out = addr;
        return MIN(left, s->vga.vram_size - addr);
    } else if (s->cp.aic_cntl & AIC_DIS_OUT_OF_GART) {
        return 0;
    } else {
        /* anything else is a PCI bus address */
        *out = addr;
        *as = pci_get_address_space(&s->dev);
        return left;
    }
    radeon_tlb_fill(s, page, bus, *as);
    *out = bus | off;
    return left;
}

/*
 * Where the 2D engine finds a surface: in the video memory, at *off, or
 * outside it, through the GART, AGP or on the bus. An offset below the size
 * of the video memory that neither the frame buffer range nor the GART or
 * AGP takes stays a video memory offset, as the engine has always taken
 * it (drivers give offsets before they set MC_FB_LOCATION). Other addresses
 * only go out to the bus once the driver has turned the PCI GART on; until
 * then the engine leaves them alone.
 */
bool radeon_2d_vram_offset(RadeonState *s, uint32_t gpu_addr, uint32_t *off)
{
    uint32_t start;

    if (radeon_gpu_vram_offset(s, gpu_addr, off)) {
        return true;
    }
    if (((s->cp.aic_cntl & AIC_GART_EN) &&
         gpu_addr >= s->cp.aic_lo_addr && gpu_addr <= s->cp.aic_hi_addr) ||
        radeon_range(s->cp.mc_agp_location, gpu_addr, &start)) {
        return false;
    }
    if (!(s->cp.aic_cntl & AIC_GART_EN) || !s->cp.mc_fb_location_set ||
        gpu_addr < s->vga.vram_size) {
        *off = gpu_addr;
        return true;
    }
    return false;
}

/* whether [addr, addr + len) is all there, without touching it */
bool radeon_gpu_mapped(RadeonState *s, uint32_t addr, uint32_t len,
                       bool write)
{
    while (len) {
        AddressSpace *as;
        dma_addr_t a;
        uint32_t n = radeon_gpu_translate(s, addr, &a, &as);

        if (!n) {
            return false;
        }
        n = MIN(n, len);
        if (!as ? n > s->vga.vram_size - a :
            !address_space_access_valid(as, a, n, write,
                                        MEMTXATTRS_UNSPECIFIED)) {
            return false;
        }
        if ((uint64_t)addr + n > UINT32_MAX + UINT64_C(1)) {
            return false;
        }
        addr += n;
        len -= n;
    }
    return true;
}

/* whether a GPU address is in the GART or the AGP aperture */
bool radeon_gpu_in_aperture(RadeonState *s, uint32_t addr)
{
    uint32_t start;

    return ((s->cp.aic_cntl & AIC_GART_EN) &&
            addr >= s->cp.aic_lo_addr && addr <= s->cp.aic_hi_addr) ||
           radeon_range(s->cp.mc_agp_location, addr, &start);
}

bool radeon_gpu_rw(RadeonState *s, uint32_t addr, void *buf, uint32_t len,
                bool write)
{
    uint8_t *p = buf;

    while (len) {
        AddressSpace *as;
        dma_addr_t a;
        uint32_t n = radeon_gpu_translate(s, addr, &a, &as);

        if (!n) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "radeon_cp: GPU address 0x%08x is not mapped\n",
                          addr);
            if (!write) {
                memset(p, 0, len);
            }
            return false;
        }
        n = MIN(n, len);
        if (!as) {
            n = MIN(n, s->vga.vram_size - a);
            if (write) {
                memcpy(s->vga.vram_ptr + a, p, n);
                memory_region_set_dirty(&s->vga.vram, a, n);
            } else {
                memcpy(p, s->vga.vram_ptr + a, n);
            }
        } else if (dma_memory_rw(as, a, p, n,
                                 write ? DMA_DIRECTION_FROM_DEVICE :
                                         DMA_DIRECTION_TO_DEVICE,
                                 MEMTXATTRS_UNSPECIFIED) != MEMTX_OK) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "radeon_cp: bus address 0x%" PRIx64
                          " (GPU 0x%08x) failed\n", (uint64_t)a, addr);
            if (!write) {
                memset(p, 0, len);
            }
            return false;
        }
        p += n;
        addr += n;
        len -= n;
    }
    return true;
}

static uint32_t radeon_cp_swap(uint32_t v, int swap)
{
    switch (swap) {
    case 1:
        return ((v & 0x00ff00ff) << 8) | ((v >> 8) & 0x00ff00ff);
    case 2:
        return bswap32(v);
    case 3:
        return ror32(v, 16);
    default:
        return v;
    }
}

static void radeon_gpu_write32(RadeonState *s, uint32_t addr, uint32_t val,
                               int swap)
{
    uint32_t le = cpu_to_le32(radeon_cp_swap(val, swap));

    radeon_gpu_rw(s, addr, &le, 4, true);
}

/* Packet execution */

static void radeon_cp_reg(RadeonState *s, uint32_t reg, uint32_t val)
{
    bool in_reg = s->cp.in_reg;

    /* rebuilding the host cursor costs as much as drawing it */
    if (reg >= CUR_CLR0 && reg < CUR_CLR1 + 4) {
        s->cp.work -= CP_CURSOR_WORK;
    }
    /* saved and restored, so that a reset of the CP here cannot upset it */
    s->cp.in_reg = true;
    radeon_mm_write(s, reg, val, 4);
    s->cp.in_reg = in_reg;
}

/* The DP_GUI_MASTER_CNTL dword of a 2D packet and what it brings along */
typedef struct RadeonCPSettings {
    uint32_t gui;
    uint32_t brush_dwords;
    uint32_t dwords;
} RadeonCPSettings;

static bool radeon_cp_settings(const uint32_t *d, uint32_t n,
                               RadeonCPSettings *st)
{
    uint32_t gui, dst;

    if (!n) {
        return false;
    }
    gui = d[0];
    dst = GMC_DST_TYPE(gui);
    if (dst < DST_8BPP || dst > DST_32BPP) {
        return false;
    }
    switch (GMC_BRUSH(gui)) {
    case 0: /* 8x8 mono: background, foreground, bitmap */
        st->brush_dwords = 4;
        break;
    case 1: /* 8x8 mono, transparent background: foreground, bitmap */
        st->brush_dwords = 3;
        break;
    case 10: /* 8x8 colour: the 64 pixels */
        if (dst == DST_24BPP) {
            return false;
        }
        st->brush_dwords = 16 * (dst == DST_8BPP ? 1 :
                                 dst == DST_32BPP ? 4 : 2);
        break;
    case 13: /* solid colour */
    case 14: /* solid line */
        st->brush_dwords = 1;
        break;
    case 15: /* none */
        st->brush_dwords = 0;
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "radeon_cp: brush type %d in packet\n",
                      GMC_BRUSH(gui));
        return false;
    }
    st->gui = gui;
    st->dwords = 1 + !!(gui & GMC_SRC_PITCH_OFFSET) +
                 !!(gui & GMC_DST_PITCH_OFFSET) + !!(gui & GMC_SRC_CLIP) +
                 2 * !!(gui & GMC_DST_CLIP) + st->brush_dwords +
                 !!(gui & GMC_LD_BRUSH_YX);
    return st->dwords <= n;
}

static void radeon_cp_settings_apply(RadeonState *s, const uint32_t *d,
                                     const RadeonCPSettings *st)
{
    uint32_t gui = st->gui, i = 1, k;

    radeon_cp_reg(s, DP_GUI_MASTER_CNTL, gui);
    if (gui & GMC_SRC_PITCH_OFFSET) {
        radeon_cp_reg(s, SRC_PITCH_OFFSET, d[i++]);
    }
    if (gui & GMC_DST_PITCH_OFFSET) {
        radeon_cp_reg(s, DST_PITCH_OFFSET, d[i++]);
    }
    if (gui & GMC_SRC_CLIP) {
        radeon_cp_reg(s, SRC_SC_BOTTOM_RIGHT, d[i++]);
    }
    if (gui & GMC_DST_CLIP) {
        radeon_cp_reg(s, SC_TOP_LEFT, d[i++]);
        radeon_cp_reg(s, SC_BOTTOM_RIGHT, d[i++]);
    }
    switch (GMC_BRUSH(gui)) {
    case 0:
        radeon_cp_reg(s, DP_BRUSH_BKGD_CLR, d[i]);
        radeon_cp_reg(s, DP_BRUSH_FRGD_CLR, d[i + 1]);
        radeon_cp_reg(s, BRUSH_DATA0, d[i + 2]);
        radeon_cp_reg(s, BRUSH_DATA0 + 4, d[i + 3]);
        break;
    case 1:
        radeon_cp_reg(s, DP_BRUSH_FRGD_CLR, d[i]);
        radeon_cp_reg(s, BRUSH_DATA0, d[i + 1]);
        radeon_cp_reg(s, BRUSH_DATA0 + 4, d[i + 2]);
        break;
    case 10:
        for (k = 0; k < st->brush_dwords; k++) {
            radeon_cp_reg(s, BRUSH_DATA0 + k * 4, d[i + k]);
        }
        break;
    case 13:
    case 14:
        radeon_cp_reg(s, DP_BRUSH_FRGD_CLR, d[i]);
        break;
    }
    i += st->brush_dwords;
    if (gui & GMC_LD_BRUSH_YX) {
        radeon_cp_reg(s, BRUSH_Y_X, d[i++]);
    }
    assert(i == st->dwords);
}

/*
 * The packets that radeon has always taken colours for a monochrome source
 * from: they follow the settings when the source type is monochrome.
 */
static uint32_t radeon_cp_mono_dwords(uint32_t gui)
{
    return GMC_SRC_DT(gui) < 2 ? 2 : 0;
}

static void radeon_cp_mono_apply(RadeonState *s, uint32_t gui,
                                 const uint32_t *d)
{
    if (radeon_cp_mono_dwords(gui)) {
        radeon_cp_reg(s, DP_SRC_FRGD_CLR, d[0]);
        radeon_cp_reg(s, DP_SRC_BKGD_CLR, d[1]);
    }
}

/*
 * The rectangle packets give the top left corner. The 2D registers want
 * the first pixel drawn, which DP_CNTL chooses.
 */
static uint32_t radeon_cp_xy(RadeonState *s, uint32_t xy, uint32_t wh)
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

/* Fills one rectangle of a paint packet, as radeon_cp_paint() says */
static void radeon_cp_paint_rect(RadeonState *s, uint8_t op, uint32_t xy,
                                 uint32_t wh)
{
    if ((op | 0x80) == CP3_CNTL_PAINT) {
        int y1 = sextract32(xy, 16, 16), x1 = sextract32(xy, 0, 16);
        int y2 = sextract32(wh, 16, 16), x2 = sextract32(wh, 0, 16);

        if (x2 <= x1 || y2 <= y1) {
            return;
        }
        xy = (uint32_t)(x1 & 0xffff) << 16 | (y1 & 0xffff);
        wh = (uint32_t)(x2 - x1) << 16 | (y2 - y1);
    }
    radeon_cp_reg(s, DST_X_Y, radeon_cp_xy(s, xy, wh));
    radeon_cp_reg(s, DST_WIDTH_HEIGHT, wh);
}

/*
 * CNTL_PAINT_MULTI gives each rectangle as X:Y and W:H, as X.Org uses it.
 * CNTL_PAINT gives its corners instead: the top left as Y:X and the bottom
 * right, which is not drawn, as Y:X. ATI's Windows 98 driver fills with it
 * (its clock: the corner is one past the bottom right of the scissor).
 */
static bool radeon_cp_paint(RadeonState *s, uint8_t op, const uint32_t *d,
                            uint32_t n)
{
    RadeonCPSettings st;
    uint32_t i;

    if (!radeon_cp_settings(d, n, &st)) {
        return false;
    }
    /*
     * With no rectangles, the packet only loads the settings. ATI's
     * Windows 98 driver sends such a CNTL_PAINT_MULTI to set up the
     * NEXT_CHAR packets that copy a DIB to the screen line by line.
     */
    if (n == st.dwords) {
        radeon_cp_settings_apply(s, d, &st);
        return true;
    }
    i = st.dwords + radeon_cp_mono_dwords(st.gui);
    if (n < i + 2 || (n - i) % 2) {
        return false;
    }
    radeon_cp_settings_apply(s, d, &st);
    radeon_cp_mono_apply(s, st.gui, d + st.dwords);
    for (; i < n; i += 2) {
        radeon_cp_paint_rect(s, op, d[i], d[i + 1]);
    }
    return true;
}

/*
 * One rectangle of a BITBLT packet: the top left corners of the source and
 * the destination, then the size. The blit picks its own directions from
 * them, so that a source and a destination that overlap copy as a whole:
 * ATI's Windows 98 driver moves a window with one CNTL_BITBLT and leaves
 * DP_CNTL left to right and top to bottom, also when the window moves
 * down or right. DP_CNTL keeps what the guest wrote.
 */
static void radeon_cp_blit_rect(RadeonState *s, uint32_t src, uint32_t dst,
                                uint32_t wh)
{
    uint32_t dp_cntl = s->regs.dp_cntl;
    int sx = sextract32(src, 16, 14), sy = sextract32(src, 0, 14);
    int dx = sextract32(dst, 16, 14), dy = sextract32(dst, 0, 14);

    s->regs.dp_cntl &= ~(DST_X_LEFT_TO_RIGHT | DST_Y_TOP_TO_BOTTOM);
    s->regs.dp_cntl |= (dx > sx ? 0 : DST_X_LEFT_TO_RIGHT) |
                       (dy > sy ? 0 : DST_Y_TOP_TO_BOTTOM);
    radeon_cp_reg(s, SRC_X_Y, radeon_cp_xy(s, src, wh));
    radeon_cp_reg(s, DST_X_Y, radeon_cp_xy(s, dst, wh));
    radeon_cp_reg(s, DST_WIDTH_HEIGHT, wh);
    s->regs.dp_cntl = dp_cntl;
}

static bool radeon_cp_bitblt(RadeonState *s, uint8_t op, const uint32_t *d,
                             uint32_t n)
{
    RadeonCPSettings st;
    uint32_t i, extra = op == CP3_CNTL_TRANS_BITBLT ? 3 : 0;
    uint32_t mono;

    if (!radeon_cp_settings(d, n, &st)) {
        return false;
    }
    /*
     * The source colours of a monochrome source come after the settings;
     * Xorg leaves them out of a BITBLT_MULTI that only uses the brush. A
     * packet of rectangles has room for them or not, never both.
     */
    mono = radeon_cp_mono_dwords(st.gui);
    if (mono && n >= st.dwords + extra + 3 &&
        !((n - st.dwords - extra) % 3)) {
        mono = 0;
    }
    i = st.dwords + mono;
    if (n < i + extra + 3 || (n - i - extra) % 3) {
        return false;
    }
    radeon_cp_settings_apply(s, d, &st);
    if (mono) {
        radeon_cp_mono_apply(s, st.gui, d + st.dwords);
    }
    if (extra) {
        radeon_cp_reg(s, CLR_CMP_CNTL, d[i++]);
        radeon_cp_reg(s, CLR_CMP_CLR_SRC, d[i++]);
        radeon_cp_reg(s, CLR_CMP_CLR_DST, d[i++]);
    }
    for (; i < n; i += 3) {
        radeon_cp_blit_rect(s, d[i], d[i + 1], d[i + 2]);
    }
    return true;
}

/* A point of a polyline, its coordinates signed 14 bit numbers */
static uint32_t radeon_cp_point(uint32_t p)
{
    return (sextract32(p, 16, 14) & 0xffff) << 16 |
           (sextract32(p, 0, 14) & 0xffff);
}

static bool radeon_cp_polyline(RadeonState *s, const uint32_t *d, uint32_t n)
{
    RadeonCPSettings st;
    uint64_t pixels = 0;
    uint32_t i, first;

    if (!radeon_cp_settings(d, n, &st)) {
        return false;
    }
    first = st.dwords + radeon_cp_mono_dwords(st.gui);
    if (n < first + 2) {
        return false;
    }
    /* even a line drawn out of the scissors takes its time */
    for (i = first + 1; i < n; i++) {
        int dx = sextract32(d[i], 0, 14) - sextract32(d[i - 1], 0, 14);
        int dy = sextract32(d[i], 16, 14) - sextract32(d[i - 1], 16, 14);

        pixels += MAX(abs(dx), abs(dy)) + 1;
    }
    if (pixels > CP_MAX_2D_PIXELS) {
        qemu_log_mask(LOG_GUEST_ERROR, "radeon_cp: polyline of %" PRIu64
                      " pixels\n", pixels);
        return false;
    }
    radeon_cp_settings_apply(s, d, &st);
    radeon_cp_mono_apply(s, st.gui, d + st.dwords);
    radeon_cp_reg(s, DST_LINE_START, radeon_cp_point(d[first]));
    for (i = first + 1; i < n; i++) {
        /* the end of one line starts the next */
        radeon_cp_reg(s, DST_LINE_END, radeon_cp_point(d[i]));
    }
    return true;
}

/* Spans of one scanline block: height and top, then start and end of each */
static void radeon_cp_spans(RadeonState *s, uint32_t height_top,
                            const uint32_t *spans, uint32_t n)
{
    unsigned int height = extract32(height_top, 16, 14);

    for (uint32_t i = 0; i < n; i++) {
        int start = sextract32(spans[i], 0, 16);
        int end = sextract32(spans[i], 16, 16);
        uint32_t wh, xy;

        if (!height || end <= start) {
            continue;
        }
        /* the end is not drawn, as the right edge of a rectangle */
        wh = ((end - start) & 0x3fff) << 16 | height;
        xy = ((uint32_t)start & 0x3fff) << 16 | (height_top & 0x3fff);
        radeon_cp_reg(s, DST_X_Y, radeon_cp_xy(s, xy, wh));
        radeon_cp_reg(s, DST_WIDTH_HEIGHT, wh);
    }
}

static bool radeon_cp_polyscanlines(RadeonState *s, const uint32_t *d,
                                    uint32_t n)
{
    RadeonCPSettings st;
    uint32_t scans, i, k;

    if (!radeon_cp_settings(d, n, &st)) {
        return false;
    }
    i = st.dwords;
    if (i == n) {
        /* only the settings, for PLY_NEXTSCAN packets to come */
        radeon_cp_settings_apply(s, d, &st);
        return true;
    }
    scans = d[i++];
    if (scans > (n - i) / 2) {
        return false;
    }
    /* every block must be whole before anything is drawn */
    for (k = 0; k < scans; k++) {
        uint32_t spans;

        if (n - i < 2) {
            return false;
        }
        spans = d[i] & 0x3fff;
        i += 2;
        if (spans > n - i) {
            return false;
        }
        i += spans;
    }
    if (i != n) {
        return false;
    }
    radeon_cp_settings_apply(s, d, &st);
    i = st.dwords + 1;
    for (k = 0; k < scans; k++) {
        uint32_t spans = d[i++] & 0x3fff;
        uint32_t height_top = d[i++];

        radeon_cp_spans(s, height_top, d + i, spans);
        i += spans;
    }
    return true;
}

/* Feeds n dwords to the HOST_DATA blit the last DST_HEIGHT_WIDTH started */
static bool radeon_cp_host_data(RadeonState *s, const uint32_t *d, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        if (!s->host_data.active) {
            return false;
        }
        radeon_cp_reg(s, i + 1 == n ? HOST_DATA_LAST : HOST_DATA0, d[i]);
    }
    return true;
}

static bool radeon_cp_nextchar(RadeonState *s, const uint32_t *d, uint32_t n)
{
    uint32_t source = s->regs.dp_mix & DP_SRC_SOURCE;
    uint32_t src_type = s->regs.dp_datatype & DP_SRC_DATATYPE;
    uint32_t dst_type = s->regs.dp_datatype & DP_DST_DATATYPE;
    unsigned int w, h;
    uint64_t row_bits;
    uint32_t xy;

    if (n < 3 || (source != DP_SRC_HOST && source != DP_SRC_HOST_BYTEALIGN) ||
        (src_type != SRC_MONO_FRGD_BKGD && src_type != SRC_MONO_FRGD &&
         src_type != SRC_COLOR) ||
        dst_type < DST_8BPP || dst_type > DST_32BPP) {
        return false;
    }
    w = extract32(d[1], 0, 14);
    h = extract32(d[1], 16, 14);
    if (!w || !h || (uint64_t)w * h > CP_MAX_2D_PIXELS) {
        return false;
    }
    if (src_type == SRC_COLOR) {
        row_bits = (uint64_t)w * 8 * (dst_type == DST_8BPP ? 1 :
                                      dst_type <= DST_16BPP ? 2 :
                                      dst_type == DST_24BPP ? 3 : 4);
    } else {
        row_bits = source == DP_SRC_HOST_BYTEALIGN ? QEMU_ALIGN_UP(w, 8) : w;
    }
    /* the whole bitmap must be there before anything changes */
    if (DIV_ROUND_UP(row_bits * h, 32) != n - 2) {
        return false;
    }
    /* Y:X and H:W, the top left corner */
    xy = radeon_cp_xy(s, rol32(d[0], 16), rol32(d[1], 16));
    radeon_cp_reg(s, DST_Y_X, rol32(xy, 16));
    radeon_cp_reg(s, DST_HEIGHT_WIDTH, d[1]);
    return radeon_cp_host_data(s, d + 2, n - 2);
}

/*
 * CNTL_SMALLTEXT: the settings, the text colour (and the background one
 * when the background is drawn), the baseline as Y:X, then one header per
 * character with its bits right after. A header holds the advance from the
 * last character in bits 7:0, how far the character rises above the
 * baseline in 15:8, its width in 23:16 and its height in 31:24. The bits
 * run on from row to row, as host data does, and fill whole dwords.
 * ATI's Windows 98 driver draws all its text with it.
 */
static bool radeon_cp_smalltext(RadeonState *s, const uint32_t *d, uint32_t n)
{
    RadeonCPSettings st;
    uint32_t i, colours, src_type;
    int x, y;

    if (!radeon_cp_settings(d, n, &st)) {
        return false;
    }
    src_type = GMC_SRC_DT(st.gui);
    if (src_type > 1) {
        return false;   /* only mono text */
    }
    colours = src_type == 1 ? 1 : 2;
    if (n < st.dwords + colours + 1) {
        return false;
    }
    /* every character must be whole before anything is drawn */
    for (i = st.dwords + colours + 1; i < n; ) {
        uint32_t w = extract32(d[i], 16, 8), h = extract32(d[i], 24, 8);

        i += 1 + DIV_ROUND_UP(w * h, 32);
        if (i > n) {
            return false;
        }
    }
    radeon_cp_settings_apply(s, d, &st);
    i = st.dwords;
    radeon_cp_reg(s, DP_SRC_FRGD_CLR, d[i++]);
    if (colours == 2) {
        radeon_cp_reg(s, DP_SRC_BKGD_CLR, d[i++]);
    }
    y = sextract32(d[i], 16, 16);
    x = sextract32(d[i], 0, 16);
    i++;
    while (i < n) {
        uint32_t hdr = d[i++];
        unsigned int w = extract32(hdr, 16, 8), h = extract32(hdr, 24, 8);
        unsigned int dwords = DIV_ROUND_UP(w * h, 32);
        int top = y - (int)extract32(hdr, 8, 8);

        x += extract32(hdr, 0, 8);
        if (w && h) {
            radeon_cp_reg(s, DST_Y_X, (uint32_t)(top & 0x3fff) << 16 |
                                      (x & 0x3fff));
            radeon_cp_reg(s, DST_HEIGHT_WIDTH, h << 16 | w);
            if (!radeon_cp_host_data(s, d + i, dwords)) {
                return false;
            }
        }
        i += dwords;
    }
    return true;
}

static bool radeon_cp_load_palette(RadeonState *s, const uint32_t *d,
                                   uint32_t n)
{
    uint32_t entries;

    if (!n || (d[0] != 1 && d[0] != 2)) {
        return false;
    }
    entries = d[0] == 1 ? 16 : 256;
    if (n != entries + 1) {
        return false;
    }
    /* the entries are already in the format of the destination */
    memcpy(s->cp.palette, d + 1, entries * 4);
    s->cp.palette_format = d[0];
    return true;
}

/* Expands 8 bit indices through the LOAD_PALETTE table into host data */
static bool radeon_cp_host_indexed(RadeonState *s, const uint32_t *raster,
                                   uint32_t pixels, unsigned int dst_bits,
                                   uint32_t swap)
{
    uint32_t packed = 0, mask = MAKE_64BIT_MASK(0, dst_bits);
    unsigned int bits = 0;

    for (uint32_t i = 0; i < pixels; i++) {
        uint32_t word = radeon_cp_swap(raster[i / 4], swap);
        uint32_t index = (word >> ((i % 4) * 8)) & 0xff;
        bool last = i + 1 == pixels;

        packed |= (s->cp.palette[index] & mask) << bits;
        bits += dst_bits;
        if (bits == 32 || last) {
            if (!s->host_data.active) {
                return false;
            }
            radeon_cp_reg(s, last ? HOST_DATA_LAST : HOST_DATA0, packed);
            packed = 0;
            bits = 0;
        }
    }
    return true;
}

static bool radeon_cp_hostdata(RadeonState *s, const uint32_t *d, uint32_t n)
{
    RadeonCPSettings st;
    uint32_t i, src_type, datatype, mix, guicntl;
    unsigned int dst_bits;
    bool indexed, ok = true;

    if (!radeon_cp_settings(d, n, &st)) {
        return false;
    }
    src_type = GMC_SRC_DT(st.gui) | (st.gui & GMC_SRC_DATATYPE2 ? 4 : 0);
    indexed = src_type == 5;
    if ((src_type >= 4 && !indexed) || (indexed && !s->cp.palette_format)) {
        return false;
    }
    if ((!indexed && GMC_SRC_SOURCE(st.gui) != DP_SRC_HOST >> 8 &&
         GMC_SRC_SOURCE(st.gui) != DP_SRC_HOST_BYTEALIGN >> 8) ||
        n < st.dwords + 2) {
        return false;
    }
    /* the colours, then any number of characters: Y:X, H:W, count, data */
    for (i = st.dwords + 2; i < n; ) {
        uint32_t count;

        if (n - i < 3) {
            return false;
        }
        count = d[i + 2] & 0x3fff;
        if (!count || count > n - i - 3) {
            return false;
        }
        if (indexed) {
            uint64_t pixels = (uint64_t)extract32(d[i + 1], 0, 14) *
                              extract32(d[i + 1], 16, 14);

            if (!pixels || pixels > CP_MAX_2D_PIXELS ||
                DIV_ROUND_UP(pixels, 4) != count) {
                return false;
            }
        }
        i += 3 + count;
    }
    if (i != n) {
        return false;
    }

    radeon_cp_settings_apply(s, d, &st);
    datatype = s->regs.dp_datatype;
    mix = s->regs.dp_mix;
    guicntl = s->regs.rbbm_guicntl;
    dst_bits = GMC_DST_TYPE(st.gui) == DST_32BPP ? 32 :
               GMC_DST_TYPE(st.gui) == DST_8BPP ? 8 : 16;
    if (indexed) {
        /* the expanded pixels take the colour source path */
        s->regs.dp_datatype = (datatype & ~DP_SRC_DATATYPE) | SRC_COLOR;
        s->regs.dp_mix = (mix & ~DP_SRC_SOURCE) | DP_SRC_HOST;
    }
    /*
     * The HOST_DATA swap of RBBM_GUICNTL is that of the bus: the words of
     * a packet come in the CP's own order. ATI's Mac OS 9 driver sets the
     * 32-bit swap for its own writes and sends the pixels it saved under a
     * menu in big endian words in its indirect buffers.
     */
    s->regs.rbbm_guicntl &= ~HOST_DATA_SWAP_MASK;
    i = st.dwords;
    radeon_cp_reg(s, DP_SRC_FRGD_CLR, d[i++]);
    radeon_cp_reg(s, DP_SRC_BKGD_CLR, d[i++]);
    while (ok && i < n) {
        uint32_t count = d[i + 2] & 0x3fff;
        uint32_t pixels = extract32(d[i + 1], 0, 14) *
                          extract32(d[i + 1], 16, 14);

        radeon_cp_reg(s, DST_Y_X, d[i]);
        radeon_cp_reg(s, DST_HEIGHT_WIDTH, d[i + 1]);
        i += 3;
        if (!s->host_data.active) {
            ok = false;
        } else if (indexed) {
            ok = radeon_cp_host_indexed(s, d + i, pixels, dst_bits,
                                        guicntl & HOST_DATA_SWAP_MASK);
        } else {
            ok = radeon_cp_host_data(s, d + i, count);
        }
        i += count;
    }
    if (!ok) {
        radeon_host_data_finish(s);
    }
    s->regs.dp_datatype = datatype;
    s->regs.dp_mix = mix;
    s->regs.rbbm_guicntl = guicntl;
    return ok;
}

/*
 * The short forms (0x11 to 0x1c) leave out DP_GUI_MASTER_CNTL and what it
 * chooses: they draw with the current one. AmigaOS 4.1 draws its
 * checkmarks with HOSTDATA_BLT (0x14).
 */
static void radeon_cp_short(RadeonState *s, uint8_t op, const uint32_t *d,
                            uint32_t n)
{
    uint32_t gmc = (s->regs.dp_datatype & DP_SRC_DATATYPE) >> 4, i = 0;

    op |= 0x80;
    /* mono sources take their colours from the packet */
    if (op == CP3_CNTL_HOSTDATA_BLT || GMC_SRC_DT(gmc) < 2) {
        if (i + 2 > n) {
            return;
        }
        radeon_cp_reg(s, DP_SRC_FRGD_CLR, d[i++]);
        radeon_cp_reg(s, DP_SRC_BKGD_CLR, d[i++]);
    }

    switch (op) {
    case CP3_CNTL_PAINT:
    case CP3_CNTL_PAINT_MULTI:
        /*
         * As in the long forms: ATI's Windows 98 driver clears the
         * buffers of OpenGL games with a short CNTL_PAINT of two corners.
         */
        for (; i + 2 <= n; i += 2) {
            radeon_cp_paint_rect(s, op, d[i], d[i + 1]);
        }
        break;
    case CP3_CNTL_BITBLT:
    case CP3_CNTL_BITBLT_MULTI:
        while (i + 3 <= n) {
            radeon_cp_reg(s, SRC_X_Y, d[i++]);
            radeon_cp_reg(s, DST_X_Y, d[i++]);
            radeon_cp_reg(s, DST_WIDTH_HEIGHT, d[i++]);
        }
        break;
    case CP3_CNTL_HOSTDATA_BLT:
    {
        uint32_t count;

        if (i + 3 > n) {
            return;
        }
        radeon_cp_reg(s, DST_Y_X, d[i++]);
        radeon_cp_reg(s, DST_HEIGHT_WIDTH, d[i++]);
        count = MIN(d[i++], n - i);
        while (count--) {
            radeon_cp_reg(s, count ? HOST_DATA0 : HOST_DATA_LAST, d[i++]);
        }
        break;
    }
    case CP3_CNTL_POLYLINE:
        if (i + 1 > n) {
            return;
        }
        radeon_cp_reg(s, DST_LINE_START, d[i++]);
        while (i < n) {
            radeon_cp_reg(s, DST_LINE_END, d[i++]);
        }
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "radeon_cp: 2D packet 0x%02x\n", op & 0x7f);
        break;
    }
}

/* The cost of a packet besides its dwords: the vertices it draws */
static uint64_t radeon_cp_cost(RadeonState *s, uint8_t op, const uint32_t *d,
                               uint32_t n)
{
    uint32_t vf, size = 0;
    bool aos = false;

    switch (op) {
    case 0x23: /* 3D_RNDR_GEN_INDX_PRIM */
        if (n < 4) {
            return 0;
        }
        vf = d[3];
        break;
    case 0x28: /* 3D_DRAW_VBUF */
    case 0x2a: /* 3D_DRAW_INDX */
        if (n < 2) {
            return 0;
        }
        vf = d[1];
        aos = true;
        break;
    case 0x29: /* 3D_DRAW_IMMD: the vertices are counted as dwords */
        if (n < 2) {
            return 0;
        }
        vf = d[1];
        break;
    case 0x34: /* 3D_DRAW_VBUF_2 */
    case 0x36: /* 3D_DRAW_INDX_2 */
        if (n < 1) {
            return 0;
        }
        vf = d[0];
        aos = true;
        break;
    case 0x35: /* 3D_DRAW_IMMD_2 */
        if (n < 1) {
            return 0;
        }
        vf = d[0];
        break;
    default:
        return 0;
    }
    if (aos) {
        for (int i = 0; i < s->tcl.naos; i++) {
            size += s->tcl.aos[i].size;
        }
    }
    return (uint64_t)(vf >> 16) * (size + CP_VERTEX_WORK);
}

/* Runs a type 3 packet; false if it is rejected */
static bool radeon_cp_type3(RadeonState *s, uint32_t hdr, const uint32_t *d,
                         uint32_t n)
{
    uint8_t op = CP_PKT3_OPCODE(hdr);

    trace_radeon_cp_packet3(op, n);
    trace_radeon_cp_packet3_data(n > 0 ? d[0] : 0, n > 1 ? d[1] : 0,
                                 n > 2 ? d[2] : 0, n > 3 ? d[3] : 0,
                                 n > 4 ? d[4] : 0, n > 5 ? d[5] : 0,
                                 n > 6 ? d[6] : 0, n > 7 ? d[7] : 0);
    switch (op) {
    case CP3_NOP:
    case CP3_WAIT_FOR_IDLE:
    case CP3_LOAD_MICROCODE:
        return true;
    case CP3_SET_SCISSORS:
        if (n != 2) {
            return false;
        }
        radeon_cp_reg(s, SC_TOP_LEFT, d[0]);
        radeon_cp_reg(s, SC_BOTTOM_RIGHT, d[1]);
        return true;
    case CP3_NEXT_CHAR:
        return radeon_cp_nextchar(s, d, n);
    case CP3_PLY_NEXTSCAN:
        if (n < 2) {
            return false;
        }
        radeon_cp_spans(s, d[0], d + 1, n - 1);
        return true;
    case CP3_LOAD_PALETTE:
        return radeon_cp_load_palette(s, d, n);
    case CP3_CNTL_PAINT:
    case CP3_CNTL_PAINT_MULTI:
        return radeon_cp_paint(s, op, d, n);
    case CP3_CNTL_BITBLT:
    case CP3_CNTL_BITBLT_MULTI:
    case CP3_CNTL_TRANS_BITBLT:
        return radeon_cp_bitblt(s, op, d, n);
    case CP3_CNTL_HOSTDATA_BLT:
        return radeon_cp_hostdata(s, d, n);
    case CP3_CNTL_SMALLTEXT:
        return radeon_cp_smalltext(s, d, n);
    case CP3_CNTL_POLYLINE:
        return radeon_cp_polyline(s, d, n);
    case CP3_CNTL_POLYSCANLINES:
        return radeon_cp_polyscanlines(s, d, n);
    case CP3_CNTL_PAINT & 0x7f:
    case CP3_CNTL_BITBLT & 0x7f:
    case CP3_CNTL_SMALLTEXT & 0x7f:
    case CP3_CNTL_HOSTDATA_BLT & 0x7f:
    case CP3_CNTL_POLYLINE & 0x7f:
    case CP3_CNTL_POLYSCANLINES & 0x7f:
    case CP3_CNTL_PAINT_MULTI & 0x7f:
    case CP3_CNTL_BITBLT_MULTI & 0x7f:
    case CP3_CNTL_TRANS_BITBLT & 0x7f:
        radeon_cp_short(s, op, d, n);
        return true;
    case 0x23:
    case 0x25:
    case 0x27 ... 0x2b:
    case 0x2d ... 0x3f:
        radeon_3d_packet(s, op, d, n);
        return true;
    default:
        qemu_log_mask(LOG_UNIMP, "radeon_cp: packet 0x%02x:", op);
        for (uint32_t j = 0; j < n; j++) {
            qemu_log_mask(LOG_UNIMP, " %08x", d[j]);
        }
        qemu_log_mask(LOG_UNIMP, "\n");
        return true;
    }
}

static void radeon_cp_parser_reset(RadeonCPParser *p)
{
    p->left = 0;
    p->pos = 0;
    p->ready = false;
}

/*
 * Feeds one dword to a packet parser. Register writes happen at once; a
 * whole type 3 packet is left ready for radeon_cp_exec().
 */
static void radeon_cp_feed(RadeonState *s, RadeonCPParser *p, uint32_t dw)
{
    if (!p->left) {
        p->hdr = dw;
        p->pos = 0;
        switch (CP_PKT_TYPE(dw)) {
        case 0:
            p->reg = CP_PKT0_REG(dw);
            p->left = CP_PKT_COUNT(dw) + 1;
            break;
        case 1:
            p->left = 2;
            break;
        case 2:
            break;
        case 3:
            p->left = CP_PKT_COUNT(dw) + 1;
            break;
        }
        return;
    }
    p->left--;
    switch (CP_PKT_TYPE(p->hdr)) {
    case 0:
        radeon_cp_reg(s, p->reg, dw);
        if (!(p->hdr & CP_PKT0_ONE_REG_WR)) {
            p->reg += 4;
        }
        break;
    case 1:
        radeon_cp_reg(s, p->pos++ ? CP_PKT1_REG1(p->hdr) :
                   CP_PKT1_REG0(p->hdr), dw);
        break;
    case 3:
        p->buf[p->pos++] = dw;
        if (!p->left) {
            p->ready = true;
        }
        break;
    }
}

/* Engine */

static uint32_t radeon_cp_ring_dwords(RadeonState *s)
{
    /* no more than the 1M dwords a ring can be */
    return RB_BUFSZ(s->cp.rb_cntl) < 20 ? 2u << RB_BUFSZ(s->cp.rb_cntl) : 0;
}

/* The primary queue is fed by bus mastering from the ring */
static bool radeon_cp_ring_on(RadeonState *s)
{
    uint32_t mode = CSQ_MODE(s->cp.csq_cntl);

    return mode >= 2 && mode <= 8 && !(mode & 1);
}

/* Indirect buffers are taken by bus mastering */
static bool radeon_cp_ib_on(RadeonState *s)
{
    uint32_t mode = CSQ_MODE(s->cp.csq_cntl);

    return mode >= 3 && mode <= 8;
}

static void radeon_cp_writeback_rptr(RadeonState *s)
{
    if (!(s->cp.rb_cntl & RB_NO_UPDATE) && s->cp.rptr_addr_set) {
        radeon_gpu_write32(s, s->cp.rb_rptr_addr & ~3, s->cp.rb_rptr,
                           s->cp.rb_rptr_addr & 3);
    }
}

/* Reads ring dwords into the FIFO; false if there are none */
static bool radeon_cp_fetch(RadeonState *s)
{
    uint32_t n = radeon_cp_ring_dwords(s), mask, wptr, dw;
    bool moved = false;

    if (!n || !radeon_cp_ring_on(s)) {
        return false;
    }
    mask = n - 1;
    s->cp.rb_rptr &= mask;
    wptr = s->cp.rb_wptr & mask;
    if (s->cp.rb_rptr != wptr) {
        trace_radeon_cp_ring(s->cp.rb_rptr, wptr);
    }
    while (s->cp.rb_rptr != wptr && s->cp.fifo_count < CP_FIFO_DWORDS) {
        /* as many as there are up to the end of the ring, or of the page */
        uint32_t addr = s->cp.rb_base + s->cp.rb_rptr * 4;
        uint32_t k = s->cp.rb_rptr < wptr ? wptr - s->cp.rb_rptr :
                                            n - s->cp.rb_rptr;
        uint32_t buf[RADEON_CP_PREFETCH];

        k = MIN(k, CP_FIFO_DWORDS - s->cp.fifo_count);
        k = MIN(k, RADEON_CP_PREFETCH);
        k = MIN(k, (ATI_GPU_PAGE - (addr & (ATI_GPU_PAGE - 1))) / 4);
        k = MAX(k, 1);
        moved = true;
        if (!radeon_gpu_rw(s, addr, buf, k * 4, false)) {
            s->cp.rb_rptr = wptr;
            break;
        }
        for (uint32_t i = 0; i < k; i++) {
            dw = buf[i];
            s->cp.fifo[(s->cp.fifo_rd + s->cp.fifo_count) % CP_FIFO_DWORDS] =
                radeon_cp_swap(le32_to_cpu(dw), RB_SWAP(s->cp.rb_cntl));
            s->cp.fifo_count++;
        }
        s->cp.rb_rptr = (s->cp.rb_rptr + k) & mask;
    }
    if (moved) {
        radeon_cp_writeback_rptr(s);
    }
    return s->cp.fifo_count;
}

/* Throws away everything queued: a packet was rejected */
static void radeon_cp_abort(RadeonState *s)
{
    uint32_t n = radeon_cp_ring_dwords(s);
    uint32_t wptr = s->cp.rb_wptr & (n - 1);

    for (int i = 0; i < s->cp.ib_depth; i++) {
        radeon_cp_parser_reset(&s->cp.ibs[i].p);
    }
    s->cp.ib_depth = 0;
    s->cp.fifo_rd = 0;
    s->cp.fifo_count = 0;
    radeon_cp_parser_reset(&s->cp.ring);
    if (n && radeon_cp_ring_on(s) && s->cp.rb_rptr != wptr) {
        s->cp.rb_rptr = wptr;
        radeon_cp_writeback_rptr(s);
    }
}

static void radeon_cp_pause(RadeonState *s)
{
    timer_mod(s->cp.resume,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + CP_RESUME_NS);
}

/*
 * Runs the packet waiting in a parser. With a budget, a packet that costs
 * more than the slice has left waits for the next slice, unless it is the
 * first of its slice. Returns false if it has to wait.
 */
static bool radeon_cp_exec(RadeonState *s, RadeonCPParser *p, bool budget)
{
    uint64_t cost = radeon_cp_cost(s, CP_PKT3_OPCODE(p->hdr), p->buf, p->pos);
    bool ok;

    if (budget && s->cp.slice_packets && s->cp.work - (int64_t)cost < 0) {
        radeon_cp_pause(s);
        return false;
    }
    s->cp.work -= cost;
    s->cp.slice_packets++;
    p->ready = false;
    ok = radeon_cp_type3(s, p->hdr, p->buf, p->pos);
    if (!ok) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "radeon_cp: packet 0x%02x of %u dwords rejected\n",
                      CP_PKT3_OPCODE(p->hdr), p->pos);
        radeon_cp_abort(s);
    }
    return true;
}

/*
 * The next dword of an indirect buffer. They are read ahead up to the end
 * of the GPU page, as many at a time as fit, while the guest does not run.
 */
static bool radeon_cp_ib_dword(RadeonState *s, RadeonCPStream *st,
                               uint32_t *dw)
{
    uint32_t i = st->pos - st->ahead_pos;

    if (st->ahead_gen != s->tlb_gen || st->pos < st->ahead_pos ||
        i >= st->ahead_len) {
        uint32_t addr = st->base + st->pos * 4;
        uint32_t n = MIN(st->size - st->pos, RADEON_CP_PREFETCH);

        n = MIN(n, (ATI_GPU_PAGE - (addr & (ATI_GPU_PAGE - 1))) / 4);
        n = MAX(n, 1);
        st->ahead_len = 0;
        if (!radeon_gpu_rw(s, addr, st->ahead, n * 4, false)) {
            return false;
        }
        st->ahead_pos = st->pos;
        st->ahead_len = n;
        st->ahead_gen = s->tlb_gen;
        i = 0;
    }
    *dw = st->ahead[i];
    st->pos++;
    return true;
}

/*
 * Runs the indirect buffers and the ring: a slice at a time with slice,
 * or for a drain, as much as CP_DRAIN_WORK at once. Either has a budget.
 */
static void radeon_cp_run(RadeonState *s, bool slice)
{
    if (s->cp.running) {
        return;
    }
    s->cp.running = true;
    timer_del(s->cp.resume);
    s->cp.work = slice ? CP_WORK_SLICE : CP_DRAIN_WORK;
    s->cp.slice_packets = 0;
    for (;;) {
        RadeonCPParser *p;
        uint32_t dw;

        if (s->cp.ib_depth) {
            RadeonCPStream *st = &s->cp.ibs[s->cp.ib_depth - 1];

            p = &st->p;
            if (p->ready) {
                if (!radeon_cp_exec(s, p, true)) {
                    break;
                }
                continue;
            }
            if (st->pos >= st->size) {
                if (p->left) {
                    qemu_log_mask(LOG_GUEST_ERROR,
                                  "radeon_cp: indirect buffer ends in a "
                                  "packet\n");
                }
                radeon_cp_parser_reset(p);
                s->cp.ib_depth--;
                continue;
            }
            if (s->cp.work <= 0) {
                radeon_cp_pause(s);
                break;
            }
            if (!radeon_cp_ib_dword(s, st, &dw)) {
                radeon_cp_abort(s);
                continue;
            }
            dw = radeon_cp_swap(le32_to_cpu(dw), RB_SWAP(s->cp.rb_cntl));
        } else {
            p = &s->cp.ring;
            if (p->ready) {
                if (!radeon_cp_exec(s, p, true)) {
                    break;
                }
                continue;
            }
            if (!s->cp.fifo_count && !radeon_cp_fetch(s)) {
                break;
            }
            if (s->cp.work <= 0) {
                radeon_cp_pause(s);
                break;
            }
            dw = s->cp.fifo[s->cp.fifo_rd];
            s->cp.fifo_rd = (s->cp.fifo_rd + 1) % CP_FIFO_DWORDS;
            s->cp.fifo_count--;
        }
        s->cp.work--;
        radeon_cp_feed(s, p, dw);
    }
    s->cp.running = false;
}

static void radeon_cp_resume(void *opaque)
{
    RadeonState *s = opaque;
    MemReentrancyGuard *guard = &DEVICE(s)->mem_reentrancy_guard;
    bool engaged = guard->engaged_in_io;

    /* the guest ran since the last slice */
    radeon_tlb_flush(s);
    /* the CP writes memory by DMA, which must not come back to our MMIO */
    guard->engaged_in_io = true;
    radeon_cp_run(s, true);
    guard->engaged_in_io = engaged;
}

/*
 * What the 2D engine drew for a packet costs against the slice too: a
 * packet of a few dwords can fill the whole screen many times.
 */
void radeon_cp_charge_2d(RadeonState *s, uint64_t pixels)
{
    if (s->cp.running) {
        s->cp.work -= pixels / CP_2D_PIXELS_PER_WORK + 1;
    }
}

bool radeon_cp_busy(RadeonState *s)
{
    return s->cp.ib_depth || s->cp.fifo_count || timer_pending(s->cp.resume);
}

/* Finishes all queued work at once, before something that must follow it */
static void radeon_cp_drain(RadeonState *s)
{
    if (s->cp.ib_depth || s->cp.fifo_count || s->cp.ring.ready) {
        radeon_cp_run(s, false);
    }
}

/* A write to CP_IB_BUFSZ starts an indirect buffer */
static void radeon_cp_start_ib(RadeonState *s)
{
    uint32_t size = s->cp.ib_bufsz & 0x7fffff;
    RadeonCPStream *st;

    if (!radeon_cp_ib_on(s)) {
        qemu_log_mask(LOG_GUEST_ERROR, "radeon_cp: indirect buffer while "
                      "CP_CSQ_CNTL takes none\n");
        return;
    }
    if (!size) {
        return;
    }
    if (s->cp.ib_depth >= RADEON_CP_IB_DEPTH) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "radeon_cp: indirect buffers nested too deep\n");
        radeon_cp_abort(s);
        return;
    }
    trace_radeon_cp_ib(s->cp.ib_base & ~3, size);
    st = &s->cp.ibs[s->cp.ib_depth++];
    st->base = s->cp.ib_base & ~3;
    st->pos = 0;
    st->ahead_len = 0;
    st->size = size;
    radeon_cp_parser_reset(&st->p);
    /* from a packet, the engine goes on with it; from the CPU, start it */
    if (!s->cp.in_reg) {
        radeon_cp_run(s, true);
    }
}

static void radeon_cp_scratch(RadeonState *s, int i, uint32_t val)
{
    s->cp.scratch[i] = val;
    if (s->cp.scratch_umsk & BIT(i)) {
        radeon_gpu_write32(s, (s->cp.scratch_addr & ~0x1f) + i * 4, val,
                           (s->cp.scratch_umsk >> 16) & 3);
    }
}

/* Register interface, returns true if the register was handled here */

bool radeon_cp_mm_read(RadeonState *s, hwaddr addr, unsigned size,
                    uint32_t *val)
{
    /* a byte or a half of a register reads that part of it */
    switch (addr & ~3ULL) {
    case RADEON_MC_FB_LOCATION:
        *val = radeon_mc_fb_location(s);
        break;
    case RADEON_MC_AGP_LOCATION:
        *val = s->cp.mc_agp_location;
        break;
    case RADEON_AGP_BASE:
        *val = s->cp.agp_base;
        break;
    case RADEON_AIC_CNTL:
        *val = s->cp.aic_cntl;
        break;
    case RADEON_AIC_STAT:
        *val = 0;
        break;
    case RADEON_AIC_PT_BASE:
        *val = s->cp.aic_pt_base;
        break;
    case RADEON_AIC_LO_ADDR:
        *val = s->cp.aic_lo_addr;
        break;
    case RADEON_AIC_HI_ADDR:
        *val = s->cp.aic_hi_addr;
        break;
    case RADEON_CP_RB_BASE:
        *val = s->cp.rb_base;
        break;
    case RADEON_CP_RB_CNTL:
        *val = s->cp.rb_cntl;
        break;
    case RADEON_CP_RB_RPTR_ADDR:
        *val = s->cp.rb_rptr_addr;
        break;
    case RADEON_CP_RB_RPTR:
    case RADEON_CP_RB_RPTR_WR:
        *val = s->cp.rb_rptr;
        break;
    case RADEON_CP_RB_WPTR:
        *val = s->cp.rb_wptr;
        break;
    case RADEON_CP_IB_BASE:
        *val = s->cp.ib_base;
        break;
    case RADEON_CP_IB_BUFSZ:
        *val = s->cp.ib_bufsz;
        break;
    case RADEON_CP_CSQ_CNTL:
        /*
         * The low byte counts the free entries of the primary queue and the
         * next one those of the indirect queue. We run every packet as it
         * comes, so both queues (as big as the 128 dword PIO apertures) are
         * always empty. ATI's Radeon driver of Mac OS X 10.0 waits for room
         * in the indirect one before each packet, and drops the packet when
         * it never comes.
         */
        *val = (s->cp.csq_cntl & ~0xffff) | 0x8080;
        break;
    case RADEON_CP_CSQ_MODE:
        *val = s->cp.csq_mode;
        break;
    case RADEON_SCRATCH_UMSK:
        *val = s->cp.scratch_umsk;
        break;
    case RADEON_SCRATCH_ADDR:
        *val = s->cp.scratch_addr;
        break;
    case RADEON_SCRATCH_REG0 ... RADEON_SCRATCH_REG7:
        *val = s->cp.scratch[(addr - RADEON_SCRATCH_REG0) / 4];
        break;
    case RADEON_CP_STAT:
    case RADEON_CP_CSQ_STAT:
    case RADEON_CP_CSQ2_STAT:
        *val = 0; /* everything is done as soon as it is written */
        break;
    case RADEON_CP_ME_CNTL:
        *val = s->cp.me_cntl;
        break;
    case RADEON_CP_ME_RAM_ADDR:
        *val = s->cp.me_ram_addr;
        break;
    case RADEON_CP_ME_RAM_DATAH:
        *val = s->cp.me_ram[(s->cp.me_ram_raddr & 0xff) * 2];
        break;
    case RADEON_CP_ME_RAM_DATAL:
        *val = s->cp.me_ram[(s->cp.me_ram_raddr & 0xff) * 2 + 1];
        s->cp.me_ram_raddr++;
        break;
    case RADEON_RB2D_DSTCACHE_CTLSTAT:
    case RADEON_RB3D_DSTCACHE_CTLSTAT:
        *val = 0; /* never busy */
        break;
    default:
        return false;
    }
    if (size < 4) {
        *val = extract32(*val, (addr & 3) * 8, size * 8);
    }
    return true;
}

bool radeon_cp_mm_write(RadeonState *s, hwaddr addr, uint32_t data,
                     unsigned size)
{
    if ((addr >= RADEON_CP_CSQ_APER_PRIMARY &&
         addr < RADEON_CP_CSQ_APER_PRIMARY + 0x200) ||
        (addr >= RADEON_CP_CSQ_APER_INDIRECT &&
         addr < RADEON_CP_CSQ_APER_INDIRECT + 0x100)) {
        RadeonCPParser *p = addr < RADEON_CP_CSQ_APER_INDIRECT ?
                            &s->cp.ring : &s->cp.ib;

        /*
         * A packet that writes the CSQ apertures would feed the CP from
         * inside the CP, as deep as the guest likes: drop it.
         */
        if (s->cp.in_reg) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "radeon_cp: packet writes the CSQ aperture 0x%x\n",
                          (unsigned)addr);
            return true;
        }
        /* PIO mode: the packets are written straight to the CSQ */
        radeon_cp_drain(s);
        radeon_cp_feed(s, p, data);
        if (p->ready) {
            radeon_cp_exec(s, p, false);
        }
        /* and an indirect buffer that one of them started */
        radeon_cp_drain(s);
        return true;
    }
    if ((addr & 3) || size < 4) {
        /*
         * A byte or a half of one of our registers changes only those
         * bytes: ATI's Mac OS 9 driver sets the start and the top of
         * MC_FB_LOCATION with two 16-bit writes.
         */
        unsigned int shift = (addr & 3) * 8;
        uint32_t mask = (size >= 4 ? UINT32_MAX : BIT(size * 8) - 1) << shift;
        uint32_t cur;

        if (!radeon_cp_mm_read(s, addr & ~3ULL, 4, &cur)) {
            return false;
        }
        return radeon_cp_mm_write(s, addr & ~3ULL,
                                  (cur & ~mask) | ((data << shift) & mask), 4);
    }
    switch (addr) {
    case RADEON_MC_FB_LOCATION:
    case RADEON_MC_AGP_LOCATION:
    case RADEON_AGP_BASE:
    case RADEON_AIC_CNTL:
    case RADEON_AIC_PT_BASE:
    case RADEON_AIC_LO_ADDR:
    case RADEON_AIC_HI_ADDR:
        /* the apertures or the GART move */
        radeon_tlb_flush(s);
        break;
    }
    switch (addr) {
    case RADEON_MC_FB_LOCATION:
        s->cp.mc_fb_location = data;
        s->cp.mc_fb_location_set = true;
        break;
    case RADEON_MC_AGP_LOCATION:
        s->cp.mc_agp_location = data;
        break;
    case RADEON_AGP_BASE:
        s->cp.agp_base = data;
        break;
    case RADEON_AIC_CNTL:
        s->cp.aic_cntl = data;
        break;
    case RADEON_AIC_STAT:
    case RADEON_AIC_TLB_ADDR:
    case RADEON_AIC_TLB_DATA:
        break;
    case RADEON_AIC_PT_BASE:
        s->cp.aic_pt_base = data & ~(ATI_GPU_PAGE - 1);
        break;
    case RADEON_AIC_LO_ADDR:
        s->cp.aic_lo_addr = data & ~(ATI_GPU_PAGE - 1);
        break;
    case RADEON_AIC_HI_ADDR:
        s->cp.aic_hi_addr = data;
        break;
    case RADEON_CP_RB_BASE:
        s->cp.rb_base = data & ~3;
        break;
    case RADEON_CP_RB_CNTL:
        s->cp.rb_cntl = data;
        break;
    case RADEON_CP_RB_RPTR_ADDR:
        /* bits 1:0 swap the write-back; address 0 is a valid one */
        s->cp.rb_rptr_addr = data;
        s->cp.rptr_addr_set = true;
        break;
    case RADEON_CP_RB_RPTR:
    case RADEON_CP_RB_RPTR_WR:
        if (s->cp.rb_cntl & RB_RPTR_WR_ENA) {
            s->cp.rb_rptr = data & (radeon_cp_ring_dwords(s) - 1);
        }
        break;
    case RADEON_CP_RB_WPTR:
        s->cp.rb_wptr = data;
        if (radeon_cp_ring_on(s)) {
            radeon_cp_run(s, true);
        }
        break;
    case RADEON_CP_IB_BASE:
        s->cp.ib_base = data;
        break;
    case RADEON_CP_IB_BUFSZ:
        s->cp.ib_bufsz = data;
        radeon_cp_start_ib(s);
        break;
    case RADEON_CP_CSQ_CNTL:
        if (!s->cp.in_reg) {
            radeon_cp_drain(s);
        }
        s->cp.csq_cntl = data;
        if (CSQ_MODE(data) == 0) {
            radeon_cp_parser_reset(&s->cp.ring);
            s->cp.fifo_rd = 0;
            s->cp.fifo_count = 0;
        }
        if (radeon_cp_ring_on(s)) {
            radeon_cp_run(s, true);
        }
        break;
    case RADEON_CP_CSQ_MODE:
        s->cp.csq_mode = data;
        break;
    case RADEON_SCRATCH_UMSK:
        /* bits 17:16 swap the write-back */
        s->cp.scratch_umsk = data & 0x300ff;
        break;
    case RADEON_SCRATCH_ADDR:
        s->cp.scratch_addr = data;
        break;
    case RADEON_SCRATCH_REG0 ... RADEON_SCRATCH_REG7:
        radeon_cp_scratch(s, (addr - RADEON_SCRATCH_REG0) / 4, data);
        break;
    case RADEON_CP_ME_CNTL:
        s->cp.me_cntl = data;
        break;
    case RADEON_CP_ME_RAM_ADDR:
        s->cp.me_ram_addr = data;
        break;
    case RADEON_CP_ME_RAM_RADDR:
        s->cp.me_ram_raddr = data;
        break;
    case RADEON_CP_ME_RAM_DATAH:
        s->cp.me_ram[(s->cp.me_ram_addr & 0xff) * 2] = data;
        break;
    case RADEON_CP_ME_RAM_DATAL:
        s->cp.me_ram[(s->cp.me_ram_addr & 0xff) * 2 + 1] = data;
        s->cp.me_ram_addr++;
        break;
    case RADEON_RBBM_SOFT_RESET:
        if (data & RADEON_SOFT_RESET_CP) {
            timer_del(s->cp.resume);
            for (int i = 0; i < s->cp.ib_depth; i++) {
                radeon_cp_parser_reset(&s->cp.ibs[i].p);
            }
            s->cp.ib_depth = 0;
            s->cp.fifo_rd = 0;
            s->cp.fifo_count = 0;
            s->cp.rb_rptr = 0;
            s->cp.rb_wptr = 0;
            radeon_cp_parser_reset(&s->cp.ring);
            radeon_cp_parser_reset(&s->cp.ib);
        }
        s->cp.soft_reset = data;
        break;
    case WAIT_UNTIL:
    case RADEON_ISYNC_CNTL:
    case RADEON_RB2D_DSTCACHE_CTLSTAT:
    case RADEON_RB3D_DSTCACHE_CTLSTAT:
        break; /* the engine is always idle and coherent */
    default:
        return false;
    }
    return true;
}

/* Migration */

#define CP_PKT_DWORDS           0x4000      /* the body of a packet at most */

/* the body read so far fits the packet buffer */
static bool radeon_cp_parser_valid(void *opaque, int version_id)
{
    RadeonCPParser *p = opaque;

    return p->pos <= CP_PKT_DWORDS && p->left <= CP_PKT_DWORDS - p->pos &&
           (!p->ready || (!p->left && CP_PKT_TYPE(p->hdr) == 3));
}

static const VMStateDescription vmstate_radeon_cp_parser = {
    .name = "radeon/cp/parser",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(hdr, RadeonCPParser),
        VMSTATE_UINT32(left, RadeonCPParser),
        VMSTATE_UINT32(pos, RadeonCPParser),
        VMSTATE_UINT32(reg, RadeonCPParser),
        VMSTATE_BOOL(ready, RadeonCPParser),
        VMSTATE_VALIDATE("parser in bounds", radeon_cp_parser_valid),
        /* a partial packet: the dwords of its body so far */
        VMSTATE_VARRAY_UINT32(buf, RadeonCPParser, pos, 0,
                              vmstate_info_uint32, uint32_t),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_radeon_cp_stream = {
    .name = "radeon/cp/stream",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(base, RadeonCPStream),
        VMSTATE_UINT32(pos, RadeonCPStream),
        VMSTATE_UINT32(size, RadeonCPStream),
        VMSTATE_STRUCT(p, RadeonCPStream, 0, vmstate_radeon_cp_parser,
                       RadeonCPParser),
        VMSTATE_END_OF_LIST()
    },
};

/* the ring dwords read ahead go from the start of the FIFO */
static int radeon_cp_pre_save(void *opaque)
{
    RadeonState *s = opaque;
    RadeonCPState *cp = &s->cp;

    if (cp->fifo_rd) {
        g_autofree uint32_t *tmp = g_new(uint32_t, cp->fifo_count);

        for (uint32_t i = 0; i < cp->fifo_count; i++) {
            tmp[i] = cp->fifo[(cp->fifo_rd + i) % CP_FIFO_DWORDS];
        }
        memcpy(cp->fifo, tmp, cp->fifo_count * sizeof(uint32_t));
        cp->fifo_rd = 0;
    }
    return 0;
}

static bool radeon_cp_fifo_valid(void *opaque, int version_id)
{
    RadeonState *s = opaque;

    return s->cp.fifo_rd == 0 && s->cp.fifo_count <= CP_FIFO_DWORDS;
}

static int radeon_cp_post_load(void *opaque, int version_id)
{
    RadeonState *s = opaque;

    radeon_tlb_flush(s);
    if (s->cp.ib_depth < 0 || s->cp.ib_depth > RADEON_CP_IB_DEPTH) {
        return -EINVAL;
    }
    s->cp.running = false;
    s->cp.in_reg = false;
    return 0;
}

/*
 * The command processor, a subsection of the device's: its registers, the
 * packets it is in the middle of (a partial packet of the ring and of each
 * indirect buffer), the ring dwords it has read ahead and when it goes on
 * with the work left.
 */
const VMStateDescription vmstate_radeon_cp = {
    .name = "radeon/cp",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save = radeon_cp_pre_save,
    .post_load = radeon_cp_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(cp.mc_fb_location, RadeonState),
        VMSTATE_BOOL(cp.mc_fb_location_set, RadeonState),
        VMSTATE_UINT32(cp.mc_agp_location, RadeonState),
        VMSTATE_UINT32(cp.agp_base, RadeonState),
        VMSTATE_UINT32(cp.aic_cntl, RadeonState),
        VMSTATE_UINT32(cp.aic_pt_base, RadeonState),
        VMSTATE_UINT32(cp.aic_lo_addr, RadeonState),
        VMSTATE_UINT32(cp.aic_hi_addr, RadeonState),
        VMSTATE_UINT32(cp.rb_base, RadeonState),
        VMSTATE_UINT32(cp.rb_cntl, RadeonState),
        VMSTATE_UINT32(cp.rb_rptr_addr, RadeonState),
        VMSTATE_UINT32(cp.rb_rptr, RadeonState),
        VMSTATE_UINT32(cp.rb_wptr, RadeonState),
        VMSTATE_UINT32(cp.ib_base, RadeonState),
        VMSTATE_UINT32(cp.ib_bufsz, RadeonState),
        VMSTATE_UINT32(cp.csq_cntl, RadeonState),
        VMSTATE_UINT32(cp.csq_mode, RadeonState),
        VMSTATE_UINT32_ARRAY(cp.scratch, RadeonState, 8),
        VMSTATE_UINT32(cp.scratch_umsk, RadeonState),
        VMSTATE_UINT32(cp.scratch_addr, RadeonState),
        VMSTATE_UINT32(cp.me_cntl, RadeonState),
        VMSTATE_UINT32(cp.me_ram_addr, RadeonState),
        VMSTATE_UINT32(cp.me_ram_raddr, RadeonState),
        VMSTATE_UINT32_ARRAY(cp.me_ram, RadeonState, 512),
        VMSTATE_UINT32(cp.soft_reset, RadeonState),
        VMSTATE_BOOL(cp.rptr_addr_set, RadeonState),
        VMSTATE_STRUCT(cp.ring, RadeonState, 0, vmstate_radeon_cp_parser,
                       RadeonCPParser),
        VMSTATE_STRUCT(cp.ib, RadeonState, 0, vmstate_radeon_cp_parser,
                       RadeonCPParser),
        VMSTATE_UINT32(cp.fifo_rd, RadeonState),
        VMSTATE_UINT32(cp.fifo_count, RadeonState),
        VMSTATE_VALIDATE("fifo in bounds", radeon_cp_fifo_valid),
        VMSTATE_VARRAY_UINT32(cp.fifo, RadeonState, cp.fifo_count, 0,
                              vmstate_info_uint32, uint32_t),
        VMSTATE_STRUCT_ARRAY(cp.ibs, RadeonState, RADEON_CP_IB_DEPTH, 0,
                             vmstate_radeon_cp_stream, RadeonCPStream),
        VMSTATE_INT32(cp.ib_depth, RadeonState),
        VMSTATE_INT64(cp.work, RadeonState),
        VMSTATE_UINT32(cp.slice_packets, RadeonState),
        VMSTATE_TIMER_PTR(cp.resume, RadeonState),
        VMSTATE_UINT32_ARRAY(cp.palette, RadeonState, 256),
        VMSTATE_UINT32(cp.palette_format, RadeonState),
        VMSTATE_END_OF_LIST()
    },
};

void radeon_cp_reset(RadeonState *s)
{
    uint32_t *ring_buf = s->cp.ring.buf;
    uint32_t *ib_buf = s->cp.ib.buf;
    uint32_t *ibs_buf[RADEON_CP_IB_DEPTH];
    uint32_t *fifo = s->cp.fifo;
    QEMUTimer *resume = s->cp.resume;

    timer_del(resume);
    for (int i = 0; i < RADEON_CP_IB_DEPTH; i++) {
        ibs_buf[i] = s->cp.ibs[i].p.buf;
    }
    memset(&s->cp, 0, sizeof(s->cp));
    s->cp.ring.buf = ring_buf;
    s->cp.ib.buf = ib_buf;
    for (int i = 0; i < RADEON_CP_IB_DEPTH; i++) {
        s->cp.ibs[i].p.buf = ibs_buf[i];
    }
    s->cp.fifo = fifo;
    s->cp.resume = resume;
    /* no AGP aperture (start above end) */
    s->cp.mc_agp_location = 0x0000ffff;
    radeon_tlb_flush(s);
}

void radeon_cp_init(RadeonState *s)
{
    s->cp.ring.buf = g_new0(uint32_t, 0x4000);
    s->cp.ib.buf = g_new0(uint32_t, 0x4000);
    for (int i = 0; i < RADEON_CP_IB_DEPTH; i++) {
        s->cp.ibs[i].p.buf = g_new0(uint32_t, 0x4000);
    }
    s->cp.fifo = g_new0(uint32_t, CP_FIFO_DWORDS);
    s->cp.resume = timer_new_ns(QEMU_CLOCK_VIRTUAL, radeon_cp_resume, s);
    radeon_tlb_flush(s);
}

void radeon_cp_exit(RadeonState *s)
{
    timer_free(s->cp.resume);
    s->cp.resume = NULL;
    g_free(s->cp.ring.buf);
    g_free(s->cp.ib.buf);
    for (int i = 0; i < RADEON_CP_IB_DEPTH; i++) {
        g_free(s->cp.ibs[i].p.buf);
    }
    g_free(s->cp.fifo);
}
