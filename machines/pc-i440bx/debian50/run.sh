#!/bin/sh
# Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Debian GNU/Linux 5.0.10 (kernel 2.6.26, Mesa's radeon DRI) on the 440BX
# machine, with a Radeon 9250 (MODEL=rv280) in the AGP slot.
cd "$(dirname "$0")" || exit 1
Q=${Q:-qemu-system-i386}
MODEL=${MODEL:-rv280}
exec "$Q" -name "Debian GNU/Linux 5.0.10 x86 PC-I440BX $MODEL" \
 -M pc-i440bx -m 512M \
 -nic user,model=e1000 \
 -vga none -device radeon,model=$MODEL,agp=on,vgamem_mb=64,bus=agp.0 \
 -drive file=ide0.qcow2,if=ide,index=0,format=qcow2 \
 -drive if=ide,index=2,media=cdrom,id=cd0 -monitor none "$@"
