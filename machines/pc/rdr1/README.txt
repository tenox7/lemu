Apple's Rhapsody Developer Release 1 for Intel on a PC (Pentium II, 128 MB, Diamond Stealth 64 graphics 1280x1024 in 16 bit colour, IDE disk, Intel PRO/100B network, Sound Blaster 16)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
The options that Rhapsody needs are in run.sh: without mouse-throttle and cascade-drop the mouse jumps and clicks by itself and the keyboard and mouse stop, and without chip-model=on the network card receives nothing. machines/pc/OPENSTEP.md in the QEMU source has the reasons.
It logs in by itself as me, a user with no password. telnet localhost 51486: log in as me or as root (no password).
Installed: Rhapsody 5.0 from September 1997 with all packages of its CD: demonstrations, developer tools, Enterprise Objects 2, Samba and the documentation. Terminal is in /NextApps, the demos are in /NextDeveloper/Demos.
The disk is set up for the Internet (router 10.0.2.2, name server 10.0.2.3). SHARE=/full/path/folder ./run.sh gives the guest a host folder on /Net/nfs (Windows: set SHARE=C:\path\folder, then run.cmd).
The Command key is Alt. 128 MB is what we test it with.
Click in the QEMU window to grab the mouse; Ctrl-Alt-G (Ctrl-Option-G on a Mac) lets it go.
Network is QEMU user mode NAT: the guest gets 10.0.2.15, and QEMU answers its bootparam, NetInfo and time requests, so the network step of the boot takes about 20 seconds and not minutes.
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
The terminal holds the QEMU monitor. quit there stops QEMU at once.

To install it yourself, you need the Developer Release 1 CD and its installation and driver floppies as images.
1. Make an empty disk: qemu-img create -f qcow2 rdr1.qcow2 2G
2. CD=/full/path/cd.iso FLOPPY=/full/path/install.img ./run.sh (Windows: set ISO=C:\path\cd.iso, set FLOPPY=C:\path\install.img, then run.cmd)
3. When it asks for the driver disk, type change fd0 /full/path/driver.img at the (qemu) prompt, then press Return in the window. Choose 5, Primary/Secondary(Dual) EIDE and ATAPI, for the CD and again for the hard disk. The CD drive is on the second IDE channel, because with the CD on the disk's channel the installer hangs after it copied its files.
4. When it asks for a restart, type eject fd0 at the (qemu) prompt first.
5. In Configure, choose the DiamondStealth 64 VRAM (S3 968) PCI display at 1280x1024, 72 Hz, RGB:555/16, the Intel EtherExpress PRO/100B PCI, and the Sound Blaster 16 (8 and 16 bit DMA) at port 0x220, IRQ 5, DMA 1 and 5.
6. For the big screen, the I/O Ports of the DiamondStealthDisplayDriver need 0x1ce-0x1d0 too: as root, change "I/O Ports" = "0x3b0-0x3df" to "0x3b0-0x3df 0x1ce-0x1d0" in /private/Drivers/i386/DiamondStealthDisplayDriver.config/Instance0.table and restart. Until then the screen stays 640x480 in greys: the driver runs the card's video BIOS in an emulator, which allows only the ports in this list.
Shut down: choose Power Off or Log Out in the Workspace, or type halt as root in a telnet session; type quit at the (qemu) prompt when the disk is quiet.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-i386" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-i386 --version names the commit.
