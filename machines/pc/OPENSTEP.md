# OPENSTEP 4.2, NeXTSTEP 3.3 and Rhapsody (Intel) on the PC

**TL;DR** OPENSTEP's PS/2 mouse driver needs two switches that are off by
default, so no other guest changes:
`-global i8042.mouse-throttle=on -global isa-i8259.cascade-drop=on`.

    qemu-system-i386 -M pc -cpu pentium2 -m 512 -vga std \
        -global i8042.mouse-throttle=on -global isa-i8259.cascade-drop=on \
        -drive if=ide,media=disk,file=openstep.img,format=raw \
        -drive if=ide,media=cdrom,file=OpenStep-Install-4.2.iso

(`openstep.img` and the ISO are yours; they are not part of LEMU.)

[os42/run.sh](os42/run.sh), [ns33/run.sh](ns33/run.sh), [rdr1/run.sh](rdr1/run.sh)
and [rdr2/run.sh](rdr2/run.sh) start OPENSTEP 4.2, NeXTSTEP 3.3 and Rhapsody
Developer Release 1 and 2 with these switches and with network and sound cards they have
drivers for. Their README.txt files say how to install from your own CD.

## The mouse jumps to the top and clicks by itself

- **Cause.** The i8042 made the next mouse byte, and IRQ12, available the
  instant the guest read the previous one. A real mouse needs about a
  millisecond a byte on its serial line. OPENSTEP's `PS2Mouse` handler is not
  re-entrant and enables interrupts, so a back-to-back IRQ12 lands in the
  middle of the previous one and corrupts its byte counter. Every packet is
  then read a byte late: the pointer goes to the top of the screen, buttons
  press by themselves and vertical moves turn horizontal.
- **Fix.** `-global i8042.mouse-throttle=on` paces the mouse bytes 1 ms apart
  with the same timer `kbd-throttle` uses for the keyboard.

## The mouse and keyboard stop for good

- **Cause.** The master's IRQ2 input is the slave's INT output. When the
  slave stops asserting it before the CPU has acknowledged (the guest masked
  its only pending interrupt), the master kept the edge-latched request, and
  the CPU took a spurious IRQ15. OPENSTEP sends no EOI to the master for it,
  so the cascade stays in service and no slave interrupt (the PS/2 mouse on
  IRQ12) arrives again.
- **Fix.** `-global isa-i8259.cascade-drop=on` makes the master forget the
  latched IRQ2 when the slave withdraws it. A real 8259A keeps it, which is
  why it is off by default.
- Bursts of relative mouse events show it: six of them used to leave the
  master with `isr=04`; with the switch the PIC is idle after each.

## Boot

OPENSTEP 4.2 boots to the login window from an IDE disk with `-cpu pentium2`
and `-vga std`. The kernel finds the IDE disk and the ATAPI CD-ROM, and
`PS2Controller` and `PCKeyboard0` attach.

## OPENSTEP 4.2: one minute of empty screen after the login

- **Cause.** A bug in OPENSTEP. `loginwindow` forks, and the child connects to
  the window server to set the background colour. `getPSPort` in `libNeXT` first
  tries the server's port that the parent saved. Mach ports do not survive a
  fork, so that number is nothing in the child, and the call fails at once; then
  it looks the port up again. Here the number belongs to some other port of the
  child. The message goes there, and the child waits for the answer until the
  timeout of 60 seconds. With a slow CPU (`-icount shift=5`) it does not happen.
- **Fix.** Five bytes in `/usr/lib/NextStep/loginwindow.app/loginwindow` (338212
  bytes, from the 4.2 CD): at offset 9101, `e8 86 e1 ff 05` becomes
  `31 c0 90 90 90`. The child then skips the step. The colour is already set.

## Rhapsody

- **128 MB.** Developer Release 2 stops with a panic with 256 MB.
- **Developer Release 1: the CD on the second IDE channel** (`index=2`). With the
  disk and the CD on one channel, the installer hangs at its end.
- **The display.** Both releases have a driver for the Diamond Stealth 64 VRAM,
  which `-vga s3vision` is modelled on. The driver runs the card's video BIOS in an x86
  emulator of its own (`vidBIOS`) to get the list of VESA modes and to set one.
  That emulator stops at any I/O port that is not in the driver's list, and the
  screen stays at 640x480 in greys. So:
  - the card has the Bochs VBE ports 0x1ce to 0x1d0, which its BIOS uses;
  - its BIOS, `vgabios-s3v964.bin`, is a SeaBIOS build without debug output,
    which would go to port 0x402 (`roms/config.vga-s3v964`);
  - the guest needs those ports in
    `/private/Drivers/i386/DiamondStealthDisplayDriver.config/Instance0.table`:
    `"I/O Ports" = "0x3b0-0x3df 0x1ce-0x1d0";`
- `dmesg` shows what the emulator met: `vidBIOS: emu486 error 030001ce` is a
  port that is not in the list, here 0x1ce.
