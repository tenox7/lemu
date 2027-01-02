#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Whitesmiths Idris/S68K 2.1 (January 1983) on an Omnibyte OB68K1A (ob68k1a):
# 68000, Multibus, 512 KB RAM.
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-m68k ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-m68k ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-m68k ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-m68k ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
# Idris knows only 1970 to 1999: take an older year with the same calendar
y=$(date +%Y)
while [ "$y" -gt 1999 ]; do y=$((y - 28)); done
# The console is this terminal; Ctrl-A C switches to the QEMU monitor.
# Start: type 0, then idris, then Ctrl-D. Log in as root, no password.
# Stop: sync, sync, then Ctrl-A X. Second login: telnet 127.0.0.1 10125
exec "$q" \
	-name "Idris 2.1 68000 OB68K1A" \
	-M ob68k1a -m 512K -bios ob68k1a-cboot.rom \
	-drive if=ide,file=idris21.qcow2,format=qcow2 \
	-drive if=floppy,file=floppies/disk0.img,format=raw,readonly=on \
	-rtc base="$y-$(date +%m-%dT%H:%M:%S)" \
	-display none -serial mon:stdio \
	-serial telnet:127.0.0.1:10125,server=on,wait=off \
	"$@"
