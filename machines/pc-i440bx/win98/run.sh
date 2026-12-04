#!/bin/sh
# Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Windows 98 SE on the 440BX machine, with a Radeon VE (MODEL=rv100) in the
# AGP slot. Windows 98 has the 440BX AGP driver (VGARTD) built in.
cd "$(dirname "$0")" || exit 1
Q=${Q:-qemu-system-i386}
MODEL=${MODEL:-rv100}
exec "$Q" -name "Windows 98 SE x86 PC-I440BX $MODEL" \
 -M pc-i440bx -m 128M -nic none \
 -vga none -device radeon,model=$MODEL,agp=on,vgamem_mb=32,bus=agp.0 \
 -device sb16 -hda work.qcow2 -cdrom "${CD:-}" -monitor none "$@"
