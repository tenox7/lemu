#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Write run.sh, run.cmd and README.txt of a MINIX kit.

All the PC kits of MINIX come from this one table, so that they stay alike.

usage: mkkit.py GUEST DIR    the files of one kit
       mkkit.py -vm GUEST DIR  run.sh (and runs.sh) and README.md for a VM
                             folder: ~/code/lemu/build-all and a raw disk
       mkkit.py -list        the guests, one line each: key, kit, disks, ROMs
"""
import os
import sys

# XT: an IBM PC XT as in ../xt/qnx12. The system board switches say 640 KB,
# CGA 80x25 and two floppy drives. The fixed disk adapter is IBM's (Xebec)
# with its own BIOS, 62X0822. xt-model.bin: the model byte FE of an XT, because
# MINIX 1.3 reads it to choose the interrupt of the disk. no-wrap-seek: the
# floppy driver of MINIX 1 reads on a wrong track after a retry without it.
# thre-kick=off: COM1 is an INS8250, as in the PC. MINIX 1 hangs without it.
XT = ['-M isapc,fd-bootchk=off -cpu 486 -m 1',
      '-device loader,file=fw/xt-model.bin,addr=0xffffe,force-raw=on',
      '-global isa-pcspk.xt-switches=0x6d',
      '-vga std -global isa-vga.cga-crtc=on',
      '-option-rom fw/ibm-xebec-62x0822-1985.bin',
      '-drive file={disk},if=none,id=hd0,format={fmt}',
      '-device xt-hdc,drive0=hd0',
      '-drive file=boot.img,if=floppy,index=0,id=fd0,format=raw',
      '-drive file=root.img,if=floppy,index=1,id=fd1,format=raw',
      '-global isa-fdc.no-wrap-seek=on -global isa-fdc.fallback=120',
      '-global isa-fdc.fixed-rate=on',
      '-boot order=a,menu=off',
      '-global isa-serial.thre-kick=off -serial null',
      '-nic none']
IDE = ['-drive file={disk},if=none,id=hd0,format={fmt}',
       '-device ide-hd,drive=hd0,bus=ide.0,unit=0',
       '-boot order=c,menu=off']


def pc(card, cpu='486', mem=16, vga='std', extra=()):
    return (['-M pc -cpu %s -m %d' % (cpu, mem), '-rtc base=localtime',
             '-vga %s' % vga] + IDE + list(extra) +
            ['-serial null', '{nic}'], card)


NE = 'ne2k_isa,iobase=0x300,irq=9'
P3 = dict(cpu='pentium3', mem=256)

# A 486 AT for MINIX 1.5. It starts from a floppy and has its root on the hard
# disk. at_winchester waits for ever for a drive 1 that is not there, so there
# are two disks.
AT = ['-M isapc,fd-bootchk=off -cpu 486 -m 4 -rtc base=localtime -vga std',
      '-drive file={disk},if=none,id=hd0,format={fmt}',
      '-device ide-hd,drive=hd0,bus=ide.0,unit=0',
      '-drive file={disk2},if=none,id=hd1,format={fmt}',
      '-device ide-hd,drive=hd1,bus=ide.0,unit=1',
      '-drive file=boot.img,if=floppy,index=0,id=fd0,format=raw',
      '-global isa-fdc.no-wrap-seek=on',
      '-boot order=a,menu=off',
      '-global isa-serial.thre-kick=off -serial null',
      '-nic none']
IC = ['-icount shift=3,sleep=on']

GUESTS = {}


def guest(key, kit, ver, args, card='', **kw):
    GUESTS[key] = dict(key=key, kit=kit, ver=ver, args=args, card=card, **kw)


OLDSTOP = ('To stop, type sync, wait for the prompt, then quit QEMU. This '
           'MINIX has no shutdown command.')
HALT = ('To stop, type {cmd} as root, wait until the machine is halted, then '
        'quit QEMU. If you quit before that, the next start checks the disk.')
XTBOOT = ('{name} starts from the boot floppy (boot.img). At the menu press = '
          'to start. Then type the date as MMDDYYhhmmss, for example '
          '{date}.\nLog in as root. There is no password.')

for key, v, date, book in (
        ('11', '1.1', '010187120000', '1987'),
        ('12', '1.2', '010188120000', '1987'),
        ('13', '1.3', '010189120000', '1988')):
    guest(key, 'minix%sxt-lemu' % key, v, XT, xt=True, cpu='8088',
          roms='bios.bin vgabios.bin',
          where='an IBM PC XT: 640 KB, CGA, two floppy drives and a 10 MB '
                'disk')

GUESTS['11'].update(
    head='MINIX 1.1 (Andrew S. Tanenbaum, 1987), the MINIX of the first '
         'edition of the book',
    login=XTBOOT.format(name='MINIX', date='010187120000'),
    use=['C: cc -o hello hello.c, then hello. The editor is mined.',
         '/usr is the hard disk (/dev/hd1): all the floppies of 1.1, with the '
         'source of MINIX in /usr/src and /usr/commands, and the tests in '
         '/usr/test. /usr/doc/READ_ME has the changes since the book.'],
    notes=['The five floppies come from the archive of the Unix Heritage '
           'Society. MINIX 1.1 has no installer for a hard disk. This kit has '
           'a disk made on another computer, with all the files.',
           'boot.img is the original boot floppy with three changed bytes: '
           'the root floppy is in drive B (two bytes), and a stray LOCK '
           'prefix, which a 286 and up refuse, is a NOP.',
           '/etc/rc mounts the hard disk and not the floppy.'])
GUESTS['12'].update(
    head='MINIX 1.2 (Andrew S. Tanenbaum, 1987)',
    login=XTBOOT.format(name='MINIX', date='010188120000'),
    use=['C: cc -o hello hello.c, then ./hello. The editor is mined.',
         '/usr is the hard disk (/dev/hd1): all the files of 1.2, with the '
         'source of MINIX in /usr/src and /usr/commands.'],
    notes=['Warren Toomey made these floppies again in the 1990s from his '
           '1.2 system and the patches on Usenet.',
           'boot.img is his boot floppy with two changes: the root floppy is '
           'in drive B, and the disk driver uses 17 sectors a track, as IBM '
           'disks have. His was compiled for an RLL disk with 25.'])
GUESTS['13'].update(
    head='MINIX 1.3 (Andrew S. Tanenbaum, 1988)',
    login=XTBOOT.format(name='MINIX', date='010189120000'),
    use=['C: cc -F -o hello hello.c, then hello. cc needs -F because 640 KB '
         'is not enough to run its parts at the same time. The editor is '
         'mined. /usr/local/bin has vi, less, kermit and patch.',
         '/usr is the hard disk (/dev/hd1): all the files of 1.3d, with the '
         'source of MINIX in /usr/src and /usr/commands.'],
    notes=['The floppies are a 1.3d that Warren Toomey made again from his '
           'system.',
           'boot.img is his boot floppy with two changes: the root floppy is '
           'in drive B, and the disk driver uses 17 sectors a track, as IBM '
           'disks have. His was compiled for an RLL disk with 25.'])

guest('15', 'minix15at-lemu', '1.5', AT, cpu='8086', at=True,
      roms='bios.bin vgabios.bin',
      head='MINIX 1.5 (Andrew S. Tanenbaum, 1991)',
      where='a 486 AT: 4 MB, VGA and two 40 MB disks',
      login='MINIX starts from the boot floppy (boot.img). At the menu press '
            '= to start.\nLog in as root. The password is Geheim. It is the '
            'password of all MINIX 1.5 floppies; the other user is ast '
            '(Wachtwoord).',
      use=['C: cc -o hello hello.c, then hello. Editors: elvis (vi), elle '
           '(Emacs), mined. Kermit and zmodem are here too.',
           '/ and /usr are on the first disk. /user is the second disk and is '
           'empty: put your files there.',
           'The source of MINIX is in /usr/src. To compile the kernel: in '
           '/usr/src/kernel, cp klib88.x klib.x; cp mpx88.x mpx.x; make.'],
      notes=['The floppies are the 720 KB set of Prentice-Hall, installed with '
             'their own scripts (setup_root, setup_usr).',
             'boot.img is the original boot floppy for an AT with one change: '
             'the root device is /dev/hd1 and not the RAM disk. The menu (r) '
             'can change it back.',
             '/etc/rc mounts the hard disks and not the floppy.'])

# MINIX 1.7 and 2.0 on a 486 with an NE2000
OLD = ('The boot monitor waits for = or Enter; it goes on by itself after a '
       'few seconds.\nLog in as root. {pw}')
NOPW = 'There is no password.'
PW = 'The password is minix.'
OLDUSE = ['C: cc -o hello hello.c, then ./hello. Editors: elvis (vi), elle '
          '(Emacs), mined. Manual: man NAME.',
          'The source of MINIX is in /usr/src. To make a new kernel: '
          'cd /usr/src/tools, then make hdboot.']


def old(key, ver, year, head, net, telnet, card=NE, notes=(), use=()):
    args, card = pc(card)
    guest(key, 'minix%sx86-lemu' % key, ver, args, card, cpu='486',
          roms='bios-256k.bin vgabios-stdvga.bin',
          where='a 486 PC: 16 MB, VGA, a 128 MB IDE disk and %s' %
                ('a WD8003E' if 'wd8003' in card else 'an NE2000'),
          head=head, login=OLD.format(pw=PW if telnet else NOPW), use=OLDUSE + list(use),
          port=24000 + int(key) if telnet else 0, net=net, notes=list(notes),
          stop=HALT.format(cmd='shutdown -h now'))


FIX = ('Network: QEMU user networking, fixed address 10.0.2.15 (see '
       '/etc/rc.net).')
DYN = 'Network: QEMU user networking, address by DHCP.'
SRV = ' MINIX has telnet, ftp, rlogin and rsh, as client and as server.'
old('170', '1.7.0', 1995, 'MINIX 1.7.0 (Andrew S. Tanenbaum and Kees J. Bot, '
    '1995)', FIX + ' telnet and rlogin are here, but no telnet server.',
    False, card='wd8003,iobase=0x280,irq=5,membase=0xd0000')
old('171', '1.7.1', 1995, 'MINIX 1.7.1 (1995)', FIX +
    ' telnet and rlogin are here, but no telnet server.', False)
old('172', '1.7.2', 1996, 'MINIX 1.7.2 (1996)', FIX +
    ' telnet, ftp and rlogin work from MINIX to other computers. Its telnet '
    'server refuses a computer without a name in the DNS.', False)
old('174', '1.7.4', 1996, 'MINIX 1.7.4 (1996)', FIX + SRV, True)
old('175', '1.7.5', 1996, 'MINIX 1.7.5 (1996), the last one before 2.0', FIX +
    SRV, True)
old('200', '2.0.0', 1997, 'MINIX 2.0.0 (1996), the MINIX of the second '
    'edition of the book', FIX + SRV, True)
args, card = pc(NE, cpu='pentium', mem=32, extra=['-smp 2,sockets=2'])
guest('200smp', 'minix200smpx86-lemu', '2.0.0 SMP', args, card, cpu='Pentium',
      roms='bios-256k.bin vgabios-stdvga.bin',
      head='MINIX 2.0.0 with Minix SMP 1.0, for computers with more than one '
           'processor',
      where='a PC with two Pentiums: 32 MB, VGA, a 128 MB IDE disk and an '
            'NE2000',
      login=OLD.format(pw=PW),
      use=OLDUSE + [
          'F1 shows the processes and the processor (CPU) of each. F6 turns '
          'CPU 0 off, F5 turns it on; F8 and F7 do that for CPU 1.',
          'To see the difference, run two long programs at the same time: each '
          'one gets a processor.'],
      port=24220, net=FIX + SRV,
      notes=['Minix SMP 1.0 is by Jesus M. Alvarez Llorente, University of '
             'Extremadura, 2002. The original package and his thesis are in '
             'ibmpc/2.0.0-smp on the server that has this kit.',
             'His kernel lost interrupts of the disk and then hung when both '
             'processors were busy. This disk has a repaired kernel. '
             '/usr/src/kernel/CHANGES.SMP has the list of the changes, and '
             'the source is next to it.'],
      stop=HALT.format(cmd='shutdown -h now'))
old('202', '2.0.2', 1998, 'MINIX 2.0.2 (1998)', FIX + SRV, True)
old('203', '2.0.3', 2001, 'MINIX 2.0.3 (2001)', DYN + SRV +
    ' urlget gets files from web servers.', True)
old('21', '2.1', 2001, 'MINIX 2.1 (2001), a test version on the way to 2.0.4',
    DYN + SRV + ' urlget gets files from web servers.', True)
old('204', '2.0.4', 2003, 'MINIX 2.0.4 (2003), the last MINIX 2', DYN + SRV +
    ' urlget gets files from web servers.', True)


# MINIX 3
NET3 = DYN + ' MINIX has telnet and ftp servers.'
P31 = ('packman installs more packages from the install CD of this version.')
EDE = ('X11: startx starts the EDE desktop (1152x768). In the file .xinitrc '
       'write xterm & and exec twm for a plain twm. Ctrl-Alt-Backspace ends '
       'X.')
EDE2 = ('X11: startx starts the EDE desktop ({res}){icons}. The root '
        'button has the menu; Logout in it ends X, as does '
        'Ctrl-Alt-Backspace. For a plain twm write xterm & and exec twm in '
        'the file .xinitrc.')
ICONS = (', with icons for a terminal, an editor, xv, a calculator and the '
         'manual')
WMAKER = ('X11: startx starts the Window Maker desktop (1024x768). The right '
          'button on the background has the menu: terminal, Links for the '
          'web, NEdit, Midnight Commander, LinCity, NetHack, XaoS and more. '
          'Exit in it ends X. A double click starts a program of the dock.')
STORE = ('pkgin gets packages from the store at www.minix3.org, which still '
         'works: pkgin update, pkgin avail, pkgin install NAME.')
CC31 = ('C: cc -o hello hello.c, then ./hello. Editors: vi, elle (Emacs), '
        'mined. Manual: man NAME. The source of MINIX is in /usr/src.')
VT = 'Alt-F2, Alt-F3 and Alt-F4 are more consoles.'

FIX32 = ('{w} have repairs in this kit, because {h} could hang. The changed '
         'source is in /usr/src/servers.')


def three(key, ver, head, use, net=NET3, notes=(), vga='cirrus',
          nic='ne2k_pci', extra=(), disk='2 GB', telnet=True, mem=256, pw=PW,
          stop='shutdown', ssh=False):
    args, card = pc(nic, vga=vga, cpu='pentium3', mem=mem, extra=extra)
    guest(key, 'minix%sx86-lemu' % key, ver, args, card, cpu='X86',
          roms='bios-256k.bin vgabios-%s.bin %s' %
               ('stdvga' if vga == 'std' else vga,
                'efi-e1000.rom' if nic == 'e1000' else
                'efi-ne2k_pci.rom' if nic == 'ne2k_pci' else ''),
          where='a PC: Pentium III, %d MB, %s, a %s IDE disk and %s' %
                (mem, {'std': 'VGA', 'cirrus': 'a Cirrus GD5446'}[vga], disk,
                 'an Intel E1000' if nic == 'e1000' else 'an NE2000'),
          head=head, use=list(use) + [VT], port=24000 + int(key) if telnet
          else 0, net=net, notes=list(notes),
          login='MINIX starts by itself after a few seconds.\n'
                'Log in as root. ' + pw,
          stop=HALT.format(cmd=stop), ssh=ssh)


# 3.1.0 and 3.1.1 time their IDE and NE2000 drivers with loops that are too
# short for a fast host, so they run at 125 MIPS.
three('310', '3.1.0', 'MINIX 3.1.0 (2005), the first MINIX 3, on the CD of '
      'the third edition of the book',
      [CC31, 'Also here: emacs, lynx, kermit, python and bzip2.'],
      vga='std', nic=NE, extra=IC, disk='1 GB')
three('311', '3.1.1', 'MINIX 3.1.1 (2006)', [CC31], vga='std', nic=NE,
      extra=IC, disk='1 GB')
three('312', '3.1.2', 'MINIX 3.1.2a (2006)',
      [CC31, 'All the packages of the CD are installed: gcc is in '
       '/usr/gnu/bin. Also emacs, vim, perl, python, lynx and bash.',
       EDE2.format(res='1280x1024', icons=''), 'VICE is here too: x64 is a '
       'Commodore 64.'], disk='1 GB')
three('313', '3.1.3', 'MINIX 3.1.3a (2007)',
      [CC31, 'Most packages of the CD are installed: emacs, vim, perl, '
       'python, lynx, links and bash.', EDE], disk='1 GB')
three('315', '3.1.5', 'MINIX 3.1.5 (2009)',
      [CC31, 'The packages of the CD are installed: emacs, vim, perl, '
       'python, lynx, links and bash.', EDE, P31], disk='1.5 GB')
three('316', '3.1.6', 'MINIX 3.1.6 (2010)',
      [CC31, 'The packages of the CD are installed: emacs, vim, perl, '
       'python, lynx, links and bash.', EDE, P31])
three('317', '3.1.7', 'MINIX 3.1.7 (2010)',
      [CC31, 'The packages of the CD are installed: emacs, vim, perl, '
       'python, lynx, links and bash.', EDE, P31])
three('318', '3.1.8', 'MINIX 3.1.8 (2010)',
      [CC31, 'Also here: bash, vim, nano, figlet and GNU make.',
       EDE2.format(res='1280x1024', icons=ICONS), STORE])
three('320', '3.2.0', 'MINIX 3.2.0 (2012), the first one with clang and much '
      'of the NetBSD programs',
      ['C: clang -o hello hello.c, then ./hello. Editors: vi, vim, nano, '
       'mined. Manual: man NAME. The source of MINIX is in /usr/src.',
       'Also here: bash, perl, nethack, cowsay, figlet and GNU make.',
       EDE2.format(res='1152x768', icons=ICONS), FIX32.format(
           w='VFS and the network server', h='X'), STORE],
      extra=['-no-reboot'],
      notes=['-no-reboot: shutdown of MINIX 3.2.0 starts the PC again. With '
             'it, QEMU ends then.'])
three('321', '3.2.1', 'MINIX 3.2.1 (2013)',
      ['C: cc -o hello hello.c, then ./hello (cc is clang). Editors: vi, '
       'vim, mined. Manual: man NAME. The source of MINIX is in /usr/src.',
       'Also here: bash, links, nethack, cowsay, figlet and GNU make.',
       EDE2.format(res='1152x768', icons=ICONS), FIX32.format(
           w='VFS, VM and the network server',
           h='X, and sometimes the start,'), STORE])
three('330', '3.3.0', 'MINIX 3.3.0 (2014)',
      ['C: clang -o hello hello.c, then ./hello. Editors: vi, vim, nano, '
       'mined. Manual: man NAME.',
       'Also here: bash, mc, lynx, links, perl, cowsay, figlet and GNU make. '
       'The source of MINIX is not on the disk.', WMAKER,
       'MINIX 3.3.0 came without X11. This is the X11 of 3.4.0, changed to '
       'run here, with repairs in VFS and in the mouse driver: see '
       '/usr/X11R7/src-3.3.0/README.', STORE], vga='std', disk='4 GB',
      stop='shutdown -p now', net=NET3)
three('340', '3.4.0', 'MINIX 3.4.0 rc6 (2017), the last MINIX',
      ['C: clang -o hello hello.c, then ./hello. Editors: vi, vim, nano. '
       'Manual: man NAME.',
       'Also here: bash, mc, lynx, links, wget, perl, cowsay, figlet and GNU '
       'make.',
       WMAKER, STORE], vga='std', nic='e1000', disk='4 GB',
      stop='shutdown -p now', net=DYN + ' MINIX has an ssh server.', ssh=True,
      notes=['There are no ssh host keys in the kit: MINIX makes them at its '
             'first start.'])


# Minix-386vm, the first MINIX with virtual memory: its only network driver is
# for the WD8003, and its XFree86 2.0 knows the ET4000. WDETH0 in the boot
# monitor turns the card on.
args, card = pc('wd8003', mem=32, vga='none')
args = [x.replace('-serial null', '-serial msmouse') for x in args]
args.insert(3, '-device et4000')
guest('1625', 'minix1625x86-lemu', '1.6.25', args, card, cpu='486',
      name='Minix-386vm', roms='bios-256k.bin vgabios.bin',
      head='Minix-386vm 1.6.25.1 (Philip Homburg and Kees J. Bot, 1994), the '
           'first MINIX with virtual memory',
      where='a 486 PC: 32 MB, a Tseng ET4000 with 1 MB, a 512 MB IDE disk, a '
            'serial mouse and a WD8003E',
      login='The boot monitor waits for =; it goes on by itself after a few '
            'seconds.\nLog in as root. ' + PW,
      use=['C: cc -o hello hello.c, then ./hello. gcc is here too. Editors: '
           'elvis (vi), elle (Emacs), mined. Also perl, screen and man NAME.',
           'The source is in /usr/src: the kernel in /usr/src/sys, the '
           'programs in /usr/src/cmd. Most files are diffs to MINIX 1.5: '
           'patchtree makes the files again (man usage).',
           'X11: startx gives XFree86 2.0 with vtwm (1024x768) after about '
           '10 seconds. The buttons on the background have the menus. '
           'Ctrl-Alt-Backspace ends X. All the programs of X11R5 are here, '
           'and xv, xfig and xloadimage.'],
      net=FIX + ' telnet, ftp, rlogin and rsh are here, but no telnet server.',
      stop=HALT.format(cmd='shutdown -h now'), notes=[
          '/ is /dev/hd1a, /tmp is /dev/hd1b with the swap space, /usr is '
          '/dev/hd1c.'])

# Minix-vmd, the MINIX with virtual memory: the same PC with more memory, and
# a Cirrus for its XFree86 3.1.1
args, card = pc(NE, mem=32, vga='cirrus')
guest('vmd', 'minixvmd170x86-lemu', '1.7.0', args, card, cpu='486',
      name='Minix-vmd', roms='bios-256k.bin vgabios-cirrus.bin',
      head='Minix-vmd 1.7.0 (Philip Homburg and Kees J. Bot, 1996), the '
           'MINIX with virtual memory',
      where='a 486 PC: 32 MB, a Cirrus GD5446, a 512 MB IDE disk and an '
            'NE2000',
      login=OLD.format(pw=PW),
      use=['C: cc -o hello hello.c, then ./hello. Editors: elvis (vi), joe, '
           'mined. Manual: man NAME.',
           'The source is in /usr/src: the kernel in /usr/src/sys, the '
           'programs in /usr/src/cmd.',
           'X11: startx gives XFree86 3.1.1 with vtwm (1024x768) after about '
           '15 seconds. The left button on the background has the menus. '
           'Ctrl-Alt-Backspace ends X.',
           'In /opt: xv, xanim, mpeg_play, the web browser chimera, calc, elm, '
           'mh, vmail and NCSA httpd.'],
      port=24179, net=FIX + ' MINIX has telnet, ftp, rlogin and rsh, as '
      'client and as server.',
      stop=HALT.format(cmd='shutdown -h now'), notes=[
          '/ is /dev/hd1a, /tmp is /dev/hd1b with the swap space, /usr is '
          '/dev/hd1c.'])

# The newest Minix-vmd, a snapshot of 2023. Its IDE driver and the busmaster
# DMA of the PIIX3 do not agree ("DMA still active"), so this is an ISA PC.
args, card = pc(NE, mem=64, vga='cirrus')
args = [x.replace('-M pc ', '-M isapc ') for x in args]
guest('vmd201', 'minixvmd201x86-lemu', '2.0.1', args, card, cpu='486',
      name='Minix-vmd', roms='bios.bin vgabios-cirrus.bin',
      head='Minix-vmd 2.0.1 (Philip Homburg, snapshot of 24 March 2023), the '
           'newest MINIX with virtual memory',
      where='a 486 PC with an ISA bus: 64 MB, a Cirrus GD5446, a 512 MB IDE '
            'disk and an NE2000',
      login=OLD.format(pw=PW),
      use=['C: cc -o hello hello.c, then ./hello. This is the ACK compiler; '
           'the snapshot has no gcc. Editors: vi (nvi), joe. Manual: man '
           'NAME.',
           'The source of all of it is in /usr/src: the kernel in '
           '/usr/src/sys, the programs in /usr/src/cmd, bsd44, gnu, vmd and '
           'pkg. amake in the folders of /usr/conf/minix/i386.ack compiles '
           'it.',
           'Also here: screen, openssl, the name server BIND (named, host), '
           'tcpdump, traceroute, httpget. There is no X11.'],
      port=24201, net=FIX + ' IPv6 works too. MINIX has telnet as client and '
      'as server (/etc/inetd.conf, /etc/serv.access).',
      stop=HALT.format(cmd='shutdown -h now'), notes=[
          'The snapshot is a live CD with no installer. This kit has it on a '
          'hard disk: / is /dev/c0d0p0s0, /tmp is /dev/c0d0p0s1 with the swap '
          'space, /usr is /dev/c0d0p0s2.',
          'The C library and the manual pages were made here from /usr/src.'])


def lines(g, disk, fmt, nic, cont):
    a = [x.format(disk=disk, disk2=disk.replace('.', 'b.'), fmt=fmt, nic=nic)
         for x in g['args']]
    return ''.join(' %s %s\n' % (x, cont) for x in a)


def title(g):
    return '%s %s %s' % (g.get('name', 'MINIX'), g['ver'], 'IBM PC XT' if g.get('xt') else
                            'AT' if g.get('at') else
                            g['cpu'] + ' PC' if g['cpu'] != 'X86' else
                            'X86 PC')


def nic(g, user=True, mac=None):
    if not g['card']:
        return ''
    net = 'user' if user else '"${LEMU_NIC:-vmnet-bridged,ifname=en0}"'
    if user and g.get('port'):
        net += ',hostfwd=tcp:127.0.0.1:%d-:%d' % (
            g['port'], 22 if g.get('ssh') else 23)
    s = '-netdev %s,id=net0 -device %s,netdev=net0' % (net, g['card'])
    if mac:
        s += ',mac=' + mac
    return s


def login(g):
    return ('ssh -p %d root@localhost' if g.get('ssh') else
            'telnet localhost %d') % g['port']


def kit(g, d):
    disk = 'minix%s.qcow2' % g['key']
    note = ('# The PC of %s: see README.txt.\n' % title(g))
    with open(os.path.join(d, 'run.sh'), 'w') as f:
        f.write('''#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-i386 ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-i386 ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-i386 ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-i386 ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
%sexec "$q" \\
 -name "%s" \\
%s -monitor stdio \\
 "$@"
''' % (note, title(g), lines(g, disk, 'qcow2', nic(g), '\\')))
    os.chmod(os.path.join(d, 'run.sh'), 0o755)
    with open(os.path.join(d, 'run.cmd'), 'w') as f:
        f.write('''@echo off
cd /d "%%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%%PROCESSOR_ARCHITECTURE%%"=="ARM64" set arch=arm64
if /i "%%PROCESSOR_ARCHITEW6432%%"=="ARM64" set arch=arm64
rem %s: see run.sh and README.txt.
bin\\windows-%%arch%%\\qemu-system-i386.exe ^
 -name "%s" ^
%s -monitor stdio ^
 %%*
''' % (title(g), title(g), lines(g, disk, 'qcow2', nic(g), '^')))
    p = ['%s, on %s' % (g['head'], g['where']), '',
         'Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 '
         'with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or '
         'arm64).', g['login']] + g['use']
    if g.get('net'):
        p.append(g['net'])
    if g.get('port'):
        p.append('%s logs in over the network. The port listens on this '
                 'computer only.' % login(g))
    p += [g.get('stop', OLDSTOP),
          'macOS: if the binary is blocked, run xattr -cr . in this folder.']
    if g['notes']:
        p += ['', 'Notes'] + ['- ' + n for n in g['notes']]
    p += ['', 'MINIX is free software since 2000 (BSD licence).',
          'AI agents (macOS, Linux): in this folder, claude mcp add lemu -s '
          'user -- "$PWD/bin/macos-arm64/qemu-system-i386" -mcp-bridge (on an '
          'Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or '
          'bin/linux-aarch64) lets an agent such as Claude Code see the '
          'screen and use the keyboard and mouse of the running VM. See '
          'MCP.md in the QEMU source.',
          'QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, '
          'see bin/COPYING). qemu-system-i386 --version names the commit.']
    with open(os.path.join(d, 'README.txt'), 'w') as f:
        f.write('\n'.join(p) + '\n')


def vm(g, d):
    def put(name, nicarg, what):
        with open(os.path.join(d, name), 'w') as f:
            f.write('#!/bin/sh\n# %s on LEMU, %s\ncd "$(dirname "$0")" || '
                    'exit 1\nexec "${QEMU:-$HOME/code/lemu/build-all/'
                    'qemu-system-i386}" \\\n -name "%s" \\\n%s -monitor stdio '
                    '\\\n "$@"\n' % (title(g), what, title(g), lines(
                        g, 'minix%s.img' % g['key'], 'raw', nicarg,
                        '\\').replace('fw/', '')))
        os.chmod(os.path.join(d, name), 0o755)
    if g.get('net', '').startswith(DYN):
        put('run.sh', nic(g, False, '52:54:00:4d:58:%02x' %
                          (int(g['key'].ljust(3, '0')) % 251)),
            "on the user's LAN (bridged)")
        put('runs.sh', nic(g), 'with QEMU NAT')
    else:
        put('run.sh', nic(g), 'with QEMU NAT' if g['card'] else 'no network')
    lan = g.get('net', '').startswith(DYN)
    p = ['# ' + title(g), '', g['head'] + ', on ' + g['where'] + '.', '',
         '- `./run.sh` starts it' +
         (' on the LAN (bridged, address by DHCP). `./runs.sh` uses QEMU NAT.'
          if lan else '.')]
    p += ['- ' + x for x in g['login'].split('\n') + g['use']]
    if g.get('net') and not lan:
        p.append('- ' + g['net'])
    if g.get('port'):
        p.append('- `%s` with `./%s`.' %
                 (login(g), 'runs.sh' if lan else 'run.sh'))
    p += ['- ' + x for x in [g.get('stop', OLDSTOP)] + g['notes']]
    p += ['- Kit: %s.tar.lz, from machines/minix in LEMU (mkkit.py has the '
          'options of all MINIX versions).' % g['kit']]
    with open(os.path.join(d, 'README.md'), 'w') as f:
        f.write('\n'.join(p) + '\n')


if __name__ == '__main__':
    a = sys.argv[1:]
    if a == ['-list']:
        for g in GUESTS.values():
            print(g['key'], g['kit'], 'xt' if g.get('xt') else 'at'
                  if g.get('at') else 'pc',
                  g['roms'], sep='|')
    elif len(a) == 3 and a[0] == '-vm':
        vm(GUESTS[a[1]], a[2])
    elif len(a) == 2 and a[0] in GUESTS:
        kit(GUESTS[a[0]], a[1])
    else:
        sys.exit(__doc__)
