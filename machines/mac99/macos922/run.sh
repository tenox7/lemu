#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Mac OS 9.2.2 on a Power Mac G4 (AGP Graphics) (mac99): G4, 512 MB RAM,
# an ATI Rage 128 Pro in the AGP slot, Sun GEM Ethernet.
#
# The card runs the Open Firmware FCode of the ROM of ATI's Mac card
# (ati-mac-rage128p.rom, in this folder: -L . makes QEMU look here), as on a
# Mac; the firmware is openbios-ppc-mac99.
# MODEL= picks another card: rv100 (Radeon 7000), rv280 (Radeon 9200).
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-ppc ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-ppc ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-ppc ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-ppc ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
model=${MODEL:-rage128}
case $model in
rage128) card="-vga ati" ;;
*) card="-vga none -device radeon,model=$model,vgamem_mb=64" ;;
esac
# SDL on macOS drops the click that focuses a window
export SDL_MOUSE_FOCUS_CLICKTHROUGH=1
# The terminal holds the QEMU monitor.
exec "$q" \
 -name "Mac OS 9.2.2 G4 MAC99 $model" \
 -M mac99 -m 512M \
 -L . \
 -g 1024x768x32 \
 $card \
 -netdev user,id=n0 -device sungem,netdev=n0 \
 -drive file=macos_922.qcow2,if=ide,index=0,format=qcow2 \
 -monitor stdio \
 "$@"
