# MVME160x

## What PPCBug reports

PPCBug 2.3 starts without the RAM, clock and NVRAM errors it shows on a
bare model: it sizes the memory from the DRAM size register
(`System Memory: 32MB`, and the RAM ADR addressability test passes),
the NVRAM clock reads back, and the software readable header returns
the jumpers of an as-shipped board, so the memory-at-zero debugger
warning and the RTC failure are gone.

The messages that remain are the ones that come from the firmware's own
assumptions rather than from the model:

- `MPU Clock Speed =4295Mhz`: PPCBug times a loop against the CPU
  time base. With the default host based clock the time base does not
  move inside that loop, so the firmware divides by zero. Start QEMU
  with `-icount` and the line reads a real number instead (148 MHz with
  `-icount shift=6`).
- The two `Does Not Match the Board Configuration` warnings: PPCBug
  compares the measured clocks with the board data of the NVRAM, which
  this board does not have. `cnfg` shows `MPU Clock Speed = "????"`
  and `BUS Clock Speed = "????"`, and every other board field blank.
  The `BUS Clock Speed` line itself is right: it follows the time base
  and reads 66 MHz for the 66 MHz bus of the board.
- `Parity NOT Enabled (DRAM Controller Revision Error)`: QEMU's RAM has
  no parity, so PPCBug cannot enable it and blames the DRAM controller
  revision. It stays with a saved NVRAM.
- `NVRAM Header Test Failed`, `Configuration Data Failure` and
  `Board Reset Failure` only appear on a blank NVRAM: give it a backing
  file (see above) and start PPCBug once more. The second boot keeps its
  configuration data and goes straight to the system menu.

The `PC16550 IRQ` self-test needs an interrupt acknowledge. PPCBug
unmasks IRQ3, sets the UART's interrupt enable and takes the interrupt
at `0xfff1cacc`. Its handler reads the interrupt identification
register, which drops the UART's request, but it never reads the
acknowledge register at `0xbffffff0` and never sends an end of
interrupt. An 8259A moves a request to its in-service register only on
an INTA cycle, so without one the edge request stays pending and the
CPU takes the same interrupt a second time. PPCBug then reports an
unsolicited exception and restarts.

The CPU now pulses its `ext-ack` line when it takes an external
interrupt, and the bridge runs the 8259 acknowledge on that pulse, as
on hardware. With it, `PC16550 IRQ` passes and the self-test moves on
to `PC16550 BAUD`.

The bridge also ends the acknowledged request, because PPCBug never
writes an end of interrupt to the 8259s either. This is the `ack-eoi`
property of the i82378, which only the mvmeppc sets. The master also
drops a latched cascade request when the slave withdraws it, so the
short pulse the slave makes just after the acknowledge does not become
a spurious IRQ15.

`PC16550 BAUD` then stops in a loop that reads the line status register
and waits for bit 0 (data ready). That wait runs with `MSR[EE]` clear
and needs no interrupt, so it is not related to the acknowledge.

The wait has a timeout, and the timeout is what fails. PPCBug measures
it with a 16 bit counter at `0x80000078`, which is ISA I/O port `0x78`: the
helper at `0xfff1d3e4` writes 0xffff there, reads it back and compares
`0xffff - value` with `10000000 / baud`. That port did not answer, so
reads returned 0xff and the measured time was always zero. The timeout
never expired and the loop never ended.

The port is the BIOS timer of the 82378: a 16 bit down counter at I/O
`0x78`-`0x7B`, clocked at 1.04 MHz (the 8.33 MHz ISA clock divided by
8). A write loads the count and starts it, it counts down and it stops
at zero. The i82378 model now has it, and `PC16550 BAUD` passes. The
timer's enable bit, PCI configuration offset `0x80`, is not modelled:
the timer always answers at `0x78`.

The 16550 model's loopback is also correct, and the run shows it:
`serial_write [0x00] <- 0x55` followed by `serial_read [0x00] -> 0x55`,
once for each byte of the test. The character comes from the model's
own loopback, so the serial backend and a wrap plug play no part.

## Z8536 CIO

The CIO is an ISA device at `0x844`-`0x847`: Port C data, Port B data,
Port A data and the control register, plus the pseudo IACK port at
`0x84f`. Its interrupt goes to IRQ9. The model is `hw/misc/z8536.c`.

It has the full register file (`0x00`-`0x3f`), the control port
protocol (write the register number, then read or write the data, with
the reset state that answers `0x01` until a zero is written), the three
ports with their direction and polarity registers, the three 16 bit
down counters with their time constants and modes, and the interrupt
logic with the three vectors, the current vector register and the
acknowledge that sets IUS and clears IP.

The firmware's register test writes the register number first and the
data second, which is the order the data sheet gives: the helper at
`0xfff49b5c` stores its first argument (the register number) and then
its second (the data) to the control port. The first call writes only
the register number, 0, to select MICR.

The port pins are not wired to board signals. They read the value of
the `port-in` property, which the machine sets to 0xffffbfff: Port A and
Port C pins high, and Port B at 0xbf so that Port B reads 0x80, the fuse
status the firmware wants. The counters count down at 8 MHz, the value
of the `pclk` property. A counter starts from its current count, which
is zero after a reset, so the first terminal count comes at once; after
that the time constant is loaded again at each terminal count.

## The parallel port

Nothing is plugged into the LPT connector, so the five status inputs of
the port read low and the three spare bits of its status register read
high. With the control register at its reset value, a read of `0x3bd`
returns `0x07`, and that is the value the `PAR87303 REG` test wants.
The port is the ISA parallel model with a flag that says no printer is
attached. Without the flag it still acts as a printer that is ready, as
it does on other machines.

## Z85230 ESCC

The Z85230 is the serial controller of ports 3 and 4. It answers at
`0x840`-`0x843`: channel B control and data, then channel A control and
data. The model is QEMU's ESCC one (`hw/char/escc.c`), aliased there as
a whole: its four bytes are in the same order as the board's ports, with
the channel in address bit 0 and the control port in bit 1. Its serial
clock, the `frequency` property, is 8 MHz.

The CIO and the two SCC channels share IRQ9 on the board, so their
three interrupt outputs meet in an OR gate. The pseudo IACK port at
`0x84f` answers for both chips: the CIO's vector when the CIO has a
pending interrupt, and the SCC's WR2 vector otherwise.

Two things were missing from the ESCC model and are added for this
board:

- The baud rate generator. It counts down from the time constant in
  WR12 and WR13 at the serial clock and reloads at zero. WR14 bits 7 to
  5 start it. Its zero count raises the external/status interrupt when
  WR15 bit 1 enables it, and a read of RR0 or RR15 clears it.
- The interrupt vector of a channel, which the pseudo IACK port needs.

`SCC ACCESS` passes. `SCC IRQ` passes too: the first interrupt has
vector 0x40 and the second has vector 0x41. Two things make the second
one arrive. The acknowledge ends the request (see above), and the model
clears the zero count when the firmware writes WR0 command 0x10, which
is "reset external/status interrupts". Without that command the SCC
holds IRQ9 high, and a level-triggered input would interrupt again at
once. With it the line drops in the handler and the next zero count of
the baud rate generator makes a new request.

## Z8536 CIO results

All four CIO tests pass: `Z8536 CNT`, `Z8536 LNK`, `Z8536 IRQ` and
`Z8536 REG`. Four things were wrong first:

- A read of the control port after a data cycle found no register
  selected and returned 0xff. The last register stays selected, so the
  read must return its value again.
- A port read must return the pin state, not the data register, and the
  data path polarity inverts the pins: the value read is the pin state
  after the polarity. Port B then reads 0x80, the fuse status the
  firmware looks for.
- The command and status registers have this order of bits: IUS is bit
  7, IE bit 6, IP bit 5, the error bit 4 and, for a counter, count in
  progress bit 3. A write carries a command in bits 7 to 5: 001 clears
  IP and IUS, 110 sets IE and 111 clears it. Bits 2 and 1 of a counter
  write are the trigger and gate commands, and they start the counter.
- The counter's timer callback never found its own counter, so a
  terminal count never set IP and no interrupt came out.

## The front panel

The front panel has six LEDs in this order: CHS (checkstop), BFL (board
failure), CPU and PCI (bus activity), FUS (power) and SYS (VMEbus system
controller). CHS and BFL are yellow and the other four are green. They
show in a window of their own, as the RS/6000 panel does.

BFL follows the BRDFAIL output of the Z8536 CIO, Port A bit 6, which
software sets; a high pin lights the LED. The model now sends the Port A
pins out as the `porta` GPIO lines of the CIO, and the machine wires bit
6 to the panel.

FUS and SYS are on while the board has power and is the VMEbus system
controller (J9 as shipped). CHS stays dark because the model has no
checkstop. The CPU light is on while the CPU runs, and the PCI light
while a SCSI disk or CD on the PCI bus moves data: the DBB and IRDY bus
signals themselves are not modelled.

## What is not modelled

- The VMEbus itself: no cycle reaches it, and the VMEchip2 DMA
  controller, its tick and watchdog timers and the arbiter do nothing.
- The board signals behind the Z8536 CIO port pins: the fuse status,
  the SCSI terminator status and control, the ABORT switch on PB7 and
  the modem control lines. The CIO itself is modelled (see below).
- The IDE interface of the PC87303: it is only a pair of chip selects
  and a buffer, and the board does not wire a disk to it.
- The ABORT and RESET switches, and the mezzanine module ID of the
  synchronous serial ports.
