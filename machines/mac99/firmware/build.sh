#!/bin/sh
# Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds pc-bios/openbios-ppc-mac99, the default firmware of mac99 with a
# G4 CPU: the OpenBIOS of roms/openbios with
# - openbios-radeon.patch, which runs the Open Firmware FCode of the ROM of
#   an ATI Rage 128 or Radeon as a Mac does (or makes Apple's nodes for it
#   when the ROM has none), and
# - openbios-agp.patch, which puts mac99's AGP bus and the card in its slot
#   in the device tree under /pci@f0000000,
# built with the compiler of the Dockerfile here.
set -e
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../.." && pwd)
base=e5ac46d    # the commit of roms/openbios the patch applies to

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
git -C "$top/roms/openbios" archive "$base" | tar -x -C "$work"
patch -d "$work" -p1 -s < "$here/openbios-radeon.patch"
patch -d "$work" -p1 -s < "$here/openbios-agp.patch"
docker build -q -t lemu-openbios-ppc "$here" >/dev/null
docker run --rm -u "$(id -u):$(id -g)" -v "$work:/src" -w /src \
    lemu-openbios-ppc sh -c 'config/scripts/switch-arch ppc >/dev/null &&
                              make -s'
cp "$work/obj-ppc/openbios-qemu.elf" "$top/pc-bios/openbios-ppc-mac99"
echo "Built $top/pc-bios/openbios-ppc-mac99"
