/*
 * QTest testcase for DMA through the MPC105 host bridge
 *
 * A DEC 21041 in a BeBox reads a setup frame from RAM and gives its
 * descriptor back. The card only takes its descriptors from RAM.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "hw/net/tulip.h"

#define PCI_IO          0x80000000
#define PCI_RAM         0x80000000      /* RAM, as the cards see it */
#define NIC_DEVFN       (0x0e << 3)
#define NIC_IO          0x1000
#define DESC            0x10000
#define SETUP_FRAME     0x11000

static void writel_le(QTestState *s, uint64_t addr, uint32_t val)
{
    val = cpu_to_le32(val);
    qtest_memwrite(s, addr, &val, 4);
}

static uint32_t readl_le(QTestState *s, uint64_t addr)
{
    uint32_t val;

    qtest_memread(s, addr, &val, 4);
    return le32_to_cpu(val);
}

static void config_write(QTestState *s, int devfn, int reg, uint32_t val)
{
    writel_le(s, PCI_IO + 0xcf8, 0x80000000 | devfn << 8 | reg);
    writel_le(s, PCI_IO + 0xcfc, val);
}

static void test_descriptor_dma(void)
{
    QTestState *s = qtest_init("-M bebox -m 32 -nic none "
                               "-device tulip-21041,addr=0e");

    /* Bank 0 is 32 MiB at 0, and on */
    config_write(s, 0, 0x80, 0);
    config_write(s, 0, 0x90, 0x1f);
    config_write(s, 0, 0xa0, 1);
    config_write(s, 0, 0xf0, 0x00080000);
    writel_le(s, DESC, 0x12345678);
    g_assert_cmphex(readl_le(s, DESC), ==, 0x12345678);

    config_write(s, NIC_DEVFN, 0x10, NIC_IO | 1);
    config_write(s, NIC_DEVFN, 0x04, 5);

    writel_le(s, DESC, TDES0_OWN);
    writel_le(s, DESC + 4, TDES1_SET | 192);
    writel_le(s, DESC + 8, PCI_RAM + SETUP_FRAME);
    writel_le(s, DESC + 12, 0);
    writel_le(s, PCI_IO + NIC_IO + 0x20, PCI_RAM + DESC);
    writel_le(s, PCI_IO + NIC_IO + 0x30, CSR6_ST);

    g_assert_cmphex(readl_le(s, DESC) & TDES0_OWN, ==, 0);
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/mpc105/descriptor-dma", test_descriptor_dma);
    return g_test_run();
}
