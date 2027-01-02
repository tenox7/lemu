# Mac OS 9, Mac OS X and Power MachTen on the Power Mac G4 (mac99)

**TL;DR** `-M mac99 -vga ati` with a G4 is a Power Mac G4 (AGP
Graphics): an ATI Rage 128 Pro in the AGP slot, with the ROM of Apple's
card, and `openbios-ppc-mac99`. A `radeon` given with `-device` goes in
the AGP slot too. Without an ATI card, mac99 stays as it was: QEMU's VGA
and `openbios-ppc`.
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

[machten414](machten414) is Power MachTen 4.1.4 on Mac OS 9.2.2, on
QEMU's VGA instead of an ATI card: see [Power MachTen 4.1.4](#power-machten-414).
[minix313](minix313) is MINIX 3.1.3 for the PowerPC (MinixPPC), with no ATI
card either: see [its notes](minix313/README.md).

Mac OS 9 stays on the Rage 128 Pro, the G4's own card. Each Mac OS X kit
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

- `-vga ati` is the Rage 128 Pro (1002:5046) and `-vga radeon` a Radeon,
  on the UniNorth AGP bus, as in the AGP slot of the G4;
- an `ati-vga` or `radeon` given with `-device` and no `bus=` goes on the
  AGP bus too (a `radeon` unless `agp=off`);
- with such a card the firmware is `openbios-ppc-mac99`, unless `-bios`
  gives another;
- a card in the AGP slot without `romfile=` gets the ROM of ATI's Mac card
  of its PCI ID from pc-bios, as Macs had them. These are ATI's firmware
  and not in git: they come from "Original ATI PPC Roms" in the
  [Macintosh Repository](https://www.macintoshrepository.org/28211-ati-and-nvidia-video-card-rom-files),
  renamed as in the table; put them in `pc-bios` before you build or make
  a kit (`release/mkrelease.sh` copies them into the folder of each kit,
  outside `bin`, and the kits' run scripts give QEMU `-L .`). Mac OS 9 on
  the Rage 128 Pro needs its ROM: without it, it stops at the desktop.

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

Without an ATI card, mac99 is upstream's: its default display is QEMU's
VGA on the PCI bus, and its firmware `openbios-ppc`. With a 970 CPU
(`qemu-system-ppc64`) mac99 is a G5: no AGP bus, `openbios-ppc`, and the
cards on the PCI bus.

## What works

Mac OS X 10.3.9 on the Rage 128 Pro (`-M mac99 -vga ati`; tried before the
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

The five Mac OS X kits come up at 1280x1024 in millions of colours, which
`xres=1280,yres=1024` puts in the EDID, and the network (`sungem`, DHCP) works.

Mac OS X 10.3.9 on the Radeon 9200 (`macosx1039/run.sh`): the desktop with ATI's drivers
(`ATIRadeon8500.kext`, the ATI `ndrv`), the card in the AGP slot. Earlier,
on the PCI bus: System Profiler shows `ATY,RV280`, 64 MB, ROM
113-A27503-201; OpenGL lists ATI's hardware renderer; resolution and depth
changes work.

Mac OS X 10.0.4 needs the first Radeon (`MODEL=r100`, `ATY,RADEONp`):
its `ATIRadeon.kext` knows only 1002:5144, and with the later cards,
whose FCode makes a parent node with two heads, no framebuffer opens and
the WindowServer quits. With `r100` it boots to the desktop in the AGP
slot. Mac OS X 10.1 and later take the other Radeons.

Sleep does not work: Mac OS X 10.2 and later go to sleep after 10 idle
minutes (10.0 and 10.1 after 30 and 20), print "System Sleep" and never wake
up. The machine says PowerMac3,1, which sleeps through its PMU, and mac99 has
the CUDA. `via=pmu` does not help: the keyboard is not identified. The
kits' disks have sleep off in Energy Saver.

On 10.4.11 the Screen Saver page of System Preferences crashes the first
time it is opened after a boot (`gleFlushPrimitiveTCLFunc`, from Flurry's
preview, which draws from two threads). The next time it works, and so does
the screen saver itself.

## Firmware

[firmware/build.sh](firmware/build.sh) builds `pc-bios/openbios-ppc-mac99`,
mac99's firmware with a G4, in Docker ([firmware/Dockerfile](firmware/Dockerfile),
the fcode-utils image of `roms/openbios/docker`) from `roms/openbios` and
three patches.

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

[firmware/openbios-ide.patch](firmware/openbios-ide.patch): the IDE driver
waits up to 60 s for a disk, not 5 s. When the host was slow (a kit just
unpacked, a busy Mac), one read took longer, the firmware gave up, and the
boot stopped at "No valid state has been set by load or init-program". To
see it: `-drive ...,throttling.bps-read=20`, and the limit off after 24 s.

## QEMU changes

- `hw/ppc/mac_newworld.c`: ATI cards in the AGP slot, their Mac ROMs,
  and `openbios-ppc-mac99` when there is one.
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

## Power MachTen 4.1.4

**TL;DR** `machten414/run.sh` boots Mac OS 9.2.2 on
`-M mac99,via=cuda,abs-mouse=on` with OpenBIOS, and Mac OS starts Tenon's
Power MachTen 4.1.4 (4.4BSD on Mach, as a Mac program). The machine is
QEMU's own; LEMU adds an IDE fix, the seamless mouse, a screen that takes
the window's size ([qemuvga](qemuvga/README.md)) and the kit.

### Kit

[machten414/run.sh](machten414/run.sh) and [run.cmd](machten414/run.cmd)
start the kit `machten414mac99-lemu` (see
[README.txt](machten414/README.txt));
[release/mkrelease.sh](release/mkrelease.sh) packs it from the one build
of [../release](../release/README.md):

    sh release/mkrelease.sh machten414 VMDIR STAGE/ppc machten414mac99-lemu.tar.lz

`VMDIR` holds the disk `disk.qcow2`. The kit gets it as
`machten414.qcow2`, with `openbios-ppc`, `vgabios-stdvga.bin` and `qemu_vga.ndrv` in its
`share` folders.

### Machine

| Option | Why |
|---|---|
| `-M mac99,via=cuda` | ADB keyboard and mouse on CUDA. Mac OS 9 shuts the machine down through it: `halt` in MachTen ends QEMU. The PMU's ADB (`via=pmu-adb`) works too since LEMU's PMU answers ADB commands as a real one does ([../openbios](../openbios/README.md), patch 0053); before, Mac OS 9.2.2 had no mouse and said "Apple Monitor Plugins did not load completely". |
| `abs-mouse=on` | Seamless mouse: LEMU puts the host pointer's position in Mac OS's low memory, as on the q800 (`hw/input/adb-mouse.c`), read through the page table as the supervisor. `abs-mouse=off`: the relative ADB mouse. |
| `-m 512` | Mac OS 9 and MachTen use less, but more does no harm. |
| `-g 1024x768x32` | The start mode: OpenBIOS sets it, the qemu_vga.ndrv driver gives it to Mac OS. |
| `-device VGA,resize=on` | The screen takes the host window's size, with LEMU Resize in the Extensions folder: see [qemuvga](qemuvga/README.md). |
| `-nic ...,model=sungem` | Open Transport has a driver for the Sun GEM. |
| `if=ide,index=0` | The disk on the first IDE channel. `index=2` is the CD. |

- Mac OS "Restart" works since LEMU clears the BATs and segment registers
  in the CPU reset (`target/ppc/cpu_init.c`). Before, OpenBIOS ran through
  the BATs Mac OS left, wrote its data to the ROM and hung.
- Drive Setup 2.x of Mac OS 9.1 and up sends ATA SET FEATURES 0x88 (and
  other ATA-1 and ATA-2 subcommands) before it initializes a disk. LEMU
  accepts them (`hw/ide/core.c`); upstream QEMU aborts the command and
  Drive Setup says the disk can not be initialized.

### Network

- Mac OS gets its address by DHCP (Open Transport, TCP/IP control
  panel). Power MachTen uses Open Transport for TCP/IP, so `netstat`
  shows no inet sockets.
- The kit gives slirp `net=192.168.1.0/24,host=192.168.1.10,dns=192.168.1.1`:
  Mac OS gets 192.168.1.15, and MachTen Controls has 192.168.1.1 as its
  name server. Without one MachTen uses 127.0.0.1, and telnetd and ftpd
  then wait about a minute on each reverse lookup.
- MachTen's licence is tied to the network card's address. The kit sets
  no `mac=`, so the guest has QEMU's default 52:54:00:12:34:56, and the
  kit's disk has the licence number entered for it. With another
  address MachTen asks for the number again at start.
- telnet: MachTen's telnetd prints its banner, then waits for a key
  before the login prompt.

### Making a kit

1. Copy the VM's disk (`cp -c`) and boot the copy with the kit's slirp
   line and `restrict=on`, never on the LAN.
   To copy files in from a LAN host (NFS), boot it once on QEMU's default
   slirp network (`-nic user,model=sungem`): Mac OS takes 10.0.2.15 by
   DHCP, and gets the kit's address again at the next start.
2. Answer MachTen's licence question (the new address), then telnet in
   as root. Clear root's shell history, `/var/log/*`, `wtmp`,
   `lastlog` and `/tmp`. Keep only `localhost` and the guest's own name
   in `/etc/hosts`. In MachTen Controls > Networking, set the domain to `local`
   (the LAN's goes into `/etc/hosts`), then
   `/bin/sh /etc/rc.config /dev/preferences && cp /dev/preferences /etc/Install.conf`
   (as `/etc/rc` does at boot) and remove the `/etc/PRE.*` folders it
   leaves: they hold the old files.
3. Fill the free space with zeros from MachTen, which has no `/dev/zero`:
   a perl loop of `syswrite` with 64 KB of zeros, then 1 KB files for the
   last fragments, on `/tmp` (the root FFS file), `/usr/X11R6` (the X11
   FFS file) and `//` (the HFS volume, in files of less than 2 GB), then
   remove the files. The HFS part runs at about 0.4 MB/s: for 4.1.4 it was
   stopped after 1.1 GB.
4. `halt`. The fill can't reach the FFS reserve (minfree, 10%, even for
   root) and the free fragments of partly used blocks, which still held
   old shell commands and LAN names. Zero them offline on a raw copy:
   `qemu-img convert -O raw disk.qcow2 disk.raw`, then
   `python3 -I machines/q800/release/ffszero.py disk.raw START --write` for
   each FFS file, START = its first sector (the superblock magic `0x011954`
   is at 8192 + 1372 bytes into it). Scan the raw copy for the LAN's
   addresses and names, convert it back to qcow2, then pack.
5. Run `/sbin/fsck -n '//MachTen 4.1.4/MachTen_FFS' /MachTen_Folder/X11R6_FFS`
   on a test boot of the packed disk. In the 4.1.4 capture the block of the
   directory `/var/at/jobs` came out as zeros (cause unknown, the user's disk
   was fine), so the next unclean stop ended in "RUN fsck MANUALLY". The
   block was copied back from the user's disk.

### Known problems

- XMachTen gets no keys, and its pointer does not follow the seamless
  mouse: it decouples the Mac cursor (CrsrCouple 0) and reads motion
  itself. With `abs-mouse=off` the pointer moves; keys still don't reach
  the X clients. It was the same with `via=pmu` and USB (where the
  pointer moved 0.1 pixel a count). X gets no events at all: no keys,
  clicks or motion in xev. Mac OS posts the keys and an application takes
  them from the event queue at once, but they reach neither the X server
  nor the tty of its terminal window (`/dev/wina0`). Tenon's Mac OS 9.1
  update (new MachLib, SocketLib, OTSocketLib) is on the disk. A report
  from 2004 (comp.unix.machten) has the same on a real G4 with Mac OS 9,
  so it is MachTen's, not QEMU's; Tenon gave Mac OS 8.5 on a G3 as the
  best host.
- Once X has run, quitting MachTen (`halt`, or File > Quit) hangs the VM;
  `startX` from telnet hangs at once. `startX` from the console terminal
  window works, and so do X clients started from telnet. After X: `sync`,
  then `quit` in the monitor. Mac OS then runs Disk First Aid at the next
  start, and MachTen's fsck salvages the summary information.
