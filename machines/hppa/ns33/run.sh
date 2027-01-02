#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# NeXTSTEP 3.3 for HP PA-RISC on an HP 9000/715 (PA-7100LC): one CPU, 128 MB RAM, Artist
# graphics in 24 bit colour, a SCSI disk and a CD drive, LASI LAN.
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-hppa ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-hppa ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-hppa ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-hppa ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
# The firmware is LEMU's SeaBIOS-hppa (bin/share/qemu/hppa-firmware.img).
#   CD=/full/path/file.iso ./run.sh       a CD in the drive
#   SHARE=/full/path/folder ./run.sh      a host folder, mounted on /Net/nfs
#   BOOT=d CD=/full/path/file.iso ./run.sh   start from the CD, to install
# filter-next answers the bootparam, NetInfo and time requests at boot, which otherwise
# waits a long time for them.
# The terminal holds the QEMU monitor.
exec "$q" \
	-name "NeXTSTEP 3.3 PA-RISC 715" \
	-machine 715 -m 128 \
	-boot "${BOOT:-c}" -boot menu=off \
	-drive if=scsi,bus=0,index=6,file=ns33.qcow2,format=qcow2 \
	-drive if=scsi,bus=0,index=2,id=cd0,media=cdrom,readonly=on${CD:+,format=raw,file="$CD"} \
	-netdev user,id=n0,hostfwd=tcp:127.0.0.1:33715-:23 \
	-net nic,model=lasi_82596,netdev=n0 \
	-object filter-next,id=next0,netdev=n0,system-type="HP 9000/715"${SHARE:+,share="$SHARE"} \
	-monitor stdio \
	"$@"
