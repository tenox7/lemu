/*
 * QEMU PPC PREP hardware System Emulator
 *
 * Copyright (c) 2003-2007 Jocelyn Mayer
 * Copyright (c) 2017 Hervé Poussineau
 * Copyright (c) 2026 Stefanos Stefanidis
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#include "qemu/osdep.h"
#include "hw/rtc/m48t59.h"
#include "hw/block/fdc.h"
#include "net/net.h"
#include "hw/isa/isa.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pci_host.h"
#include "hw/ppc/ppc.h"
#include "hw/core/boards.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/datadir.h"
#include "hw/core/loader.h"
#include "hw/rtc/mc146818rtc.h"
#include "hw/pci-host/mpc105.h"
#include "hw/isa/pc87312.h"
#include "hw/input/vmmouse-mmio.h"
#include "hw/char/serial-isa.h"
#include "chardev/char.h"
#include "hw/core/qdev-properties.h"
#include "hw/block/flash.h"
#include "exec/target_page.h"
#include "system/block-backend.h"
#include "system/blockdev.h"
#include "system/kvm.h"
#include "system/qtest.h"
#include "system/reset.h"
#include "system/system.h"
#include "trace.h"
#include "elf.h"
#include "qemu/units.h"

enum PRePMachine {
    PREP_MACHINE_40P,
    PREP_MACHINE_POWERSTACK,
    PREP_MACHINE_MAX
};

/* SMP is not enabled, for now */
#define MAX_CPUS 1

#define CFG_ADDR 0xf0000510

#define KERNEL_LOAD_ADDR 0x01000000
#define INITRD_LOAD_ADDR 0x01800000

#define BIOS_ADDR         0xfff00000
#define BIOS_SIZE         (1 * MiB)
#define NVRAM_SIZE        0x2000

/* PowerStack Ultra 60x flash: 1 MB at FF000000, repeated every 1 MB */
#define POWERSTACK_FLASH_BASE    0xff000000
#define POWERSTACK_FLASH_SIZE    (1 * MiB)
#define POWERSTACK_FLASH_MIRRORS 16

/* PowerStack board CSRs in ISA I/O space (ULMB60XA/PG 2-1 to 2-7) */
#define POWERSTACK_CSR_BASE      0x0800
#define POWERSTACK_CSR_SIZE      8

/* OS/2's S3 PMI driver expects the frame buffer here */
#define PREP_VGA_FB_BASE  0x02800000

/* The firmware leaves network cards unconfigured, place them after the SCSI */
#define PREP_NIC_IO_BASE  0x20001000
#define PREP_NIC_MEM_BASE 0x08000000
#define PREP_PCI_IRQ      15
#define PREP_SCSI_IRQ     13

/* Two ports physically on the machine */
#define PREP_SERIAL_PORTS 2

static void fw_cfg_boot_set(void *opaque, const char *boot_device,
                            Error **errp)
{
    fw_cfg_modify_i16(opaque, FW_CFG_BOOT_DEVICE, boot_device[0]);
}

static void ppc_prep_reset(void *opaque)
{
    PowerPCCPU *cpu = opaque;

    cpu_reset(CPU(cpu));
    cpu_ppc_tb_reset(&cpu->env);
}


/*****************************************************************************/
/* NVRAM helpers */
static inline uint32_t nvram_read(Nvram *nvram, uint32_t addr)
{
    NvramClass *k = NVRAM_GET_CLASS(nvram);
    return (k->read)(nvram, addr);
}

static inline void nvram_write(Nvram *nvram, uint32_t addr, uint32_t val)
{
    NvramClass *k = NVRAM_GET_CLASS(nvram);
    (k->write)(nvram, addr, val);
}

static void NVRAM_set_byte(Nvram *nvram, uint32_t addr, uint8_t value)
{
    nvram_write(nvram, addr, value);
}

static uint8_t NVRAM_get_byte(Nvram *nvram, uint32_t addr)
{
    return nvram_read(nvram, addr);
}

static void NVRAM_set_word(Nvram *nvram, uint32_t addr, uint16_t value)
{
    nvram_write(nvram, addr, value >> 8);
    nvram_write(nvram, addr + 1, value & 0xFF);
}

static uint16_t NVRAM_get_word(Nvram *nvram, uint32_t addr)
{
    uint16_t tmp;

    tmp = nvram_read(nvram, addr) << 8;
    tmp |= nvram_read(nvram, addr + 1);

    return tmp;
}

static void NVRAM_set_lword(Nvram *nvram, uint32_t addr, uint32_t value)
{
    nvram_write(nvram, addr, value >> 24);
    nvram_write(nvram, addr + 1, (value >> 16) & 0xFF);
    nvram_write(nvram, addr + 2, (value >> 8) & 0xFF);
    nvram_write(nvram, addr + 3, value & 0xFF);
}

static void NVRAM_set_string(Nvram *nvram, uint32_t addr, const char *str,
                             uint32_t max)
{
    int i;

    for (i = 0; i < max && str[i] != '\0'; i++) {
        nvram_write(nvram, addr + i, str[i]);
    }
    nvram_write(nvram, addr + i, str[i]);
    nvram_write(nvram, addr + max - 1, '\0');
}

static uint16_t NVRAM_crc_update (uint16_t prev, uint16_t value)
{
    uint16_t tmp;
    uint16_t pd, pd1, pd2;

    tmp = prev >> 8;
    pd = prev ^ value;
    pd1 = pd & 0x000F;
    pd2 = ((pd >> 4) & 0x000F) ^ pd1;
    tmp ^= (pd1 << 3) | (pd1 << 8);
    tmp ^= pd2 | (pd2 << 7) | (pd2 << 12);

    return tmp;
}

static uint16_t NVRAM_compute_crc (Nvram *nvram, uint32_t start, uint32_t count)
{
    uint32_t i;
    uint16_t crc = 0xFFFF;
    int odd;

    odd = count & 1;
    count &= ~1;
    for (i = 0; i != count; i++) {
        crc = NVRAM_crc_update(crc, NVRAM_get_word(nvram, start + i));
    }
    if (odd) {
        crc = NVRAM_crc_update(crc, NVRAM_get_byte(nvram, start + i) << 8);
    }

    return crc;
}

#define CMDLINE_ADDR 0x017ff000

static int PPC_NVRAM_set_params (Nvram *nvram, uint16_t NVRAM_size,
                          const char *arch,
                          uint32_t RAM_size, int boot_device,
                          uint32_t kernel_image, uint32_t kernel_size,
                          const char *cmdline,
                          uint32_t initrd_image, uint32_t initrd_size,
                          uint32_t NVRAM_image,
                          int width, int height, int depth)
{
    uint16_t crc;

    /* Set parameters for Open Hack'Ware BIOS */
    NVRAM_set_string(nvram, 0x00, "QEMU_BIOS", 16);
    NVRAM_set_lword(nvram,  0x10, 0x00000002); /* structure v2 */
    NVRAM_set_word(nvram,   0x14, NVRAM_size);
    NVRAM_set_string(nvram, 0x20, arch, 16);
    NVRAM_set_lword(nvram,  0x30, RAM_size);
    NVRAM_set_byte(nvram,   0x34, boot_device);
    NVRAM_set_lword(nvram,  0x38, kernel_image);
    NVRAM_set_lword(nvram,  0x3C, kernel_size);
    if (cmdline) {
        /* XXX: put the cmdline in NVRAM too ? */
        pstrcpy_targphys("cmdline", CMDLINE_ADDR, RAM_size - CMDLINE_ADDR,
                         cmdline);
        NVRAM_set_lword(nvram,  0x40, CMDLINE_ADDR);
        NVRAM_set_lword(nvram,  0x44, strlen(cmdline));
    } else {
        NVRAM_set_lword(nvram,  0x40, 0);
        NVRAM_set_lword(nvram,  0x44, 0);
    }
    NVRAM_set_lword(nvram,  0x48, initrd_image);
    NVRAM_set_lword(nvram,  0x4C, initrd_size);
    NVRAM_set_lword(nvram,  0x50, NVRAM_image);

    NVRAM_set_word(nvram,   0x54, width);
    NVRAM_set_word(nvram,   0x56, height);
    NVRAM_set_word(nvram,   0x58, depth);
    crc = NVRAM_compute_crc(nvram, 0x00, 0xF8);
    NVRAM_set_word(nvram,   0xFC, crc);

    return 0;
}

static int prep_set_cmos_checksum(DeviceState *dev, void *opaque)
{
    uint16_t checksum = *(uint16_t *)opaque;

    if (object_dynamic_cast(OBJECT(dev), TYPE_MC146818_RTC)) {
        MC146818RtcState *rtc = MC146818_RTC(dev);
        mc146818rtc_set_cmos_data(rtc, 0x2e, checksum & 0xff);
        mc146818rtc_set_cmos_data(rtc, 0x3e, checksum & 0xff);
        mc146818rtc_set_cmos_data(rtc, 0x2f, checksum >> 8);
        mc146818rtc_set_cmos_data(rtc, 0x3f, checksum >> 8);

        object_property_add_alias(qdev_get_machine(), "rtc-time", OBJECT(rtc),
                                  "date");
    }
    return 0;
}

static PCIBus *prep_pci_bus;
static PCIDevice *prep_vga;
static PCIDevice *prep_onboard_scsi;

/* -M 40p,vga-bar=on also assigns the BARs of command-line display devices */
static bool prep_vga_bar;

static bool ibm_40p_get_vga_bar(Object *obj, Error **errp)
{
    return prep_vga_bar;
}

static void ibm_40p_set_vga_bar(Object *obj, bool value, Error **errp)
{
    prep_vga_bar = value;
}

static void prep_vga_bar_assign(PCIBus *bus, PCIDevice *d, void *opaque)
{
    if (pci_get_byte(d->config + PCI_CLASS_DEVICE + 1) != PCI_BASE_CLASS_DISPLAY ||
        !d->io_regions[0].size) {
        return;
    }

    /*
     * The video framebuffer lives at the fixed PCI memory address
     * PREP_VGA_FB_BASE (CPU 0xC2800000), where the S3 PMI drivers of OS/2
     * for PowerPC look for it; the constant is driver expectation, not
     * something the planar documents (no 0x02800000 appears in the P12
     * ROM). The P12 ROM never programs video memory BARs itself, so a
     * guest that expects a pre-assigned framebuffer finds none when the
     * VGA comes from the command line instead of the machine's own
     * pci_vga_init(): the OS/2 PPC Beta 1 video layer computed a bogus
     * VRAM address and its conmgr gave up with "Memory range does not
     * start on page alignment".
     *
     * The machine's own VGA always gets the BAR, as it has since the
     * NT-port days. Command-line display devices only get it behind the
     * vga-bar machine property: the other 40p kits all pass their own
     * card (-device s3-trio64 with a 64 MB BAR on AIX and NT, p9100 on
     * NT 3.51 and Solaris, s3-trio on the OS/2 GA) and never got an
     * assigned BAR before, so they must stay untouched by default.
     */
    pci_default_write_config(d, PCI_BASE_ADDRESS_0, PREP_VGA_FB_BASE, 4);
    pci_default_write_config(d, PCI_COMMAND,
                             pci_get_word(d->config + PCI_COMMAND) |
                             PCI_COMMAND_MEMORY, 2);
}

typedef struct PrepNicWindows {
    pcibus_t io;
    pcibus_t mem;
} PrepNicWindows;

static void prep_nic_bar_assign(PCIBus *bus, PCIDevice *d, void *opaque)
{
    PrepNicWindows *w = opaque;
    int r;

    if (pci_get_byte(d->config + PCI_CLASS_DEVICE + 1) !=
        PCI_BASE_CLASS_NETWORK) {
        return;
    }
    for (r = 0; r < PCI_ROM_SLOT; r++) {
        PCIIORegion *region = &d->io_regions[r];
        pcibus_t *next = region->type & PCI_BASE_ADDRESS_SPACE_IO ?
                         &w->io : &w->mem;

        if (!region->size || region->type & PCI_BASE_ADDRESS_MEM_TYPE_64) {
            continue;
        }
        *next = ROUND_UP(*next, region->size);
        pci_default_write_config(d, pci_bar(d, r), *next, 4);
        *next += region->size;
    }
    pci_default_write_config(d, PCI_COMMAND, PCI_COMMAND_IO |
                             PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER, 2);
}

/*
 * All PCI cards use the shared IRQ 15, as the PReP specification says.
 * The onboard 40p SCSI controller keeps its fixed IRQ 13 route.
 */
static void prep_pci_irq_assign(PCIBus *bus, PCIDevice *d, void *opaque)
{
    pci_default_write_config(d, PCI_INTERRUPT_LINE,
                             d == prep_onboard_scsi ? PREP_SCSI_IRQ
                                                    : PREP_PCI_IRQ, 1);
}

static void prep_pci_bar_reset(void *opaque)
{
    PCIBus *bus = opaque;
    PrepNicWindows w = { PREP_NIC_IO_BASE, PREP_NIC_MEM_BASE };

    if (prep_vga) {
        prep_vga_bar_assign(bus, prep_vga, NULL);
    }
    if (prep_vga_bar) {
        pci_for_each_device(bus, 0, prep_vga_bar_assign, NULL);
    }
    pci_for_each_device(bus, 0, prep_nic_bar_assign, &w);
    pci_for_each_device(bus, 0, prep_pci_irq_assign, NULL);
}

static void prep_machine_done(Notifier *notifier, void *data)
{
    qemu_register_reset(prep_pci_bar_reset, prep_pci_bus);
    prep_pci_bar_reset(prep_pci_bus);
}

static Notifier prep_machine_done_notifier = {
    .notify = prep_machine_done,
};

static bool ibm_40p_panel;

static bool ibm_40p_get_panel(Object *obj, Error **errp)
{
    return ibm_40p_panel;
}

static void ibm_40p_set_panel(Object *obj, bool value, Error **errp)
{
    ibm_40p_panel = value;
}

/* Halt the CPU in the idle loop of the OS, see target/ppc/translate.c */
static bool ibm_40p_idle = true;

static bool ibm_40p_get_idle(Object *obj, Error **errp)
{
    return ibm_40p_idle;
}

static void ibm_40p_set_idle(Object *obj, bool value, Error **errp)
{
    ibm_40p_idle = value;
}

static bool nvram_kept(Nvram *nvram)
{
    return object_property_get_bool(OBJECT(nvram), "persistent", NULL);
}

static uint8_t powerstack_dram_cfg;
static uint8_t powerstack_power_down;

static uint8_t powerstack_simm_size_code(uint64_t size)
{
    switch (size) {
    case 8 * MiB:
        return 0x3;     /* 8 MB SIMM */
    case 16 * MiB:
        return 0x1;     /* 16 MB SIMM */
    case 32 * MiB:
        return 0x2;     /* 32 MB SIMM */
    default:
        return 0x0;     /* 4 MB or 64 MB SIMM */
    }
}

static uint8_t powerstack_dram_config(uint64_t ram_size)
{
    uint8_t size = powerstack_simm_size_code(ram_size / 4);

    /* Both groups are populated equally, with 60 ns SIMMs */
    return size << 6 | 0x3 << 4 | size << 2 | 0x3;
}

static uint64_t powerstack_csr_read(void *opaque, hwaddr addr, unsigned size)
{
    switch (addr) {
    case 0:
        /* Board ID 4, no cache card (CSIZE 11) */
        return 0x43;
    case 2:
        /* TERMPW, 66 MHz bus (BUS2X-), TEST-; all options present */
        return 0x98;
    case 4:
        return powerstack_dram_cfg;
    default:
        return 0;
    }
}

static void powerstack_csr_write(void *opaque, hwaddr addr, uint64_t val,
                                 unsigned size)
{
    switch (addr) {
    case 7:
        /* RSPDN, AMPDN, AUDDN, IODN, TERM- */
        powerstack_power_down = val & 0x75;
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "powerstack: write of 0x%" PRIx64 " to read-only CSR "
                      "0x%" HWADDR_PRIx "\n", val, addr);
        break;
    }
}

static const MemoryRegionOps powerstack_csr_ops = {
    .read = powerstack_csr_read,
    .write = powerstack_csr_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.max_access_size = 1,
    .impl.max_access_size = 1,
};

static void powerstack_init_flash(MachineState *machine)
{
    DriveInfo *dinfo = drive_get(IF_PFLASH, 0, 0);
    MemoryRegion *sysmem = get_system_memory();
    const char *name = machine->firmware ?: "openbios-ppc";
    g_autofree char *filename = NULL;
    MemoryRegion *rom;
    int i;

    if (dinfo) {
        BlockBackend *blk = blk_by_legacy_dinfo(dinfo);

        if (blk_getlength(blk) != POWERSTACK_FLASH_SIZE) {
            error_report("powerstack: the boot flash image must be 1 MB");
            exit(1);
        }
        pflash_cfi02_register(POWERSTACK_FLASH_BASE, "powerstack.flash",
                              POWERSTACK_FLASH_SIZE, blk, 64 * KiB,
                              POWERSTACK_FLASH_MIRRORS, 1,
                              0x01, 0xa4, 0x00, 0x00, 0x5555, 0x2aaa, 1);
        if (machine->firmware) {
            warn_report("powerstack: -bios is ignored, the flash drive "
                        "is used");
        }
        return;
    }

    filename = qemu_find_file(QEMU_FILE_TYPE_BIOS, name);
    if (!filename && !qtest_enabled()) {
        error_report("Could not find bios image '%s'", name);
        exit(1);
    }
    rom = g_new(MemoryRegion, 1);
    memory_region_init_rom(rom, NULL, "powerstack.rom",
                           POWERSTACK_FLASH_SIZE, &error_fatal);
    for (i = 0; i < POWERSTACK_FLASH_MIRRORS; i++) {
        MemoryRegion *alias = g_new(MemoryRegion, 1);

        memory_region_init_alias(alias, NULL, "powerstack.rom-mirror", rom, 0,
                                 POWERSTACK_FLASH_SIZE);
        memory_region_add_subregion(sysmem,
                                    POWERSTACK_FLASH_BASE +
                                    i * POWERSTACK_FLASH_SIZE, alias);
    }
    if (filename) {
        ssize_t bios_size = load_elf(filename, NULL, NULL, NULL, NULL, NULL,
                                     NULL, NULL, ELFDATA2MSB, PPC_ELF_MACHINE,
                                     0, 0);

        if (bios_size < 0) {
            bios_size = load_image_targphys(filename, POWERSTACK_FLASH_BASE,
                                            POWERSTACK_FLASH_SIZE,
                                            &error_fatal);
        }
        if (bios_size < 0) {
            error_report("Could not load bios image '%s'", filename);
            exit(1);
        }
    }
}

static void prep_init(MachineState *machine, enum PRePMachine mc_type)
{
    const char *bios_name = machine->firmware ?: "openbios-ppc";
    MachineClass *mc = MACHINE_GET_CLASS(machine);
    CPUPPCState *env = NULL;
    uint16_t cmos_checksum;
    PowerPCCPU *cpu;
    DeviceState *dev, *i82378_dev;
    SysBusDevice *pcihost, *s;
    Nvram *m48t59 = NULL;
    PCIBus *pci_bus;
    ISADevice *isa_dev;
    ISABus *isa_bus;
    void *fw_cfg;
    MemoryRegion *bios = g_new(MemoryRegion, 1);
    char *filename;
    ssize_t bios_size = -1;
    uint32_t kernel_base = 0, initrd_base = 0;
    long kernel_size = 0, initrd_size = 0;
    char boot_device;
    int i;

    if (kvm_enabled()) {
        error_report("machine %s does not support the KVM accelerator",
                     MACHINE_GET_CLASS(machine)->name);
        exit(EXIT_FAILURE);
    }

    /* init CPU */
    cpu = POWERPC_CPU(cpu_create(machine->cpu_type));
    env = &cpu->env;
    if (PPC_INPUT(env) != PPC_FLAGS_INPUT_6xx) {
        error_report("only 6xx bus is supported on this machine");
        exit(1);
    }
    if (mc_type == PREP_MACHINE_POWERSTACK) {
        /* The SDR1=0 direct-map passthrough and related PowerStack
         * behaviors are only for 604-class CPUs.  The 603/603e use a
         * software TLB whose miss path must not be bypassed — doing so
         * corrupts the early boot and causes NT 3.51 to bugcheck with
         * 0x79 MISMATCHED_HAL.  The older ARC firmware that needed the
         * passthrough does not support the 604 anyway. */
        uint32_t pvr_version = env->spr[SPR_PVR] >> 16;
        if (pvr_version == 0x0004) {  /* 604 family only */
            cpu->sdr1_zero_direct_map = true;
        }
    }
    env->os_idle = ibm_40p_idle;

    /*
     * The IBM firmware tells the OS in the residual data that the bus runs
     * at 60 MHz with 4 bus clocks per time-base tick, so 15 MHz. The 601
     * RTC and decrementer count nanoseconds, so it runs on a 1 GHz time
     * base instead.
     */
    switch (mc_type) {
    case PREP_MACHINE_40P:
        if (env->flags & POWERPC_FLAG_601) {
            cpu_ppc_tb_init(env, NANOSECONDS_PER_SECOND);
        } else {
            cpu_ppc_tb_init(env, 60UL * 1000UL * 1000UL / 4);
        }
        break;
    case PREP_MACHINE_POWERSTACK:
        cpu_ppc_tb_init(env, 66UL * 1000UL * 1000UL / 4);
        break;
    default:
        g_assert_not_reached();
    }
    qemu_register_reset(ppc_prep_reset, cpu);

    /* allocate and load firmware */
    if (mc_type == PREP_MACHINE_POWERSTACK) {
        powerstack_init_flash(machine);
    } else {
        filename = qemu_find_file(QEMU_FILE_TYPE_BIOS, bios_name);
        if (!filename) {
            error_report("Could not find bios image '%s'", bios_name);
            exit(1);
        }
        memory_region_init_rom(bios, NULL, "bios", BIOS_SIZE, &error_fatal);
        memory_region_add_subregion(get_system_memory(), BIOS_ADDR, bios);
        bios_size = load_elf(filename, NULL, NULL, NULL, NULL, NULL, NULL,
                             NULL, ELFDATA2MSB, PPC_ELF_MACHINE, 0, 0);
        if (bios_size < 0) {
            bios_size = load_image_targphys(filename, BIOS_ADDR, BIOS_SIZE,
                                            &error_fatal);
        }
        if (bios_size < 0 || bios_size > BIOS_SIZE) {
            error_report("Could not load bios image '%s'", filename);
            return;
        }
        g_free(filename);
    }

    /* PCI host */
    switch (mc_type) {
    case PREP_MACHINE_40P:      /* Motorola Raven */
        dev = qdev_new("raven-pcihost");
        pcihost = SYS_BUS_DEVICE(dev);
        object_property_add_child(qdev_get_machine(), "raven", OBJECT(dev));
        break;
    case PREP_MACHINE_POWERSTACK:   /* MPC105 ("Eagle") */
        dev = qdev_new(TYPE_MPC105_PCI_HOST_BRIDGE);
        pcihost = SYS_BUS_DEVICE(dev);
        object_property_set_link(OBJECT(pcihost), "ram", OBJECT(machine->ram),
                                 &error_fatal);
        qdev_prop_set_uint32(dev, "ram-banks", 4);
        qdev_prop_set_bit(dev, "powerstack-irqs", true);
        object_property_add_child(qdev_get_machine(), "mpc105", OBJECT(dev));
        break;
    default:
        g_assert_not_reached();
    }
    sysbus_realize_and_unref(pcihost, &error_fatal);
    pci_bus = PCI_BUS(qdev_get_child_bus(dev, "pci.0"));
    if (!pci_bus) {
        error_report("could not create PCI host controller");
        exit(1);
    }

    /* PCI -> ISA bridge */
    if (mc_type == PREP_MACHINE_POWERSTACK) {
        /* The PIB hangs off IDSEL 11 on the PowerStack */
        i82378_dev = DEVICE(pci_new(PCI_DEVFN(11, 0), "i82378"));
        /* ack-eoi disabled: NT writes manual EOIs and the auto-EOI
         * clears the ISR before the handler runs, breaking interrupt
         * priority and causing duplicate level-triggered interrupts. */
        qdev_prop_set_bit(i82378_dev, "ack-eoi", false);
        qdev_prop_set_bit(i82378_dev, "pirq-routing", true);
    } else {
        i82378_dev = DEVICE(pci_new(PCI_DEVFN(0, 0), "i82378"));
    }
    qdev_realize_and_unref(i82378_dev, BUS(pci_bus), &error_fatal);
    qdev_connect_gpio_out(i82378_dev, 0,
                          qdev_get_gpio_in(DEVICE(cpu), PPC6xx_INPUT_INT));

    if (mc_type == PREP_MACHINE_POWERSTACK) {
        /*
         * PPCBug never sends an EOI: the CPU acknowledge line does it.
         * The Ultra 60x wires the MPC105 outputs to the PIB's PIRQ
         * inputs.  The firmware programs those routes through the
         * i82378 registers at 0x60-0x63 (82378ZB section 3.1.25); in
         * particular, its 0x0f0f0b09 write routes PIRQ2 (SCSI) to
         * IRQ15, which is also the PCI interrupt line used by NT.
         */
        qdev_connect_gpio_out_named(DEVICE(cpu), "ext-ack", 0,
                                    qdev_get_gpio_in_named(i82378_dev,
                                                           "ext-ack", 0));
        for (i = 0; i < MPC105_PCI_NUM_IRQS; i++) {
            sysbus_connect_irq(pcihost, i,
                               qdev_get_gpio_in_named(i82378_dev,
                                                      "pirq", i));
        }
    } else {
        sysbus_connect_irq(pcihost, 0,
                           qdev_get_gpio_in(i82378_dev, PREP_PCI_IRQ));
    }
    isa_bus = ISA_BUS(qdev_get_child_bus(i82378_dev, "isa.0"));

    /* system control ports */
    if (mc_type == PREP_MACHINE_POWERSTACK) {
        MemoryRegion *csr = g_new(MemoryRegion, 1);

        powerstack_dram_cfg = powerstack_dram_config(machine->ram_size);
        memory_region_init_io(csr, NULL, &powerstack_csr_ops, NULL,
                              "powerstack-csr", POWERSTACK_CSR_SIZE);
        memory_region_add_subregion(isa_address_space_io(NULL),
                                    POWERSTACK_CSR_BASE, csr);
    } else {
        isa_dev = isa_new("prep-systemio");
        dev = DEVICE(isa_dev);
        /*
         * No L2 cache card is emulated. The L2 present, L2 256 KB and L2
         * copy-back bits are active low, so set all three to report absent.
         *
         * This also makes the L2 cache test not appear on SMS.
         */
        qdev_prop_set_uint32(dev, "ibm-planar-id", 0xfc);
        qdev_prop_set_uint32(dev, "equipment", 0xc0 | 0x01 | 0x04 | 0x08);
        isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);

        qdev_connect_gpio_out(dev, 0, qdev_get_gpio_in(DEVICE(pcihost), 0));

        if (ibm_40p_panel) {
            DeviceState *panel = DEVICE(isa_new("prep-panel"));

            panel->id = g_strdup("panel");
            object_property_add_child(OBJECT(machine), "front-panel",
                                      OBJECT(panel));
            isa_realize_and_unref(ISA_DEVICE(panel), isa_bus, &error_fatal);
            qdev_connect_gpio_out_named(dev, "hardfile-light", 0,
                                        qdev_get_gpio_in(panel, 0));
        }
    }

    /* Memory controller (40p only) */
    if (mc_type == PREP_MACHINE_40P) {
        isa_dev = isa_new("rs6000-mc");
        dev = DEVICE(isa_dev);
        qdev_prop_set_uint32(dev, "ram-size", machine->ram_size);
        isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);
    }

    /* RTC */
    if (mc_type == PREP_MACHINE_POWERSTACK) {
        /* The M48T18 combines the RTC with 8 KB of NVRAM */
        isa_dev = isa_new("isa-m48t59");
        isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);
        m48t59 = NVRAM(isa_dev);
    } else {
        isa_dev = isa_new(TYPE_MC146818_RTC);
        isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);
        isa_connect_gpio_out(isa_dev, 0, RTC_ISA_IRQ);

        /* initialize CMOS checksums */
        cmos_checksum = 0x6aa9;
        qbus_walk_children(BUS(isa_bus), prep_set_cmos_checksum, NULL, NULL,
                           NULL, &cmos_checksum);
    }

    /* add some more devices */
    if (defaults_enabled()) {
        if (mc_type == PREP_MACHINE_40P) {
            m48t59 = NVRAM(isa_create_simple(isa_bus, "isa-m48t59"));
        }

        /*
         * The audio codec sits at 0x830 on IRQ 10, with DMA 6 for
         * playback and DMA 7 for capture, on both boards.
         */
        isa_dev = isa_new("cs4231a");
        dev = DEVICE(isa_dev);
        qdev_prop_set_uint32(dev, "iobase", 0x830);
        qdev_prop_set_uint32(dev, "irq", 10);
        qdev_prop_set_uint32(dev, "dma", 6);
        qdev_prop_set_uint32(dev, "dma-capture", 7);
        if (machine->audiodev) {
            qdev_prop_set_string(dev, "audiodev", machine->audiodev);
        }
        isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);

        if (mc_type == PREP_MACHINE_40P) {
            /* Parallel port at 0x3bc on IRQ 7 leaves IRQ 5 free. */
            isa_dev = isa_new("pc87312");
            dev = DEVICE(isa_dev);
            qdev_prop_set_uint32(dev, "config", 13);
            qdev_prop_set_bit(dev, "uarts", false);
            isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);

            /*
             * VMMouse backdoor (seamless absolute mouse) for the NT
             * vmmouse.sys driver. It adopts the i8042 inside the pc87312
             * super-I/O by itself and rings it as a doorbell. Mapped in
             * the ISA/PCI memory window below the PCI BARs; the NT driver
             * maps this page.
             */
            {
                DeviceState *vmm = qdev_new(TYPE_VMMOUSE_MMIO);

                sysbus_realize_and_unref(SYS_BUS_DEVICE(vmm), &error_fatal);
                memory_region_add_subregion_overlap(get_system_memory(),
                    0xc0f00000,
                    sysbus_mmio_get_region(SYS_BUS_DEVICE(vmm), 0), 1000);
            }

            for (i = 0; i < PREP_SERIAL_PORTS; i++) {
                Chardev *chr = serial_hd(i);

                if (!chr) {
                    g_autofree char *label = g_strdup_printf("prep-serial%d",
                                                             i);

                    chr = qemu_chr_new(label, "null", NULL);
                }
                isa_dev = isa_new(TYPE_ISA_SERIAL);
                dev = DEVICE(isa_dev);
                qdev_prop_set_uint32(dev, "index", i);
                qdev_prop_set_chr(dev, "chardev", chr);
                isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);
            }

            dev = DEVICE(pci_create_simple(pci_bus, PCI_DEVFN(1, 0),
                                           "lsi53c810"));
            prep_onboard_scsi = PCI_DEVICE(dev);
            lsi53c8xx_handle_legacy_cmdline(dev);
            qdev_connect_gpio_out(dev, 0, qdev_get_gpio_in(i82378_dev,
                                                           PREP_SCSI_IRQ));

            prep_vga = pci_vga_init(pci_bus);

            /* First PCNET device at PCI_DEVFN(3, 0) */
            pci_init_nic_in_slot(pci_bus, mc->default_nic, NULL, "3");
            pci_init_nic_devices(pci_bus, mc->default_nic);
        } else {
            /*
             * PC87303 ISASIO at 0x398/0x399, strapped for the parallel
             * port (LPT1 at 0x3bc), COM1, COM2, the floppy controller
             * and IDE: FER 0x4f, FAR 0x11.
             */
            isa_dev = isa_new("pc87303");
            qdev_prop_set_uint8(DEVICE(isa_dev), "fer", 0x4f);
            qdev_prop_set_uint8(DEVICE(isa_dev), "far", 0x11);
            isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);

            /* NCR53C810 SCSI at device 12.  Its INTA reaches the PIB
             * through MPC105/PIRQ2, not through the legacy ext_irq
             * output; the firmware routes PIRQ2 to IRQ15. */
            dev = DEVICE(pci_create_simple(pci_bus, PCI_DEVFN(12, 0),
                                           "lsi53c810"));
            lsi53c8xx_handle_legacy_cmdline(dev);

            /* CL-GD5434 graphics at device 15 */
            if (vga_interface_type != VGA_NONE) {
                PCIDevice *vga = pci_new(PCI_DEVFN(15, 0),
                                         "cirrus-vga-gd5434");
                qdev_prop_set_bit(DEVICE(vga), "report-actual-vram", true);
                pci_realize_and_unref(vga, pci_bus, &error_fatal);
            }

            /* DEC 21041 Ethernet at device 14; the slot is a hex number */
            pci_init_nic_in_slot(pci_bus, mc->default_nic, NULL, "e");
            pci_init_nic_devices(pci_bus, mc->default_nic);
        }
    }
    if (mc_type == PREP_MACHINE_40P) {
        prep_pci_bus = pci_bus;
        qemu_add_machine_init_done_notifier(&prep_machine_done_notifier);
    }

    /* Prepare firmware configuration for OpenBIOS */
    dev = qdev_new(TYPE_FW_CFG_MEM);
    fw_cfg = FW_CFG(dev);
    qdev_prop_set_uint32(dev, "data_width", 1);
    qdev_prop_set_bit(dev, "dma_enabled", false);
    object_property_add_child(OBJECT(qdev_get_machine()), TYPE_FW_CFG,
                              OBJECT(fw_cfg));
    s = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(s, &error_fatal);
    sysbus_mmio_map(s, 0, CFG_ADDR);
    sysbus_mmio_map(s, 1, CFG_ADDR + 2);

    if (machine->kernel_filename) {
        /* load kernel */
        kernel_base = KERNEL_LOAD_ADDR;
        kernel_size = load_image_targphys(machine->kernel_filename,
                                          kernel_base,
                                          machine->ram_size - kernel_base,
                                          &error_fatal);
        fw_cfg_add_i32(fw_cfg, FW_CFG_KERNEL_ADDR, kernel_base);
        fw_cfg_add_i32(fw_cfg, FW_CFG_KERNEL_SIZE, kernel_size);
        /* load initrd */
        if (machine->initrd_filename) {
            initrd_base = INITRD_LOAD_ADDR;
            initrd_size = load_image_targphys(machine->initrd_filename,
                                              initrd_base,
                                              machine->ram_size - initrd_base,
                                              &error_fatal);
            fw_cfg_add_i32(fw_cfg, FW_CFG_INITRD_ADDR, initrd_base);
            fw_cfg_add_i32(fw_cfg, FW_CFG_INITRD_SIZE, initrd_size);
        }
        if (machine->kernel_cmdline && *machine->kernel_cmdline) {
            fw_cfg_add_i32(fw_cfg, FW_CFG_KERNEL_CMDLINE, CMDLINE_ADDR);
            pstrcpy_targphys("cmdline", CMDLINE_ADDR, TARGET_PAGE_SIZE,
                             machine->kernel_cmdline);
            fw_cfg_add_string(fw_cfg, FW_CFG_CMDLINE_DATA,
                              machine->kernel_cmdline);
            fw_cfg_add_i32(fw_cfg, FW_CFG_CMDLINE_SIZE,
                           strlen(machine->kernel_cmdline) + 1);
        }
        boot_device = 'm';
    } else {
        boot_device = machine->boot_config.order[0];
    }

    fw_cfg_add_i16(fw_cfg, FW_CFG_MAX_CPUS, (uint16_t)machine->smp.max_cpus);
    fw_cfg_add_i64(fw_cfg, FW_CFG_RAM_SIZE, (uint64_t)machine->ram_size);
    fw_cfg_add_i16(fw_cfg, FW_CFG_MACHINE_ID, ARCH_PREP);

    if (!graphic_width) {
        graphic_width = 800;
    }
    if (!graphic_height) {
        graphic_height = 600;
    }
    if (!graphic_depth) {
        graphic_depth = 32;
    }
    fw_cfg_add_i16(fw_cfg, FW_CFG_PPC_WIDTH, graphic_width);
    fw_cfg_add_i16(fw_cfg, FW_CFG_PPC_HEIGHT, graphic_height);
    fw_cfg_add_i16(fw_cfg, FW_CFG_PPC_DEPTH, graphic_depth);

    fw_cfg_add_i32(fw_cfg, FW_CFG_PPC_TBFREQ, NANOSECONDS_PER_SECOND);
    fw_cfg_add_i16(fw_cfg, FW_CFG_BOOT_DEVICE, boot_device);
    qemu_register_boot_set(fw_cfg_boot_set, fw_cfg);

    /* Prepare firmware configuration for Open Hack'Ware */
    if (mc_type == PREP_MACHINE_40P && m48t59 && !nvram_kept(m48t59)) {
        PPC_NVRAM_set_params(m48t59, NVRAM_SIZE, "PREP", machine->ram_size,
                             boot_device,
                             kernel_base, kernel_size,
                             machine->kernel_cmdline,
                             initrd_base, initrd_size,
                             /* XXX: need an option to load a NVRAM image */
                             0,
                             graphic_width, graphic_height, graphic_depth);
    }
}

static void ibm_40p_init(MachineState *machine)
{
    prep_init(machine, PREP_MACHINE_40P);
}

static void powerstack_init(MachineState *machine)
{
    prep_init(machine, PREP_MACHINE_POWERSTACK);
}

static void ibm_40p_machine_init(MachineClass *mc)
{
    /*
     * These make shared device models act as the 40p's chips do; other
     * machines keep them off.
     */
    static GlobalProperty compat[] = {
        { TYPE_ISA_FDC, "sra", "on" },
        { TYPE_ISA_FDC, "seek-latency-us", "1000" },
        { TYPE_ISA_FDC, "cmd-drops-irq", "on" },
        { TYPE_ISA_FDC, "recal-eqpmt-check", "on" },
        { TYPE_MC146818_RTC, "base_year", "2000" },
        { TYPE_MC146818_RTC, "century-byte", "off" },
        { "scsi-cd", "quirk_mode_sense_rom_use_dbd", "on" },
        { "pcnet", "dword-decode", "on" },
        { "i8042", "ctrl-reply-first", "on" },
        /* The PReP PIC starts with IRQ 15 level-sensitive for PCI. */
        { "isa-i8259-pic", "level-irqs", "0x8000" },
        { "lsi53c810", "wait-phase-idle", "on" },
        { "lsi53c810", "stack-sist", "on" },
        { "lsi53c810", "sip-until-read", "on" },
        { "lsi53c810", "reg-alias", "on" },
        /*
         * The residual data gives the video no interrupt, and Solaris
         * turns on the P9100 vblank interrupt without a handler: on the
         * slots' shared IRQ 15 that would hang it once the PCnet unmasks it.
         */
        { "p9100", "intx", "off" },
    };

    mc->desc = "IBM RS/6000 7020 (40p)",
    mc->init = ibm_40p_init;
    mc->max_cpus = 1;
    mc->default_ram_size = 128 * MiB;
    mc->block_default_type = IF_SCSI;
    mc->default_boot_order = "c";
    mc->default_cpu_type = POWERPC_CPU_TYPE_NAME("604");
    mc->default_display = "std";
    mc->default_nic = "pcnet";
    compat_props_add(mc->compat_props, compat, G_N_ELEMENTS(compat));

    machine_add_audiodev_property(mc);
    object_class_property_add_bool(OBJECT_CLASS(mc), "panel",
                                   ibm_40p_get_panel, ibm_40p_set_panel);
    object_class_property_set_description(OBJECT_CLASS(mc), "panel",
        "Front panel window with the lights and firmware progress codes");
    object_class_property_add_bool(OBJECT_CLASS(mc), "idle",
                                   ibm_40p_get_idle, ibm_40p_set_idle);
    object_class_property_set_description(OBJECT_CLASS(mc), "idle",
        "Halt the CPU while AIX, Windows NT, Solaris or OS/2 is idle, "
        "instead of spinning (default: on)");
    object_class_property_add_bool(OBJECT_CLASS(mc), "vga-bar",
                                   ibm_40p_get_vga_bar, ibm_40p_set_vga_bar);
    object_class_property_set_description(OBJECT_CLASS(mc), "vga-bar",
        "Assign the fixed framebuffer BAR to command-line display devices "
        "too, as the OS/2 for PowerPC Beta 1 video layer expects "
        "(default: off)");
}

static void powerstack_machine_init(MachineClass *mc)
{
    static GlobalProperty compat[] = {
        /* PCI INT0-3 are level sensitive on IRQ9 and IRQ11.
         * IRQ15 is also level: the firmware routes PIRQ2 (SCSI) to IRQ15,
         * and PCI interrupts are level-sensitive — edge triggering loses
         * interrupts and forces the driver to poll. */
        { "isa-i8259-pic", "level-irqs", "0x8a00" },
        /* The PC87303 FDC has the National mode command 0x01 */
        { TYPE_ISA_FDC, "mode-command", "on" },
        /* The POSTLOOP-select input is pulled high on the PowerStack. */
        { "i8042", "inport-reply", "0xa0" },
        /* Same i8042 reply ordering as the 40p, for NT mouse detection. */
        { "i8042", "ctrl-reply-first", "on" },
        /* PPCBug reads SIST0/SIST1 twice and expects them to stay set
         * until cleared by a write of 1, as on the real 53C810. */
        { "lsi53c810", "sist-w1c", "off" },
        /* PPCBug loads DSP in single-step mode and uses STD to start and
         * restart the SCRIPTS processor. */
        { "lsi53c810", "dsp-ssm-autostart", "off" },
        { "lsi53c810", "std-resumes", "on" },
        /* SCSI Gross Error detection and dynamic DFE for PPCBug self-tests. */
        { "lsi53c810", "sge-detect", "on" },
        { "lsi53c810", "dfe-dynamic", "on" },
        /* Real 53C810 accuracy: same properties the 40p and 7006 use.
         * Without these the SIP bit clears too early, stacked interrupts
         * are lost, and NT's SCSI driver polls instead of taking
         * interrupts — causing the extreme disk slowness. */
        { "lsi53c810", "wait-phase-idle", "on" },
        { "lsi53c810", "stack-sist", "on" },
        { "lsi53c810", "sip-until-read", "on" },
        { "lsi53c810", "reg-alias", "on" },
    };

    mc->desc = "Motorola PowerStack (Ultra 60x)",
    mc->init = powerstack_init;
    mc->max_cpus = 1;
    mc->default_ram_size = 128 * MiB;
    mc->default_ram_id = "powerstack.ram";
    mc->block_default_type = IF_SCSI;
    mc->default_boot_order = "c";
    mc->default_cpu_type = POWERPC_CPU_TYPE_NAME("604_v3.3");
    mc->default_display = "cirrus";
    mc->default_nic = "tulip-21041";
    compat_props_add(mc->compat_props, compat, G_N_ELEMENTS(compat));

    machine_add_audiodev_property(mc);
    object_class_property_add_bool(OBJECT_CLASS(mc), "idle",
                                   ibm_40p_get_idle, ibm_40p_set_idle);
    object_class_property_set_description(OBJECT_CLASS(mc), "idle",
        "Halt the CPU while AIX, Windows NT, Solaris or OS/2 is idle, "
        "instead of spinning (default: on)");
}

DEFINE_MACHINE("40p", ibm_40p_machine_init)
DEFINE_MACHINE("powerstack", powerstack_machine_init)
