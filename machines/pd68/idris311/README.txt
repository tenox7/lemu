Whitesmiths Idris 3.11 (1987), a UNIX work-alike, on QEMU's PD68 Monoboard, a Norwegian VMEbus computer board (68000, 3.5 MB RAM, 21 MB hard disk, floppy, 2 serial ports)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+) or run.cmd (Windows 10+ x64 or arm64).
The console is your terminal, a VT100. Start Idris:
1. At root> set the clock: date 9901011200 (year, month, day, hour, minute; years 70 to 99).
2. Press Ctrl-D: this starts multi-user mode.
3. At login: type root. There is no password.
Shut down: type sync two times, then press Ctrl-A X.
The BUSERR lines at the start are normal: the kernel looks for hardware that is not there.

To see:
Compile: c hello.c makes the program xeq. It is an ANSI C compiler. pc prog.p compiles Pascal, also to xeq.
Type cd on a line of its own: after cd x; the shell loses the next command.
Edit: emacs hello.c (MicroEMACS; Ctrl-X Ctrl-S saves, Ctrl-X Ctrl-C ends). Its source is in /usr/src/uemacs.
Kernel: the sources of the drivers are in /stage/mres311b. Make there links a new kernel, Make cn.c first compiles one file. Kermit is in /stage/kermit.
A second user: telnet 127.0.0.1 10126. The port listens on this computer only.
The EPROM monitor SNACKSbug 2.1: MONITOR=1 ./run.sh (Windows: set MONITOR=1, then run.cmd). HE lists its commands.
/usr/u is an empty file system of 10 MB for your files.
The disk is a copy of a real computer's disk, which its owner published in the VCFed forum. Changed for this kit: the users' accounts, home folders, mail and login log are removed, the kernel and emacs sources are moved out of the home folders, the terminal type is vt100 (was vt100f, 72 lines), and the unused parts of the disk are erased.
Idris 3.11 has no network here.

Extra QEMU options are passed through. Ctrl-A C is the QEMU monitor, Ctrl-A X ends QEMU.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-m68k" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code use the serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-m68k --version names the commit. The machine pd68 is LEMU's.
