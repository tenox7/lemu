#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Whitesmiths Idris 3.11 on a PD68 Monoboard (pd68): 68000, VMEbus, 3.5 MB RAM.
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-m68k ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-m68k ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-m68k ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-m68k ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
# MONITOR=1 ./run.sh starts the EPROM monitor in place of Idris.
kernel="-kernel idrisk1a"
[ -z "$MONITOR" ] || kernel=
# The console is this terminal; Ctrl-A C switches to the QEMU monitor.
# Start: date 9901011200, then Ctrl-D. Log in as root, no password.
# Stop: sync, sync, then Ctrl-A X. Second login: telnet 127.0.0.1 10126
exec "$q" \
	-name "Idris 3.11 68000 PD68" \
	-M pd68 -bios pd68.rom $kernel \
	-drive if=ide,file=idris311.qcow2,format=qcow2 \
	-display none -serial mon:stdio \
	-serial telnet:127.0.0.1:10126,server=on,wait=off \
	"$@"
