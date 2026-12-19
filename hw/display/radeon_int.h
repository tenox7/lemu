/*
 * QEMU ATI SVGA emulation
 *
 * Copyright (c) 2019 BALATON Zoltan
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * This work is licensed under the GNU GPL license version 2 or later.
 */

#ifndef RADEON_INT_H
#define RADEON_INT_H

#include "qemu/timer.h"
#include "qemu/units.h"
#include "hw/pci/pci_device.h"
#include "hw/i2c/bitbang_i2c.h"
#include "hw/display/i2c-ddc.h"
#include "vga_int.h"
#include "qom/object.h"
#include "hw/display/radeon.h"

/*#define DEBUG_ATI*/

#ifdef DEBUG_ATI
#define DPRINTF(fmt, ...) printf("%s: " fmt, __func__, ## __VA_ARGS__)
#else
#define DPRINTF(fmt, ...) do {} while (0)
#endif

#ifndef PCI_VENDOR_ID_ATI
#define PCI_VENDOR_ID_ATI 0x1002
#endif
/* Radeon 7000 / VE (RV100), the default */
#define PCI_DEVICE_ID_ATI_RADEON_QY 0x5159
/* Radeon ES1000 (RN50), a server RV100 */
#define PCI_DEVICE_ID_ATI_RADEON_ES1000 0x515e

/* the chips of the R100 and R200 generations */
typedef enum RadeonFamily {
    RADEON_R100,        /* Radeon (7200), the first, with TCL */
    RADEON_RV100,       /* Radeon 7000 / VE, ES1000, Mobility M6: no TCL */
    RADEON_RS100,       /* IGP 320 */
    RADEON_RV200,       /* Radeon 7500, Mobility M7 */
    RADEON_RS200,       /* IGP 330 / 340 / 350, Mobility 7000 IGP */
    RADEON_R200,        /* Radeon 8500 / 9100, FireGL 8800 */
    RADEON_RV250,       /* Radeon 9000, Mobility M9 */
    RADEON_RS300,       /* IGP 9100, Mobility 9000 / 9100 IGP */
    RADEON_RV280,       /* Radeon 9200 / 9250, Mobility M9+ */
} RadeonFamily;

#define RADEON_MOBILITY     BIT(0)
#define RADEON_IGP          BIT(1)
#define RADEON_SINGLE_CRTC  BIT(2)
#define RADEON_PM_CAP       BIT(3)  /* a PCI power management capability */

typedef struct RadeonModel {
    uint16_t dev_id;
    uint8_t family;
    uint8_t flags;
    uint16_t subsys_id;     /* of ATI's own board (vendor ATI); 0: dev_id */
    const char *alias;      /* the model= name, or NULL */
    const char *name;
} RadeonModel;

const RadeonModel *radeon_find_model(uint16_t dev_id);

#define ATI_R100_LINEAR_APER_SIZE (128 * MiB)
#define ATI_R100_MMIO_SIZE (64 * KiB)

OBJECT_DECLARE_SIMPLE_TYPE(RadeonState, RADEON)

typedef struct RadeonRegs {
    uint32_t mm_index;
    uint32_t clock_cntl_index;
    uint32_t pll[64];
    uint32_t bios_scratch[8];
    uint32_t gen_int_cntl;
    uint32_t gen_int_status;
    uint32_t crtc_gen_cntl;
    uint32_t crtc_ext_cntl;
    uint32_t dac_cntl;
    uint32_t dac_ext_cntl;
    uint32_t dac_macro_cntl;
    uint32_t gpio_vga_ddc;
    uint32_t gpio_dvi_ddc;
    uint32_t gpio_monid;
    uint32_t config_cntl;
    uint32_t surface_cntl;
    uint32_t palette[256];
    uint32_t crtc_h_total_disp;
    uint32_t crtc_h_sync_strt_wid;
    uint32_t crtc_v_total_disp;
    uint32_t crtc_v_sync_strt_wid;
    uint32_t crtc_offset;
    uint32_t crtc_offset_cntl;
    uint32_t crtc_pitch;
    uint32_t cur_offset;
    uint32_t cur_hv_pos;
    uint32_t cur_hv_offs;
    uint32_t cur_color0;
    uint32_t cur_color1;
    uint32_t dst_offset;
    uint32_t dst_pitch;
    uint32_t dst_tile;
    uint32_t dst_width;
    uint32_t dst_height;
    uint32_t src_offset;
    uint32_t src_pitch;
    uint32_t src_tile;
    uint32_t src_x;
    uint32_t src_y;
    uint32_t dst_x;
    uint32_t dst_y;
    uint32_t dst_line_start;
    uint32_t dp_gui_master_cntl;
    uint32_t brush_y_x;
    uint32_t dp_brush_bkgd_clr;
    uint32_t dp_brush_frgd_clr;
    uint32_t brush_data[64];
    uint32_t dp_src_frgd_clr;
    uint32_t dp_src_bkgd_clr;
    uint16_t sc_top;
    uint16_t sc_left;
    uint16_t sc_bottom;
    uint16_t sc_right;
    uint16_t src_sc_bottom;
    uint16_t src_sc_right;
    uint32_t dp_cntl;
    uint32_t dp_datatype;
    uint32_t dp_mix;
    uint32_t dp_write_mask;
    uint32_t clr_cmp_cntl;
    uint32_t clr_cmp_clr_src;
    uint32_t clr_cmp_clr_dst;
    uint32_t clr_cmp_mask;
    uint32_t default_offset;
    uint32_t default_pitch;
    uint16_t default_sc_bottom;
    uint16_t default_sc_right;
    uint32_t default_tile;
    uint32_t rbbm_guicntl;
} RadeonRegs;

typedef struct RadeonHostDataState {
    bool active;
    uint32_t src_source;
    uint32_t row;
    uint32_t col;
} RadeonHostDataState;

typedef struct RadeonCPParser {
    uint32_t hdr;
    uint32_t left;      /* dwords of the current packet still to come */
    uint32_t pos;
    uint32_t reg;
    bool ready;         /* a whole type 3 packet waits to be run */
    uint32_t *buf;      /* body of a type 3 packet */
} RadeonCPParser;

/* an indirect buffer being run */
/* The dwords of an indirect buffer read ahead of the parser */
#define RADEON_CP_PREFETCH 256

typedef struct RadeonCPStream {
    uint32_t base;
    uint32_t pos;       /* dwords read */
    uint32_t size;
    RadeonCPParser p;
    /* dwords from pos on, read while tlb_gen was ahead_gen */
    uint32_t ahead[RADEON_CP_PREFETCH];
    uint32_t ahead_pos, ahead_len, ahead_gen;
} RadeonCPStream;

/*
 * A GPU page outside the video memory: its bus address, or for AGP the
 * address the bridge's GART gives, in as
 */
#define RADEON_TLB_SIZE 64

typedef struct RadeonTlbEntry {
    uint32_t gen;
    uint32_t page;
    hwaddr bus;
    AddressSpace *as;
} RadeonTlbEntry;

#define RADEON_CP_IB_DEPTH 4

typedef struct RadeonCPState {
    uint32_t mc_fb_location;
    bool mc_fb_location_set;
    uint32_t mc_agp_location;
    uint32_t agp_base;
    uint32_t aic_cntl;
    uint32_t aic_pt_base;
    uint32_t aic_lo_addr;
    uint32_t aic_hi_addr;
    uint32_t rb_base;
    uint32_t rb_cntl;
    uint32_t rb_rptr_addr;
    uint32_t rb_rptr;
    uint32_t rb_wptr;
    uint32_t ib_base;
    uint32_t ib_bufsz;
    uint32_t csq_cntl;
    uint32_t csq_mode;
    uint32_t scratch[8];
    uint32_t scratch_umsk;
    uint32_t scratch_addr;
    uint32_t me_cntl;
    uint32_t me_ram_addr;
    uint32_t me_ram_raddr;
    uint32_t me_ram[512];
    uint32_t soft_reset;
    bool rptr_addr_set; /* the driver gave CP_RB_RPTR_ADDR */
    bool in_reg;        /* a packet is writing a register */
    bool running;
    RadeonCPParser ring;    /* the ring, and the primary PIO aperture */
    RadeonCPParser ib;      /* the indirect PIO aperture */
    /* ring dwords fetched (CP_RB_RPTR is past them) but not yet run */
    uint32_t *fifo;
    uint32_t fifo_rd;
    uint32_t fifo_count;
    /* the indirect buffers being run, the innermost last */
    RadeonCPStream ibs[RADEON_CP_IB_DEPTH];
    int ib_depth;
    /* work left in this slice; the rest runs later from resume */
    int64_t work;
    uint32_t slice_packets;
    QEMUTimer *resume;
    /* the colour table of LOAD_PALETTE, for indexed HOSTDATA_BLT */
    uint32_t palette[256];
    uint32_t palette_format;    /* 0 none, 1 16 entries, 2 256 entries */
} RadeonCPState;

/* the vertex arrays of 3D_LOAD_VBPNTR */
typedef struct RadeonAos {
    uint32_t addr;
    uint8_t size;       /* dwords of a vertex */
    uint8_t stride;     /* dwords from a vertex to the next */
} RadeonAos;

#define ATI_TCL_VECTORS 0x200
#define ATI_TCL_SCALARS 0x200
#define ATI_AOS_MAX 16
#define ATI_SURFACES 8

/* a tiled surface as the CPU sees it, linear, over the frame buffer BAR */
typedef struct RadeonSurfAper {
    MemoryRegion mr;
    struct RadeonState *s;
    uint32_t lo, hi;    /* the video memory it covers */
    uint32_t pitch;
    unsigned int tile;  /* as DST_TILE: 1 macro, 3 macro and micro */
} RadeonSurfAper;

/*
 * Aperture n as the CPU sees it when its swap is not the one the video
 * memory is kept in: Mac OS X turns the 32 bit swap on for aperture 1 only
 * and writes its cursor and textures through aperture 0
 */
typedef struct RadeonAperSwap {
    MemoryRegion mr;
    struct RadeonState *s;
    int xm;             /* the byte address mask between the two */
} RadeonAperSwap;

#define ATI_PORT_DWORDS 0x4000

/* the memory of the transform and lighting engine, and its write ports */
typedef struct RadeonTCLState {
    float vec[ATI_TCL_VECTORS][4];
    float scl[ATI_TCL_SCALARS];
    uint32_t vec_idx;
    uint32_t vec_stride;
    uint32_t vec_dw;
    uint32_t vec_dwords;
    uint32_t scl_idx;
    uint32_t scl_stride;
    RadeonAos aos[ATI_AOS_MAX];
    int naos;
    /* the vertices written to SE_PORT_DATA since SE_VF_CNTL */
    uint32_t port[ATI_PORT_DWORDS];
    uint32_t port_count;
    uint32_t port_expected;
    /* the R100 fog table and its write index (FOG_TABLE_INDEX) */
    uint8_t fog_table[256];
    uint8_t fog_index;
    /*
     * An indexed draw (3D_DRAW_INDX, 3D_DRAW_INDX_2) without indices,
     * which waits for 3D_INDX_BUFFER to fetch them from memory
     */
    bool indx_pending;
    uint32_t indx_fmt;
    uint32_t indx_vf;
    /*
     * The R200's vertices made from the vertex state registers
     * (SE_VTX_ST_*) since SE_VF_CNTL, drawn at SE_VTX_ST_END_OF_PKT
     */
    uint32_t *st_buf;
    uint32_t st_dwords;         /* in st_buf */
    uint32_t st_alloc;
    uint32_t st_count;          /* vertices */
    uint32_t st_size;           /* dwords a vertex */
    uint32_t st_fmt0, st_fmt1;  /* SE_VTX_FMT_0 and _1 of those vertices */
    /*
     * The R100's diffuse colour of the last vertex that had one: a vertex
     * format without colour takes it (ATI's Mac OS X driver draws glBitmap
     * as points of x and y in the colour of a point before them)
     */
    bool color_set;
    float color[4];
} RadeonTCLState;

struct RadeonState {
    PCIDevice dev;
    VGACommonState vga;
    char *model;
    uint16_t dev_id;
    uint16_t subsys_vendor;
    uint16_t subsys_id;
    uint8_t revision;
    const RadeonModel *chip;
    uint8_t mode;
    uint8_t use_pixman;
    bool cursor_guest_mode;
    OnOffAuto agp_mode;         /* the agp property: auto on an AGP bus */
    bool agp;
    /* the AGP bridge's GART: AGP transfers go through it, when there is one */
    AddressSpace agp_as;
    bool agp_gart;
    /*
     * Where GPU pages outside the video memory are, through the PCI GART
     * or the AGP bridge's GART: tlb_gen tags the entries that are valid,
     * and goes up when the guest runs again (radeon_tlb_flush)
     */
    uint32_t tlb_gen;
    RadeonTlbEntry tlb[RADEON_TLB_SIZE];
    bool default_rom;
    uint16_t cursor_size;
    uint32_t cursor_offset;
    uint32_t cursor_hv_offs;
    uint32_t cursor_hash;       /* of what the host cursor was made from */
    bool cursor_host_visible;   /* the host shows the cursor */
    QEMUCursor *cursor;
    QEMUTimer vblank_timer;
    bitbang_i2c_interface bbi2c;
    I2CDDCState i2cddc;
    uint64_t linear_aper_sz;
    MemoryRegion linear_aper;
    MemoryRegion vram_view;
    MemoryRegion aper0;
    MemoryRegion aper1;
    MemoryRegion io;
    MemoryRegion mm;
    RadeonRegs regs;
    RadeonHostDataState host_data;
    RadeonCPState cp;
    RadeonTCLState tcl;
    /*
     * The visible buffer kept in another order than the memory around it,
     * as the display cannot show the swap that the CPU now uses there
     */
    bool vis_pin;
    uint32_t vis_lo, vis_hi;
    int vis_xm;
    /*
     * The CPU's view of the surfaces that are tiled: an aperture over each
     * of them that turns its linear addresses into tiled ones
     */
    RadeonSurfAper surf_aper[ATI_SURFACES];
    RadeonAperSwap aper_swap[2];
    /* the tile row that CRTC_OFFSET_CNTL gives the display, and its scan */
    uint8_t crtc_tile_line_active;
    struct {
        uint32_t base;
        uint32_t pitch;
        uint32_t start_tile;
        unsigned int cpp;
        unsigned int start_line;
    } scanout;
    uint32_t *mmregs;   /* registers that are only stored */
    /*
     * The display's clock and scan: the PLL dividers in use (PPLL_REF_DIV
     * and PPLL_DIV_0 to 3), the offset and pitch the CRTC shows (CRTC_OFFSET
     * and CRTC_PITCH take effect at the vertical blank when the guest locks
     * them or a flip is pending) and where the CRTC is in its frame.
     */
    uint32_t pll_active[5];
    uint32_t crtc_offset_active;
    uint32_t crtc_pitch_active;
    int64_t crtc_frame_start_ns;
    int64_t crtc_frame_elapsed_ns;  /* into the frame, for migration */
    uint32_t crtc_event_line;
    uint32_t crtc_frame;
    uint16_t crtc_vline;
    bool crtc_vblank_save;
};

/* the R200 family: R200, RV250, RV280 and the RS300 IGPs */
static inline bool radeon_is_r200(RadeonState *s)
{
    return s->chip->family >= RADEON_R200;
}

const char *ati_reg_name(int num);
void radeon_tcl_write(RadeonState *s, uint32_t addr, uint32_t val);
void radeon_mm_write(void *opaque, hwaddr addr, uint64_t data,
                     unsigned int size);


uint32_t radeon_fb_offset(RadeonState *s, uint32_t gpu_addr);
int radeon_vram_xm(RadeonState *s, uint32_t off);
bool radeon_gpu_vram_offset(RadeonState *s, uint32_t gpu_addr, uint32_t *off);
bool radeon_2d_vram_offset(RadeonState *s, uint32_t gpu_addr, uint32_t *off);
bool radeon_gpu_mapped(RadeonState *s, uint32_t addr, uint32_t len,
                       bool write);
bool radeon_tile_offset(uint32_t base, uint32_t pitch, unsigned int cpp,
                        unsigned int tile, uint32_t xbyte, uint32_t y,
                        uint64_t *offset);
void radeon_surface_update(RadeonState *s);
void radeon_aper_swap_update(RadeonState *s);
void radeon_3d_packet(RadeonState *s, uint8_t op, const uint32_t *d,
                      uint32_t n);
bool radeon_gpu_rw(RadeonState *s, uint32_t addr, void *buf, uint32_t len,
                bool write);
bool radeon_gpu_in_aperture(RadeonState *s, uint32_t addr);
void radeon_tlb_flush(RadeonState *s);
bool radeon_3d_mm_read(RadeonState *s, hwaddr addr, unsigned size,
                       uint32_t *val);
bool radeon_3d_mm_write(RadeonState *s, hwaddr addr, uint32_t data,
                        unsigned size);
bool radeon_cp_mm_read(RadeonState *s, hwaddr addr, unsigned size,
                    uint32_t *val);
bool radeon_cp_mm_write(RadeonState *s, hwaddr addr, uint32_t data,
                     unsigned size);
void radeon_cp_reset(RadeonState *s);
void radeon_cp_init(RadeonState *s);
void radeon_cp_exit(RadeonState *s);
bool radeon_cp_busy(RadeonState *s);
void radeon_cp_charge_2d(RadeonState *s, uint64_t pixels);

#define RADEON_GUI_IDLE_INT BIT(19)

bool radeon_combios_install(RadeonState *s, uint8_t *rom, uint64_t rom_size);
void radeon_2d_complete(RadeonState *s);
void radeon_2d_blt(RadeonState *s);
void radeon_2d_line(RadeonState *s, uint32_t end);
void radeon_2d_bresenham(RadeonState *s, uint32_t err, uint32_t inc,
                         uint32_t dec, unsigned int length);
void radeon_2d_reset(RadeonState *s);
void radeon_host_data_write(RadeonState *s, uint32_t data, bool last);
void radeon_host_data_finish(RadeonState *s);
extern const VMStateDescription vmstate_radeon_2d;
extern const VMStateDescription vmstate_radeon_cp;
extern const VMStateDescription vmstate_radeon_tcl;
extern const VMStateDescription vmstate_radeon_3d;
extern const VMStateDescription vmstate_radeon_color;

#endif /* RADEON_INT_H */
