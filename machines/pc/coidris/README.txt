Whitesmiths Co-Idris 2.37 (August 1985), a UNIX work-alike for the 8086 that runs as a program of MS-DOS, on QEMU's PC (16 MB, 100 MB hard disk, 2 serial ports)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
MS-DOS 6.22 starts Co-Idris by itself, in a few seconds. At login: type root (or pat, the sample user). There is no password.
Shut down: type sync, then quit. You are back in DOS: close the window, or type IDR to start Co-Idris again.

To see:
Look around: ls /bin /usr/bin /etc/bin. cmds lists the commands. Most work as in the UNIX of the early 1980s. e is the line editor, mince a screen editor.
Compile: c -o hello hello.c (C), pc -o prog prog.p (Pascal). cdos86 -o hello.exe hello.c makes a DOS program; ccpm86 and ccpm80 are for CP/M.
DOS from inside Idris: dir, copy, type and the other DOS names in /usr/bin run the real DOS command. Its text goes to the PC screen, also when you are on COM1 or COM2. Copy files: import c:x.txt > x (from DOS), export c:x.txt < x (to DOS).
More users: telnet 127.0.0.1 10123 (COM1) and telnet 127.0.0.1 10124 (COM2) are two more logins at the same time. The ports listen on this computer only.
Its disk is one DOS file, C:\IDRIS.0, 30 MB.
Co-Idris has no network. The clock is the host's local time; it shows 2027 fine.
Not tested: the compilers for CP/M.

Extra QEMU options are passed through. The terminal you start it from is the QEMU monitor: quit ends QEMU.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-i386" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-i386 --version names the commit. LEMU added isa-serial.irq-pulse, the interrupt of the IBM PC's first serial chip: without it the serial logins stop after a fast paste.
