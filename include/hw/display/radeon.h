/*
 * ATI Radeon (R100 and R200): what machines and firmware glue may use
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_DISPLAY_RADEON_H
#define HW_DISPLAY_RADEON_H

#include "hw/pci/pci_device.h"

#define TYPE_RADEON "radeon"

#ifndef PCI_VENDOR_ID_ATI
#define PCI_VENDOR_ID_ATI 0x1002
#endif

/* the card got no romfile=: its ROM is QEMU's vgabios-ati.bin */
bool radeon_has_default_rom(PCIDevice *dev);

/* a 32-bit write to the register aperture, as the card's own BIOS would */
void radeon_reg_write(PCIDevice *dev, uint32_t addr, uint32_t val);

#endif /* HW_DISPLAY_RADEON_H */
