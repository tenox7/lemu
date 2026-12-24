/*
 * PowerPC-based Motorola MVME single board computers.
 *
 * This file contains emulation support for:
 *
 * An MVME1600-001 base board with a PowerPC 603 or a 604. The
 * memory map and the register layouts follow the MVME1603/MVME1604
 * Single Board Computer Programmer's Reference Guide (V1600-1A/PGX)
 * and the Installation and Use manual (V1600-1A/IH3):
 *
 *   00000000-7fffffff  DRAM, through the MPC105
 *   80000000-807fffff  ISA/PCI I/O, contiguous
 *   80800000-80ffffff  direct mapped PCI configuration space
 *   81000000-bf7fffff  PCI I/O space
 *   bffffff0-bfffffff  PCI IACK cycles
 *   c0000000-c0ffffff  PCI/ISA memory space
 *   c1000000-feffffff  PCI memory space
 *   ff000000-ffffffff  1MB boot flash, repeated every 1MB
 *
 * On the PCI bus the board documentation fixes the IDSELs of the IBC
 * (i82378) at device 11, the 53C810 SCSI controller at 12, the VME2PCI
 * bridge at 13 and the PMC slot at 16. Ethernet and video are placed in
 * the two free slots here, 14 and 15, with the suggested PCI to ISA
 * interrupt routing of table 4-3: Ethernet on IRQ10, VME2PCI on IRQ11,
 * SCSI on IRQ14 and video on IRQ15.
 *
 * The ISASIO is a PC87303 at its 0x398/0x399 configuration ports,
 * strapped for the floppy controller, COM1, COM2 and LPT1 at 0x3bc, so
 * software can move or disable those ports through its configuration
 * registers as on the real board.
 *
 * Not modelled: the VMEbus and the VMEchip2 DMA controller, the board
 * signals behind the Z8536 CIO port pins, the front panel LEDs and the
 * ABORT switch. The second
 * 512 KB flash bank is part of one 1 MB CFI chip here: the two banks
 * are contiguous in the processor's address map.
 *
 * An MVME2700 series board with an MPC750. It is an MVME2600 base
 * board, so the memory map and registers follow the MVME2600/MVME2700
 * Programmer's Reference Guide (V2600A/PG):
 *
 *   00000000-7fffffff  DRAM, through the Falcon
 *   80000000-8001ffff  PCI/ISA I/O
 *   80800000-80ffffff  direct mapped PCI configuration
 *   c0000000-feffffff  PCI memory
 *   fef80000-fef8ffff  Falcon registers
 *   feff0000-feffffff  Raven registers and interrupt controller
 *   fff00000-ffffffff  1 MB bootstrap flash
 *
 * The Raven is strapped to AD30 here, the PCI to ISA bridge (a
 * W83C553) to device 0, and the 53C825A SCSI controller to device 3.
 * The Z85230 ESCC and the Z8536 CIO keep the ports they have on the
 * MVME1600, 0x840 and 0x844, and share IRQ9.
 *
 * Not modelled on the MVME2700: the Falcon ECC and interleaving (its
 * registers are kept but RAM is mapped from reset), the Raven MPIC
 * (interrupts use the PIB's 8259 pair), the W83C553 (an i82378 stands
 * in for it), the PC87308 (a PC87303 stands in for it), the Universe II
 * VME bridge and the DEC21140 Ethernet controller. The 53C825A is an
 * lsi53c810 here, which has the same register interface but one byte of
 * SCSI data path instead of two.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/datadir.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "system/qtest.h"
#include "system/system.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/irq.h"
#include "hw/core/loader.h"
#include "hw/core/qdev-properties.h"
#include "hw/block/flash.h"
#include "hw/char/escc.h"
#include "hw/core/or-irq.h"
#include "hw/intc/i8259.h"
#include "hw/isa/isa.h"
#include "hw/misc/z8536.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_bus.h"
#include "hw/pci/pci_device.h"
#include "hw/pci-host/mpc105.h"
#include "hw/ppc/mvmeppc_panel.h"
#include "hw/ppc/ppc.h"
#include "hw/rtc/m48t59.h"
#include "hw/scsi/scsi.h"
#include "system/block-backend.h"
#include "system/blockdev.h"
#include "system/kvm.h"
#include "system/reset.h"
#include "target/ppc/cpu-qom.h"
#include "cpu.h"

/* Common state for every board in this file */
#define TYPE_MVMEPPC_MACHINE "mvmeppc-machine"
OBJECT_DECLARE_SIMPLE_TYPE(MvmeppcMachineState, MVMEPPC_MACHINE)

#define TYPE_MVME1600_MACHINE MACHINE_TYPE_NAME("mvme1600")
#define TYPE_MVME2700_MACHINE MACHINE_TYPE_NAME("mvme2700")

/* ---- MVME1600 ---- */

#define MVMEPPC_FLASH_BASE    0xff000000
#define MVMEPPC_FLASH_SIZE    (1 * MiB)
/* The flash decodes over 16 MB, every 1 MB (note 4 of table 2-1) */
#define MVMEPPC_FLASH_WINDOW  (16 * MiB)

#define MVMEPPC_MAX_RAM       (128 * MiB)

/* Clock configuration CKM=11: 33 MHz PCI, 66 MHz processor bus */
#define MVMEPPC_BUS_HZ        66000000

/* Processor side CSRs, in ISA I/O space (table 2-3) */
#define MVMEPPC_CSR_BASE      0x0800
#define MVMEPPC_CSR_SIZE      8

#define MVMEPPC_CSR_CPU       0
#define MVMEPPC_CSR_SRH       1
#define MVMEPPC_CSR_BOARD     2
#define MVMEPPC_CSR_DRAMSIZ   4

/*
 * CPU Configuration Register: CPUTYPE is hardwired to 0001, CKM1-CKM0
 * is 11 (33 MHz PCI, 66 MHz bus) and L2P1-L2P0 is 11, no L2 cache.
 */
#define MVMEPPC_CPUTYPE       0x10
#define MVMEPPC_CKM           0x0c
#define MVMEPPC_NOL2          0x03

/*
 * Board Configuration Register: a set bit means the option is absent.
 * GIOP_ SCCP_ PMCP_ VMEP_ GFXP_ LANP_ SCSIP_ occupy SD7 to SD1 in the
 * register description; SD0 is not named and reads high. The PMC slot
 * is empty and the base board has its SCC, video, Ethernet and SCSI.
 */
#define MVMEPPC_BOARD_SD0     0x01
#define MVMEPPC_BOARD_PMCP    0x20

/* DRAM Size Register: ASYM, SIZ2, SIZ1, SIZ0 for banks 2/3 and 0/1 */
#define MVMEPPC_DRAM_NONE     0xf

/* Table 4-3: suggested PCI to ISA interrupt routing */
#define MVMEPPC_CIO_BASE      0x0844
#define MVMEPPC_CIO_PORT_IN   0xffffbfff
#define MVMEPPC_SCC_BASE      0x0840
/* The SCC's serial clock, the source of its baud rate generator */
#define MVMEPPC_SCC_CLOCK     8000000
#define MVMEPPC_IRQ_CIO       9
#define MVMEPPC_IRQ_LANC      10
#define MVMEPPC_IRQ_VME       11
#define MVMEPPC_IRQ_SCSI      14
#define MVMEPPC_IRQ_VIDEO     15

/* PCI slots */
#define MVMEPPC_IBC_DEVFN     PCI_DEVFN(11, 0)
#define MVMEPPC_SCSI_DEVFN    PCI_DEVFN(12, 0)
#define MVMEPPC_VME_DEVFN     PCI_DEVFN(13, 0)
#define MVMEPPC_LANC_DEVFN    PCI_DEVFN(14, 0)
#define MVMEPPC_VIDEO_DEVFN   PCI_DEVFN(15, 0)

/* ---- MVME2700 ---- */

#define MVME2700_FLASH_ADDR   0xfff00000
#define MVME2700_FLASH_SIZE   (1 * MiB)
#define MVME2700_FALCON_ADDR  0xfef80000
#define MVME2700_RAVEN_ADDR   0xfeff0000
#define MVME2700_SYSREG_SIZE  0x10000

/* Processor side CSRs, in ISA I/O space */
#define MVME2700_CSR_BASE     0x800
#define MVME2700_CSR_SIZE     0x100
#define MVME2700_SEVENSEG     0xc0

/* The ESCC and CIO keep the MVME1600 ports and share IRQ9 */
#define MVME2700_SCC_CLOCK    10000000
#define MVME2700_CIO_PCLK     5000000
#define MVME2700_CIO_PORT_IN  0xffffffff

/* PCI to ISA interrupt routing. The PIB supplies the 8259 pair. */
#define MVME2700_PCI_IRQ      15

/* Raven is strapped to AD30, so its configuration space is device 30 */
#define MVME2700_RAVEN_DEVFN  PCI_DEVFN(30, 0)
/* The 53C825A sits behind one of the PIB's request lines */
#define MVME2700_SCSI_DEVFN   PCI_DEVFN(3, 0)

struct MvmeppcMachineState {
    MachineState parent_obj;

    MemoryRegion csr;
    /* The four SCC ports, an alias of the ESCC model's region */
    MemoryRegion scc;
    uint8_t board_config;
    uint8_t dram_size;

    /* MVME2700 system registers and diagnostic display */
    MemoryRegion falcon;
    MemoryRegion raven;
    uint8_t *falcon_regs;
    uint8_t *raven_regs;
    uint16_t sevseg;
};

static void mvmeppc_cpu_reset(void *opaque)
{
    PowerPCCPU *cpu = opaque;

    cpu_reset(CPU(cpu));
    cpu_ppc_tb_reset(&cpu->env);
}

static PowerPCCPU *mvmeppc_cpu_init(MachineState *machine)
{
    PowerPCCPU *cpu = POWERPC_CPU(cpu_create(machine->cpu_type));

    if (PPC_INPUT(&cpu->env) != PPC_FLAGS_INPUT_6xx) {
        error_report("only 6xx bus is supported on this machine");
        exit(1);
    }
    cpu_ppc_tb_init(&cpu->env, MVMEPPC_BUS_HZ / 4);
    qemu_register_reset(mvmeppc_cpu_reset, cpu);
    return cpu;
}

/*
 * Z85230 ESCC at 0x840 and Z8536 CIO at 0x844, the CIO's pseudo IACK
 * port at 0x84f, and the front panel. The CIO's interrupt and the two
 * SCC channel interrupts are wire ORed into IRQ9 on the board, so they
 * meet in an OR gate. The BFL LED follows the BRDFAIL output of the
 * CIO, Port A bit 6; the panel keeps FUS and SYS lit itself.
 */
static void mvmeppc_init_cio(MachineState *machine, MvmeppcMachineState *s,
                             ISABus *isa_bus, uint32_t scc_clock,
                             uint32_t cio_pclk, uint32_t port_in)
{
    DeviceState *scc, *cio, *or_irq, *panel;
    ISADevice *isa_dev;

    /*
     * The device comes first because the CIO below takes it as a link.
     * Its region is aliased as a whole because the four bytes are in
     * the order of the ports: channel B control and data, then channel
     * A control and data.
     */
    scc = qdev_new(TYPE_ESCC);
    qdev_prop_set_uint32(scc, "frequency", scc_clock);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(scc), &error_fatal);
    memory_region_init_alias(&s->scc, OBJECT(machine), "mvmeppc-scc",
                             sysbus_mmio_get_region(SYS_BUS_DEVICE(scc), 0),
                             0, 4);
    memory_region_add_subregion(isa_address_space_io(NULL),
                                MVMEPPC_SCC_BASE, &s->scc);

    /*
     * Port C data at 0x844, Port B data at 0x845, Port A data at 0x846,
     * control register at 0x847 and the pseudo IACK port at 0x84f.
     * The machine wire ORs the CIO and the SCC onto IRQ9 itself.
     */
    isa_dev = isa_new(TYPE_Z8536);
    qdev_prop_set_uint32(DEVICE(isa_dev), "iobase", MVMEPPC_CIO_BASE);
    qdev_prop_set_uint32(DEVICE(isa_dev), "irq", 0);
    qdev_prop_set_uint32(DEVICE(isa_dev), "port-in", port_in);
    if (cio_pclk) {
        qdev_prop_set_uint32(DEVICE(isa_dev), "pclk", cio_pclk);
    }
    object_property_set_link(OBJECT(isa_dev), "scc", OBJECT(scc), &error_fatal);
    isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);
    cio = DEVICE(isa_dev);

    or_irq = qdev_new(TYPE_OR_IRQ);
    qdev_prop_set_uint16(or_irq, "num-lines", 3);
    qdev_realize_and_unref(or_irq, NULL, &error_fatal);
    qdev_connect_gpio_out(or_irq, 0, isa_get_irq(NULL, MVMEPPC_IRQ_CIO));
    qdev_connect_gpio_out(DEVICE(isa_dev), 0, qdev_get_gpio_in(or_irq, 0));
    sysbus_connect_irq(SYS_BUS_DEVICE(scc), 0, qdev_get_gpio_in(or_irq, 1));
    sysbus_connect_irq(SYS_BUS_DEVICE(scc), 1, qdev_get_gpio_in(or_irq, 2));

    panel = qdev_new(TYPE_MVMEPPC_PANEL);
    panel->id = g_strdup("panel");
    object_property_add_child(OBJECT(machine), "panel", OBJECT(panel));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(panel), &error_fatal);
    qdev_connect_gpio_out_named(cio, "porta", 6,
                                qdev_get_gpio_in(panel, MVMEPPC_LED_BFL));
}

/* ---- MVME1600 ---- */

/*
 * The DRAM Size Register gives one four bit field per pair of banks,
 * B2/B3 in bits 7-4 and B0/B1 in bits 3-0. In a field, the low three
 * bits select the bank size and bit 3 says whether the second bank of
 * the pair is populated: 0x2 is one 8 MB bank, 0x1 one 32 MB bank,
 * 0xe two 8 MB banks and 0xd two 32 MB banks, while 0xf means the pair
 * is empty. The processor module carries banks 0 and 1; banks 2 and 3
 * would be on a RAM104, which this machine does not have.
 */
static uint8_t mvmeppc_dram_size(uint64_t ram_size)
{
    uint8_t banks01;

    switch (ram_size) {
    case 8 * MiB:
        banks01 = 0x2;
        break;
    case 16 * MiB:
        banks01 = 0xe;
        break;
    case 32 * MiB:
        banks01 = 0x1;
        break;
    case 64 * MiB:
        banks01 = 0xd;
        break;
    default:
        banks01 = MVMEPPC_DRAM_NONE;
        break;
    }

    return MVMEPPC_DRAM_NONE << 4 | banks01;
}

static uint64_t mvmeppc_csr_read(void *opaque, hwaddr addr, unsigned size)
{
    MvmeppcMachineState *s = opaque;

    switch (addr) {
    case MVMEPPC_CSR_CPU:
        return MVMEPPC_CPUTYPE | MVMEPPC_CKM | MVMEPPC_NOL2;
    case MVMEPPC_CSR_SRH:
        /*
         * SRH0-SRH3 are installed as the board ships. SRH0 in place keeps
         * the debugger from putting its memory at address zero.
         */
        return 0xf0;
    case MVMEPPC_CSR_BOARD:
        return s->board_config;
    case MVMEPPC_CSR_DRAMSIZ:
        return s->dram_size;
    default:
        return 0;
    }
}

static void mvmeppc_csr_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "mvmeppc: write of 0x%" PRIx64 " to read-only CSR "
                  "0x%" HWADDR_PRIx "\n", val, addr);
}

static const MemoryRegionOps mvmeppc_csr_ops = {
    .read = mvmeppc_csr_read,
    .write = mvmeppc_csr_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.max_access_size = 1,
    .impl.max_access_size = 1,
};

static void mvmeppc_init_flash(MachineState *machine)
{
    DriveInfo *dinfo = drive_get(IF_PFLASH, 0, 0);
    MemoryRegion *sysmem = get_system_memory();
    const int mirrors = MVMEPPC_FLASH_WINDOW / MVMEPPC_FLASH_SIZE;

    if (dinfo) {
        BlockBackend *blk = blk_by_legacy_dinfo(dinfo);

        if (blk_getlength(blk) != MVMEPPC_FLASH_SIZE) {
            error_report("mvmeppc: the boot flash image must be 1 MB");
            exit(1);
        }
        pflash_cfi02_register(MVMEPPC_FLASH_BASE, "mvmeppc.flash",
                              MVMEPPC_FLASH_SIZE, blk, 64 * KiB, mirrors, 1,
                              0x01, 0xd5, 0x00, 0x00, 0x5555, 0x2aaa, 1);
        if (machine->firmware) {
            warn_report("mvmeppc: -bios is ignored, the flash drive is used");
        }
    } else {
        const char *name = machine->firmware ?: "mvmeppc-flash.bin";
        g_autofree char *filename = qemu_find_file(QEMU_FILE_TYPE_BIOS, name);
        MemoryRegion *rom = g_new(MemoryRegion, 1);
        int i;

        if (!filename && !qtest_enabled()) {
            error_report("mvmeppc: no boot flash, give it with -bios or "
                         "-drive if=pflash (see machines/mvmeppc/README.md)");
            exit(1);
        }
        /* qtest starts every machine without firmware: map an empty ROM */
        memory_region_init_rom(rom, NULL, "mvmeppc.rom", MVMEPPC_FLASH_SIZE,
                               &error_fatal);
        if (filename && load_image_mr(filename, rom) < 0) {
            error_report("mvmeppc: could not load boot flash '%s'", filename);
            exit(1);
        }
        for (i = 0; i < mirrors; i++) {
            MemoryRegion *alias = g_new(MemoryRegion, 1);

            memory_region_init_alias(alias, NULL, "mvmeppc.rom-mirror", rom, 0,
                                     MVMEPPC_FLASH_SIZE);
            memory_region_add_subregion(sysmem,
                                        MVMEPPC_FLASH_BASE +
                                        i * MVMEPPC_FLASH_SIZE, alias);
        }
    }
}

static void mvmeppc_init(MachineState *machine)
{
    MvmeppcMachineState *s = MVMEPPC_MACHINE(machine);
    MachineClass *mc = MACHINE_GET_CLASS(machine);
    PowerPCCPU *cpu;
    DeviceState *pcihost, *i82378, *dev;
    PCIBus *pci_bus;
    ISABus *isa_bus;
    ISADevice *isa_dev;

    if (kvm_enabled()) {
        error_report("machine %s does not support the KVM accelerator",
                     mc->name);
        exit(EXIT_FAILURE);
    }
    if (machine->ram_size > MVMEPPC_MAX_RAM) {
        error_report("mvmeppc: at most %d MB of RAM",
                     (int)(MVMEPPC_MAX_RAM / MiB));
        exit(EXIT_FAILURE);
    }

    /* CPU: Only a 603 or a 604 is supported */
    cpu = mvmeppc_cpu_init(machine);

    mvmeppc_init_flash(machine);

    /* MPC105 bridge and memory controller */
    pcihost = qdev_new(TYPE_MPC105_PCI_HOST_BRIDGE);
    object_property_set_link(OBJECT(pcihost), "ram", OBJECT(machine->ram),
                             &error_fatal);
    object_property_add_child(OBJECT(machine), "mpc105", OBJECT(pcihost));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(pcihost), &error_fatal);
    pci_bus = PCI_BUS(qdev_get_child_bus(pcihost, "pci.0"));

    /* IBC, the i82378 PCI to ISA bridge, with its 8259s and DMA */
    i82378 = DEVICE(pci_new(MVMEPPC_IBC_DEVFN, "i82378"));
    /* PPCBug never sends an end of interrupt: the ack line does it */
    qdev_prop_set_bit(i82378, "ack-eoi", true);
    qdev_realize_and_unref(i82378, BUS(pci_bus), &error_fatal);
    qdev_connect_gpio_out(i82378, 0,
                          qdev_get_gpio_in(DEVICE(cpu), PPC6xx_INPUT_INT));
    /*
     * The 8259s keep the request pending until an INTA cycle. The CPU
     * pulses its ext-ack line when it takes the interrupt, which is the
     * acknowledge the firmware does not send. The bridge also ends the
     * request there, because the firmware sends no end of interrupt
     * either.
     */
    qdev_connect_gpio_out_named(DEVICE(cpu), "ext-ack", 0,
                                qdev_get_gpio_in_named(i82378, "ext-ack", 0));
    isa_bus = ISA_BUS(qdev_get_child_bus(i82378, "isa.0"));

    /* Board CSRs */
    s->board_config = MVMEPPC_BOARD_SD0 | MVMEPPC_BOARD_PMCP;
    s->dram_size = mvmeppc_dram_size(machine->ram_size);
    memory_region_init_io(&s->csr, OBJECT(machine), &mvmeppc_csr_ops, s,
                          "mvmeppc-csr", MVMEPPC_CSR_SIZE);
    memory_region_add_subregion(isa_address_space_io(NULL),
                                MVMEPPC_CSR_BASE, &s->csr);

    /* PReP system control ports */
    isa_dev = isa_new("prep-systemio");
    isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);

    mvmeppc_init_cio(machine, s, isa_bus, MVMEPPC_SCC_CLOCK, 0,
                     MVMEPPC_CIO_PORT_IN);

    /* M48T18 RTC and its 8 KB of NVRAM */
    isa_create_simple(isa_bus, "isa-m48t59");

    if (defaults_enabled()) {
        /*
         * PC87303 ISASIO, strapped for FDC, COM1, COM2 and LPT1 at
         * 0x3bc: FER 0x0f, FAR 0x11. Its configuration ports are at
         * 0x398 and 0x399 and it brings its own keyboard and mouse
         * controller.
         */
        isa_dev = isa_new("pc87303");
        qdev_prop_set_uint8(DEVICE(isa_dev), "fer", 0x0f);
        qdev_prop_set_uint8(DEVICE(isa_dev), "far", 0x11);
        isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);
    }

    /*
     * PCI devices. The host bridge gives one interrupt line to each of
     * the four slots from device 12 on; route them as table 4-3 of the
     * reference guide suggests.
     */
    sysbus_connect_irq(SYS_BUS_DEVICE(pcihost), 0,
                       qdev_get_gpio_in(i82378, MVMEPPC_IRQ_SCSI));
    sysbus_connect_irq(SYS_BUS_DEVICE(pcihost), 1,
                       qdev_get_gpio_in(i82378, MVMEPPC_IRQ_VME));
    sysbus_connect_irq(SYS_BUS_DEVICE(pcihost), 2,
                       qdev_get_gpio_in(i82378, MVMEPPC_IRQ_LANC));
    sysbus_connect_irq(SYS_BUS_DEVICE(pcihost), 3,
                       qdev_get_gpio_in(i82378, MVMEPPC_IRQ_VIDEO));

    /* VME2PCI: the bridge to the VMEchip2 */
    dev = DEVICE(pci_new(MVMEPPC_VME_DEVFN, "vme2pci"));
    pci_realize_and_unref(PCI_DEVICE(dev), pci_bus, &error_fatal);

    if (defaults_enabled()) {
        dev = DEVICE(pci_create_simple(pci_bus, MVMEPPC_SCSI_DEVFN,
                                       "lsi53c810"));
        lsi53c8xx_handle_legacy_cmdline(dev);
    }

    if (vga_interface_type != VGA_NONE) {
        PCIDevice *vga = pci_new(MVMEPPC_VIDEO_DEVFN, "cirrus-vga-gd5434");

        pci_realize_and_unref(vga, pci_bus, &error_fatal);
    }

    if (defaults_enabled()) {
        pci_init_nic_in_slot(pci_bus, mc->default_nic, NULL, "14");
    }
}

/* ---- MVME2700 ---- */

static uint64_t mvme2700_be_read(const uint8_t *p, unsigned size)
{
    uint64_t val = 0;

    for (unsigned i = 0; i < size; i++) {
        val = val << 8 | p[i];
    }
    return val;
}

static void mvme2700_be_write(uint8_t *p, unsigned size, uint64_t val)
{
    for (unsigned i = 0; i < size; i++) {
        p[size - 1 - i] = val >> (8 * i);
    }
}

/*
 * The Falcon registers describe the board at reset. The system
 * configuration register says MVME2600/2700 (0xfe), a 66 MHz clock, a
 * 1 MB look-aside cache and one processor. The memory configuration
 * register depends on the DRAM fitted, so it reads as unknown straps.
 */
static uint64_t mvme2700_falcon_read(void *opaque, hwaddr addr, unsigned size)
{
    MvmeppcMachineState *s = opaque;

    if (addr + size > MVME2700_SYSREG_SIZE) {
        return 0;
    }
    return mvme2700_be_read(s->falcon_regs + addr, size);
}

static void mvme2700_falcon_write(void *opaque, hwaddr addr, uint64_t val,
                                  unsigned size)
{
    MvmeppcMachineState *s = opaque;

    if (addr + size <= MVME2700_SYSREG_SIZE) {
        mvme2700_be_write(s->falcon_regs + addr, size, val);
    }
}

static const MemoryRegionOps mvme2700_falcon_ops = {
    .read = mvme2700_falcon_read,
    .write = mvme2700_falcon_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

/*
 * The Raven register file identifies the bridge and holds the four map
 * decoders. The decoders are stored but do not change the fixed map the
 * machine builds. A read of PIACK runs the 8259 acknowledge.
 */
static uint64_t mvme2700_raven_read(void *opaque, hwaddr addr, unsigned size)
{
    MvmeppcMachineState *s = opaque;

    if (addr == 0x30 && size <= 4) {
        uint8_t vec = pic_read_irq(isa_pic);

        return size == 1 ? vec : (uint64_t)vec << (8 * (size - 1));
    }
    if (addr + size > MVME2700_SYSREG_SIZE) {
        return 0;
    }
    return mvme2700_be_read(s->raven_regs + addr, size);
}

static void mvme2700_raven_write(void *opaque, hwaddr addr, uint64_t val,
                                 unsigned size)
{
    MvmeppcMachineState *s = opaque;

    if (addr + size <= MVME2700_SYSREG_SIZE) {
        mvme2700_be_write(s->raven_regs + addr, size, val);
    }
}

static const MemoryRegionOps mvme2700_raven_ops = {
    .read = mvme2700_raven_read,
    .write = mvme2700_raven_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
};

/*
 * Board CSRs: the old MVME1600 CPU register reads 0xef, the base module
 * feature register says what the board has, the base module status says
 * it is an MVME2600/2700 with MVME712M I/O, and the diagnostic display
 * is a 16-bit read/write register.
 */
static uint64_t mvme2700_csr_read(void *opaque, hwaddr addr, unsigned size)
{
    MvmeppcMachineState *s = opaque;

    switch (addr) {
    case 0x00:
        return 0xef;                    /* CPU configuration */
    case 0x02:
        /* ESCC, SCSI, VME and Ethernet present; no PMC, no graphics */
        return 0x69;
    case 0x03:
        return 0xfb;                    /* MVME2600/2700, MVME712M I/O */
    case MVME2700_SEVENSEG:
        return size == 2 ? s->sevseg : s->sevseg >> 8;
    case MVME2700_SEVENSEG + 1:
        return s->sevseg & 0xff;
    default:
        return 0;
    }
}

static void mvme2700_csr_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    MvmeppcMachineState *s = opaque;

    if (addr == MVME2700_SEVENSEG) {
        if (size == 2) {
            s->sevseg = val;
        } else {
            s->sevseg = (s->sevseg & 0xff) | (val & 0xff) << 8;
        }
    } else if (addr == MVME2700_SEVENSEG + 1) {
        s->sevseg = (s->sevseg & 0xff00) | (val & 0xff);
    }
}

static const MemoryRegionOps mvme2700_csr_ops = {
    .read = mvme2700_csr_read,
    .write = mvme2700_csr_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
};

static void mvme2700_init_sysregs(MvmeppcMachineState *s, MachineState *machine)
{
    MemoryRegion *sysmem = get_system_memory();

    s->falcon_regs = g_new0(uint8_t, MVME2700_SYSREG_SIZE);
    s->raven_regs = g_new0(uint8_t, MVME2700_SYSREG_SIZE);

    /*
     * System configuration register: SYSID 0xfe, 66.66 MHz system and
     * 33.33 MHz PCI clock, 1 MB look-aside cache, one processor with no
     * in-line cache, and a second processor absent.
     */
    stl_be_p(s->falcon_regs + 0x400, 0xfefc7fff);
    /* ROM block B is the socketed 1 MB bank at 0xfff00000 */
    stl_be_p(s->falcon_regs + 0x058, 0xff400000);
    /* External cache control: cache and tags enabled */
    s->falcon_regs[0x8000] = 0xf0;

    stl_be_p(s->raven_regs + 0x00, 0x10574801);  /* VENID/DEVID */
    stl_be_p(s->raven_regs + 0x04, 0x00000002);  /* REVID */
    /* Keep the four map decoders at their reset values */
    stl_be_p(s->raven_regs + 0x40, 0x4000fcff);
    stl_be_p(s->raven_regs + 0x44, 0x000000c2);
    stl_be_p(s->raven_regs + 0x48, 0xfd00fdff);
    stl_be_p(s->raven_regs + 0x4c, 0x030000c2);

    memory_region_init_io(&s->falcon, OBJECT(machine),
                          &mvme2700_falcon_ops, s, "mvme2700-falcon",
                          MVME2700_SYSREG_SIZE);
    memory_region_add_subregion_overlap(sysmem, MVME2700_FALCON_ADDR,
                                        &s->falcon, 1);
    memory_region_init_io(&s->raven, OBJECT(machine),
                          &mvme2700_raven_ops, s, "mvme2700-raven",
                          MVME2700_SYSREG_SIZE);
    memory_region_add_subregion_overlap(sysmem, MVME2700_RAVEN_ADDR,
                                        &s->raven, 1);
}

static void mvme2700_init_csr(MvmeppcMachineState *s, MachineState *machine)
{
    memory_region_init_io(&s->csr, OBJECT(machine), &mvme2700_csr_ops, s,
                          "mvme2700-csr", MVME2700_CSR_SIZE);
    memory_region_add_subregion(isa_address_space_io(NULL),
                                MVME2700_CSR_BASE, &s->csr);
}

static void mvme2700_init_flash(MachineState *machine)
{
    const char *name = machine->firmware ?: "mvme2700-flash.bin";
    g_autofree char *filename = qemu_find_file(QEMU_FILE_TYPE_BIOS, name);
    MemoryRegion *rom = g_new(MemoryRegion, 1);

    memory_region_init_rom(rom, NULL, "mvme2700.rom",
                           MVME2700_FLASH_SIZE, &error_fatal);
    if (filename) {
        if (load_image_mr(filename, rom) < 0) {
            error_report("mvme2700: could not load boot flash '%s'", name);
            exit(1);
        }
    } else if (!qtest_enabled()) {
        error_report("mvme2700: no boot flash, give it with -bios "
                     "(see machines/mvme2700/README.md)");
        exit(1);
    }
    memory_region_add_subregion(get_system_memory(), MVME2700_FLASH_ADDR,
                                rom);
}

static void mvme2700_init(MachineState *machine)
{
    MvmeppcMachineState *s = MVMEPPC_MACHINE(machine);
    MachineClass *mc = MACHINE_GET_CLASS(machine);
    PowerPCCPU *cpu;
    DeviceState *pcihost, *pib, *dev;
    PCIBus *pci_bus;
    ISABus *isa_bus;
    ISADevice *isa_dev;

    if (kvm_enabled()) {
        error_report("machine %s does not support the KVM accelerator",
                     mc->name);
        exit(EXIT_FAILURE);
    }

    cpu = mvmeppc_cpu_init(machine);

    memory_region_add_subregion(get_system_memory(), 0, machine->ram);
    mvme2700_init_flash(machine);

    /* Raven PCI host bridge, with the PCI to ISA bridge at device 0 */
    pcihost = qdev_new("raven-pcihost");
    qdev_prop_set_uint8(pcihost, "devfn", MVME2700_RAVEN_DEVFN >> 3);
    object_property_add_child(OBJECT(machine), "raven", OBJECT(pcihost));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(pcihost), &error_fatal);
    pci_bus = PCI_BUS(qdev_get_child_bus(pcihost, "pci.0"));

    pib = DEVICE(pci_new(PCI_DEVFN(0, 0), "i82378"));
    qdev_realize_and_unref(pib, BUS(pci_bus), &error_fatal);
    qdev_connect_gpio_out(pib, 0,
                          qdev_get_gpio_in(DEVICE(cpu), PPC6xx_INPUT_INT));
    sysbus_connect_irq(SYS_BUS_DEVICE(pcihost), 0,
                       qdev_get_gpio_in(pib, MVME2700_PCI_IRQ));
    isa_bus = ISA_BUS(qdev_get_child_bus(pib, "isa.0"));

    mvme2700_init_sysregs(s, machine);
    mvme2700_init_csr(s, machine);

    mvmeppc_init_cio(machine, s, isa_bus, MVME2700_SCC_CLOCK,
                     MVME2700_CIO_PCLK, MVME2700_CIO_PORT_IN);

    /* M48T59 clock and NVRAM, at ISA ports 0x74, 0x75 and 0x77 */
    isa_create_simple(isa_bus, "isa-m48t59");

    if (defaults_enabled()) {
        /* PC87308 Super I/O, with the PC87303 model standing in for it */
        isa_dev = isa_new("pc87303");
        qdev_prop_set_uint8(DEVICE(isa_dev), "fer", 0x0f);
        qdev_prop_set_uint8(DEVICE(isa_dev), "far", 0x11);
        isa_realize_and_unref(isa_dev, isa_bus, &error_fatal);

        /* 53C825A SCSI, with the lsi53c810 model standing in for it */
        dev = DEVICE(pci_create_simple(pci_bus, MVME2700_SCSI_DEVFN,
                                       "lsi53c810"));
        lsi53c8xx_handle_legacy_cmdline(dev);
    }
}

/* ---- machine types ---- */

static void mvme1600_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Motorola MVME160x board";
    mc->init = mvmeppc_init;
    mc->max_cpus = 1;
    mc->default_ram_size = 32 * MiB;
    mc->default_ram_id = "mvmeppc.ram";
    mc->block_default_type = IF_SCSI;
    mc->default_boot_order = "c";
    mc->default_cpu_type = POWERPC_CPU_TYPE_NAME("604");
    mc->default_display = "cirrus";
    mc->default_nic = "tulip";
}

static void mvme2700_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Motorola MVME2700 (MPC750, Raven)";
    mc->init = mvme2700_init;
    mc->max_cpus = 1;
    mc->default_ram_size = 32 * MiB;
    mc->default_ram_id = "mvme2700.ram";
    mc->block_default_type = IF_SCSI;
    mc->default_boot_order = "c";
    mc->default_cpu_type = POWERPC_CPU_TYPE_NAME("750_v3.1");
}

static const TypeInfo mvmeppc_machine_info = {
    .name = TYPE_MVMEPPC_MACHINE,
    .parent = TYPE_MACHINE,
    .abstract = true,
    .instance_size = sizeof(MvmeppcMachineState),
};

static const TypeInfo mvme1600_machine_info = {
    .name = TYPE_MVME1600_MACHINE,
    .parent = TYPE_MVMEPPC_MACHINE,
    .class_init = mvme1600_machine_class_init,
};

static const TypeInfo mvme2700_machine_info = {
    .name = TYPE_MVME2700_MACHINE,
    .parent = TYPE_MVMEPPC_MACHINE,
    .class_init = mvme2700_machine_class_init,
};

static void mvmeppc_machine_register_types(void)
{
    type_register_static(&mvmeppc_machine_info);
    type_register_static(&mvme1600_machine_info);
    type_register_static(&mvme2700_machine_info);
}

type_init(mvmeppc_machine_register_types)
