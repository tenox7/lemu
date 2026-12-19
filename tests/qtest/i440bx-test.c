/*
 * qtest of the 440BX AGPset machine (pc-i440bx)
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The IDs of the 82443BX host bridge, its PCI-to-AGP bridge and the PIIX4,
 * the AGP registers, the sizing of the AGP aperture (APBASE), and the GART:
 * CPU reads and writes through the aperture reach the RAM pages its table
 * (ATTBASE) names, again after the table changes and a GTLB flush, and so
 * do the reads and writes of a bus master in the AGP slot.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "libqos/pci.h"
#include "libqos/pci-pc.h"
#include "hw/pci/pci_regs.h"

#define NBXCFG          0x50
#define AGP_CAP         0xa0
#define AGPCTRL         0xb0
#define APSIZE          0xb4
#define ATTBASE         0xb8

#define APBASE_ADDR     0xe0000000u     /* where the test maps the aperture */
#define GATT            0x00100000u     /* the table, in RAM */
#define PAGE0           0x00200000u     /* what the aperture pages map to */
#define PAGE1           0x00300000u
#define PAGE2           0x00500000u
#define PAGE0_NEW       0x00600000u
#define DMA_CHECK       0x00700000u

/* the AGP slot: the bridge's secondary bus 1 and a window for its card */
#define AGP_DEVFN       QPCI_DEVFN(0x20, 0)     /* bus 1, device 0 */
#define AGP_MMIO        0xfe000000u

static QPCIDevice *find(QPCIBus *bus, int devfn)
{
    QPCIDevice *dev = qpci_device_find(bus, devfn);

    g_assert(dev);
    return dev;
}

static void check_ids(QPCIBus *bus, int devfn, uint16_t device,
                      uint16_t class)
{
    QPCIDevice *dev = find(bus, devfn);

    g_assert_cmphex(qpci_config_readw(dev, PCI_VENDOR_ID), ==, 0x8086);
    g_assert_cmphex(qpci_config_readw(dev, PCI_DEVICE_ID), ==, device);
    g_assert_cmphex(qpci_config_readw(dev, PCI_CLASS_DEVICE), ==, class);
    g_free(dev);
}

static void test_ids(void)
{
    QTestState *qts = qtest_init("-machine pc-i440bx -nodefaults");
    QPCIBus *bus = qpci_new_pc(qts, NULL);
    QPCIDevice *host, *agp;

    check_ids(bus, QPCI_DEVFN(0, 0), 0x7190, 0x0600);
    check_ids(bus, QPCI_DEVFN(1, 0), 0x7191, 0x0604);
    check_ids(bus, QPCI_DEVFN(7, 0), 0x7110, 0x0601);
    check_ids(bus, QPCI_DEVFN(7, 1), 0x7111, 0x0101);
    check_ids(bus, QPCI_DEVFN(7, 2), 0x7112, 0x0c03);
    check_ids(bus, QPCI_DEVFN(7, 3), 0x7113, 0x0680);

    host = find(bus, QPCI_DEVFN(0, 0));
    g_assert_cmphex(qpci_config_readb(host, PCI_REVISION_ID), ==, 0x03);
    /* the AGP capability: AGP 1.0, 1x and 2x, side band, 32 requests */
    g_assert(qpci_config_readw(host, PCI_STATUS) & PCI_STATUS_CAP_LIST);
    g_assert_cmphex(qpci_config_readb(host, PCI_CAPABILITY_LIST), ==,
                    AGP_CAP);
    g_assert_cmphex(qpci_config_readb(host, AGP_CAP), ==, PCI_CAP_ID_AGP);
    g_assert_cmphex(qpci_config_readb(host, AGP_CAP + 2), ==, 0x10);
    g_assert_cmphex(qpci_config_readl(host, AGP_CAP + 4), ==, 0x1f000203);
    /* the AGP command register takes the enable, the rate and SBA */
    qpci_config_writel(host, AGP_CAP + 8, 0xffffffff);
    g_assert_cmphex(qpci_config_readl(host, AGP_CAP + 8), ==, 0x00000303);
    /* PAM and SMRAM are where the i440FX has them */
    g_assert_cmphex(qpci_config_readb(host, 0x72), ==, 0x02);
    /* the default aperture of 64 MiB */
    g_assert_cmphex(qpci_config_readb(host, APSIZE), ==, 0x30);
    /* ATTBASE keeps the 4 KiB page, AGPCTRL the GTLB enable */
    qpci_config_writel(host, ATTBASE, 0x12345fff);
    g_assert_cmphex(qpci_config_readl(host, ATTBASE), ==, 0x12345000);
    qpci_config_writel(host, AGPCTRL, 0x2280);
    g_assert_cmphex(qpci_config_readl(host, AGPCTRL), ==, 0x80);

    agp = find(bus, QPCI_DEVFN(1, 0));
    g_assert_cmphex(qpci_config_readb(agp, PCI_HEADER_TYPE) & 0x7f, ==,
                    PCI_HEADER_TYPE_BRIDGE);

    g_free(agp);
    g_free(host);
    qpci_free_pc(bus);
    qtest_quit(qts);
}

/* APBASE sizes to the aperture, as APSIZE says */
static void check_apbase(const char *args, uint32_t mask, uint8_t apsize)
{
    g_autofree char *cmd = g_strdup_printf("-machine pc-i440bx -nodefaults %s",
                                           args);
    QTestState *qts = qtest_init(cmd);
    QPCIBus *bus = qpci_new_pc(qts, NULL);
    QPCIDevice *host = find(bus, QPCI_DEVFN(0, 0));

    g_assert_cmphex(qpci_config_readb(host, APSIZE), ==, apsize);
    qpci_config_writel(host, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(qpci_config_readl(host, PCI_BASE_ADDRESS_0), ==,
                    mask | PCI_BASE_ADDRESS_MEM_PREFETCH);

    g_free(host);
    qpci_free_pc(bus);
    qtest_quit(qts);
}

static void test_apbase(void)
{
    check_apbase("", 0xfc000000, 0x30);
    check_apbase("-global i440BX.aperture-size=32M", 0xfe000000, 0x38);
    check_apbase("-global i440BX.aperture-size=256M", 0xf0000000, 0x00);
}

/* Maps the aperture at APBASE_ADDR with its table at GATT */
static QPCIDevice *gart_setup(QTestState *qts, QPCIBus *bus)
{
    QPCIDevice *host = find(bus, QPCI_DEVFN(0, 0));

    qpci_config_writel(host, PCI_BASE_ADDRESS_0, APBASE_ADDR);
    qpci_config_writew(host, PCI_COMMAND, PCI_COMMAND_MEMORY);
    qpci_config_writel(host, ATTBASE, GATT);
    qpci_config_writel(host, AGPCTRL, 0x80);
    qpci_config_writew(host, NBXCFG, qpci_config_readw(host, NBXCFG) |
                       (1 << 9));

    /* pages 0, 1 and 2 of the aperture; the GATT entries are valid (bit 0) */
    qtest_writel(qts, GATT + 0, PAGE0 | 1);
    qtest_writel(qts, GATT + 4, PAGE1 | 1);
    qtest_writel(qts, GATT + 8, PAGE2 | 1);
    return host;
}

static void gtlb_flush(QPCIDevice *host)
{
    /* as Linux's agpgart does it */
    qpci_config_writel(host, AGPCTRL, 0x2200);
    qpci_config_writel(host, AGPCTRL, 0x2280);
}

static void test_gart(void)
{
    QTestState *qts = qtest_init("-machine pc-i440bx -nodefaults -m 128M");
    QPCIBus *bus = qpci_new_pc(qts, NULL);
    QPCIDevice *host = gart_setup(qts, bus);
    uint8_t buf[16];
    int i;

    /* reads through the aperture */
    qtest_writel(qts, PAGE0 + 0x10, 0x11223344);
    qtest_writel(qts, PAGE1 + 0x20, 0x55667788);
    qtest_writel(qts, PAGE2 + 0xffc, 0x99aabbcc);
    g_assert_cmphex(qtest_readl(qts, APBASE_ADDR + 0x10), ==, 0x11223344);
    g_assert_cmphex(qtest_readl(qts, APBASE_ADDR + 0x1020), ==, 0x55667788);
    g_assert_cmphex(qtest_readl(qts, APBASE_ADDR + 0x2ffc), ==, 0x99aabbcc);
    g_assert_cmphex(qtest_readb(qts, APBASE_ADDR + 0x1021), ==, 0x77);

    /* writes through the aperture */
    qtest_writel(qts, APBASE_ADDR + 0x2008, 0xcafef00d);
    g_assert_cmphex(qtest_readl(qts, PAGE2 + 0x8), ==, 0xcafef00d);
    qtest_writeq(qts, APBASE_ADDR + 0x1100, 0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(qts, PAGE1 + 0x100), ==,
                    0x0123456789abcdefULL);

    /* a block that runs from one page into the next */
    for (i = 0; i < sizeof(buf); i++) {
        buf[i] = i + 1;
    }
    qtest_memwrite(qts, APBASE_ADDR + 0x1ff8, buf, sizeof(buf));
    g_assert_cmphex(qtest_readl(qts, PAGE1 + 0xff8), ==, 0x04030201);
    g_assert_cmphex(qtest_readl(qts, PAGE2 + 0x4), ==, 0x100f0e0d);

    /* a new table entry, then a GTLB flush: page 0 moves */
    qtest_writel(qts, PAGE0_NEW + 0x10, 0xdeadbeef);
    qtest_writel(qts, GATT + 0, PAGE0_NEW | 1);
    gtlb_flush(host);
    g_assert_cmphex(qtest_readl(qts, APBASE_ADDR + 0x10), ==, 0xdeadbeef);
    /* the table somewhere else, then a flush */
    qtest_writel(qts, GATT + 0x1000, PAGE0 | 1);
    qpci_config_writel(host, ATTBASE, GATT + 0x1000);
    gtlb_flush(host);
    g_assert_cmphex(qtest_readl(qts, APBASE_ADDR + 0x10), ==, 0x11223344);

    /* the aperture moves with APBASE */
    qpci_config_writel(host, PCI_BASE_ADDRESS_0, APBASE_ADDR + 0x4000000);
    g_assert_cmphex(qtest_readl(qts, APBASE_ADDR + 0x4000010), ==, 0x11223344);

    g_free(host);
    qpci_free_pc(bus);
    qtest_quit(qts);
}

/* edu's DMA: cnt bytes from src to dst, one of them its buffer at 0x40000 */
static void edu_dma(QTestState *qts, uint64_t src, uint64_t dst,
                    uint64_t cnt, bool to_pci)
{
    qtest_writeq(qts, AGP_MMIO + 0x80, src);
    qtest_writeq(qts, AGP_MMIO + 0x88, dst);
    qtest_writeq(qts, AGP_MMIO + 0x90, cnt);
    qtest_writeq(qts, AGP_MMIO + 0x98, to_pci ? 3 : 1);
    qtest_clock_step(qts, 200 * 1000 * 1000);
    g_assert_cmphex(qtest_readq(qts, AGP_MMIO + 0x98) & 1, ==, 0);
}

static void test_agp_bus_master(void)
{
    QTestState *qts;
    QPCIBus *bus;
    QPCIDevice *host, *bridge, *card;

    if (!qtest_has_device("edu")) {
        g_test_skip("no edu device to do the DMA");
        return;
    }
    qts = qtest_init("-machine pc-i440bx -nodefaults -m 128M "
                     "-device edu,bus=agp.0,dma_mask=0xffffffff");
    bus = qpci_new_pc(qts, NULL);
    host = gart_setup(qts, bus);

    /* the AGP bridge: bus 1 behind it, a memory window, bus mastering */
    bridge = find(bus, QPCI_DEVFN(1, 0));
    qpci_config_writeb(bridge, PCI_PRIMARY_BUS, 0);
    qpci_config_writeb(bridge, PCI_SECONDARY_BUS, 1);
    qpci_config_writeb(bridge, PCI_SUBORDINATE_BUS, 1);
    qpci_config_writew(bridge, PCI_MEMORY_BASE, AGP_MMIO >> 16);
    qpci_config_writew(bridge, PCI_MEMORY_LIMIT, AGP_MMIO >> 16);
    qpci_config_writew(bridge, PCI_COMMAND,
                       PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);

    /* the card in the AGP slot */
    card = find(bus, AGP_DEVFN);
    g_assert_cmphex(qpci_config_readw(card, PCI_DEVICE_ID), ==, 0x11e8);
    qpci_config_writel(card, PCI_BASE_ADDRESS_0, AGP_MMIO);
    qpci_config_writew(card, PCI_COMMAND,
                       PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    g_assert_cmphex(qtest_readl(qts, AGP_MMIO), ==, 0x010000ed);

    /* the card reads page 1 through the aperture... */
    qtest_writel(qts, PAGE1 + 0x40, 0x600dcafe);
    qtest_writel(qts, PAGE1 + 0x44, 0x0badf00d);
    edu_dma(qts, APBASE_ADDR + 0x1040, 0x40000, 8, false);
    /* ...and writes it to RAM, and through the aperture to page 2 */
    edu_dma(qts, 0x40000, DMA_CHECK, 8, true);
    g_assert_cmphex(qtest_readl(qts, DMA_CHECK), ==, 0x600dcafe);
    g_assert_cmphex(qtest_readl(qts, DMA_CHECK + 4), ==, 0x0badf00d);
    edu_dma(qts, 0x40000, APBASE_ADDR + 0x2080, 8, true);
    g_assert_cmphex(qtest_readl(qts, PAGE2 + 0x80), ==, 0x600dcafe);
    g_assert_cmphex(qtest_readl(qts, PAGE2 + 0x84), ==, 0x0badf00d);

    /* after a table change and a flush, the card sees the new page */
    qtest_writel(qts, PAGE0_NEW + 0x40, 0x5eed5eed);
    qtest_writel(qts, GATT + 4, PAGE0_NEW | 1);
    gtlb_flush(host);
    edu_dma(qts, APBASE_ADDR + 0x1040, 0x40000, 4, false);
    edu_dma(qts, 0x40000, DMA_CHECK + 0x100, 4, true);
    g_assert_cmphex(qtest_readl(qts, DMA_CHECK + 0x100), ==, 0x5eed5eed);

    g_free(card);
    g_free(bridge);
    g_free(host);
    qpci_free_pc(bus);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/i440bx/ids", test_ids);
    qtest_add_func("/i440bx/apbase", test_apbase);
    qtest_add_func("/i440bx/gart", test_gart);
    qtest_add_func("/i440bx/agp-bus-master", test_agp_bus_master);

    return g_test_run();
}
