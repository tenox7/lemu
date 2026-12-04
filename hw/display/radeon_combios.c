/*
 * ATI Radeon (R100 and R200): the BIOS tables of ATI's own VGA BIOS
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/*
 * ATI's drivers do not take the clocks, the memory and the outputs from the
 * chip: they read them from tables in the card's VGA BIOS (the "COMBIOS" of
 * the R100 and R200, as XFree86's radeon driver calls it). ATI's ROMs have
 * "761295520" at 0x30 and, at 0x48, the offset of a header that points to
 * the tables. QEMU's VGA BIOS (SeaVGABIOS) has none, so drivers such as
 * ATI's for Windows 98 see no PLL and no memory and refuse most modes.
 * radeon_combios_install() appends the tables past the end of that ROM:
 * one CRT on the primary DAC, a 27 MHz reference and the memory the card
 * has. The layout of the tables is the one of hw/ia64/hp_int10.c, which
 * makes them for the HP machines' own ROM.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "radeon_int.h"

#define COMBIOS_SIGNATURE_OFF   0x30
#define COMBIOS_HEADER_PTR      0x48

/* offsets in the appended block */
#define CB_HEADER       0x000   /* 0x60 bytes */
#define CB_INIT         0x060   /* empty init tables: 16 zero bytes */
#define CB_SUPPORT      0x070   /* 12 bytes */
#define CB_MISC         0x07c   /* 2 bytes */
#define CB_CONNECTOR    0x080   /* 6 bytes, then a 0 end */
#define CB_PLL          0x090   /* 0x46 bytes */
#define CB_MEM_PREFIX   0x0e0   /* 3 bytes before the memory config */
#define CB_MEM_CONFIG   0x0e3   /* 6 bytes */
#define CB_SIZE         0x100

static void combios_clock_range(uint8_t *pll, size_t offset,
                                uint16_t reference, uint16_t divider,
                                uint32_t minimum, uint32_t maximum)
{
    stw_le_p(pll + offset, reference);
    stw_le_p(pll + offset + 2, divider);
    stl_le_p(pll + offset + 4, minimum);
    stl_le_p(pll + offset + 8, maximum);
}

static uint8_t combios_sum(const uint8_t *p, size_t len)
{
    uint8_t sum = 0;

    while (len--) {
        sum += *p++;
    }
    return sum;
}

bool radeon_combios_install(RadeonState *s, uint8_t *rom, uint64_t rom_size)
{
    static const uint8_t connector[] = { 0x11, 0x11, 0x00, 0x23, 0x00, 0x00 };
    PCIDevice *dev = PCI_DEVICE(s);
    uint32_t image = rom[2] * 512, base, len;
    uint32_t memory_mb = MIN(s->vga.vram_size_mb, 256U);
    uint16_t clock = s->dev_id == PCI_DEVICE_ID_ATI_RADEON_ES1000 ?
                     20000 : 16600;
    uint8_t *h, *pll;

    static const uint8_t empty[16];
    uint32_t pcir;

    /*
     * Only QEMU's SeaVGABIOS for ATI: its 0x30 is empty and its 0x48 points
     * at the empty 0x50. Other ROMs (a card's own, the HP machines') have
     * their own tables, or none on purpose.
     */
    if (rom_size < 0x200 || rom[0] != 0x55 || rom[1] != 0xaa ||
        memcmp(rom + COMBIOS_SIGNATURE_OFF, empty, sizeof(empty)) ||
        lduw_le_p(rom + COMBIOS_HEADER_PTR) != 0x50) {
        return false;
    }
    pcir = lduw_le_p(rom + 0x18);
    if (pcir + 0x18 > image || memcmp(rom + pcir, "PCIR", 4)) {
        return false;
    }
    /* the tables go on whole 512 byte blocks after the image */
    base = image;
    len = ROUND_UP(image + CB_SIZE, 512);
    if (len > rom_size || len / 512 > 0xff) {
        return false;
    }
    memset(rom + base, 0, len - base);
    h = rom + base + CB_HEADER;
    pll = rom + base + CB_PLL;

    memcpy(rom + COMBIOS_SIGNATURE_OFF, "761295520", 9);
    stw_le_p(rom + COMBIOS_HEADER_PTR, base + CB_HEADER);

    h[0] = 8;           /* header revision */
    h[1] = 0xa0;
    stw_le_p(h + 0x06, 0x60);
    stw_le_p(h + 0x0c, base + CB_INIT);
    stw_le_p(h + 0x14, base + CB_SUPPORT);
    stw_le_p(h + 0x1c, pci_get_word(dev->config + PCI_SUBSYSTEM_VENDOR_ID));
    stw_le_p(h + 0x1e, pci_get_word(dev->config + PCI_SUBSYSTEM_ID));
    stw_le_p(h + 0x30, base + CB_PLL);
    stw_le_p(h + 0x46, base + CB_INIT);
    stw_le_p(h + 0x48, base + CB_MEM_CONFIG);
    stw_le_p(h + 0x4e, base + CB_INIT);
    stw_le_p(h + 0x50, base + CB_CONNECTOR);     /* one CRT, primary DAC */
    stw_le_p(h + 0x52, base + CB_INIT);
    stw_le_p(h + 0x5e, base + CB_MISC);
    memcpy(rom + base + CB_CONNECTOR, connector, sizeof(connector));

    /* the memory: revision 1, in 2 MiB units */
    rom[base + CB_MEM_PREFIX] = 3;
    rom[base + CB_MEM_PREFIX + 2] = 1;
    rom[base + CB_MEM_CONFIG] = memory_mb / 2;
    rom[base + CB_MEM_CONFIG + 1] = 0x25;
    rom[base + CB_MEM_CONFIG + 3] = 1;
    rom[base + CB_MEM_CONFIG + 5] = 0xff;

    /* the PLLs: 27 MHz reference, memory and engine clocks */
    pll[0] = 0x0a;
    pll[1] = 0x46;
    pll[2] = 3;
    pll[3] = 3;
    stw_le_p(pll + 0x04, s->dev_id == PCI_DEVICE_ID_ATI_RADEON_ES1000 ?
             0x05ee : 0x05a6);
    stw_le_p(pll + 0x06, s->dev_id == PCI_DEVICE_ID_ATI_RADEON_ES1000 ?
             0x05e6 : 0x059e);
    stw_le_p(pll + 0x08, clock);
    stw_le_p(pll + 0x0a, clock);
    pll[0x0c] = 3;
    pll[0x0d] = 12;
    combios_clock_range(pll, 0x0e, 2700, 60, 12000, 35000);
    combios_clock_range(pll, 0x1a, 2700, 12, 20000, 40000);
    combios_clock_range(pll, 0x26, 2700, 12, 20000, 40000);
    pll[0x32] = 1;
    pll[0x33] = 0x12;
    stw_le_p(pll + 0x34, 2700);
    stl_le_p(pll + 0x36, 40);
    stl_le_p(pll + 0x3a, 3000);
    stl_le_p(pll + 0x3e, 12000);
    stl_le_p(pll + 0x42, 35000);

    /* the longer image, whose last byte makes its sum 0 */
    rom[2] = len / 512;
    stw_le_p(rom + pcir + 0x10, len / 512);
    rom[len - 1] = 0;
    rom[len - 1] = -combios_sum(rom, len);
    return true;
}
