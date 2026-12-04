#!/bin/sh
# Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds pc-bios/bios-i440bx.bin: the SeaBIOS of roms/seabios with
# seabios-i440bx.patch, which knows the 82443BX host bridge of the
# pc-i440bx machine, in the configuration of bios-256k.bin. Needs a host
# gcc that makes x86 code, python3 and make.
set -e
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../.." && pwd)
base=b52ca86e   # the commit of roms/seabios the patch applies to

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
git -C "$top/roms/seabios" archive "$base" | tar -x -C "$work"
patch -d "$work" -p1 -s < "$here/seabios-i440bx.patch"
# the version a release tarball has, so the build does not stamp the host
echo "rel-1.17.0" > "$work/.version"
cp "$top/roms/config.seabios-256k" "$work/.config"
make -C "$work" -s EXTRAVERSION=-lemu-i440bx oldnoconfig
make -C "$work" -s EXTRAVERSION=-lemu-i440bx
cp "$work/out/bios.bin" "$top/pc-bios/bios-i440bx.bin"
echo "Built $top/pc-bios/bios-i440bx.bin"
