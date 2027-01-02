# LEMU

LEMU is a fork of [QEMU](https://www.qemu.org/).
It emulates **old computers**, and it is made to be used **with AI agents**.

## How LEMU differs from QEMU

- **Old machines.** The focus is complete system emulation of legacy
  platforms and their operating systems. Modern systems, KVM and cloud
  virtualization are not the goal.
- **Made for AI.** QEMU does not accept AI-generated code. LEMU is the
  opposite: it is written with AI agents and built for them.
- **Built-in MCP server.** An AI agent can see the screen, type, use the
  mouse and serial ports, change disks, power the VM and take snapshots.
  See [MCP.md](MCP.md).
- **Agent guides and skills.** [AGENTS.md](AGENTS.md) is for agents that
  work on LEMU. Skills are in [.agents/skills](.agents/skills).
- **[Ready-to-run kits](#kits).** One portable folder per guest: LEMU for
  macOS, Linux and Windows, the disk, the firmware and `run.sh` / `run.cmd`.
  The scripts that build the kits are in [machines/](machines).
- **Bridged networking without sudo (macOS).** Install the setuid helper
  `lemu-vmnet` once, and VMs can use `vmnet-bridged`, `vmnet-shared` and
  `vmnet-host` without sudo or a password. See
  [MCP.md](MCP.md#networking).
- **Seamless mouse for Windows NT.** [machines/vmmouse](machines/vmmouse)
  is a mouse driver for NT 3.1 to 4.0 on the PC, the Magnum, the RM200,
  the Jensen and the 40P. The window stops grabbing the mouse, and
  NT 4.0 gets a scroll wheel.
- **RDP server.** Next to VNC, `-rdp localhost:3389` lets Remote Desktop
  clients see and use the guest. TLS and a password are optional. The
  protocol code comes from [ntrdps](https://github.com/tenox7/ntrdps);
  see [ui/rdp](ui/rdp/README.md).
- **Serial gateway (experimental).** A `lemu>` prompt on a serial port
  gives guests without a network file transfers, telnet and ssh. See
  [Serial gateway](#serial-gateway).

## Kits

Kits are ready to run. Click a version to download it, then:

1. Unpack it: `tar xf KIT.tar.lz`. On Linux, install `lzip` first.
2. Start `./run.sh` on macOS and Linux, or `run.cmd` on Windows.
3. `README.txt` in the kit has the logins.

Add your kit: put its link in [machines/kits.toml](machines/kits.toml) and
open a pull request.

<!-- kits: made by machines/kits.go -->
| System | Machine | Download |
|---|---|---|
| A/UX | Apple Macintosh IIx (68030) | [0.7](https://osarchive.dmtr.ru/os/a-ux/Virtual/qemu/aux07macii-lemu.tar.lz), [1.1](https://osarchive.dmtr.ru/os/a-ux/Virtual/qemu/aux11macii-lemu.tar.lz), [2.0](https://osarchive.dmtr.ru/os/a-ux/Virtual/qemu/aux20macii-lemu.tar.lz) |
| A/UX | Apple Quadra 800 (68040) | [3.1.1](https://osarchive.dmtr.ru/os/a-ux/Virtual/qemu/aux311q800-lemu.tar.lz) |
| AIX | PC (486) | [PS/2 1.3](https://osarchive.dmtr.ru/os/aix/Virtual/aix13ps2-lemu.tar.lz), [PS/2 1.3, TCF cluster of 2](https://osarchive.dmtr.ru/os/aix/Virtual/aix13ps2-tcf-lemu.tar.lz) |
| AIX | IBM RS/6000 7006-41T (PowerPC 601) | [3.2.5](https://osarchive.dmtr.ru/os/aix/Virtual/aix325rs6000-lemu.tar.lz) |
| AIX | IBM RS/6000 40P (PowerPC) | [4.1.5](https://osarchive.dmtr.ru/os/aix/Virtual/aix415rs6k-lemu.tar.lz), [4.3.3](https://osarchive.dmtr.ru/os/aix/Virtual/aix433rs6k-lemu.tar.lz), [5.1](https://osarchive.dmtr.ru/os/aix/Virtual/aix51rs6k-lemu.tar.lz) |
| AIX | HP i2000 (Itanium) | [5.1](https://osarchive.dmtr.ru/os/aix/Virtual/aix51i2000-lemu.tar.lz) |
| AIX | IBM pSeries (POWER7 to POWER9) | [5.3](https://osarchive.dmtr.ru/os/aix/Virtual/aix53pseries-lemu.tar.lz), [6.1](https://osarchive.dmtr.ru/os/aix/Virtual/aix61pseries-lemu.tar.lz), [7.1](https://osarchive.dmtr.ru/os/aix/Virtual/aix71pseries-lemu.tar.lz), [7.2](https://osarchive.dmtr.ru/os/aix/Virtual/aix72pseries-lemu.tar.lz), [7.3](https://osarchive.dmtr.ru/os/aix/Virtual/aix73pseries-lemu.tar.lz) |
| Atari System V | Atari TT030 (68030) | [1.1-06](https://osarchive.dmtr.ru/os/asv/virt/ataritt-asv1106-ultimate-lemu.tar.lz), [1.1-06, Crazy Dots II](https://osarchive.dmtr.ru/os/asv/virt/ataritt-asv1106-crazydots-lemu.tar.lz) |
| Atari TOS | Atari TT030 (68030) | [3.06](https://osarchive.dmtr.ru/os/tos/virt/ataritt-tos306-ultimate-lemu.tar.lz) |
| Co-Idris | PC (8086 code) | [2.37 (MS-DOS)](https://osarchive.dmtr.ru/os/idris/virt/coidris237x86-lemu.tar.lz) |
| DEC OSF/1 | DEC Jensen (Alpha) | [2.0](https://osarchive.dmtr.ru/os/decunix/Virtual/osf20axp-lemu.tar.lz), [3.0](https://osarchive.dmtr.ru/os/decunix/Virtual/osf30axp-lemu.tar.lz), [3.2B](https://osarchive.dmtr.ru/os/decunix/Virtual/osf32baxp-lemu.tar.lz) |
| Dell UNIX | PC (Pentium) | [2.2](https://osarchive.dmtr.ru/os/dellunix/virt/dellunix22-lemu.tar.lz), [2.2.1](https://osarchive.dmtr.ru/os/dellunix/virt/dellunix221-vanilla-lemu.tar.lz), [2.2.1 with apps](https://osarchive.dmtr.ru/os/dellunix/virt/dellunix221-apps-lemu.tar.lz) |
| Dell UNIX | PC (Atom N270) | [2.2.1 Ultimate](https://osarchive.dmtr.ru/os/dellunix/virt/dellunix221-ultimate-lemu.tar.lz) |
| DG/UX | Data General AViiON 530 (88100) | [5.4R3.00](https://osarchive.dmtr.ru/os/dgux/Virtual/dgux54r300-88k-lemu.tar.lz), [5.4R3.00T, C2 Trusted](https://osarchive.dmtr.ru/os/dgux/Virtual/dgux54r300t-88k-lemu.tar.lz), [5.4R3.10](https://osarchive.dmtr.ru/os/dgux/Virtual/dgux54r310-88k-lemu.tar.lz), [R4.11MU03](https://osarchive.dmtr.ru/os/dgux/Virtual/dgux411-88k-lemu.tar.lz), [R4.11MU06](https://osarchive.dmtr.ru/os/dgux/Virtual/dgux411mu06-88k-lemu.tar.lz) |
| DG/UX | PC (Pentium) | [R4.20](https://osarchive.dmtr.ru/os/dgux/Virtual/dgux420x86-lemu.tar.lz) |
| Digital UNIX | DEC Jensen (Alpha) | [3.2C](https://osarchive.dmtr.ru/os/decunix/Virtual/osf32caxp-lemu.tar.lz), [3.2G](https://osarchive.dmtr.ru/os/decunix/Virtual/osf32gaxp-lemu.tar.lz) |
| Digital UNIX | AlphaServer ES40 (Alpha) | [4.0G](https://osarchive.dmtr.ru/os/decunix/Virtual/decunix40es40-lemu.tar.lz) |
| DYNIX/ptx | Sequent Symmetry (4 i486) | [4.1.3](https://osarchive.dmtr.ru/os/dynix/dynixptx413x86-lemu.tar.lz) |
| FreeMiNT | Atari TT030 (68030) | [1.19](https://osarchive.dmtr.ru/os/mint/Virtual/ataritt-freemint119-lemu.tar.lz) |
| HP-UX | HP 9000/370 (68030) | [7.0](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux70-hp9k370-lemu.tar.lz), [7.0, installed from tapes](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux70tape-hp9k370-lemu.tar.lz), [9.10](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux910-hp9k370-lemu.tar.lz) |
| HP-UX | HP 9000/715 (PA-RISC) | [9.05](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux905-715-lemu.tar.lz), [9.07](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux907-715-lemu.tar.lz), [9.07 with OpenView NNM](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux907-715-nnm-lemu.tar.lz) |
| HP-UX | HP B160L (4 PA-RISC) | [10.20](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux1020b160l-lemu.tar.lz), [10.20 with OpenView NNM](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux1020b160l-nnm-lemu.tar.lz), [11.00](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux1100b160l-lemu.tar.lz), [11i v1](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux11v1b160l-lemu.tar.lz) |
| HP-UX | HP C3700 (64-bit PA-RISC) | [11i v2](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux11v2c3700-lemu.tar.lz) |
| HP-UX | HP A400 (64-bit PA-RISC) | [11i v3](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux11v3a400-lemu.tar.lz) |
| HP-UX | HP i2000 (Itanium) | [11i v1.5 (11.20)](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux1120i2000-lemu.tar.lz) |
| HP-UX | HP Integrity rx2660 (Itanium 2) | [11i v3](https://osarchive.dmtr.ru/os/hpux/Qemu/hpux11v3rx2660-lemu.tar.lz) |
| ICL DRS/NX | PC (Pentium) | [V7L7](https://osarchive.dmtr.ru/os/unixware/virt/icldrsnx77x86-lemu.tar.lz) |
| Idris | Omnibyte OB68K1A (68000) | [2.1](https://osarchive.dmtr.ru/os/idris/virt/idris21-ob68k1a-lemu.tar.lz) |
| Idris | PD68 Monoboard (68000) | [3.11](https://osarchive.dmtr.ru/os/idris/virt/idris311-pd68-lemu.tar.lz) |
| INTERACTIVE 386/ix | PC AT (486) | [2.0](https://osarchive.dmtr.ru/os/interactiveunix/2.x/386ix20x86-lemu.tar.lz) |
| INTERACTIVE UNIX | PC AT (486) | [2.2](https://osarchive.dmtr.ru/os/interactiveunix/2.x/isc22x86-lemu.tar.lz), [3.0](https://osarchive.dmtr.ru/os/interactiveunix/3.x/isc30x86-lemu.tar.lz), [4.0](https://osarchive.dmtr.ru/os/interactiveunix/4.x/isc40x86-lemu.tar.lz), [4.1](https://osarchive.dmtr.ru/os/interactiveunix/4.x/isc41x86-lemu.tar.lz) |
| IRIX | SGI Indy (MIPS) | [5.3](https://osarchive.dmtr.ru/os/irix/Virtual/indy-irix53-lemu.tar.lz), [6.5.22](https://osarchive.dmtr.ru/os/irix/Virtual/indy-irix65-lemu.tar.lz) |
| Mac OS | Apple Quadra 800 (68040) | [7.5.3](https://osarchive.dmtr.ru/os/macos/qemu/macos753q800-lemu.tar.lz) |
| Mac OS X | Apple Power Mac G4 | [10.0.4](https://osarchive.dmtr.ru/os/osx/Virtual/macosx1004mac99-lemu.tar.lz), [10.1.5](https://osarchive.dmtr.ru/os/osx/Virtual/macosx1015mac99-lemu.tar.lz), [10.2.8](https://osarchive.dmtr.ru/os/osx/Virtual/macosx1028mac99-lemu.tar.lz), [10.3.9](https://osarchive.dmtr.ru/os/osx/Virtual/macosx1039mac99-lemu.tar.lz), [10.4.11](https://osarchive.dmtr.ru/os/osx/Virtual/macosx10411mac99-lemu.tar.lz) |
| MachTen | Apple Quadra 800 (68040) | [2.3](https://osarchive.dmtr.ru/os/machten/Virtual/machten23q800-lemu.tar.lz) |
| MachTen | Apple Power Mac G4 | [4.1.4](https://osarchive.dmtr.ru/os/machten/Virtual/machten414mac99-lemu.tar.lz) |
| MacMinix | Apple Quadra 800 (68040) | [1.5](https://osarchive.dmtr.ru/os/minix/mac/macminix15q800-lemu.tar.lz) |
| Minix | IBM PC XT (8088) | [1.1](https://osarchive.dmtr.ru/os/minix/ibmpc/minix11xt-lemu.tar.lz), [1.2](https://osarchive.dmtr.ru/os/minix/ibmpc/minix12xt-lemu.tar.lz), [1.3](https://osarchive.dmtr.ru/os/minix/ibmpc/minix13xt-lemu.tar.lz) |
| Minix | PC AT (486) | [1.5](https://osarchive.dmtr.ru/os/minix/ibmpc/minix15at-lemu.tar.lz) |
| Minix | PC (486) | [1.6.25](https://osarchive.dmtr.ru/os/minix/ibmpc/minix1625x86-lemu.tar.lz), [1.7.0](https://osarchive.dmtr.ru/os/minix/ibmpc/minix170x86-lemu.tar.lz), [1.7.1](https://osarchive.dmtr.ru/os/minix/ibmpc/minix171x86-lemu.tar.lz), [1.7.2](https://osarchive.dmtr.ru/os/minix/ibmpc/minix172x86-lemu.tar.lz), [1.7.4](https://osarchive.dmtr.ru/os/minix/ibmpc/minix174x86-lemu.tar.lz), [1.7.5](https://osarchive.dmtr.ru/os/minix/ibmpc/minix175x86-lemu.tar.lz), [2.0.0](https://osarchive.dmtr.ru/os/minix/ibmpc/minix200x86-lemu.tar.lz), [2.0.2](https://osarchive.dmtr.ru/os/minix/ibmpc/minix202x86-lemu.tar.lz), [2.0.3](https://osarchive.dmtr.ru/os/minix/ibmpc/minix203x86-lemu.tar.lz), [2.1](https://osarchive.dmtr.ru/os/minix/ibmpc/minix21x86-lemu.tar.lz), [2.0.4](https://osarchive.dmtr.ru/os/minix/ibmpc/minix204x86-lemu.tar.lz) |
| Minix | PC (2 Pentiums) | [2.0.0 SMP](https://osarchive.dmtr.ru/os/minix/ibmpc/minix200smpx86-lemu.tar.lz) |
| Minix | PC (Pentium III) | [3.1.0](https://osarchive.dmtr.ru/os/minix/ibmpc/minix310x86-lemu.tar.lz), [3.1.1](https://osarchive.dmtr.ru/os/minix/ibmpc/minix311x86-lemu.tar.lz), [3.1.2](https://osarchive.dmtr.ru/os/minix/ibmpc/minix312x86-lemu.tar.lz), [3.1.3](https://osarchive.dmtr.ru/os/minix/ibmpc/minix313x86-lemu.tar.lz), [3.1.5](https://osarchive.dmtr.ru/os/minix/ibmpc/minix315x86-lemu.tar.lz), [3.1.6](https://osarchive.dmtr.ru/os/minix/ibmpc/minix316x86-lemu.tar.lz), [3.1.7](https://osarchive.dmtr.ru/os/minix/ibmpc/minix317x86-lemu.tar.lz), [3.1.8](https://osarchive.dmtr.ru/os/minix/ibmpc/minix318x86-lemu.tar.lz), [3.2.0](https://osarchive.dmtr.ru/os/minix/ibmpc/minix320x86-lemu.tar.lz), [3.2.1](https://osarchive.dmtr.ru/os/minix/ibmpc/minix321x86-lemu.tar.lz), [3.3.0](https://osarchive.dmtr.ru/os/minix/ibmpc/minix330x86-lemu.tar.lz), [3.4.0](https://osarchive.dmtr.ru/os/minix/ibmpc/minix340x86-lemu.tar.lz) |
| Minix | Acorn Archimedes 420 (ARM2) | [1.5.10](https://osarchive.dmtr.ru/os/minix/acorn/minix15a420-lemu.tar.lz) |
| Minix | Sun SPARCstation 20 | [2.0.0 (SMX)](https://osarchive.dmtr.ru/os/minix/sun/minix200smx-ss20-lemu.tar.lz) |
| Minix | Apple Power Mac G4 | [3.1.3](https://osarchive.dmtr.ru/os/minix/minix3/ppc/minix313mac99-lemu.tar.lz) |
| Minix | BeagleBone Black (ARM Cortex-A8) | [3.3.0](https://osarchive.dmtr.ru/os/minix/minix3/arm/minix330arm-lemu.tar.lz) |
| Minix-vmd | PC (486) | [1.7.0](https://osarchive.dmtr.ru/os/minix/ibmpc/minixvmd170x86-lemu.tar.lz), [2.0.1](https://osarchive.dmtr.ru/os/minix/ibmpc/minixvmd201x86-lemu.tar.lz) |
| NCR UNIX | NCR Tower 1632 (68010) | [3.01](https://osarchive.dmtr.ru/os/mpras/ncrunix301-tower1632-lemu.tar.lz) |
| NCR UNIX | NCR Tower 32/200 (68020) | [System V.3](https://osarchive.dmtr.ru/os/mpras/ncrunixv3-tower32-lemu.tar.lz) |
| NCR UNIX | PC (Pentium III) | [MP-RAS 3.02.05](https://osarchive.dmtr.ru/os/mpras/mpras30205x86-lemu.tar.lz) |
| NetBSD | Atari TT030 (68030) | [1.6.2](https://osarchive.dmtr.ru/os/netbsd/virt/ataritt-netbsd162-lemu.tar.lz), [6.1.4](https://osarchive.dmtr.ru/os/netbsd/virt/ataritt-netbsd614-lemu.tar.lz) |
| NetBSD | OMRON LUNA-88K (88100) | [3.1](https://osarchive.dmtr.ru/os/netbsd/virt/luna88k-netbsd31-lemu.tar.lz) |
| NEWS-OS | Sony NEWS (68030) | [3.2](https://osarchive.dmtr.ru/os/newsos/virtual/newsos32-pws1560-lemu.tar.lz), [3.3](https://osarchive.dmtr.ru/os/newsos/virtual/newsos33-nws1580-lemu.tar.lz), [4.1C](https://osarchive.dmtr.ru/os/newsos/virtual/newsos41c-nws1250-lemu.tar.lz) |
| NEWS-OS | Sony NEWS (MIPS) | [4.1R](https://osarchive.dmtr.ru/os/newsos/virtual/newsos41r-nws3260-lemu.tar.lz), [4.2.1R](https://osarchive.dmtr.ru/os/newsos/virtual/newsos421-nws5000x-lemu.tar.lz), [5.0.1U](https://osarchive.dmtr.ru/os/newsos/virtual/newsos501-nws3260-lemu.tar.lz), [5.0.2U](https://osarchive.dmtr.ru/os/newsos/virtual/newsos502-nws3260-lemu.tar.lz), [6.1.2](https://osarchive.dmtr.ru/os/newsos/virtual/newsos612-nws4000-lemu.tar.lz) |
| NeXTSTEP | NeXT Computer (68030) | [0.8](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns08computer-lemu.tar.lz), [0.9](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns09computer-lemu.tar.lz), [1.0](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns10computer-lemu.tar.lz), [1.0a](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns10acomputer-lemu.tar.lz), [2.2](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns22computer-lemu.tar.lz) |
| NeXTSTEP | NeXTcube and NeXTstation (68040) | [2.0](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns20cube-lemu.tar.lz), [2.1](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns21color-lemu.tar.lz), [3.0](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns30station-lemu.tar.lz), [3.1](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns31turbo-lemu.tar.lz), [3.2](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns32cube-lemu.tar.lz), [3.3](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns33station-lemu.tar.lz), [3.3, Turbo Color](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/ns33turbocolor-lemu.tar.lz) |
| NeXTSTEP | HP 9000/715 (PA-RISC) | [3.3](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/nextstep33hppa-lemu.tar.lz) |
| NeXTSTEP | PC (Pentium) | [3.3](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/nextstep33x86-lemu.tar.lz) |
| NeXTSTEP | Sun SPARCstation 20 | [3.3](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/nextstep33sparc-lemu.tar.lz) |
| OpenBSD | OMRON LUNA-88K (88100) | [8.0](https://osarchive.dmtr.ru/os/openbsd/virt/luna88k-openbsd80-lemu.tar.lz) |
| OPENSTEP | NeXTcube and NeXTstation (68040) | [4.0](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/os40cubeturbo-lemu.tar.lz), [4.2](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/os42color-lemu.tar.lz) |
| OPENSTEP | PC (Pentium II) | [4.2](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/openstep42x86-lemu.tar.lz) |
| OPENSTEP | Sun SPARCstation 20 | [4.2](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/openstep42sparc-lemu.tar.lz) |
| OpenVMS | DEC Jensen (Alpha) | [1.5-1H1](https://osarchive.dmtr.ru/os/vms/Virtual/vms15axp-lemu.tar.lz) |
| OpenVMS | AlphaServer ES40 (Alpha) | [8.4](https://osarchive.dmtr.ru/os/vms/Virtual/openvms84es40-lemu.tar.lz) |
| OpenVMS | HP Integrity rx2660 (Itanium 2) | [8.4](https://osarchive.dmtr.ru/os/vms/Virtual/openvms84rx2660-lemu.tar.lz) |
| OS/2 | IBM 40P (PowerPC) | [Warp PowerPC Edition](https://osarchive.dmtr.ru/os/os2/virtual/os2powerpc-lemu.tar.lz) |
| PC/IX | IBM PC XT (8088) | [1.0](https://osarchive.dmtr.ru/os/interactiveunix/1.x/pcix10xt-lemu.tar.lz) |
| QNX | IBM PC XT (8088) | [1.1 demo](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx11xt-lemu.tar.lz), [1.2](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx12xt-lemu.tar.lz) |
| QNX | PC (486) | [2.15](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx215x86-lemu.tar.lz), [2.21](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx221x86-lemu.tar.lz) |
| QNX | PC (Pentium III) | [4.25](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx425x86-lemu.tar.lz), [6.0](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx60x86-lemu.tar.lz), [6.1](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx61x86-lemu.tar.lz), [6.2.1](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx621x86-lemu.tar.lz), [6.3.2](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx632x86-lemu.tar.lz), [6.4.0](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx640x86-lemu.tar.lz), [6.4.1](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx641x86-lemu.tar.lz), [6.5.0 SP1](https://osarchive.dmtr.ru/os/qnx/Virtual/qnx650x86-lemu.tar.lz) |
| Rhapsody | PC (Pentium II) | [Developer Release 1](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/rhapsodydr1x86-lemu.tar.lz), [Developer Release 2](https://osarchive.dmtr.ru/os/nextopenstep/Qemu/rhapsodydr2x86-lemu.tar.lz) |
| RISC iX | Acorn R140 (ARM2) | [1.21](https://osarchive.dmtr.ru/os/riscix/virt/riscix121r140-lemu.tar.lz) |
| RISC iX | Acorn A540 (ARM3) | [1.21](https://osarchive.dmtr.ru/os/riscix/virt/riscix121a540-lemu.tar.lz) |
| RISC/os | MIPS RS2030 (R2000A) | [4.52](https://osarchive.dmtr.ru/os/risc_os/VM/riscos452rs2030-lemu.tar.lz) |
| SCO XENIX 386 | PC AT (486) | [2.3.4](https://osarchive.dmtr.ru/os/xenix/sco/VMs/xenix234x86-lemu.tar.lz) |
| SerenityOS | PC (x86-64) | [December 2026](https://osarchive.dmtr.ru/os/serenityos/serenityos-x86_64-lemu.tar.lz) |
| SINIX-N | Siemens Nixdorf RM200 (MIPS) | [5.45](https://osarchive.dmtr.ru/os/sinix/virt/sinixn545-lemu.tar.lz) |
| SINIX-Z | PC (Pentium II) | [5.42](https://osarchive.dmtr.ru/os/sinix/virt/sinixz542-lemu.tar.lz) |
| Solaris | Sun SPARCstation 20 | [2.1](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sol21-ss20-lemu.tar.lz), [2.2](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sol22-ss20-lemu.tar.lz), [2.3](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sol23-ss20-lemu.tar.lz), [2.4](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sol24-ss20-lemu.tar.lz), [2.5](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sol25-ss20-lemu.tar.lz), [2.5.1](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sol251-ss20-lemu.tar.lz), [2.6](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sol26-ss20-lemu.tar.lz), [7](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sol7-ss20-lemu.tar.lz), [8](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sol8-ss20-lemu.tar.lz), [9](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sol9-ss20-lemu.tar.lz) |
| Solaris | Sun Ultra 5 (UltraSPARC-IIi) | [7](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc64/sol7-ultra-lemu.tar.lz), [8](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc64/sol8-ultra-lemu.tar.lz), [9](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc64/sol9-ultra-lemu.tar.lz), [10](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc64/sol10-ultra-lemu.tar.lz) |
| Solaris | Sun sun4v logical domain (UltraSPARC T2) | [11.4](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc64/sol11-ldom-lemu.tar.lz) |
| Solaris | PC (x86) | [2.4](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/x86/sol24-x86-lemu.tar.lz), [2.5.1](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/x86/sol251-x86-lemu.tar.lz), [2.6](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/x86/sol26-x86-lemu.tar.lz), [7](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/x86/sol7-x86-lemu.tar.lz), [8](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/x86/sol8-x86-lemu.tar.lz), [9](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/x86/sol9-x86-lemu.tar.lz), [10](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/x86/sol10-x86-lemu.tar.lz), [11.4](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/x86/sol11-x86-lemu.tar.lz) |
| Solaris | IBM 40P (PowerPC) | [2.5.1](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/powerpc/sol251powerpc-lemu.tar.lz) |
| SunOS | Sun386i (386) | [4.0.2](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sun386i/sunos402-sun386i-lemu.tar.lz) |
| SunOS | Sun SPARCserver 600MP | [4.1.2](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sunos412-lemu.tar.lz) |
| SunOS | Sun SPARCstation 10 | [4.1.3](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sunos413-lemu.tar.lz), [4.1.3_U1](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/sparc32/sunos413u1-lemu.tar.lz) |
| SunOS | Sun SPARCstation 5 | [4.1.4](https://osarchive.dmtr.ru/os/sunos/Virtual/qemu/SunOS414/sunos414-lemu.tar.lz) |
| Tru64 UNIX | AlphaServer ES40 (Alpha) | [5.1B](https://osarchive.dmtr.ru/os/decunix/Virtual/tru6451es40-lemu.tar.lz) |
| UniOS-U | OMRON LUNA-68K (68030) | [1.40](https://osarchive.dmtr.ru/os/unios/virt/luna68k-unios140-lemu.tar.lz) |
| UniPlus+ | Apple Lisa 2 (68000) | [1.4](https://osarchive.dmtr.ru/os/uniplus/virt/uniplus-1.4-lisa210-lemu.tar.lz) |
| UniStride | Stride 440 (68010) | [2.1](https://osarchive.dmtr.ru/os/unistride/unistride21-stride440-lemu.tar.lz) |
| UnixWare | PC (Pentium) | [1.0](https://osarchive.dmtr.ru/os/unixware/virt/unixware10x86-lemu.tar.lz) |
| Windows NT | MIPS Magnum (Jazz) | [3.1](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-mips/nt31mips-lemu.tar.lz), [3.51](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-mips/nt351-jazz-lemu.tar.lz), [4.0](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-mips/nt4-jazz-lemu.tar.lz) |
| Windows NT | Siemens Nixdorf RM200 and RM300 (MIPS) | [3.51](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-mips/nt351-rm200-lemu.tar.lz), [4.0](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-mips/nt4-rm200-lemu.tar.lz), [4.0, 2 CPUs](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-mips/nt4-rm200-smp-lemu.tar.lz), [4.0 Server, 4 CPUs](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-mips/nt4srv-rm300-smp4-lemu.tar.lz) |
| Windows NT | DEC Jensen (Alpha) | [3.1](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-axp/nt31axp-lemu.tar.lz), [3.51](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-axp/nt351axp-lemu.tar.lz), [4.0](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-axp/nt40axp-lemu.tar.lz) |
| Windows NT | IBM 40P (PowerPC) | [3.51](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-ppc/nt351powerpc-lemu.tar.lz), [4.0](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-ppc/nt40powerpc-lemu.tar.lz) |
| Windows NT | PC (x86) | [3.1](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-x86/nt31x86-lemu.tar.lz), [3.51](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-x86/nt351x86-lemu.tar.lz), [4.0](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-x86/nt40x86-lemu.tar.lz) |
| Windows Server | Itanium 2 virtual PC | [2003](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-ia64/w2k3ia64-lemu.tar.lz), [2008](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-ia64/w2k8ia64-lemu.tar.lz) |
| Windows XP | ARM64 virtual machine | [PiXP RC1](https://osarchive.dmtr.ru/os/winnt/VMs/qemu-arm/pixp-arm64-lemu.tar.lz) |
| XENIX | Apple Lisa 2 (68000) | [3.0](https://osarchive.dmtr.ru/os/xenix/apple-lisa/xenix-3.0-lisa210-lemu.tar.lz) |
| xv6 | RISC-V virtual machine | [RISC-V](https://osarchive.dmtr.ru/os/xv6/Virtual/xv6-riscv64-lemu.tar.lz) |
| xv6 | PC (x86-64) | [x86-64](https://osarchive.dmtr.ru/os/xv6/Virtual/xv6-x86_64-lemu.tar.lz) |
<!-- kits end -->

### No kit link yet

These systems run in LEMU too. The links show how to start them. If you have
a kit of one, add its link.

<!-- wanted: made by machines/kits.go -->
| System | Machine | How it starts |
|---|---|---|
| AmigaOS | AmigaOne (PowerPC G4) | [4.0](machines/amigaone/aos40/run.sh) |
| AmigaOS | ACube Sam440ep (PowerPC 440EP) | [4.1](machines/sam440ep/aos41/run.sh) |
| AmigaOS | Pegasos II (PowerPC G4) | [4.1 Final Edition Update 1](machines/pegasos2/aos41feu1/run.sh) |
| Arthur | Acorn Archimedes 420 (ARM2) | [1.20](machines/acorn/ar120a420/run.sh) |
| BeOS | BeBox (2 PowerPC 603e) | [1.1d7](machines/bebox/1.1d7/run.sh), [1.1d7.1](machines/bebox/1.1d7.1/run.sh), [DR8](machines/bebox/dr8/run.sh), [Preview Release](machines/bebox/pr/run.sh), [Preview Release 2](machines/bebox/pr2/run.sh), [R3](machines/bebox/r3/run.sh), [R4](machines/bebox/r4/run.sh), [R4.5](machines/bebox/r45/run.sh), [R5](machines/bebox/r5/run.sh) |
| HP-UX | HP C3700 (64-bit PA-RISC) | [11i v1](machines/hppa/hpux64/run.sh) |
| Lisa Office System | Apple Lisa (68000) | [1.0](machines/lisa/los10/run.sh), [1.2](machines/lisa/los12/run.sh) |
| Lisa Office System | Apple Lisa 2 (68000) | [2.0](machines/lisa/los20/run.sh), [3.0](machines/lisa/los30/run.sh), [3.1](machines/lisa/los31/run.sh) |
| Lisa Workshop | Apple Lisa 2 (68000) | [2.0 with BASIC-Plus](machines/lisa/basic20/run.sh), [2.0](machines/lisa/lpw20/run.sh), [3.0](machines/lisa/lpw30/run.sh) |
| MacWorks XL | Apple Macintosh XL (68000) | [3.0](machines/lisa/macxl/run.sh) |
| MorphOS | Pegasos II (PowerPC G4) | [3.21](machines/pegasos2/morphos/run.sh) |
| OS/2 | IBM 40P (PowerPC) | [PowerPC Beta 1](machines/40p/os2beta1/run.sh) |
| RISC OS | Acorn A3000 (ARM2) | [2.00](machines/acorn/ro200a3000/run.sh) |
| RISC OS | Acorn A5000 (ARM3) | [3.10](machines/acorn/ro310a5000/run.sh) |
| RISC OS | Acorn Risc PC (ARM) | [3.50](machines/acorn/ro350rpc600/run.sh), [3.60](machines/acorn/ro360rpc700/run.sh), [3.71](machines/acorn/ro371rpcsa/run.sh) |
| Solaris | Sun Ultra 2 (UltraSPARC) | [2.6](machines/ultra2/sol26/run.sh), [7](machines/ultra2/sol7/run.sh), [8](machines/ultra2/sol8/run.sh), [9](machines/ultra2/sol9/run.sh), [10](machines/ultra2/sol10/run.sh) |
<!-- wanted end -->

## Build

    ./configure --target-list=mips64el-softmmu,mips64-softmmu,alpha-softmmu,i386-softmmu,ppc-softmmu,ppc64-softmmu,hppa-softmmu,sparc-softmmu,m68k-softmmu,ia64-softmmu
    make

- You need the same tools as for QEMU, and Python 3.12 or newer.
- Leave out `--target-list` to build every target.

## Serial gateway

The serial gateway is a BBS inside LEMU, on a serial port of the guest.
The guest's terminal program gets a `lemu>` prompt. Type `help` there.

![The lemu> prompt and its help in a guest terminal program](docs/lemu/serial-gateway.png)

    -serial bbs:/host/folder

| Feature | How |
|---|---|
| Files to and from the host folder | ZMODEM `sz` `rz`, YMODEM `sb` `rb`, XMODEM `sx` `rx`, Kermit `kermit` |
| Log in to other computers | `telnet HOST [PORT]`, `ssh [USER@]HOST` |
| TCP/IP for the guest | SLIP or PPP, with NAT. Starts by itself, or with `slip`, `ppp`, `ATDT PPP`. PPP gives the address, SLIP takes any |
| Hayes modem commands | `ATDT HOST:PORT` dials telnet. `+++` stops a command, `ATO` goes back, `ATH` hangs up |
| Flow control | RTS/CTS (on by default), XON/XOFF, `flow` |
| Line speed | Any speed works. With `baud=on`, text comes at the speed the guest set |

More options need `-chardev bbs,id=b,dir=/host/folder,baud=on -serial chardev:b`.
All of them are under `-chardev bbs` in [qemu-options.hx](qemu-options.hx).

## Use it with an agent

1. Build LEMU, or take a kit made from November 2026 on. Every LEMU
   binary is also the MCP bridge when its first option is `-mcp-bridge`.
2. Add the bridge to your agent once. For Claude Code:
   `claude mcp add lemu -s user -- /path/to/qemu-system-ppc -mcp-bridge`
3. Start a VM from a shell, for example a kit's `./run.sh`.
4. Ask the agent to list the VMs and take a screenshot.

The MCP server works on macOS and Linux. All the details are in
[MCP.md](MCP.md).

## Farms and labs: many VMs at once

Agents run 10 or more VMs at once to build or test software on many systems:

1. Copy each kit or VM (while it is off) to its own folder: `cp -c -R` on macOS.
2. Start each one in the background with its own name:
   `./run.sh -name nt40axp -display none -audio none < /dev/null > nt40axp.log 2>&1 &`
3. `vm-wait` for its rsh or ssh port (see its `run.sh`), then run commands with
   [rsh-mcp](https://github.com/tenox7/rsh-mcp) or [ssh-mcp](https://github.com/tenox7/ssh-mcp)
   on 127.0.0.1. Stop it with `vm-power` `quit`.

## Rules

- LEMU code does not go back to QEMU.
- Please don't send LEMU patches or LEMU bug reports to the QEMU project.

## License

GPL version 2, like QEMU. See [COPYING](COPYING).
QEMU's own README is [README.rst](README.rst).
