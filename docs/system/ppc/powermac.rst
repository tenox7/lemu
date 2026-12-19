.. Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>

PowerMac family boards (``g3beige``, ``mac99``)
==================================================================

Use the executable ``qemu-system-ppc`` to simulate a complete PowerMac
PowerPC system.

- ``g3beige``              Heathrow based PowerMac
- ``mac99``                Mac99 based PowerMac

Supported devices
-----------------

QEMU emulates the following PowerMac peripherals:

 *  UniNorth or Grackle PCI Bridge
 *  PCI VGA compatible card with VESA Bochs Extensions
 *  ATI Rage 128 Pro or Radeon in the AGP slot of ``mac99``
 *  2 PMAC IDE interfaces with hard disk and CD-ROM support
 *  NE2000 PCI adapters
 *  Non Volatile RAM
 *  VIA-CUDA with ADB keyboard and mouse.


Graphics card of the mac99
--------------------------

The default display of ``mac99`` is QEMU's VGA on the PCI bus, with
``openbios-ppc``. ``-M mac99 -vga ati`` with a G4 CPU (the default of
``qemu-system-ppc``) is a Power Mac G4 (AGP Graphics): the ATI Rage 128
Pro (``ati-vga``, 1002:5046) is in the AGP slot, on the UniNorth AGP bus,
and ``-vga radeon`` puts a Radeon there. The Rage 128 Pro
gets the ROM of Apple's Rage 128 Pro, ``ati-mac-rage128p.rom``, whose
Open Firmware FCode the firmware runs as a Mac does: it makes the
``ATY,Rage128Pd`` node, draws the console and gives Mac OS X the card's
``ndrv``. Mac OS X 10.3.9 runs on it with Apple's own Rage 128 drivers
(``ATIRage128.kext`` and the ``ATY,Rage128`` ``ndrv``), with every mode
and depth of the monitor and the hardware cursor. Mac OS 9.0.4, 9.1 and
9.2.2 run on it with ATI's 2D acceleration: their ``.AGP`` driver sets
the AGP bridge's GART up, and ATI's drivers keep their command buffers in
AGP memory.

The ROMs of ATI's Mac cards are ATI's firmware and are not part of QEMU's
source: ``pc-bios/README`` says where to get them. Put them in
``pc-bios`` before building, or in a data directory given with ``-L``.
Without its ROM, Mac OS 9 stops at the desktop on the Rage 128 Pro.

For another Radeon, give ``-vga none -device radeon,model=...``: an
``ati-vga`` or ``radeon`` given without a bus goes in the AGP slot too
(a ``radeon`` unless ``agp=off``), and without ``romfile=`` it gets the
ROM of ATI's Mac card of that model, ``ati-mac-<model>.rom``, if there
is one (see :ref:`radeon`). ``romfile=`` gives another ROM, and an empty
one none: the firmware then makes Apple's nodes for the card itself and
a console in the mode of ``-g``. Mac OS X 10.0 knows only the first Radeon (``model=r100``); Mac OS
X 10.1 and later take the others.

With an ATI card in the AGP slot the firmware is ``openbios-ppc-mac99``,
OpenBIOS with the AGP bus in its device tree and the FCode support for
ATI's cards (``machines/mac99/firmware``); without one it is
``openbios-ppc``. With a 970 CPU (the default of ``qemu-system-ppc64``)
the machine has no AGP bus, and its firmware is ``openbios-ppc``.

Missing devices
---------------

 * To be identified

Firmware
--------

Since version 0.9.1, QEMU uses OpenBIOS https://www.openbios.org/ for
the g3beige and mac99 PowerMac and the 40p machines. OpenBIOS is a free
(GPL v2) portable firmware implementation. The goal is to implement a
100% IEEE 1275-1994 (referred to as Open Firmware) compliant firmware.
