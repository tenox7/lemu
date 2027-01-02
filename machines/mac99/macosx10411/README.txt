Mac OS X 10.4.11 on QEMU's Power Mac G4 (AGP Graphics) (mac99: G4, 1 GB, ATI Radeon 9200 in the AGP slot, IDE disk, Sun GEM Ethernet)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
The firmware is LEMU's OpenBIOS for mac99 (openbios-ppc-mac99), which runs the Open Firmware FCode of the card's Mac ROM (ati-mac-rv280.rom) as a Mac does and then boots Mac OS X 10.4.11 with BootX. The first boot can sit at the gray screen and the happy Mac for minutes.
Graphics card: QEMU's radeon device as a Radeon 9200 (model=rv280). Drivers: ATIRadeon8500.kext 1.4.18 (Quartz Extreme) and the ndrv of the card's ROM.
Other cards: MODEL=... ./run.sh (on Windows: set MODEL=..., then run.cmd): r200 (Radeon 8500), rv250d (Radeon 9000 Pro), rv200 (Radeon 7500).
Mac OS X should also be compatible with the ATI Rage 128 Pro, the G4's own card (MODEL=rage128 ./run.sh; on Windows set MODEL=rage128), whose driver it has, but that card is untested with this kit: it is left to your discretion.
Click in the QEMU window to grab the mouse; Ctrl-Alt-G (Ctrl-Option-G on a Mac) lets it go.
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
The terminal holds the QEMU monitor. quit there stops QEMU at once.
Network is QEMU user mode NAT on the Sun GEM Ethernet: Mac OS X takes its address (10.0.2.15) by DHCP.
The desktop comes up at 1280x1024, which the card's monitor asks for. For another size change xres, yres and -g in run.sh or run.cmd.
Mac OS X logs in by itself as "user", an administrator. The password is: password
Sleep is off in Energy Saver. Do not choose Sleep in the Apple menu: this machine does not wake up again.
The Screen Saver page of System Preferences can quit the first time you open it after a boot: click Reopen. The screen saver itself works.
Shut down from the Apple menu before closing QEMU.
Mac OS X 10.4.11 is not free software: see apple.com for its license.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-ppc" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-ppc --version names the commit.
