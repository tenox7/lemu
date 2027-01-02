NeXTSTEP 3.3 for HP PA-RISC on an HP 9000/715 (one PA-7100LC CPU, 128 MB, Artist graphics 1280x1024 in 24 bit colour, SCSI disk, LASI LAN)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
The firmware is LEMU's SeaBIOS-hppa, which starts the disk by itself.
It logs in by itself as me, a user with no password; su in a Terminal window (/NextApps) makes you root, no password. telnet localhost 33715: log in as me. It refuses root over telnet.
Installed: NeXTSTEP 3.3 RISC with User Patch 3, and NeXTSTEP Developer 3.3 (cc, Project Builder, Interface Builder).
The Command key is Alt. The disk is set up for the Internet (router 10.0.2.2, name server 10.0.2.3). SHARE=/full/path/folder ./run.sh gives the guest a host folder on /Net/nfs (Windows: set SHARE=C:\path\folder, then run.cmd).
Click in the QEMU window to grab the mouse; Ctrl-Alt-G (Ctrl-Option-G on a Mac) lets it go.
Network is QEMU user mode NAT: the guest gets 10.0.2.15, and QEMU answers its bootparam, NetInfo and time requests, so the network step of the boot takes about 20 seconds and not minutes.
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
The terminal holds the QEMU monitor. quit there stops QEMU at once.

To install it yourself, you need the NeXTSTEP 3.3 RISC CD as an image.
1. Make an empty disk: qemu-img create -f qcow2 ns33.qcow2 2G. NeXTSTEP 3.3 makes partitions of at most 2 GB.
2. BOOT=d CD=/full/path/cd.iso ./run.sh (Windows: set BOOT=d, set ISO=C:\path\cd.iso, then run.cmd)
3. When the installer restarts the machine, type quit at the (qemu) prompt, then CD=/full/path/cd.iso ./run.sh.
Shut down: Log Out in the Workspace menu, then Power; type quit at the (qemu) prompt when the screen says it is safe to turn off the computer.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-hppa" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-hppa --version names the commit.
