/*
 * QEMU ATI SVGA emulation
 *
 * Copyright (c) 2019 BALATON Zoltan
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * This work is licensed under the GNU GPL license version 2 or later.
 */

#ifndef ATI_INT_H
#define ATI_INT_H

#include "qemu/timer.h"
#include "qemu/units.h"
#include "hw/pci/pci_device.h"
#include "hw/i2c/bitbang_i2c.h"
#include "hw/display/i2c-ddc.h"
#include "migration/vmstate.h"
#include "vga_int.h"
#include "qom/object.h"

/*#define DEBUG_ATI*/

#ifdef DEBUG_ATI
#define DPRINTF(fmt, ...) printf("%s: " fmt, __func__, ## __VA_ARGS__)
#else
#define DPRINTF(fmt, ...) do {} while (0)
#endif

#define PCI_VENDOR_ID_ATI 0x1002
/*
 * Rage128 Pro GL. The R100 generation (RV100, RV200, ES1000) is the radeon
 * device, see radeon_int.h.
 */
#define PCI_DEVICE_ID_ATI_RAGE128_PF 0x5046

#define ATI_RAGE128_LINEAR_APER_SIZE (64 * MiB)
#define ATI_RAGE128_MMIO_SIZE (16 * KiB)
#define ATI_HOST_DATA_BANK_DWORDS 4
#define ATI_2D_MAX_PIXELS (16U * 1024U * 1024U)
#define ATI_CCE_MAX_DEPTH 4
/* the longest type 3 packet the CCE gathers, in dwords */
#define ATI_CCE_PKT3_MAX 1024
/* Two 64x64 mono cursor planes */
#define ATI_CURSOR_MAX_BYTES (64 * 64 / 4)

#define TYPE_ATI_VGA "ati-vga"
OBJECT_DECLARE_SIMPLE_TYPE(ATIVGAState, ATI_VGA)

#define ATI_PLL_REG_COUNT 64

typedef struct ATIVGARegs {
    uint32_t mm_index;
    uint32_t clock_cntl_index;
    uint32_t pll[ATI_PLL_REG_COUNT];
    uint32_t pll_active[5];
    /* Incoming migration compatibility; updates are immediate. */
    bool pll_pending;
    uint32_t bios_scratch[8];
    uint32_t gen_int_cntl;
    uint32_t gen_int_status;
    uint32_t crtc_gen_cntl;
    uint32_t crtc_ext_cntl;
    uint32_t dac_cntl;
    uint32_t gpio_vga_ddc;
    uint32_t gpio_dvi_ddc;
    uint32_t gpio_monid;
    uint32_t amcgpio_mask;
    uint32_t amcgpio_a;
    uint32_t amcgpio_en;
    uint32_t config_cntl;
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
    uint32_t dp_gui_master_cntl;
    uint32_t bres[3];
    uint32_t trail[4];
    uint32_t scale[9];
    uint32_t scale_3d_cntl;
    uint32_t scale_3d_datatype;
    uint32_t brush_y_x;
    uint32_t brush_data[64];
    uint32_t dp_brush_bkgd_clr;
    uint32_t dp_brush_frgd_clr;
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
} ATIVGARegs;

/* where the Rage 128 Pro has its AGP capability */
#define ATI_AGP_CAP 0x50

typedef struct ATICCEStream {
    uint64_t base;
    uint32_t pos;
    uint32_t remaining;
    uint32_t mask;
    uint32_t header;
    uint32_t packet_count;
    uint32_t packet_index;
} ATICCEStream;

typedef struct ATICCEState {
    uint32_t pci_gart_page;
    uint32_t agp_base;          /* the bus address of the AGP aperture */
    uint32_t agp_cntl;
    uint32_t buffer_offset;
    uint32_t buffer_cntl;
    uint32_t buffer_wm_cntl;
    uint32_t rptr_addr;
    uint32_t rptr;
    uint32_t wptr;
    uint32_t ind_offset;
    uint32_t ind_size;
    uint32_t micro_cntl;
    uint32_t scratch[6];
    uint32_t gen_reset_cntl;
    ATICCEStream streams[ATI_CCE_MAX_DEPTH + 1];
    uint32_t stream_count;
    bool halted;
    /* the packet that PM4_FIFO_DATA_EVEN and _ODD take in a PIO mode */
    uint32_t pio_header;
    uint32_t pio_count;
    uint32_t pio_index;
    uint32_t pkt3[ATI_CCE_PKT3_MAX];    /* the type 3 packet so far */
    /* Per-operation work limits, never migrated. */
    uint64_t command_budget;
    uint64_t blit_budget;
    bool processing;
    bool budget_exhausted;
    bool pio_run;               /* streams[0] is an indirect of PIO */
} ATICCEState;

typedef struct ATIHostDataState {
    bool active;
    uint32_t row;
    uint32_t col;
    uint32_t next;
    uint32_t acc[ATI_HOST_DATA_BANK_DWORDS];
    uint8_t pending[3];
    uint8_t pending_count;
} ATIHostDataState;

typedef struct ATICursorState {
    uint32_t offset;
    uint32_t hv_pos;
    uint32_t hv_offs;
} ATICursorState;

struct ATIVGAState {
    PCIDevice dev;
    VGACommonState vga;
    char *model;
    uint16_t dev_id;
    uint8_t mode;
    uint8_t use_pixman;
    bool cursor_guest_mode;
    uint8_t cursor_width;
    uint8_t cursor_height;
    uint8_t cursor_x_offset;
    uint32_t cursor_offset;
    ATICursorState cursor_active;
    QEMUCursor *cursor;
    uint8_t cursor_image[ATI_CURSOR_MAX_BYTES];
    uint32_t cursor_image_offset;
    uint32_t cursor_image_size;
    uint16_t cursor_image_stride;
    uint8_t cursor_image_x_offset;
    uint8_t cursor_image_width;
    uint8_t cursor_image_height;
    bool cursor_image_valid;
    bool cursor_host_visible;
    int cursor_host_x;
    int cursor_host_y;
    QEMUTimer vblank_timer;
    int64_t crtc_frame_start_ns;
    int64_t crtc_frame_elapsed_ns;
    uint32_t crtc_frame;
    uint16_t crtc_event_line;
    uint16_t crtc_vline;
    bool crtc_vblank_save;
    bool crtc_fix_vsync_timing;
    uint32_t crtc_offset_active;
    uint32_t crtc_pitch_active;
    uint8_t crtc_tile_line_active;
    bitbang_i2c_interface bbi2c;
    I2CDDCState i2cddc;
    uint64_t linear_aper_sz;
    MemoryRegion linear_aper;
    MemoryRegion aper1;
    MemoryRegion io;
    MemoryRegion mm;
    ATIVGARegs regs;
    ATIHostDataState host_data;
    /* Host-only staging storage; nested commands use their own allocation. */
    uint8_t *blt_row_buffer;
    size_t blt_row_buffer_size;
    bool blt_row_buffer_busy;
    ATICCEState cce;
    QEMUTimer cce_timer;
    uint64_t cce_generation;
    bool default_rom;
    OnOffAuto agp_mode;         /* the agp property: auto on an AGP bus */
    bool agp;
    AddressSpace agp_as;        /* the AGP aperture, through the GART */
    bool agp_gart;
};

const char *ati_reg_name(int num);

bool ati_2d_reg_read(ATIVGAState *s, hwaddr addr, uint64_t *value,
                     unsigned int size);
bool ati_2d_reg_write(ATIVGAState *s, hwaddr addr, uint64_t value,
                      unsigned int size);
void ati_2d_complete(ATIVGAState *s);
void ati_2d_blt(ATIVGAState *s);
bool ati_host_data_write(ATIVGAState *s, uint32_t data, bool last);
void ati_host_data_finish(ATIVGAState *s);
bool ati_cce_read(ATIVGAState *s, hwaddr addr, uint64_t *data,
                  unsigned int size);
bool ati_cce_write(ATIVGAState *s, hwaddr addr, uint64_t data,
                   unsigned int size);
void ati_cce_reset(ATIVGAState *s);
void ati_cce_init(ATIVGAState *s);
int ati_cce_post_load(ATIVGAState *s);
bool ati_cce_consume_work(ATIVGAState *s, uint64_t work, bool blit);
extern const VMStateDescription vmstate_ati_cce;
void ati_mmio_write(ATIVGAState *s, hwaddr addr, uint64_t data,
                    unsigned int size);

#endif /* ATI_INT_H */
