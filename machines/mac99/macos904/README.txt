Mac OS 9.0.4 on QEMU's Power Mac G4 (AGP Graphics) (mac99: G4, 512 MB, ATI Rage 128 Pro in the AGP slot, IDE disk, Sun GEM Ethernet)

Run ./run.sh (macOS 26+ arm64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64).
The firmware is LEMU's OpenBIOS for mac99 (openbios-ppc-mac99), which runs the Open Firmware FCode of the card's Mac ROM (ati-mac-rage128p.rom) as a Mac does and then boots Mac OS 9.0.4 from the disk. The first boot can sit at the Mac OS 9 startup screen for minutes.
Graphics card: QEMU's ati-vga device, mac99's own card. Drivers: ATI's extensions of Mac OS 9.0.4 (ATI Graphics Accelerator, ATI Rage 128 3D Accelerator), with the ndrv of the card's ROM.
Other cards: MODEL=... ./run.sh (on Windows: set MODEL=..., then run.cmd): rv100 (Radeon 7000), rv280 (Radeon 9200).
Mac OS 9.0.4's ATI extensions predate the Radeon: on a Radeon (MODEL=) it draws without ATI's acceleration.
Click in the QEMU window to grab the mouse; Ctrl-Alt-G (Ctrl-Option-G on a Mac) lets it go.
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
The terminal holds the QEMU monitor. quit there stops QEMU at once.
Network is QEMU user mode NAT on the Sun GEM Ethernet.
Shut down from the Special menu before closing QEMU, or Mac OS 9 checks the disk at the next start.
Mac OS 9.0.4 is not free software: see apple.com for its license.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-ppc" -mcp-bridge (on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-ppc --version names the commit.
Copyright (c) 2026 Natalia Portillo <claunia@claunia.com> for this kit.
