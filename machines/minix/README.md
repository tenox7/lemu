# MINIX on PCs

Kits of the PC versions of MINIX, 1.1 (1987) to 3.4.0 (2017), and of Minix-386vm and Minix-vmd.
`mkkit.py` has one table with the options, the README text and the notes of
each version. It writes run.sh, run.cmd and README.txt:

    python3 mkkit.py -list             # the versions
    python3 mkkit.py 204 DIR           # the files of one kit
    sh release/pack.sh 204 VMDIR STAGE/i386 OUT/minix204x86-lemu.tar.lz

MacMinix 1.5 is in [../q800](../q800).

## Machines

| MINIX | Machine | Why |
|---|---|---|
| 1.1, 1.2, 1.3 | IBM PC XT ([../xt](../xt)): boot floppy in A, root floppy in B, `/usr` on a 10 MB Xebec disk | The kernels have an XT disk driver. The model byte at FFFFE must be FE: on an AT they use the AT disk interrupt (`xt-model.bin`, `-device loader`). `isa-fdc.no-wrap-seek=on`, or each track ends with "Unrecoverable disk error". `isa-serial.thre-kick=off`, or the kernel hangs at the start. |
| 1.5 | 486 AT (`-M isapc`), two hard disks, boot floppy | It has no boot loader for a hard disk. `at_winchester` waits for ever for a drive 1 that is not there, so there are two disks. `isa-fdc.no-wrap-seek=on` and `isa-serial.thre-kick=off` as above. |
| 1.7.0 | 486, WD8003E | It has no NE2000 driver. |
| 1.7.1 to 2.0.4 | 486, NE2000 (ISA) | |
| 2.0.0 SMP | 2 Pentiums (`-smp 2,sockets=2`), 32 MB, NE2000 (ISA) | |
| 3.1.0, 3.1.1 | Pentium III, NE2000 (ISA), `-icount shift=3` | They time the IDE disk with short loops. A fast host is too fast for them. |
| 3.1.2 to 3.2.1 | Pentium III, NE2000 (PCI), Cirrus GD5446 | X.org hangs in the video BIOS of the standard VGA. |
| 3.3.0 | Pentium III, NE2000 (PCI) | Its X.org, from 3.4.0, works with the standard VGA. |
| 3.4.0 | Pentium III, E1000 | Its X.org works with the standard VGA. |
| Minix-386vm 1.6.25 | 486, 32 MB, WD8003E, ET4000, serial mouse | XFree86 2.0 has a driver for the ET4000. |
| Minix-vmd 1.7.0 | 486, 32 MB, NE2000 (ISA), Cirrus GD5446 | XFree86 3.1.1 uses the Cirrus as a `clgd5434` with 2 MB. |
| Minix-vmd 2.0.1 | 486 with an ISA bus (`-M isapc`), 64 MB, NE2000 (ISA) | With the PIIX3 its IDE driver says "DMA still active" and programs crash. |

- `ata_no_dma=1` is set in the boot monitor of 3.1.2 and 3.1.3.
- The PCI NE2000 needs `dp8390_arg='DPETH0=pci'` in /usr/etc/rc.local
  (3.1.2 to 3.1.6), or `dp8390_0_arg` and a line `eth0 dp8390 0 { default; };`
  in /etc/inet.conf (3.1.7 and up).
- `/etc/rc.daemons.dist` copied to `/etc/rc.daemons` starts telnet, ftp and
  rsh (3.1.2 and up). 3.2.0 and up let root in only when /etc/ttys has
  `secure` for ttyp*.

## The desktops of MINIX 3

The CDs of 3.1.3 to 3.1.7 have EDE as a package. The packages of 3.1.8 and up
come from pkgsrc, which had no EDE, and 3.3.0 came without X11. The disks:

- 3.1.2, 3.1.8, 3.2.0 and 3.2.1 have EDE 1.2 and efltk in /usr/local: one a.out
  build for the first three, one ELF build for 3.2.1. 3.1.2 has no `getdents`,
  so its menu is one file and its desktop has no icons.
- 3.3.0 and 3.4.0 have Window Maker from the packages of 3.4.0.
- 3.3.0 has the X11 of 3.4.0. Its programs load `libx.so.12`, which loads the C
  library of 3.3.0 and adds what it does not have. `libpci.so.2` maps the
  display adapter with the calls of 3.3.0. The source is in
  /usr/X11R7/src-3.3.0.

X hung on the stock systems. These are bugs of MINIX, and the disks have the
repairs:

- 3.2.0, 3.2.1: VFS lost a `select()` after a signal, after a timeout before
  the first answer of the driver, or when two threads used one entry. inet
  panicked with "request not found" when a request was cancelled.
- 3.2.1: VFS stopped answering for /proc after a full request queue, and VM
  did not unshare memory that it gave to another process, so the boot hung
  sometimes with "asyn failed for message entry".
- 3.3.0: VFS did not take back its select entries when `select()` failed, so
  the next calls waited for ever. `pckbd` did not turn the PS/2 mouse on. A
  non-blocking `read()` can return `EINTR`, which X takes for a closed
  connection: `libx.so.12` repeats it. The boot menu still has the stock
  system.

## The disk of MINIX 1.5

The disk is an installation from the 720 KB floppies with their own
`setup_root` and `setup_usr`. `/dev/hd1` is the root, `/dev/hd2` is `/usr`,
the second disk `/dev/hd7` is `/user`. boot.img is the original boot floppy
(number 02) with the root device 0x0103 (`/dev/hd1`) at 0x27526, and the name
`/dev/hd1` for `/dev/ram` at 0x275f4.

## The disk of MINIX 2.0.0 SMP

MINIX 2.0.0 with Minix SMP 1.0 (Jesus M. Alvarez Llorente, University of
Extremadura, 2002). His kernel lost disk interrupts and hung when both CPUs
were busy. The disk has a repaired kernel, with its source and the list of
changes in /usr/src/kernel/CHANGES.SMP. The reboot needs LEMU 1b281ae217 (A20
in port 92).

## The disk of Minix-vmd

The boot floppy stops with an I/O error on LEMU, so the installer ran from a
second hard disk (`bootindex`, `ramimagedev=hd6`). The packages came over a DOS
disk with `mcopy` and `pkgadd`. In the boot monitor: `DPETH0=300:9:0` and
`servers=inet`. `/etc/rc.net` has the network, `/usr/local/etc/rc` the host
name.

Minix-vmd 2.0.1 is a live CD (snapshot-2023-03-24.iso) with no installer. The
disk was made from the running CD: `mkfs -t 2f`, `tar` of `/.cdroot`,
`installboot -device` and `-master`, `mkswap -a` for the swap space behind
`/tmp`. Changes: `/etc/rc` mounts the root read-write again (the kernel mounts
it read-only), `/etc/inet.conf` (`eth0 DP8390 0 { default; };`), `/etc/hosts`
with `%nameserver`, telnet in `/etc/inetd.conf` and `/etc/serv.access`, the C
library compiled as in `/usr/src/vmd/mnximg/self-replicate.sh`. In the boot
monitor: `rootdev=bootdev`, `servers=inet`, `DPETH0=300:9:0`.

## The disks of MINIX 1.1 to 1.3

These versions have no installer for a hard disk. `tools/` makes the disks
from the floppy images:

- `mkmfs.py` makes one file system from the files of many floppies.
- `xtdisk.py` puts file systems in an XT disk image.
- `oldboot.py` changes the boot floppy: root in drive B, and 17 sectors a
  track (the 1.2 and 1.3 floppies on the net are for RLL disks with 25).
- `mfs.py` lists and reads MINIX file systems (V1, V2, V3). `zero` clears the
  free space before a kit is packed.
