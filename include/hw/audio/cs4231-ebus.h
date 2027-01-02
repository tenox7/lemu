/*
 * The Ultra 5/10's CS4231 on the PCIO ebus, with its two ebus DMA engines
 *
 * Copyright (c) 2026 Hans Christian Winther-Sorensen
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_AUDIO_CS4231_EBUS_H
#define HW_AUDIO_CS4231_EBUS_H

/*
 * A sysbus device with four MMIO regions, for the board to map in the
 * ebus: 0 the codec (0x100), 1 the playback DMA engine (0x10), 2 the
 * capture DMA engine (0x10), 3 the auxio register (4); and two
 * interrupts, 0 capture and 1 playback (the node's "interrupts" 1 and
 * 2). Its DMA goes through the address space of the PCI device in its
 * "pci-dev" link, the ebus.
 */
#define TYPE_CS4231_EBUS "sun-CS4231-ebus"

#define CS4231_EBUS_MMIO_CODEC  0
#define CS4231_EBUS_MMIO_PDMA   1
#define CS4231_EBUS_MMIO_CDMA   2
#define CS4231_EBUS_MMIO_AUXIO  3

#define CS4231_EBUS_IRQ_CAPTURE 0
#define CS4231_EBUS_IRQ_PLAY    1

#endif
