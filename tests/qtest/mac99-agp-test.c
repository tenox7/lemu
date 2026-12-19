/*
 * QTest testcase for the graphics card in the AGP slot of mac99 (a Power
 * Mac G4, AGP Graphics), and for its default display, QEMU's VGA
 *
 * Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"

#define VENDOR_APPLE        0x106b
#define DEVICE_UNI_N_AGP    0x0020
#define VENDOR_ATI          0x1002
#define VENDOR_QEMU_VGA     0x1234
#define DEVICE_QEMU_VGA     0x1111

/* whether a bus of query-pci has a device with this PCI ID */
static bool bus_has(QList *devices, int vendor, int device)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(devices, e) {
        QDict *dev = qobject_to(QDict, qlist_entry_obj(e));
        QDict *id = qdict_get_qdict(dev, "id");

        if (qdict_get_int(id, "vendor") == vendor &&
            qdict_get_int(id, "device") == device) {
            return true;
        }
    }
    return false;
}

/*
 * Whether the card with this PCI ID is on the bus of the AGP host bridge,
 * the UniNorth AGP bridge (agp), or on another bus, and on one bus only
 */
static void check_card(const char *args, int vendor, int device, bool agp)
{
    QTestState *qts = qtest_init(args);
    QDict *resp = qtest_qmp(qts, "{ 'execute': 'query-pci' }");
    QList *buses = qdict_get_qlist(resp, "return");
    const QListEntry *e;
    int on_agp = 0, elsewhere = 0;

    QLIST_FOREACH_ENTRY(buses, e) {
        QDict *bus = qobject_to(QDict, qlist_entry_obj(e));
        QList *devices = qdict_get_qlist(bus, "devices");

        if (!bus_has(devices, vendor, device)) {
            continue;
        }
        if (bus_has(devices, VENDOR_APPLE, DEVICE_UNI_N_AGP)) {
            on_agp++;
        } else {
            elsewhere++;
        }
    }
    g_assert_cmpint(on_agp, ==, agp ? 1 : 0);
    g_assert_cmpint(elsewhere, ==, agp ? 0 : 1);
    qobject_unref(resp);
    qtest_quit(qts);
}

/* mac99's default display: QEMU's VGA on the PCI bus */
static void test_default_std(void)
{
    check_card("-M mac99", VENDOR_QEMU_VGA, DEVICE_QEMU_VGA, false);
}

/* the G4's card: a Rage 128 Pro in the AGP slot */
static void test_rage128(void)
{
    check_card("-M mac99 -vga ati", VENDOR_ATI, 0x5046, true);
}

/* a radeon given without a bus goes in the AGP slot too */
static void test_radeon(void)
{
    check_card("-M mac99 -vga none -device radeon",
               VENDOR_ATI, 0x5159, true);
}

/* so does a Rage 128 given with -device */
static void test_ati_vga(void)
{
    check_card("-M mac99 -vga none -device ati-vga",
               VENDOR_ATI, 0x5046, true);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    /* the G4 is mac99's default CPU on qemu-system-ppc */
    if (!strcmp(qtest_get_arch(), "ppc")) {
        qtest_add_func("/mac99-agp/default-std", test_default_std);
        qtest_add_func("/mac99-agp/rage128", test_rage128);
        if (qtest_has_device("radeon")) {
            qtest_add_func("/mac99-agp/radeon", test_radeon);
        }
        qtest_add_func("/mac99-agp/ati-vga", test_ati_vga);
    }
    return g_test_run();
}
