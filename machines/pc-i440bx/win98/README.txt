Windows 98 SE on QEMU's 440BX AGPset PC (pc-i440bx: Pentium III, 128 MB, Radeon VE in the AGP slot, IDE disk, Sound Blaster 16)

Run ./run.sh with the disk work.qcow2 in this folder. Q= picks the QEMU binary (qemu-system-i386 by default), MODEL= the radeon model (rv100 by default), CD= an ISO for the CD-ROM drive, e.g. CD=game.iso ./run.sh.
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
Graphics: QEMU's radeon device as a Radeon VE (model=rv100, 32 MB), with ATI's own Windows 98 driver from ATI CD 107. In the AGP slot it gets agp=on: Windows 98's 440BX GART driver (VGARTD) sets up the aperture, and the ATI driver puts its AGP window there.
The same disk runs on the i440FX PC too, with the card on the PCI bus:
  qemu-system-i386 -M pc -m 128M -nic none -vga none -device radeon,model=rv100,vgamem_mb=32 -device sb16 -hda work.qcow2 -cdrom game.iso
On the 440BX the card line is -vga none -device radeon,model=rv100,agp=on,vgamem_mb=32,bus=agp.0, as run.sh gives.
Games that run without corruption: Quake II (OpenGL), Half-Life, Unreal Tournament (Direct3D), MDK2 (OpenGL) and Deus Ex (Direct3D). Expect about 1 to 4 frames a second under TCG.
Half-Life crashes when it quits and when it plays CD audio. This is a bug of ATI's driver: SeaBIOS fills the interrupt vectors that nothing uses, and the driver trips on that. A Half-Life ISO without audio tracks works.
Restart: Windows 98 with this driver stops at "Windows protection error" after ATI2VXAG.VXD loads when it starts again without a power cycle (a restart, or a reset of the VM). Quit QEMU and start it again instead.
Windows 98 is not free software; neither is ATI's driver.

QEMU source: https://github.com/tenox7/lemu branch master (GPLv2). Notes on this machine: machines/pc-i440bx/README.md and docs/system/i386/pc-i440bx.rst there.
Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
