Debian GNU/Linux 5.0.10 (lenny, kernel 2.6.26, Mesa DRI) on QEMU's 440BX AGPset PC (pc-i440bx: Pentium III, 512 MB, Radeon 9250 in the AGP slot, IDE disk, Intel e1000 network)

Run ./run.sh with the disk ide0.qcow2 in this folder. Q= picks the QEMU binary (qemu-system-i386 by default), MODEL= the radeon model (rv280 by default).
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
Graphics: QEMU's radeon device as a Radeon 9250 (model=rv280, 64 MB) in the AGP slot, with agp=on:
  -vga none -device radeon,model=rv280,agp=on,vgamem_mb=64,bus=agp.0
The kernel's agpgart finds the 440BX and the card runs at AGP 2x. Mesa's r200 DRI driver draws 3D with TCL: glxinfo says "Mesa DRI R200 20060602 AGP 2x x86/MMX/SSE TCL" and direct rendering. glxgears draws right, and Rune runs.
CD-ROM: in the QEMU monitor, change cd0 file.iso (run.sh gives -monitor none; add -monitor stdio to have one).
Network is QEMU user mode NAT on an Intel e1000.

QEMU source: https://github.com/tenox7/lemu branch master (GPLv2). Notes on this machine: machines/pc-i440bx/README.md and docs/system/i386/pc-i440bx.rst there.
Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
