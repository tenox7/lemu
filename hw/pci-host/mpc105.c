/*
 * Motorola MPC105 "Eagle" PCI bridge/memory controller
 *
 * Only address map A (the PReP map) is modelled, the one the BeBox uses:
 *
 *   0x00000000-0x7fffffff  System memory, decoded by the memory bank
 *   0x80000000-0x807fffff  ISA/PCI I/O, contiguous or discontiguous
 *   0x80800000-0x80ffffff  direct-mapped PCI configuration
 *   0x81000000-0xbf7fffff  PCI I/O 0x01000000-0x3f7fffff
 *   0xbffffff0-0xbfffffff  PCI/ISA interrupt acknowledge
 *   0xc0000000-0xfeffffff  PCI memory 0x00000000-0x3effffff
 *   0xff000000-0xffffffff  ROM, board's
 *
 * PCI masters see RAM at PCI 0x80000000.
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pci_bus.h"
#include "hw/pci/pci_host.h"
#include "hw/pci-host/mpc105.h"
#include "hw/core/qdev-properties.h"
#include "hw/intc/i8259.h"
#include "hw/core/irq.h"
#include "hw/core/cpu.h"
#include "exec/tb-flush.h"
#include "target/ppc/cpu.h"
#include "qom/object.h"
#include "migration/vmstate.h"
#include "trace.h"

OBJECT_DECLARE_SIMPLE_TYPE(MPC105State, MPC105_PCI_HOST_BRIDGE)

#define MPC105_RAM_WINDOW   (2 * GiB)
#define MPC105_MAX_CHUNKS   256

/* Configuration registers */
#define MPC105_MSAR1        0x80
#define MPC105_MSAR2        0x84
#define MPC105_EMSAR1       0x88
#define MPC105_EMSAR2       0x8c
#define MPC105_MEAR1        0x90
#define MPC105_MEAR2        0x94
#define MPC105_EMEAR1       0x98
#define MPC105_EMEAR2       0x9c
#define MPC105_MBEN         0xa0
#define MPC105_PICR1        0xa8
#define MPC105_PICR2        0xac
#define MPC105_ALT_OSV1     0xba
#define MPC105_ALT_OSV2     0xbb
#define MPC105_ERRENR1      0xc0
#define MPC105_ERRDR1       0xc1
#define MPC105_BUS_ESR      0xc3
#define MPC105_ERRENR2      0xc4
#define MPC105_ERRDR2       0xc5
#define MPC105_PCI_ESR      0xc7
#define MPC105_MCCR1        0xf0
#define MPC105_MCCR2        0xf4
#define MPC105_MCCR3        0xf8
#define MPC105_MCCR4        0xfc

#define PICR1_LE_MODE       0x00000020
#define PICR1_NO_PORT_REGS  0x00000080
#define PICR1_TEA_EN        0x00000400
#define PICR1_FLASH_WR_EN   0x00001000
#define PICR1_CF_MP_ID      0x00008000
#define PICR1_XATS          0x00010000
#define PICR1_XIO_MODE      0x00080000
#define PICR1_RCS0          0x00100000
#define PICR1_RO            0x0011c100

#define PICR2_L2_UPDATE_EN  0x80000000
#define PICR2_L2_EN         0x40000000
#define PICR2_CF_FLUSH_L2   0x10000000

#define MPC105_EXT_CFG1     0x092
#define MPC105_EXT_CFG2     0x81c
#define MPC105_EXT_CFG3     0x850

#define MCCR1_MEMGO         0x00080000
#define MCCR1_FNR           0x00400000
#define MCCR1_32N64         0x00200000

struct MPC105State {
    PCIHostState parent_obj;

    MemoryRegion *ram;
    PCIDevice *pci;

    qemu_irq irqs[MPC105_PCI_NUM_IRQS];
    qemu_irq flash_wr_en;

    AddressSpace pci_io_as;
    AddressSpace pci_memory_as;
    MemoryRegion pci_io;
    MemoryRegion isa_io;
    MemoryRegion pci_io_high;
    MemoryRegion pci_memory;
    MemoryRegion pci_memory_window;
    MemoryRegion intack;
    MemoryRegion ram_window;
    MemoryRegion chunks[MPC105_MAX_CHUNKS];
    unsigned nb_chunks;
    MemoryRegion bm;
    MemoryRegion bm_ram;
    MemoryRegion bm_ram_le;
    MemoryRegion bm_pci_memory;
    AddressSpace bm_as;
    AddressSpace bm_ram_as;

    uint32_t ram_banks;
    bool powerstack_irqs;
};

/* The PCI function (device 0 function 0) carries the configuration
 * registers.  It is a plain PCIDevice with no extra state of its own;
 * the wrapper struct exists so it can have a VMStateDescription with a
 * post_load that re-runs the register-derived updates. */
typedef struct MPC105PCIState {
    PCIDevice parent_obj;
} MPC105PCIState;

static inline uint32_t mpc105_reg(MPC105State *s, int reg)
{
    return pci_get_long(s->pci->config + reg);
}

/* MPC105UM Appendix B, Table B-1: in little-endian mode the 60x BIU
 * munges every address by XORing the low bits with a value that
 * depends on the access size. */
static inline hwaddr mpc105_munge_xor(unsigned size)
{
    switch (size) {
    case 1:
        return 7;
    case 2:
        return 6;
    case 4:
        return 4;
    default:
        return 0;   /* 8 bytes: no change */
    }
}

/* PICR1_LE_MODE configures the MPC105 to unmunge addresses and reverse
 * the byte lanes for PCI accesses while the 60x runs little-endian
 * (MPC105UM Appendix B).  The CPU translator emits munged addresses
 * with flipped endianness in that mode (HFLAGS_MUNGE); the ops below
 * undo both before forwarding to PCI.
 *
 * The munging itself is performed by the processor BIU only while
 * MSR[LE] is set (MPC105UM Appendix B.2), so the bridge must only
 * unmunge while a CPU is actually running little-endian.  PICR1_LE_MODE
 * alone is not sufficient: firmware may set it while the CPU is still
 * big-endian (PPCBug sets it via the port 0x92 shadow, which is a PIB
 * register on the PowerStack per the Ultra 60x manual), and unmunging
 * those accesses would corrupt them. */
static bool mpc105_le_mode(MPC105State *s)
{
    CPUState *cs;

    if (!(mpc105_reg(s, MPC105_PICR1) & PICR1_LE_MODE)) {
        return false;
    }
    CPU_FOREACH(cs) {
        if (POWERPC_CPU(cs)->env.hflags & (1 << HFLAGS_LE)) {
            return true;
        }
    }
    return false;
}

/*
 * Lay RAM out over the enabled banks, in bank order. A bank bigger than
 * what is left of RAM mirrors it, and banks past the end of RAM stay
 * empty, which is how the boot code finds the size of each bank.
 */
static void mpc105_update_ram(MPC105State *s)
{
    uint64_t start = mpc105_reg(s, MPC105_MSAR1) |
                     (uint64_t)mpc105_reg(s, MPC105_MSAR2) << 32;
    uint64_t xstart = mpc105_reg(s, MPC105_EMSAR1) |
                      (uint64_t)mpc105_reg(s, MPC105_EMSAR2) << 32;
    uint64_t end = mpc105_reg(s, MPC105_MEAR1) |
                   (uint64_t)mpc105_reg(s, MPC105_MEAR2) << 32;
    uint64_t xend = mpc105_reg(s, MPC105_EMEAR1) |
                    (uint64_t)mpc105_reg(s, MPC105_EMEAR2) << 32;
    uint8_t enable = s->pci->config[MPC105_MBEN];
    bool memgo = mpc105_reg(s, MPC105_MCCR1) & MCCR1_MEMGO;
    uint64_t ram_size = s->ram ? memory_region_size(s->ram) : 0;
    uint64_t placed = 0;
    unsigned i;
    int bank;

    memory_region_transaction_begin();
    for (i = 0; i < s->nb_chunks; i++) {
        memory_region_del_subregion(&s->ram_window, &s->chunks[i]);
        object_unparent(OBJECT(&s->chunks[i]));
    }
    s->nb_chunks = 0;

    if (s->ram_banks) {
        uint64_t bank_size = ram_size / s->ram_banks;

        for (bank = 0; memgo && bank < 8; bank++) {
            int sh = bank * 8;
            uint32_t bstart = ((start >> sh) & 0xff) << 20 |
                              ((xstart >> sh) & 0x3) << 28;
            uint32_t bend = ((end >> sh) & 0xff) << 20 |
                            ((xend >> sh) & 0x3) << 28 | 0xfffff;
            uint64_t left, at, pos, base;

            if (bank >= s->ram_banks || !(enable & (1 << bank)) ||
                bend < bstart || !bank_size) {
                continue;
            }
            base = bank * bank_size;
            trace_mpc105_ram_bank(bank, bstart, bend, base);

            left = (uint64_t)bend - bstart + 1;
            at = bstart;
            pos = 0;
            while (left && s->nb_chunks < MPC105_MAX_CHUNKS) {
                uint64_t len = MIN(left, bank_size - pos);
                MemoryRegion *mr = &s->chunks[s->nb_chunks];
                g_autofree char *name =
                    g_strdup_printf("mpc105-bank%d.%u", bank, s->nb_chunks);

                memory_region_init_alias(mr, OBJECT(s), name, s->ram,
                                         base + pos, len);
                memory_region_add_subregion(&s->ram_window, at, mr);
                s->nb_chunks++;
                at += len;
                left -= len;
                pos += len;
                if (pos == bank_size) {
                    pos = 0;
                }
            }
        }
    } else {
        for (bank = 0; memgo && bank < 8; bank++) {
            int sh = bank * 8;
            uint32_t bstart = ((start >> sh) & 0xff) << 20 |
                              ((xstart >> sh) & 0x3) << 28;
            uint32_t bend = ((end >> sh) & 0xff) << 20 |
                            ((xend >> sh) & 0x3) << 28 | 0xfffff;
            uint64_t left, at, off;

            if (!(enable & (1 << bank)) || bend < bstart ||
                placed >= ram_size) {
                continue;
            }
            trace_mpc105_ram_bank(bank, bstart, bend, placed);

            left = (uint64_t)bend - bstart + 1;
            at = bstart;
            off = placed;
            placed += left;
            while (left && s->nb_chunks < MPC105_MAX_CHUNKS) {
                uint64_t len = MIN(left, ram_size - off);
                MemoryRegion *mr = &s->chunks[s->nb_chunks];
                g_autofree char *name =
                    g_strdup_printf("mpc105-bank%d.%u", bank, s->nb_chunks);

                memory_region_init_alias(mr, OBJECT(s), name, s->ram, off, len);
                memory_region_add_subregion(&s->ram_window, at, mr);
                s->nb_chunks++;
                at += len;
                left -= len;
                off = 0;
            }
        }
    }
    memory_region_transaction_commit();

    /* The RAM bank configuration changed the memory map.  Flush TBs
     * so that they are re-translated with the correct host address
     * mapping (db->host_addr[0]). */
    {
        CPUState *cs;
        CPU_FOREACH(cs) {
            queue_tb_flush(cs);
        }
    }
}

static void mpc105_update_picr1(MPC105State *s)
{
    uint32_t picr1 = mpc105_reg(s, MPC105_PICR1);
    bool le = !!(picr1 & PICR1_LE_MODE);
    CPUState *cs;

    CPU_FOREACH(cs) {
        /* This platform unmunges PCI/ROM accesses in LE mode, so the
         * CPU's BIU munging must be modelled in the translator. */
        POWERPC_CPU(cs)->env.platform_munge = true;
        ppc_set_platform_le(&POWERPC_CPU(cs)->env, le);
    }
    memory_region_set_enabled(&s->bm_ram_le, le);
    qemu_set_irq(s->flash_wr_en, !!(picr1 & PICR1_FLASH_WR_EN));
}

static void mpc105_config_write(PCIDevice *d, uint32_t addr, uint32_t val,
                                int len);

static void mpc105_set_config_bits(MPC105State *s, int reg, uint32_t mask,
                                   uint32_t bits)
{
    uint32_t old = mpc105_reg(s, reg);
    uint32_t new = (old & ~mask) | (bits & mask);

    if (new != old) {
        mpc105_config_write(s->pci, reg, new, 4);
    }
}

static bool mpc105_ext_config_addr(hwaddr addr)
{
    return addr == MPC105_EXT_CFG1 || addr == MPC105_EXT_CFG2 ||
           addr == MPC105_EXT_CFG3;
}

static uint8_t mpc105_ext_config_read(MPC105State *s, hwaddr addr)
{
    uint32_t picr1 = mpc105_reg(s, MPC105_PICR1);
    uint32_t picr2 = mpc105_reg(s, MPC105_PICR2);

    switch (addr) {
    case MPC105_EXT_CFG1:
        return (picr1 & PICR1_LE_MODE) ? 0x02 : 0;
    case MPC105_EXT_CFG2:
        return ((picr2 & PICR2_L2_UPDATE_EN) ? 0x80 : 0) |
               ((picr2 & PICR2_L2_EN) ? 0x40 : 0) |
               ((picr1 & PICR1_TEA_EN) ? 0x20 : 0) |
               ((picr2 & PICR2_CF_FLUSH_L2) ? 0x10 : 0);
    case MPC105_EXT_CFG3:
        return (picr1 & PICR1_XIO_MODE) ? 0 : 0x01;
    default:
        g_assert_not_reached();
    }
}

static void mpc105_ext_config_write(MPC105State *s, hwaddr addr, uint8_t val)
{
    switch (addr) {
    case MPC105_EXT_CFG1:
        mpc105_set_config_bits(s, MPC105_PICR1, PICR1_LE_MODE,
                               (val & 0x02) ? PICR1_LE_MODE : 0);
        break;
    case MPC105_EXT_CFG2:
        mpc105_set_config_bits(s, MPC105_PICR2,
                               PICR2_L2_UPDATE_EN | PICR2_L2_EN |
                               PICR2_CF_FLUSH_L2,
                               ((val & 0x80) ? PICR2_L2_UPDATE_EN : 0) |
                               ((val & 0x40) ? PICR2_L2_EN : 0) |
                               ((val & 0x10) ? PICR2_CF_FLUSH_L2 : 0));
        mpc105_set_config_bits(s, MPC105_PICR1, PICR1_TEA_EN,
                               (val & 0x20) ? PICR1_TEA_EN : 0);
        break;
    case MPC105_EXT_CFG3:
        mpc105_set_config_bits(s, MPC105_PICR1, PICR1_XIO_MODE,
                               (val & 0x01) ? 0 : PICR1_XIO_MODE);
        break;
    }
}

/* ISA/PCI I/O, 0x80000000-0x807fffff */
static hwaddr mpc105_io_address(MPC105State *s, hwaddr addr)
{
    if (mpc105_reg(s, MPC105_PICR1) & PICR1_XIO_MODE) {
        /* Discontiguous: 32 ports for each 4 KiB page */
        return (addr & 0x1f) | ((addr & 0x7ff000) >> 7);
    }
    return addr;
}

static uint64_t mpc105_io_read(void *opaque, hwaddr addr, unsigned size)
{
    MPC105State *s = opaque;
    uint8_t buf[4];
    bool le = mpc105_le_mode(s);

    if (le) {
        /* Undo the 60x BIU address munging before translating. */
        addr ^= mpc105_munge_xor(size);
    }

    if (size == 1 && mpc105_ext_config_addr(addr) &&
        (mpc105_reg(s, MPC105_PICR1) & PICR1_NO_PORT_REGS)) {
        return mpc105_ext_config_read(s, addr);
    }

    /* Nobody answers on ISA: the bus floats high */
    if (address_space_read(&s->pci_io_as, mpc105_io_address(s, addr),
                           MEMTXATTRS_UNSPECIFIED, buf, size) != MEMTX_OK) {
        return MAKE_64BIT_MASK(0, size * 8);
    }
    switch (size) {
    case 1:
        return buf[0];
    case 2:
        return le ? lduw_be_p(buf) : lduw_le_p(buf);
    case 4:
        return le ? ldl_be_p(buf) : ldl_le_p(buf);
    default:
        g_assert_not_reached();
    }
}

static void mpc105_io_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    MPC105State *s = opaque;
    uint8_t buf[4];
    bool le = mpc105_le_mode(s);
    bool ext;

    if (le) {
        addr ^= mpc105_munge_xor(size);
    }
    ext = size == 1 && mpc105_ext_config_addr(addr);

    if (!ext || !(mpc105_reg(s, MPC105_PICR1) & PICR1_NO_PORT_REGS)) {
        switch (size) {
        case 1:
            buf[0] = val;
            break;
        case 2:
            if (le) {
                stw_be_p(buf, val);
            } else {
                stw_le_p(buf, val);
            }
            break;
        case 4:
            if (le) {
                stl_be_p(buf, val);
            } else {
                stl_le_p(buf, val);
            }
            break;
        default:
            g_assert_not_reached();
        }
        address_space_write(&s->pci_io_as, mpc105_io_address(s, addr),
                            MEMTXATTRS_UNSPECIFIED, buf, size);
    }
    if (ext) {
        mpc105_ext_config_write(s, addr, val);
    }
}

static const MemoryRegionOps mpc105_io_ops = {
    .read = mpc105_io_read,
    .write = mpc105_io_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.max_access_size = 4,
    .impl.unaligned = true,
    .valid.unaligned = true,
};

/*
 * Direct-mapped configuration: address bit n (11 to 22) drives AD line n,
 * the IDSEL of PCI device n.
 */
static inline uint32_t mpc105_idsel_to_addr(hwaddr addr)
{
    return ((ctz32(addr >> 11) + 11) << 11) | (addr & 0x7ff);
}

static void mpc105_mmcfg_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    MPC105State *s = opaque;
    PCIBus *bus = pci_get_bus(s->pci);

    if (mpc105_le_mode(s)) {
        /* Undo the BIU munging; the core already byte-swapped the data
         * for the flipped memop, so swap it back to the natural
         * little-endian config layout (MPC105UM 3.2.1.1). */
        addr ^= mpc105_munge_xor(size);
        val = size == 2 ? bswap16(val) : size == 4 ? bswap32(val) : val;
    }
    if (!(addr >> 11)) {
        return;
    }
    pci_data_write(bus, mpc105_idsel_to_addr(addr), val, size);
}

static uint64_t mpc105_mmcfg_read(void *opaque, hwaddr addr, unsigned size)
{
    MPC105State *s = opaque;
    PCIBus *bus = pci_get_bus(s->pci);
    uint64_t val;

    if (mpc105_le_mode(s)) {
        addr ^= mpc105_munge_xor(size);
    }
    if (!(addr >> 11)) {
        return MAKE_64BIT_MASK(0, size * 8);
    }
    val = pci_data_read(bus, mpc105_idsel_to_addr(addr), size);
    if (mpc105_le_mode(s)) {
        /* The core swaps the value back for the flipped memop. */
        val = size == 2 ? bswap16(val) : size == 4 ? bswap32(val) : val;
    }
    return val;
}

static const MemoryRegionOps mpc105_mmcfg_ops = {
    .read = mpc105_mmcfg_read,
    .write = mpc105_mmcfg_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

/*
 * PCI memory window (0xc0000000-0xfeffffff) and upper PCI I/O window
 * (0x81000000-0xbf7fffff) as seen from the CPU.  These used to be plain
 * aliases into the PCI address spaces; they are ops regions now so that
 * the MPC105 LE mode unmunging (PICR1_LE_MODE) can be applied: the 60x
 * BIU munges the address and reverses the byte lanes, and the MPC105
 * undoes both before forwarding to PCI, which keeps its little-endian
 * layout (MPC105UM Appendix B, Figure B-5).  The region endianness is
 * little-endian, matching the PCI devices behind it.
 */
static uint64_t mpc105_pci_window_read(void *opaque, hwaddr addr,
                                       unsigned size, bool io)
{
    MPC105State *s = opaque;
    uint8_t buf[8];
    bool le = mpc105_le_mode(s);
    AddressSpace *as = io ? &s->pci_io_as : &s->pci_memory_as;
    hwaddr base = io ? 0x01000000 : 0;

    if (le) {
        addr ^= mpc105_munge_xor(size);
    }
    if (address_space_read(as, base + addr, MEMTXATTRS_UNSPECIFIED,
                           buf, size) != MEMTX_OK) {
        /* Master abort: the bus floats high. */
        return MAKE_64BIT_MASK(0, size * 8);
    }
    switch (size) {
    case 1:
        return buf[0];
    case 2:
        return le ? lduw_be_p(buf) : lduw_le_p(buf);
    case 4:
        return le ? ldl_be_p(buf) : ldl_le_p(buf);
    default:
        g_assert_not_reached();
    }
}

static void mpc105_pci_window_write(void *opaque, hwaddr addr, uint64_t val,
                                    unsigned size, bool io)
{
    MPC105State *s = opaque;
    uint8_t buf[8];
    bool le = mpc105_le_mode(s);
    AddressSpace *as = io ? &s->pci_io_as : &s->pci_memory_as;
    hwaddr base = io ? 0x01000000 : 0;

    if (le) {
        addr ^= mpc105_munge_xor(size);
    }
    switch (size) {
    case 1:
        buf[0] = val;
        break;
    case 2:
        if (le) {
            stw_be_p(buf, val);
        } else {
            stw_le_p(buf, val);
        }
        break;
    case 4:
        if (le) {
            stl_be_p(buf, val);
        } else {
            stl_le_p(buf, val);
        }
        break;
    default:
        g_assert_not_reached();
    }
    address_space_write(as, base + addr, MEMTXATTRS_UNSPECIFIED, buf, size);
}

static uint64_t mpc105_pci_memory_read(void *opaque, hwaddr addr,
                                       unsigned size)
{
    return mpc105_pci_window_read(opaque, addr, size, false);
}

static void mpc105_pci_memory_write(void *opaque, hwaddr addr, uint64_t val,
                                    unsigned size)
{
    mpc105_pci_window_write(opaque, addr, val, size, false);
}

static const MemoryRegionOps mpc105_pci_memory_ops = {
    .read = mpc105_pci_memory_read,
    .write = mpc105_pci_memory_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.max_access_size = 4,
    .valid.unaligned = true,
};

static uint64_t mpc105_pci_io_high_read(void *opaque, hwaddr addr,
                                        unsigned size)
{
    return mpc105_pci_window_read(opaque, addr, size, true);
}

static void mpc105_pci_io_high_write(void *opaque, hwaddr addr, uint64_t val,
                                     unsigned size)
{
    mpc105_pci_window_write(opaque, addr, val, size, true);
}

static const MemoryRegionOps mpc105_pci_io_high_ops = {
    .read = mpc105_pci_io_high_read,
    .write = mpc105_pci_io_high_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.max_access_size = 4,
    .valid.unaligned = true,
};

/*
 * PCI-master view of system memory (the bm window at 0x80000000).  While
 * a CPU runs little-endian, RAM holds the BIU-munged image, so the MPC105
 * must unmunge addresses and reverse the byte lanes for PCI masters
 * (MPC105UM Appendix B, Figure B-5): a PCI access of N bytes at offset A
 * sees the same logical data as a CPU little-endian access of N bytes at
 * 0x80000000 + A, i.e. the big-endian bytes at A ^ xor(N) reversed.
 * In big-endian mode the window is a plain pass-through. */
static uint64_t mpc105_bm_ram_read(void *opaque, hwaddr addr, unsigned size)
{
    MPC105State *s = opaque;
    uint8_t buf[8];
    bool le = mpc105_le_mode(s);

    if (le) {
        addr ^= mpc105_munge_xor(size);
    }
    if (address_space_read(&s->bm_ram_as, addr, MEMTXATTRS_UNSPECIFIED,
                           buf, size) != MEMTX_OK) {
        /* Master abort: the bus floats high. */
        return MAKE_64BIT_MASK(0, size * 8);
    }
    switch (size) {
    case 1:
        return buf[0];
    case 2:
        return le ? lduw_be_p(buf) : lduw_le_p(buf);
    case 4:
        return le ? ldl_be_p(buf) : ldl_le_p(buf);
    case 8:
        return le ? ldq_be_p(buf) : ldq_le_p(buf);
    default:
        g_assert_not_reached();
    }
}

static void mpc105_bm_ram_write(void *opaque, hwaddr addr, uint64_t val,
                                unsigned size)
{
    MPC105State *s = opaque;
    uint8_t buf[8];
    bool le = mpc105_le_mode(s);

    if (le) {
        addr ^= mpc105_munge_xor(size);
    }
    switch (size) {
    case 1:
        buf[0] = val;
        break;
    case 2:
        if (le) {
            stw_be_p(buf, val);
        } else {
            stw_le_p(buf, val);
        }
        break;
    case 4:
        if (le) {
            stl_be_p(buf, val);
        } else {
            stl_le_p(buf, val);
        }
        break;
    case 8:
        if (le) {
            stq_be_p(buf, val);
        } else {
            stq_le_p(buf, val);
        }
        break;
    default:
        g_assert_not_reached();
    }
    address_space_write(&s->bm_ram_as, addr, MEMTXATTRS_UNSPECIFIED,
                        buf, size);
}

static const MemoryRegionOps mpc105_bm_ram_ops = {
    .read = mpc105_bm_ram_read,
    .write = mpc105_bm_ram_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.max_access_size = 8,
    .valid.unaligned = true,
};

static uint64_t mpc105_intack_read(void *opaque, hwaddr addr, unsigned size)
{
    /* Do not acknowledge a second time after the CPU's external acknowledge. */
    int intno = pic_read_intack(isa_pic);
    trace_mpc105_intack_read(intno, pic_last_intack_latched(isa_pic), addr, size);
    return intno;
}

static void mpc105_intack_write(void *opaque, hwaddr addr, uint64_t val,
                                unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR, "mpc105: write to interrupt acknowledge\n");
}

static const MemoryRegionOps mpc105_intack_ops = {
    .read = mpc105_intack_read,
    .write = mpc105_intack_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.max_access_size = 1,
};

/* One interrupt line per PCI device 12-15: the BeBox has no shared lines */
static int mpc105_map_irq(PCIDevice *pci_dev, int irq_num)
{
    return (PCI_SLOT(pci_dev->devfn) - MPC105_PCI_IRQ_FIRST_DEV) &
           (MPC105_PCI_NUM_IRQS - 1);
}

/* Motorola Ultra 60x/PowerStack board routing, ULMB60XA figure 2-5 and
 * table B-40.  The onboard devices use INTA only.  The PIB's PIRQ route
 * registers, not this function, select the final ISA IRQ. */
static int mpc105_map_irq_powerstack(PCIDevice *pci_dev, int irq_num)
{
    static const uint8_t onboard[] = { 2, 1, 0, 3 };
    static const uint8_t riser[3][4] = {
        { 0, 1, 2, 2 }, /* AD16: A, B, C, D */
        { 1, 2, 2, 0 }, /* AD17: A, B, C, D */
        { 2, 2, 0, 1 }, /* AD18: A, B, C, D */
    };
    int slot = PCI_SLOT(pci_dev->devfn);

    if (slot >= 12 && slot <= 15) {
        return onboard[slot - 12];
    }
    if (slot >= 16 && slot <= 18) {
        return riser[slot - 16][irq_num & 3];
    }
    return mpc105_map_irq(pci_dev, irq_num);
}

static void mpc105_set_irq(void *opaque, int irq_num, int level)
{
    MPC105State *s = opaque;

    qemu_set_irq(s->irqs[irq_num], level);
}

static AddressSpace *mpc105_get_address_space(PCIBus *bus, void *opaque,
                                              int devfn)
{
    MPC105State *s = opaque;

    return &s->bm_as;
}

static const PCIIOMMUOps mpc105_iommu_ops = {
    .get_address_space = mpc105_get_address_space,
};

static void mpc105_pcihost_realize(DeviceState *d, Error **errp)
{
    SysBusDevice *sbd = SYS_BUS_DEVICE(d);
    PCIHostState *h = PCI_HOST_BRIDGE(d);
    MPC105State *s = MPC105_PCI_HOST_BRIDGE(d);
    MemoryRegion *sysmem = get_system_memory();
    Object *obj = OBJECT(d);
    int i;

    if (!s->ram) {
        error_setg(errp, "mpc105: 'ram' link is not set");
        return;
    }

    memory_region_init(&s->pci_io, obj, "pci-io", 4 * GiB);
    memory_region_init(&s->pci_memory, obj, "pci-memory", 4 * GiB);
    address_space_init(&s->pci_io_as, &s->pci_io, "mpc105-io");
    address_space_init(&s->pci_memory_as, &s->pci_memory, "mpc105-pci-memory");

    /* RAM, filled in by the bank registers */
    memory_region_init(&s->ram_window, obj, "mpc105-ram", MPC105_RAM_WINDOW);
    memory_region_add_subregion(sysmem, 0, &s->ram_window);

    /*
     * The I/O window goes through the address space API to reach the
     * configuration ports, which this device also owns.
     */
    memory_region_init_io(&s->isa_io, obj, &mpc105_io_ops, s, "mpc105-isa-io",
                          0x00800000);
    s->isa_io.disable_reentrancy_guard = true;
    memory_region_add_subregion(sysmem, 0x80000000, &s->isa_io);

    /*
     * These windows forward through the address-space API into PCI device
     * regions that this device also owns the path back from: a device
     * callback (e.g. an LSI register write) can run SCRIPTS synchronously,
     * whose DMA fetches re-enter the bm-system window.  The windows are
     * stateless forwarders, so mark them re-entrancy safe like raven does.
     */
    memory_region_init_io(&s->pci_io_high, obj, &mpc105_pci_io_high_ops, s,
                          "mpc105-pci-io", 0x3e800000);
    s->pci_io_high.disable_reentrancy_guard = true;
    memory_region_add_subregion(sysmem, 0x81000000, &s->pci_io_high);

    memory_region_init_io(&s->pci_memory_window, obj, &mpc105_pci_memory_ops,
                          s, "mpc105-pci-memory", 0x3f000000);
    s->pci_memory_window.disable_reentrancy_guard = true;
    memory_region_add_subregion(sysmem, 0xc0000000, &s->pci_memory_window);

    memory_region_init_io(&s->intack, obj, &mpc105_intack_ops, s,
                          "mpc105-intack", 16);
    memory_region_add_subregion(sysmem, 0xbffffff0, &s->intack);

    for (i = 0; i < MPC105_PCI_NUM_IRQS; i++) {
        sysbus_init_irq(sbd, &s->irqs[i]);
    }
    qdev_init_gpio_out(d, &s->flash_wr_en, 1);

    h->bus = pci_register_root_bus(d, NULL, mpc105_set_irq,
                                   s->powerstack_irqs ?
                                   mpc105_map_irq_powerstack : mpc105_map_irq,
                                   s, &s->pci_memory, &s->pci_io, 0,
                                   MPC105_PCI_NUM_IRQS, TYPE_PCI_BUS);

    memory_region_init_io(&h->conf_mem, obj, &pci_host_conf_le_ops, s,
                          "pci-conf-idx", 4);
    memory_region_add_subregion(&s->pci_io, 0xcf8, &h->conf_mem);
    memory_region_init_io(&h->data_mem, obj, &pci_host_data_le_ops, s,
                          "pci-conf-data", 4);
    memory_region_add_subregion(&s->pci_io, 0xcfc, &h->data_mem);

    memory_region_init_io(&h->mmcfg, obj, &mpc105_mmcfg_ops, s,
                          "pci-mmcfg", 0x00800000);
    h->mmcfg.disable_reentrancy_guard = true;
    memory_region_add_subregion(sysmem, 0x80800000, &h->mmcfg);

    /* PCI masters see RAM at 0x80000000 */
    memory_region_init(&s->bm, obj, "bm-mpc105", 4 * GiB);
    memory_region_init_alias(&s->bm_pci_memory, obj, "bm-pci-memory",
                             &s->pci_memory, 0, 0x80000000);
    memory_region_init_alias(&s->bm_ram, obj, "bm-system", &s->ram_window, 0,
                             MPC105_RAM_WINDOW);
    /* On top of it while PICR1 has the little-endian mode on */
    memory_region_init_io(&s->bm_ram_le, obj, &mpc105_bm_ram_ops, s,
                          "bm-system-le", MPC105_RAM_WINDOW);
    s->bm_ram_le.disable_reentrancy_guard = true;
    memory_region_set_enabled(&s->bm_ram_le, false);
    memory_region_add_subregion(&s->bm, 0, &s->bm_pci_memory);
    memory_region_add_subregion(&s->bm, 0x80000000, &s->bm_ram);
    memory_region_add_subregion_overlap(&s->bm, 0x80000000, &s->bm_ram_le, 1);
    address_space_init(&s->bm_ram_as, &s->ram_window, "mpc105-bm-ram");
    address_space_init(&s->bm_as, &s->bm, "mpc105-bm");
    pci_setup_iommu(h->bus, &mpc105_iommu_ops, s);

    s->pci = pci_new(PCI_DEVFN(0, 0), TYPE_MPC105_PCI_DEVICE);
    pci_realize_and_unref(s->pci, h->bus, &error_fatal);
}

static const Property mpc105_pcihost_properties[] = {
    DEFINE_PROP_LINK("ram", MPC105State, ram, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_UINT32("ram-banks", MPC105State, ram_banks, 0),
    DEFINE_PROP_BOOL("powerstack-irqs", MPC105State, powerstack_irqs, false),
};

static void mpc105_pcihost_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = mpc105_pcihost_realize;
    device_class_set_props(dc, mpc105_pcihost_properties);
    dc->fw_name = "pci";
    dc->user_creatable = false;
}

/* The PCI function: the configuration registers */

static MPC105State *mpc105_host(PCIDevice *d)
{
    return MPC105_PCI_HOST_BRIDGE(pci_get_bus(d)->qbus.parent);
}

static bool ranges_overlap_reg(uint32_t addr, int len, uint32_t reg,
                               int reg_len)
{
    return addr < reg + reg_len && reg < addr + len;
}

static uint32_t mpc105_config_read(PCIDevice *d, uint32_t addr, int len)
{
    uint32_t val = pci_default_read_config(d, addr, len);

    /* CF_MP_ID tells which processor is reading */
    if (ranges_overlap_reg(addr, len, MPC105_PICR1 + 1, 1) &&
        current_cpu && current_cpu->cpu_index == 1) {
        val |= (PICR1_CF_MP_ID >> 8) << ((MPC105_PICR1 + 1 - addr) * 8);
    }
    return val;
}

static void mpc105_config_write(PCIDevice *d, uint32_t addr, uint32_t val,
                                int len)
{
    MPC105State *s = mpc105_host(d);

    trace_mpc105_config_write(addr, val, len);
    pci_default_write_config(d, addr, val, len);

    if (ranges_overlap_reg(addr, len, MPC105_MSAR1, MPC105_MBEN + 1 -
                           MPC105_MSAR1) ||
        ranges_overlap_reg(addr, len, MPC105_MCCR1, 4)) {
        mpc105_update_ram(s);
    }
    if (ranges_overlap_reg(addr, len, MPC105_PICR1, 4)) {
        mpc105_update_picr1(s);
    }
}

static void mpc105_pci_reset(DeviceState *dev)
{
    PCIDevice *d = PCI_DEVICE(dev);
    uint8_t *c = d->config;
    int i;

    pci_set_word(c + PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    pci_set_word(c + PCI_STATUS, PCI_STATUS_FAST_BACK);
    for (i = MPC105_MSAR1; i <= MPC105_MBEN; i++) {
        c[i] = 0;
    }
    /* Straps: ROM on the 60x bus, map A */
    pci_set_long(c + MPC105_PICR1, 0xff000010 | PICR1_RCS0 | PICR1_XATS);
    pci_set_long(c + MPC105_PICR2, 0x000c060c);
    c[MPC105_ALT_OSV1] = 0x04;
    c[MPC105_ALT_OSV2] = 0x00;
    c[MPC105_ERRENR1] = 0x01;
    c[MPC105_ERRDR1] = 0;
    c[MPC105_BUS_ESR] = 0;
    c[MPC105_ERRENR2] = 0;
    c[MPC105_ERRDR2] = 0;
    c[MPC105_PCI_ESR] = 0;
    pci_set_long(c + 0xc8, 0);
    /* Straps: 8-bit flash, 64-bit data bus */
    pci_set_long(c + MPC105_MCCR1, 0xff020000 | MCCR1_FNR);
    pci_set_long(c + MPC105_MCCR2, 0x00000003);
    pci_set_long(c + MPC105_MCCR3, 0x00000000);
    pci_set_long(c + MPC105_MCCR4, 0x00100000);

    if (pci_get_bus(d)) {
        MPC105State *s = mpc105_host(d);

        mpc105_update_ram(s);
        mpc105_update_picr1(s);
    }
}

static void mpc105_pci_realize(PCIDevice *d, Error **errp)
{
    uint8_t *w = d->wmask;
    uint8_t *w1c = d->w1cmask;
    int i;

    /* The standard header is read-only, apart from command and status */
    memset(w, 0, PCI_CONFIG_SPACE_SIZE);
    pci_set_word(w + PCI_COMMAND, 0xffff);
    pci_set_word(w1c + PCI_STATUS, 0xf900);

    pci_set_word(w + 0x70, 0xffff);
    for (i = MPC105_MSAR1; i < MPC105_MBEN; i++) {
        w[i] = 0xff;
    }
    /* The extended address registers only have two bits per bank */
    for (i = MPC105_EMSAR1; i < MPC105_EMSAR1 + 8; i++) {
        w[i] = 0x03;
    }
    for (i = MPC105_EMEAR1; i < MPC105_EMEAR1 + 8; i++) {
        w[i] = 0x03;
    }
    w[MPC105_MBEN] = 0xff;
    pci_set_long(w + MPC105_PICR1, ~PICR1_RO);
    pci_set_long(w + MPC105_PICR2, ~0x2c008800);
    w[MPC105_ALT_OSV1] = 0xff;
    w[MPC105_ALT_OSV2] = 0xff;
    w[MPC105_ERRENR1] = 0xff;
    w1c[MPC105_ERRDR1] = 0xff;
    w1c[MPC105_BUS_ESR] = 0xff;
    w[MPC105_ERRENR2] = 0xff;
    w1c[MPC105_ERRDR2] = 0xff;
    w1c[MPC105_PCI_ESR] = 0xff;
    pci_set_long(w + MPC105_MCCR1, ~(MCCR1_FNR | MCCR1_32N64));
    pci_set_long(w + MPC105_MCCR2, 0xfffcffff);
    pci_set_long(w + MPC105_MCCR3, 0xfff7ffff);
    pci_set_long(w + MPC105_MCCR4, 0xff3fffff);

    mpc105_pci_reset(DEVICE(d));
}

/*
 * After migration the PCI config space is restored by the generic PCI
 * vmstate, but the RAM bank mappings and the PICR1-derived settings (CPU
 * byte order, ROM mapping) are computed from those registers and are not
 * themselves migrated.  Re-run the updates so the loaded machine matches
 * the saved one instead of staying in the post-reset configuration.
 */
static int mpc105_pci_post_load(void *opaque, int version_id)
{
    MPC105PCIState *d = opaque;
    MPC105State *s = mpc105_host(&d->parent_obj);

    mpc105_update_ram(s);
    mpc105_update_picr1(s);
    return 0;
}

static const VMStateDescription vmstate_mpc105_pci = {
    .name = "mpc105-pci",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = mpc105_pci_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, MPC105PCIState),
        VMSTATE_END_OF_LIST()
    },
};

static void mpc105_pci_class_init(ObjectClass *klass, const void *data)
{
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);
    DeviceClass *dc = DEVICE_CLASS(klass);

    k->realize = mpc105_pci_realize;
    k->config_read = mpc105_config_read;
    k->config_write = mpc105_config_write;
    k->vendor_id = PCI_VENDOR_ID_MOTOROLA;
    k->device_id = PCI_DEVICE_ID_MOTOROLA_MPC105;
    k->revision = 0x24;     // Use a revision found in a real chip for NT.
    k->class_id = PCI_CLASS_BRIDGE_HOST;
    device_class_set_legacy_reset(dc, mpc105_pci_reset);
    dc->vmsd = &vmstate_mpc105_pci;
    dc->desc = "Motorola MPC105 PCI Bridge/Memory Controller";
    /* Reason: part of the host bridge, created by it */
    dc->user_creatable = false;
}

static const TypeInfo mpc105_types[] = {
    {
        .name = TYPE_MPC105_PCI_HOST_BRIDGE,
        .parent = TYPE_PCI_HOST_BRIDGE,
        .instance_size = sizeof(MPC105State),
        .class_init = mpc105_pcihost_class_init,
    },
    {
        .name = TYPE_MPC105_PCI_DEVICE,
        .parent = TYPE_PCI_DEVICE,
        .instance_size = sizeof(MPC105PCIState),
        .class_init = mpc105_pci_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { INTERFACE_CONVENTIONAL_PCI_DEVICE },
            { },
        },
    },
};

DEFINE_TYPES(mpc105_types)
