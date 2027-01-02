Whitesmiths Idris/S68K 2.1 (January 1983), an early UNIX work-alike, on QEMU's Omnibyte OB68K1A, a Multibus computer board of 1982 (68000, 512 KB RAM, 35 MB hard disk, 8-inch floppy, 2 serial ports)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+) or run.cmd (Windows 10+ x64 or arm64).
The console is your terminal. Start Idris:
1. At "boot: select disk unit (0-3)" type 0 and Return.
2. At > type idris and Return.
3. At # press Ctrl-D: this starts multi-user mode.
4. At login: type root. There is no password.
Shut down: type sync two times, then press Ctrl-A X.

To see:
Compile: c hello.c makes the program xeq. The assembler, the linker and the libraries are on the disk too.
Kernel: the source of its drivers is in /stage/ob/res.
A second user: telnet 127.0.0.1 10125. The port listens on this computer only.
Empty file systems: /dev/hd01, /dev/hd02 and /dev/hd03, 8.9 MB each. mount /dev/hd01 /usr uses one.
Installed from the five original floppies, which are in floppies/. disk0.img is in the drive (/dev/fd0). To install Idris yourself on an empty disk, see machines/ob68k1a/README.md in the QEMU source.
Changed after the install: the second login (/adm/init).
The year is 28 years back (1999 for 2027): Idris knows only 1970 to 1999. The days of the week are right.
Idris 2.1 has no network.

Extra QEMU options are passed through. Ctrl-A C is the QEMU monitor, Ctrl-A X ends QEMU.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-m68k" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code use the serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-m68k --version names the commit. The machine ob68k1a is LEMU's.
