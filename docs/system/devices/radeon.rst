.. SPDX-License-Identifier: GPL-2.0-or-later
.. Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>

.. _radeon:

ATI Radeon R100 and R200 (``radeon``)
-------------------------------------

``radeon`` (``hw/display/radeon*.c``) is every ATI chip of the R100 and
R200 generations: the Radeon 7000 to 9250, their Mobility, FireGL and IGP
parts, and the ES1000. It is the only device for these chips. ``ati-vga``
is the Rage 128 (and the older Mach64) only: asked for ``model=rv100``,
``rv200`` or ``es1000``, or for one of their device IDs, it fails and says
to use ``-device radeon``.

Add it with ``-device radeon,model=...`` or with ``-vga radeon``. A
``-device radeon`` does not turn the default VGA card off, so give
``-vga none`` with it.

Models
~~~~~~

``model=`` takes a name or any R100 or R200 PCI device ID in hex
(``model=5157`` or ``model=0x5157``). An unknown model, such as
``model=help``, fails and lists the names. Without ``model=`` the card is
a Radeon VE (``rv100``).

.. list-table::
   :header-rows: 1

   * - Model
     - PCI ID
     - Card
   * - ``rv100``
     - 1002:5159
     - Radeon 7000 / VE (R100 generation)
   * - ``rv200``
     - 1002:5157
     - Radeon 7500
   * - ``es1000``
     - 1002:515e
     - ES1000, the server chip of HP and IBM machines
   * - ``r100``
     - 1002:5144
     - Radeon (7200)
   * - ``r200``
     - 1002:514c
     - Radeon 8500 (R200 generation)
   * - ``rv250d``
     - 1002:4966
     - Radeon 9000
   * - ``rv250``
     - 1002:4c66
     - Mobility Radeon 9000 (M9)
   * - ``rv280``
     - 1002:5960
     - Radeon 9250 / 9200 PRO
   * - ``rv280b``
     - 1002:5961
     - Radeon 9200
   * - ``m6``, ``m7``, ``m9plus``
     - 1002:4c59, 4c57, 5c63
     - Mobility M6, M7 and M9+
   * - ``rs100``, ``rs200``, ``rs300``
     - 1002:4136, 4137, 5834
     - IGP 320, 340 and 9100

The other IDs, such as the FireGL 8800 (5148), the Radeon 9100 (514d) and
Apple's own 8500 and 9200 IDs (516c and 5963, which only Mac OS X's
drivers know), are taken by their hex ID. Where a driver looks for the
board ID of ATI's own card, the model has it: the Windows 98 driver takes
a Radeon VE only as subsystem 1002:013a, and AIX takes an ES1000 only as
1002:515e.

Properties
~~~~~~~~~~

``model``
  The chip, as above.

``vgamem_mb``
  The video memory in MiB, 16 by default. 3D guests want 32 or 64.

``agp=on|off|auto``
  ``on`` gives the card an AGP capability and lets it fetch through the
  host's AGP GART. ``auto`` (the default) does that only behind a bridge
  that links a GART, such as mac99's UniNorth; elsewhere the card is a
  PCI one. In the ``pc-i440bx`` AGP slot give ``agp=on``; ``-vga radeon``
  sets it there by itself.

``guest_hwcursor=true``
  QEMU draws the guest's hardware cursor into the screen, instead of
  moving the host's pointer to it. HP-UX and AIX want this: without it the
  pointer jumps.

``romfile``
  The PCI ROM, ``vgabios-ati.bin`` (QEMU's SeaVGABIOS for the card) by
  default. ``romfile=`` (empty) gives none, for firmware that runs no x86
  VGA BIOS. In the AGP slot of ``mac99`` with a G4 the default is the ROM
  of ATI's Mac card of the model, ``ati-mac-<model>.rom``, whose Open
  Firmware FCode the firmware runs (see :doc:`../ppc/powermac`).

What it does
~~~~~~~~~~~~

* VGA and VBE modes, and the native CRTC with 8 to 32 bit pixels;
* the 2D engine, with tiled surfaces and the byte swapping apertures of
  big-endian guests;
* the command processor (CP): its ring, indirect buffers and PIO path;
* the R100 and R200 3D engines, with TCL (transform, clipping and
  lighting), tiled and S3TC textures;
* PCI GART and AGP;
* the hardware cursor, DDC and EDID;
* the COMBIOS tables that Windows drivers read;
* migration.

Guests
~~~~~~

These guests were seen working. The ``machines/`` folders of the LEMU
source have a ``run.sh`` for each.

.. list-table::
   :header-rows: 1

   * - Guest
     - Machine and card
     - What works
   * - Windows 98 SE, ATI's driver from ATI CD 107
     - ``-M pc``: ``-vga none -device radeon,model=rv100,vgamem_mb=32``;
       ``-M pc-i440bx``: ``-vga none -device
       radeon,model=rv100,agp=on,vgamem_mb=32,bus=agp.0``
     - Quake II (OpenGL), Half-Life, Unreal Tournament (Direct3D), MDK2
       (OpenGL) and Deus Ex (Direct3D), at about 1 to 4 frames a second
       under TCG
   * - Debian 3.0 (XFree86 4.1)
     - ``-M pc-i440bx``: ``-vga none -device
       radeon,model=r200,agp=on,vgamem_mb=64,bus=agp.0``
     - The open radeon driver (2D and DRI); ATI's fglrx 3.2.8 (2D and 3D
       on an R200: glxgears, fgl_glxgears, Quake III Arena); Myth II
   * - Debian 5.0
     - ``-M pc-i440bx``: ``-vga none -device
       radeon,model=rv280,agp=on,vgamem_mb=64,bus=agp.0``
     - Mesa's r200 DRI driver with TCL over AGP 2x: glxgears, Rune
   * - AmigaOS 4.1 Final Edition
     - ``-M pegasos2``: ``-vga none -device
       radeon,model=rv280,vgamem_mb=64,romfile=,bus=pci.0``, or
       ``model=rv100``
     - 2D and Warp3D (GLQuake, Quake III Arena) on both; the compositing
       on ``rv280``
   * - MorphOS 3.21
     - ``-M pegasos2``, the same card
     - 2D and TinyGL 3D on ``rv280``; on ``rv100`` the 3D blankers are
       greyed out, as TinyGL has no R100 driver
   * - AmigaOS 4.1
     - ``-M sam440ep``, which makes its own ``rv250``
     - 2D, compositing and Warp3D
   * - AmigaOS 4.0
     - ``-M amigaone``: ``-vga none -device
       radeon,model=rv100,vgamem_mb=64``
     - 2D; GLQuake crashes, a problem of the guest
   * - HP-UX 11i v3 (PA-RISC)
     - ``-M A400,pluto=on``: ``-device
       radeon,model=rv200,x-linear-aper-size=0x4000000,guest_hwcursor=true,romfile=hppa-sti-radeon.rom``
     - CDE with the right colours, 2D acceleration and the hardware cursor
   * - HP-UX 11i v3 (Itanium)
     - ``-M hp-rx2660``: ``-vga radeon -global radeon.guest_hwcursor=true``
       (the machine makes it an ``es1000``)
     - The same as on PA-RISC
   * - Mac OS X 10.3.9
     - ``-M mac99``: ``-vga none -device radeon,model=rv280,vgamem_mb=64``
       (in the AGP slot, with the Mac ROM)
     - ATI's own drivers (``ATIRadeon8500.kext`` and the ATI ``ndrv``),
       every mode and depth of the monitor
   * - AIX 5.3, 6.1 and 7.1
     - ``-M pseries``: ``-vga none -device
       radeon,model=es1000,romfile=,addr=0,guest_hwcursor=true``
     - CDE

Known problems
~~~~~~~~~~~~~~

* ATI's fglrx for Linux needs AGP: on a PCI-only machine it says "PCI
  cards not yet supported". Use ``-M pc-i440bx``.
* Half-Life on Windows 98 crashes when it quits and when it plays CD
  audio. This is a bug of ATI's driver, which trips over SeaBIOS filling
  the interrupt vectors that nothing uses. An ISO without audio tracks
  works.
* Windows 98 with ATI's driver stops at "Windows protection error" when it
  starts again without a power cycle. Quit QEMU and start it again.
* The overlay is not emulated.

See also :doc:`../i386/pc-i440bx`, :doc:`../ppc/amigang`,
:doc:`../ppc/powermac` and :ref:`system-target-ia64`. The references used
are in :doc:`../../devel/gpu-emulation-provenance`.
