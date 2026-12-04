/*
 * QTest testcase for the graphics card in the AGP slot of mac99 (a Power
 * Mac G4, AGP Graphics)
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
 * the UniNorth AGP bridge, and not on another bus
 */
static void check_agp_card(const char *args, int device)
{
    QTestState *qts = qtest_init(args);
    QDict *resp = qtest_qmp(qts, "{ 'execute': 'query-pci' }");
    QList *buses = qdict_get_qlist(resp, "return");
    const QListEntry *e;
    int on_agp = 0, elsewhere = 0;

    QLIST_FOREACH_ENTRY(buses, e) {
        QDict *bus = qobject_to(QDict, qlist_entry_obj(e));
        QList *devices = qdict_get_qlist(bus, "devices");

        if (!bus_has(devices, VENDOR_ATI, device)) {
            continue;
        }
        if (bus_has(devices, VENDOR_APPLE, DEVICE_UNI_N_AGP)) {
            on_agp++;
        } else {
            elsewhere++;
        }
    }
    g_assert_cmpint(on_agp, ==, 1);
    g_assert_cmpint(elsewhere, ==, 0);
    qobject_unref(resp);
    qtest_quit(qts);
}

/* the default card of the G4: a Rage 128 Pro in the AGP slot */
static void test_default_rage128(void)
{
    check_agp_card("-M mac99", 0x5046);
}

/* a radeon given without a bus goes in the AGP slot too */
static void test_radeon(void)
{
    check_agp_card("-M mac99 -vga none -device radeon", 0x5159);
}

/* so does a Rage 128 given with -device */
static void test_ati_vga(void)
{
    check_agp_card("-M mac99 -vga none -device ati-vga", 0x5046);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    /* the G4 and its AGP bus are mac99's default on qemu-system-ppc */
    if (!strcmp(qtest_get_arch(), "ppc")) {
        qtest_add_func("/mac99-agp/default-rage128", test_default_rage128);
        if (qtest_has_device("radeon")) {
            qtest_add_func("/mac99-agp/radeon", test_radeon);
        }
        qtest_add_func("/mac99-agp/ati-vga", test_ati_vga);
    }
    return g_test_run();
}
