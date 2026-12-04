Debian GNU/Linux 3.0r6 (woody, kernel 2.4.18-686, XFree86 4.1) on QEMU's 440BX AGPset PC (pc-i440bx: Pentium III, 256 MB, Radeon 8500 in the AGP slot, IDE disk, Tulip network)

Run ./run.sh with the disk hda.qcow2 in this folder. Q= picks the QEMU binary (qemu-system-i386 by default), MODEL= the radeon model (r200 by default).
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
Graphics: QEMU's radeon device as a Radeon 8500 (model=r200, 64 MB) in the AGP slot, with agp=on:
  -vga none -device radeon,model=r200,agp=on,vgamem_mb=64,bus=agp.0
Two X drivers work:
- XFree86 4.1's own radeon driver, for 2D and DRI.
- ATI's fglrx 3.2.8, for 2D and 3D on an R200 (model=r200 and the other R200 models): glxgears, fgl_glxgears and Quake III Arena run. fglrx finds the 440BX with its own agpgart and X logs "Direct rendering enabled".
fglrx needs AGP, so it needs this machine. On a PCI-only machine, such as -M pc, it says "PCI cards not yet supported".
Moving the X configuration from PCI to AGP: keep the old file as /root/XF86Config-4.pci, then run awk '!/ForcePCIMode/' /root/XF86Config-4.pci > /etc/X11/XF86Config-4 (woody's sed has no -i).
XFree86 4.1's glxgears and fgl_glxgears need a window manager: they set their projection only when a ConfigureNotify event comes, which a window manager sends. The GDM greeter has none, so log in first, or start twm and click to place the window. Without it glxgears draws its gears far too big and fgl_glxgears a black window, as on a real card.
fgl_glxgears' cube shows a few short dark dashes: fglrx clears its pbuffer partly through the depth unit, which radeon does not fill as the card does.
Myth II runs.
Network is QEMU user mode NAT on a Tulip card.

QEMU source: https://github.com/tenox7/lemu branch master (GPLv2). Notes on this machine: machines/pc-i440bx/README.md and docs/system/i386/pc-i440bx.rst there.
Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
