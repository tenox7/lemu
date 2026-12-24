# PowerPC-based Motorola MVME boards

`hw/ppc/mvmeppc.c` holds every PowerPC based MVME machine type:
`-M mvme1600` is described below, and `-M mvme2700` in
[machines/mvme2700](../mvme2700/README.md).

## MVME1600-001

`-M mvme1600` is a VMEmodule single board computer: an MVME1600-001 base
board with either a PowerPC 603 (MVME1603) or a 604 (MVME1604). The
memory map, the PCI and ISA devices, the board CSRs and the interrupt
routing follow Motorola's *MVME1603/MVME1604 Single Board Computer
Programmer's Reference Guide* (V1600-1A/PGX) and *Installation and Use*
manual (V1600-1A/IH3).

It boots whatever is in its 1 MB of flash, which the PM604 keeps in two
512 KB banks at `0xff000000` and `0xff080000` and repeats every 1 MB
over the top 16 MB. PPCBug is the firmware the board shipped with. Its
two ROM images are the two banks, so join them in order:

    cat ppcbug23-a.bin ppcbug23-b.bin > ppcbug.bin

    qemu-system-ppc -M mvme1600 -m 32 \
        -bios ppcbug.bin \
        -drive file=nvram.bin,if=none,id=nvram,format=raw \
        -global isa-m48t59.drive=nvram \
        -serial mon:stdio -vga std

Serial port 1 is the console of PPCBug and comes out of `-serial`.
`-drive if=pflash` takes a writable 1 MB flash image instead of a
read-only `-bios`.

## What is modelled

- MPC105 "Eagle" PCI bridge and memory controller, with the PReP address
  map A the reference guide describes.
- i82378 (IBC): the two 8259 pairs, the 8254 timer and the DMA
  controllers, and the ISA bus.
- Board CSRs at ISA I/O `0x800`: CPU configuration, software readable
  header, board configuration and DRAM size.
- M48T18 RTC with 8 KB of NVRAM (`isa-m48t59`, ports `0x74`-`0x77`).
- The PC87303 ISASIO with its configuration ports at `0x398`/`0x399`:
  COM1 at `0x3f8` on IRQ4, COM2 at `0x2f8` on IRQ3, the floppy
  controller at `0x3f0` on IRQ6/DMA2, LPT1 at `0x3bc` on IRQ7, and its
  8042 keyboard and mouse controller. Software can move or disable
  these through the configuration registers, as on the board.
- PCI: 53C810 SCSI at device 12 on IRQ14, VME2PCI at device 13 on
  IRQ11, PCnet Ethernet at device 14 on IRQ10, GD5434 video at device
  15 on IRQ15. The PMC slot is the free device 16.
- VME2PCI and the VMEchip2 register window: chip ID and revision, the
  location monitor and signal register, the board status register and
  the general purpose registers.
- The front panel: the six LEDs CHS, BFL, CPU, PCI, FUS and SYS in a
  window of their own. BFL follows the BRDFAIL pin of the CIO (Port A
  bit 6), which software sets. FUS and SYS are lit while the board has
  power and is the VMEbus system controller. There is no checkstop, so
  CHS stays dark; the CPU and PCI activity lights follow the CPU and the
  SCSI traffic on the PCI bus.

# Motorola MVME2700

`-M mvme2700` is an MVME2700 VME single board computer: an MPC750, the
Raven PCI host bridge and interrupt controller, the Falcon ECC memory
controller, a W83C553 PCI/ISA bridge, a PC87308 Super I/O, an M48T59
clock and NVRAM, a Z85230 ESCC, a Z8536 CIO, a 53C825A SCSI controller,
a DEC21140 Ethernet controller and a Universe II VME bridge.

It runs the 1 MB flash at `0xfff00000`. PPCBug is the firmware the board
shipped with:

    qemu-system-ppc -M mvme2700 -m 32 \
        -bios ppcbug.bin \
        -drive file=nvram.bin,if=none,id=nvram,format=raw \
        -global isa-m48t59.drive=nvram \
        -serial mon:stdio

COM1 at `0x3f8` on IRQ4 is the PPCBug console.

## What is modelled

- MPC750 on a 66 MHz processor bus, with the time base clocked from it.
- Raven PCI host bridge: the default PReP map (PCI I/O at `0x80000000`,
  PCI memory at `0xc0000000`), direct mapped PCI configuration at
  `0x80800000`, PCI interrupt acknowledge at `0xbffffff0`, and the
  register file at `0xfeff0000` with its identity, PIACK and the four
  map decoders.
- 1 MB of bootstrap flash at `0xfff00000`, and DRAM at `0x00000000`.
- Falcon register file at `0xfef80000` and the system configuration,
  cache control and CPU control registers. The values describe an
  MVME2600/2700 with a 66 MHz bus, a 1 MB look-aside cache and one
  processor.
- Board CSRs at ISA I/O `0x800`: the old CPU configuration register,
  the base module feature and status registers, and the 16-bit
  diagnostic display register at `0x8c0`.
- M48T59 clock and 8 KB NVRAM at ports `0x74`, `0x75` and `0x77`.
- Z85230 ESCC at `0x840` and Z8536 CIO at `0x844`, sharing IRQ9, with
  the CIO's pseudo IACK port for both.
- Six front panel LEDs (CHS, BFL, CPU, PCI, FUS, SYS) in a window of
  their own. BFL follows the BRDFAIL pin of the CIO, PA6.
- 53C825A SCSI controller as an `lsi53c810` at PCI device 3.

## What is not modelled

- The Falcon ECC and interleaving. Its registers are kept but do not
  change the memory map; RAM is mapped from reset, not by the Falcon.
- The Raven MPIC. Interrupts use the PIB's 8259 pair, as on the 40P.
- The W83C553 PIB: an i82378 stands in for it, so its PCI identity and
  its PIRQ routing registers differ.
- The PC87308 Super I/O: a PC87303 stands in for it.
- The Universe II VME bridge and the DEC21140 Ethernet controller.
- The base module feature register still says that the VMEbus and the
  Ethernet interface are present, so PPCBug will test devices that this
  model does not have.

## Boot status

The machine builds and starts, but no MVME2700 PPCBug image was
available, so the boot has not been tried. The flash is loaded with
`-bios` and the CPU starts at `0xfff00100`.
