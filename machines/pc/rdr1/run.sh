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
# Apple's Rhapsody Developer Release 1 for Intel on a PC: Pentium II, 128 MB, a Diamond
# Stealth 64 VRAM (S3 Vision964, 1280x1024 in 16 bit colour), an IDE disk and CD drive,
# an Intel PRO/100B and a Sound Blaster 16.
# 128 MB: with 256 MB this system starts, but its screen stays black.
# The CD drive is on the second IDE channel: with the disk and the CD on one channel the
# installer of this release hangs at its end.
# chip-model=on: its network driver uses the card's flexible receive buffers; without it
# the guest sends but receives nothing.
# The mouse and the keyboard need two switches, which are off by default because
# no other guest wants them (machines/pc/OPENSTEP.md in the QEMU source):
#   mouse-throttle: the mouse's bytes come 1 ms apart, as from a real mouse.
#   cascade-drop: a withdrawn interrupt cannot block the mouse and keyboard.
# usb=off: they are PS/2 devices, and this system has no USB.
#   CD=/full/path/file.iso ./run.sh       a CD in the drive
#   FLOPPY=/full/path/file.img ./run.sh   a floppy in the drive; it starts from it
#   SHARE=/full/path/folder ./run.sh      a host folder, mounted on /Net/nfs
# filter-next answers the bootparam, NetInfo and time requests at boot, which
# otherwise waits a long time for them.
# The terminal holds the QEMU monitor.
exec "$q" \
 -name "Rhapsody DR1 Pentium II PC" \
 -M pc,usb=off -cpu pentium2 -m 128 \
 -global i8042.mouse-throttle=on -global isa-i8259.cascade-drop=on \
 -vga s3vision \
 -boot order=ac,menu=off \
 -drive file=rdr1.qcow2,if=ide,index=0,media=disk,format=qcow2 \
 -drive if=ide,index=2,id=cd0,media=cdrom,readonly=on${CD:+,format=raw,file="$CD"} \
 -drive if=floppy,index=0,id=fd0${FLOPPY:+,format=raw,file="$FLOPPY"} \
 -device i82557b,netdev=n0,chip-model=on \
 -device sb16 \
 -netdev user,id=n0,hostfwd=tcp:127.0.0.1:51486-:23 \
 -object filter-next,id=next0,netdev=n0${SHARE:+,share="$SHARE"} \
 -monitor stdio \
 "$@"
