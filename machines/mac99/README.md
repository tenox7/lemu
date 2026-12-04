# Mac OS 9 and Mac OS X on the Power Mac G4 (mac99) with an ATI card

<!-- Copyright (c) 2026 Natalia Portillo <claunia@claunia.com> -->

**TL;DR** `-M mac99` with a G4 is a Power Mac G4 (AGP Graphics): its
default card is an ATI Rage 128 Pro in the AGP slot, with the ROM of
Apple's card. A `radeon` given with `-device` goes in the AGP slot too.
Each folder below is a kit: its `run.sh` boots one system on the card its
ATI drivers take.

## The kits

| Folder | System | Card (`MODEL=`) | ATI drivers |
|---|---|---|---|
| [macos904](macos904) | Mac OS 9.0.4 | Rage 128 Pro (`rage128`) | ATI Graphics Accelerator, ATI Rage 128 3D Accelerator |
| [macos91](macos91) | Mac OS 9.1 | Rage 128 Pro (`rage128`) | ATI's extensions of 9.1 |
| [macos922](macos922) | Mac OS 9.2.2 | Rage 128 Pro (`rage128`) | ATI's extensions of 9.2.2 |
| [macosx1004](macosx1004) | Mac OS X 10.0.4 | Radeon 7200 (`r100`) | `ATIRadeon.kext` (1002:5144 only) |
| [macosx1015](macosx1015) | Mac OS X 10.1.5 | Radeon 7500 (`rv200`) | `ATIRadeon.kext` 1.1.16 (R100 family only) |
| [macosx1028](macosx1028) | Mac OS X 10.2.8 | Radeon 9200 (`rv280`) | `ATIRadeon8500.kext` 1.2.26 |
| [macosx1039](macosx1039) | Mac OS X 10.3.9 | Radeon 9200 (`rv280`) | `ATIRadeon8500.kext` 1.3.42 |
| [macosx10411](macosx10411) | Mac OS X 10.4.11 | Radeon 9200 (`rv280`) | `ATIRadeon8500.kext` 1.4.18 |

Mac OS 9 stays on the Rage 128 Pro, mac99's own card. Each Mac OS X kit
has the newest card that LEMU emulates and that the system's ATI drivers
match (their `IOPCIMatch`): 10.0 knows only the first Radeon, 10.1 has
only the R100 family's driver, and 10.2 and later take the Radeon 9200
(their `ATIRadeon9700.kext` is for R300 chips, which LEMU does not
have). In each kit the ATI accelerator attaches: `kextstat` (`ioreg` on
10.0 and 10.1) lists it.

    MODEL=rv100 ./run.sh

picks another card: a `radeon` model, with the Mac ROM of that model (on
Mac OS 9 also `rage128`, the default).
Mac OS X should also be compatible with the Rage 128 Pro
(`MODEL=rage128`): every version here has ATI's `ATIRage128.kext`. That
card is untested with the Mac OS X kits and left to the user's discretion.
[release/mkrelease.sh](release/mkrelease.sh) packs a kit with its disk,
the firmware and the Mac ROMs, and QEMU for macOS, Linux and Windows. The
disks are not in the repository.

## The card and its ROM

On `mac99` with a G4 CPU (the default of `qemu-system-ppc`):

- the default display is `ati`, the Rage 128 Pro (1002:5046), on the
  UniNorth AGP bus, as in the AGP slot of the G4;
- an `ati-vga` or `radeon` given with `-device` and no `bus=` goes on the
  AGP bus too (a `radeon` unless `agp=off`), and `-device radeon` turns
  the default card off;
- a card in the AGP slot without `romfile=` gets the ROM of ATI's Mac card
  of its PCI ID from pc-bios, as Macs had them:

| ROM | PCI ID | Card | Device | Nodes its FCode makes |
|---|---|---|---|---|
| `ati-mac-rage128p.rom` | 1002:5046 | Rage 128 Pro (Apple OEM 1.36) | `ati-vga` | `ATY,Rage128Pd` |
| `ati-mac-r100.rom` | 1002:5144 | Radeon 7200 | `radeon,model=r100` | `ATY,RADEONp` |
| `ati-mac-rv100.rom` | 1002:5159 | Radeon 7000 | `radeon` (`rv100`, the default) | `ATY,RV100Parent`, `ATY,RV100ad_A`, `_B` |
| `ati-mac-rv200.rom` | 1002:5157 | Radeon 7500 (G4 OEM) | `radeon,model=rv200` | `ATY,BlueStoneParent` |
| `ati-mac-r200.rom` | 1002:514c | Radeon 8500 | `radeon,model=r200` | `ATY,R200Parent`, `ATY,R200i_A`, `_B` |
| `ati-mac-rv250d.rom` | 1002:4966 | Radeon 9000 Pro | `radeon,model=rv250d` | `ATY,Radeon9000iParent` |
| `ati-mac-rv280.rom` | 1002:5960 | Radeon 9200 | `radeon,model=rv280` | `ATY,BugsyParent`, `ATY,Bugsy_A`, `_B` |
| `ati-mac-rv280b.rom` | 1002:5961 | Radeon 9200 (OEM) | `radeon,model=rv280b` | `ATY,BelcheriParent` |

Models without a Mac ROM keep QEMU's `vgabios-ati.bin`; `romfile=` wins,
also an empty one. With a ROM, the firmware runs its FCode as a Mac does:
it makes the nodes, draws the console (the Rage 128 Pro's at 640x480)
and puts the card's `ndrv` in `driver,AAPL,MacOS,PowerPC`. Without FCode
in the ROM the firmware makes the nodes and `ATY,*` properties of Apple's
FCode itself (with the EDID it reads through DDC) and a console in the
mode of `-g`.

`-vga std` gives QEMU's VGA on the PCI bus. With a 970 CPU
(`qemu-system-ppc64`) mac99 is a G5: no AGP bus, `openbios-ppc` and QEMU's
VGA, as before.

## What works

Mac OS X 10.3.9 on the Rage 128 Pro (`-M mac99` alone; tried before the
card had its AGP capability, and not a kit):

- OpenBIOS console from Apple's FCode, BootX and the verbose boot.
- The desktop at 1280x800 in millions of colours through
  `.Display_Rage128` (`IOATI128NDRV`) on `ATY,Rage128Pd@C`, with
  `ATIRage128` attached; `kextstat` shows `com.apple.ATIRage128` (3.2.8)
  and `com.apple.driver.ndrv.ATY,Rage128Pd`.
- Displays lists the modes of the monitor's EDID (640x480 to 1920x1080);
  1024x768 and 1280x800 in 256, thousands and millions of colours tried.
- The hardware cursor in thousands and millions of colours (in 256
  colours Mac OS X draws the pointer itself).
- 2D acceleration: ATI's driver sends its fills and copies through the
  CCE in PIO mode, with indirect buffers in the PCI GART.

Mac OS X 10.3.9 on the Radeon 9200 (`macosx1039/run.sh`): the desktop at 1280x800 with ATI's drivers
(`ATIRadeon8500.kext`, the ATI `ndrv`), the card in the AGP slot. Earlier,
on the PCI bus: System Profiler shows `ATY,RV280`, 64 MB, ROM
113-A27503-201; OpenGL lists ATI's hardware renderer; resolution and depth
changes work.

Mac OS X 10.0.4 needs the first Radeon (`MODEL=r100`, `ATY,RADEONp`):
its `ATIRadeon.kext` knows only 1002:5144, and with the later cards,
whose FCode makes a parent node with two heads, no framebuffer opens and
the WindowServer quits. With `r100` it boots to the desktop in the AGP
slot. Mac OS X 10.1 and later take the other Radeons.

## Firmware

[firmware/build.sh](firmware/build.sh) builds `pc-bios/openbios-ppc-mac99`,
mac99's firmware with a G4, in Docker ([firmware/Dockerfile](firmware/Dockerfile),
the fcode-utils image of `roms/openbios/docker`) from `roms/openbios` and
two patches.

[firmware/openbios-radeon.patch](firmware/openbios-radeon.patch):

- the Rage 128 Pro and the Radeons of the R100 and R200 families in the
  PCI database; their callback runs the FCode image of the PCI ROM with
  `byte-load`, or makes Apple's nodes when there is none;
- for the Rage 128 Pro it first sets `DAC_8BIT_EN`, as Apple's FCode
  writes the palette with 8 bits a gun; without FCode it sets the mode
  through the card's CRTC registers, not the VGA ports, which are not
  where the firmware's ISA I/O is when the card is on the AGP bus;
- `map-in`, `map-out` and `config-b@` ... `config-l!` on the PCI bus nodes,
  which plug-in FCode calls (`map-in` takes the address from
  `assigned-addresses`, as Apple's FCode passes it, or an offset in the
  BAR);
- `rb@` ... `rl!` that swap the bytes of PCI registers, as on a Mac (they
  were stubs);
- `fb8-install` takes the mode of the card's FCode from its node's
  `width`, `height`, `depth` and `linebytes`;
- the main PCI bus of mac99 has 512 MB from 0x80000000, room for the
  Radeon's 128 MB aperture with its registers and ROM after it.

[firmware/openbios-agp.patch](firmware/openbios-agp.patch): the AGP bus,
`/pci@f0000000`, and the card in its slot in the device tree, as a Power
Mac G4's:

- OpenBIOS numbers the AGP bus 0x80, to send a cycle to the AGP bridge,
  but the device tree numbers it 0 (`reg`, `assigned-addresses`,
  `bus-range`, the interrupt map and the `my-space` of the card's FCode).
  Mac OS 9 makes its own configuration cycles from `reg`, and with a bus
  of 0x80 it sent type 1 cycles to a bus that is not there;
- the AGP bridge function has its node, `uni-north-agp@b`, with the
  properties of a real one: Mac OS 9 matches its `.AGP` driver to it;
- a card in the AGP slot with an AGP capability gets `AGP_Master`, as
  Apple's firmware gives it.

## QEMU changes

- `hw/ppc/mac_newworld.c`: the Rage 128 Pro in the AGP slot by default,
  cards without a bus there, their Mac ROMs, `openbios-ppc-mac99`.
- `hw/pci-host/uninorth.c`: the main PCI bus has 512 MB from 0x80000000
  (and says so in register 0x48 for Mac OS X's AppleMacRiscPCI); the AGP
  bus has its memory window and a GART.
- `hw/display/ati.c` (Rage 128): aperture 1, the upper half of the linear
  aperture, shows the video memory too (Apple's FCode and Mac OS X put the
  frame buffer there); the display follows the swap of `CONFIG_CNTL`,
  which Mac OS X sets after the depth of a new mode.
- `hw/display/ati.c`: on an AGP bus with a GART, as mac99's, the Rage 128
  Pro has the real card's AGP capability (`agp=on|off|auto`).
- `hw/display/ati_cce.c`: the CCE's PIO modes (Apple's driver uses mode
  7) and the 2D type 3 packets (`PAINT`, `PAINT_MULTI`, `BITBLT`,
  `BITBLT_MULTI`, `TRANS_BITBLT`, `HOSTDATA_BLT`); with AGP on, what the
  CCE reads above the video memory comes from the AGP aperture at
  `AGP_BASE`, through the bridge's GART.
- `hw/display/radeon.c`: aperture 1 too, with the tiled surfaces on both;
  on the R200 family the tile mode of `SURFACE*_INFO` has R200's meaning.
- `hw/display/radeon_2d.c`: the 2D engine starts left to right, top to
  bottom; ATI's Mac OS X driver never writes `DP_CNTL`.
- `hw/ppc/Kconfig`: `MAC_NEWWORLD` implies `RADEON`.

## Mac OS 9

Mac OS 9.0.4, 9.1 and 9.2.2 boot to a Finder that takes the mouse and the
keyboard on the Rage 128 Pro (with its Mac ROM, at 800x600 in millions of
colours), with ATI's 2D acceleration: menus, window drags and text. The
Rage 128 Pro needed:

- Mac OS 9's `.AGP` driver: ATI's 3D Accelerator (RAVE) waits in a loop on
  ATIResManager until the system's AGP services give it AGP memory. The
  driver loads once the device tree shows the AGP bus as a Power Mac G4's
  does (see the firmware above); it then sets the bridge's GART up;
- its AGP capability, and the AGP aperture for the CCE: ATI's drivers
  keep their indirect buffers in AGP memory and leave `PCI_GART_PAGE` and
  `AGP_BASE` at 0 (the Power Mac's AGP aperture starts at bus address 0);
- `HOSTDATA_BLT` in the CCE: the drivers draw text with it.

On a Radeon 7000 (`radeon,model=rv100`, with its Mac ROM) Mac OS 9.0.4,
9.1 and 9.2.2 boot to a Finder that takes the mouse and the keyboard,
with ATI's 2D acceleration: menus and window drags. On 9.1 and 9.2.2
System Profiler lists ATI's extensions (ATI Resource Manager, ATI Radeon
3D Accelerator, ATI Driver Update, ATI Video Accelerator), and on 9.2.2
Monitors switches depths and resolutions. A Radeon 9200 (`rv280`) gets to
the Finder on 9.2.2 too. The Radeon needed:

- bus mastering from the firmware: ATI's drivers never set it, and read
  their PCI GART table and write back their scratch registers by DMA;
- `MC_FB_LOCATION` written in two 16-bit halves;
- the `RBBM_GUICNTL` host data swap only on the CPU's own writes, not on
  the words of a `HOSTDATA_BLT` packet.

## Not done

- Quartz Extreme needs a Radeon or a GeForce; the Rage 128 has none.
