#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-i386 ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-i386 ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-i386 ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-i386 ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
# irq-pulse: COM1 and COM2 are the first INS8250, as in the IBM PC. Without
# it a fast line (a paste) stops the port.
# COM1 and COM2 are two more logins: telnet 127.0.0.1 10123 and 10124.
exec "$q" \
 -name "Co-Idris 2.37 8086 PC" \
 -m 16 \
 -rtc base=localtime \
 -drive file=coidris.qcow2,format=qcow2,index=0,media=disk \
 -boot order=c,menu=off \
 -global isa-serial.irq-pulse=on \
 -serial telnet:127.0.0.1:10123,server=on,wait=off \
 -serial telnet:127.0.0.1:10124,server=on,wait=off \
 -nic none \
 -monitor stdio \
 "$@"
