#!/bin/sh
# Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Debian GNU/Linux 3.0r6 (kernel 2.4.18-686, ATI's fglrx 3.2.8) on the
# 440BX machine, with a Radeon 8500 (MODEL=r200) in the AGP slot.
cd "$(dirname "$0")" || exit 1
Q=${Q:-qemu-system-i386}
MODEL=${MODEL:-r200}
exec "$Q" -name "Debian GNU/Linux 3.0r6 x86 PC-I440BX $MODEL" \
 -M pc-i440bx -m 256M \
 -netdev user,id=n0 -device tulip,netdev=n0 \
 -vga none -device radeon,model=$MODEL,agp=on,vgamem_mb=64,bus=agp.0 \
 -hda hda.qcow2 -monitor none "$@"
