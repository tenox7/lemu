RISC iX 1.21 on an Acorn A540 (ARM3, 8 MB, VIDC1a video and sound, AKA31 SCSI card with a 270 MB disc, AKA25 Ethernet card)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
The A540 starts RISC OS 3.10 from its ROM (riscos310.rom), which runs the boot file on the SCSI disc (hd.qcow2); that loads RISCiXFS from $.!RISCiX and boots the RISC iX kernel. RISC iX is up at its X login screen in under a minute. Hold Shift while it starts to stay in RISC OS instead.
Log in as root, password "password" (on the console; root is not allowed over telnet), or as guest, password "guest" (also over telnet).
Screen: ./run.sh starts with the high resolution monitor, 1152x896 in black and white. ./run.sh colour (run.cmd colour) starts with a 640x480 colour monitor.
X11 starts by itself: log in on its screen, then choose a Motif or MIT session. Logging out of the session returns to the X login. In the Motif session, Clients and then XTerm 1 in the Xsm windows opens a shell. For the text login instead, run as root: echo AUTHOR /etc/rc.X > /etc/xdm/Xconfig and restart; x at its login: prompt then starts X. rm /etc/xdm/Xconfig brings the X login back.
Network: QEMU's user network. The A540 is 10.0.2.15 (interface et0), the gateway 10.0.2.2, the name server 10.0.2.3. telnet and ftp go out to the Internet; they take an address, or a name from /etc/hosts. Telnet to it from this machine with: telnet 127.0.0.1 2323
Shut down as root (in an XTerm) with /usr/sbin/shutdown -h now: RISC iX goes back to RISC OS, which boots it again; close the window when the disc activity has stopped (after "syncing disks... done").
The SCSI card's ROM is aka31.rom (SCSIFS); cmos.bin keeps the settings (*Configure): monitor type 2 (high resolution mono), mode 23, and cmos-colour.bin the same with monitor type 1 (multisync), mode 27. Both have SCSIFS drive 4 as the boot drive, and RISCiXFS's Device sd0, Unit 0, Partition 0 (the root file system).
The ARM3 runs at a fixed pace (-icount): RISC OS times the processor when it starts and would otherwise see a nonsense speed.
