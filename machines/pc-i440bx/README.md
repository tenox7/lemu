# The 440BX AGPset PC (pc-i440bx)

<!-- Copyright (c) 2026 Natalia Portillo <claunia@claunia.com> -->

**TL;DR** `-M pc-i440bx` (or `-M bx`) is a PC with Intel's 440BX AGPset,
like an Asus P2B or an Abit BX6, with a real AGP slot. Put an AGP card in
it with `-device radeon,agp=on,bus=agp.0`. Old drivers then find the
440BX's GART and use AGP: Linux's agpgart, ATI's fglrx, Mesa's radeon DRI
and Windows 98's built-in 440BX support.

## The machine

| PCI | Device |
|---|---|
| 00:00.0 | 82443BX host bridge, 8086:7190: PAM, SMRAM, NBXCFG, DRB, AGP capability, AGP aperture (APBASE), APSIZE, AGPCTRL, ATTBASE |
| 00:01.0 | 82443BX PCI-to-AGP bridge, 8086:7191; its secondary bus `agp.0` is the AGP slot |
| 01:00.0 | the AGP slot: the default VGA, or `-device ...,bus=agp.0` |
| 00:07.0 to 00:07.3 | PIIX4 (82371AB): ISA bridge 7110, IDE 7111, USB 7112, power management 7113 |

- The CPU is a Pentium III unless `-cpu` says otherwise. It has the MTRRs
  that ATI's fglrx needs to make the aperture write-combining.
- The aperture is 64 MiB; `-global i440BX.aperture-size=128M` (a power of
  two from 4 MiB to 256 MiB) changes it. APSIZE says the size, as a BIOS
  set it, and is read-only.
- The GART: each 4 KiB page of the aperture is the RAM page its entry in
  the table at ATTBASE names. CPUs and bus masters (the card's AGP
  fetches through `AGP_BASE`) both see it. A write to the AGP registers
  (AGPCTRL bit 7 is the GTLB flush of agpgart) drops what the CPUs cached.
- Firmware: `pc-bios/bios-i440bx.bin`, SeaBIOS with
  [firmware/seabios-i440bx.patch](firmware/seabios-i440bx.patch). SeaBIOS
  knows only the i440FX and Q35 host bridges; the patch adds the 82443BX
  (shadow RAM, SMM), a `$PIR` table with the PIIX4 router at 00:07.0 and
  the AGP slot, an MP table with the buses behind bridges, and the MTRRs of
  a BX board's BIOS (uncached by default, write-back RAM).
  [firmware/build.sh](firmware/build.sh) builds it with the host's gcc.
- ACPI: the i440FX's tables, with the PIIX4's ISA bridge (`S38`) and its
  power management (the SCI on 00:07 INTA) where this machine has them.
  No ACPI PCI hotplug behind the AGP bridge.

The docs are in
[docs/system/i386/pc-i440bx.rst](../../docs/system/i386/pc-i440bx.rst); the
qtest is `tests/qtest/i440bx-test.c`.

## Guests

Each folder has a `run.sh` for a disk of that guest in the same folder.
`Q=` picks the QEMU binary, `MODEL=` the radeon model.

| Folder | Guest | What was seen |
|---|---|---|
| [debian30](debian30/run.sh) | Debian 3.0r6, kernel 2.4.18-686, fglrx 3.2.8, Radeon 8500 (`r200`) | `agpgart: Detected Intel 440BX chipset`; fglrx's own agpgart finds the 440BX, X logs `[agp] enabling AGP with mode=0x1f000302`, `Direct rendering enabled`; `glxinfo` says direct rendering, `fglrxinfo` "Radeon 8500 (AIB) DDR Pentium III (SSE)". `glxgears` and `fgl_glxgears` draw right under a window manager (see below). |
| [debian50](debian50/run.sh) | Debian 5.0.10, kernel 2.6.26, Radeon 9250 (`rv280`) | `agpgart: Detected an Intel 440BX Chipset`, AGP 2x; `writeback test succeeded`; `glxinfo`: "Mesa DRI R200 20060602 AGP 2x x86/MMX/SSE TCL", direct rendering; `glxgears` draws right. |
| [win98](win98/run.sh) | Windows 98 SE, ATI CD 107 driver, Radeon VE (`rv100`) | Windows finds the 82443BX "to PCI bridge (with GART support)", the "to AGP controller" with the RADEON VE under it and the PIIX4. Its GART driver sets ATTBASE and flushes the GTLB; the ATI driver puts its AGP window in the aperture (`MC_AGP_LOCATION`, `AGP_BASE`). Quake II (OpenGL), Half-Life, Unreal Tournament (Direct3D), MDK2 (OpenGL) and Deus Ex (Direct3D) run without corruption, at about 1 to 4 frames a second under TCG. |

Each folder also has a `README.txt` with the guest's notes. There is no
release kit for this machine yet: the `run.sh` files run a QEMU of your
own build (`Q=`) with the disk next to them.

## The radeon here

The card is the `radeon` device. In the AGP slot it needs `bus=agp.0`
and `agp=on`, which gives it its AGP capability. Give `agp=on` here:
`agp=auto`, the default, only turns AGP on behind a bridge that links a
GART, as mac99's UniNorth does, and the 440BX's AGP bridge does not.
`-vga radeon` puts the card in the slot with `agp=on` by itself. On the
i440FX PC (`-M pc`) the same card is a PCI card:

| Machine | Card |
|---|---|
| `-M pc-i440bx` (BX) | `-vga none -device radeon,model=rv100,agp=on,vgamem_mb=32,bus=agp.0` |
| `-M pc` (FX) | `-vga none -device radeon,model=rv100,vgamem_mb=32` |

`MODEL=` in each `run.sh` picks the model. Those seen working:

| Model | Card | Guests |
|---|---|---|
| `rv100` | Radeon VE / 7000 (R100) | Windows 98 SE with ATI's driver, on BX and FX |
| `r200` | Radeon 8500 (R200) | Debian 3.0 with fglrx 3.2.8: 2D and 3D (glxgears, fgl_glxgears, Quake III Arena), BX only |
| `rv280` | Radeon 9250 (R200) | Debian 5.0 with Mesa's r200 DRI and TCL: glxgears over AGP 2x, Rune |

- ATI's fglrx needs AGP, so it needs this machine. On a PCI-only machine
  it says "PCI cards not yet supported".
- XFree86 4.1's own radeon driver gives 2D and DRI on the Debian 3.0 disk.
  Myth II runs there.

To change the X configuration of the Debian 3.0 disk from PCI to AGP:

    awk '!/ForcePCIMode/' /root/XF86Config-4.pci > /etc/X11/XF86Config-4

(after a copy of the old file to `/root/XF86Config-4.pci`; woody's sed has
no `-i`).

## Known problems

- The GDM greeter of the Debian 3.0 disk has no window manager, and
  XFree86 4.1's `glxgears` and `fgl_glxgears` set their projection only
  when a ConfigureNotify comes: without one, `glxgears` draws its gears
  far too big and `fgl_glxgears` a black window, on a real card too.
  Log in, or start `twm` and click to place the window.
- `fgl_glxgears`' cube shows a few short dark dashes: fglrx clears its
  pbuffer partly through the depth unit, and the radeon does not fill
  every pixel there as the card does.
- Half-Life on Windows 98 crashes when it quits and when it plays CD
  audio. This is a bug of ATI's driver, which trips over SeaBIOS filling
  the interrupt vectors nothing uses. An ISO of the game without audio
  tracks works.
- Windows 98 with the radeon stops at "Windows protection error" when it
  starts again without a power cycle (restart, or a reset of the VM),
  after ATI2VXAG.VXD loads. The i440FX PC does the same with this disk;
  quit QEMU and start it again instead.
