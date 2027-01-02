/*
 * QTest: reading the VGA attribute address register at 0x3c0
 *
 * The attribute controller has one port for its address and its data
 * writes (0x3c0), steered by a flip-flop that a read of input status 1
 * (0x3da) resets to the address state. The address register, with the
 * palette address source bit (0x20) that turns the display on, reads back
 * at 0x3c0 whatever the state of the flip-flop, and the read does not
 * toggle it. The Incredible Machine saves the address that way right
 * after writing an index, in the data state, and writes the saved value
 * back when it has loaded the palette: a read of 0 there blanks the
 * screen for good.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define VGA_ATT_W       0x3c0   /* attribute address/data write */
#define VGA_ATT_R       0x3c1   /* attribute data read */
#define VGA_MIS_W       0x3c2   /* miscellaneous output write */
#define VGA_IS1_RC      0x3da   /* input status 1, colour */

#define AR_PAS          0x20    /* palette address source */
#define AR_MODE         0x10    /* attribute mode control register */
#define AR_OVERSCAN     0x11    /* overscan colour register */

typedef struct {
    const char *name;
    const char *machine;
    const char *device;
} VgaCase;

static const VgaCase cases[] = {
    { "std", "pc", "VGA" },
    { "isa", "pc", "isa-vga" },
    { "cirrus", "pc", "cirrus-vga" },
    { "vmware", "pc", "vmware-svga" },
};

static QTestState *start(const VgaCase *c)
{
    QTestState *qts = qtest_initf("-machine %s -vga none -device %s",
                                  c->machine, c->device);

    /* colour mode: input status 1 at 0x3da (no BIOS runs under qtest) */
    qtest_outb(qts, VGA_MIS_W, 0x67);
    return qts;
}

/* Reset the flip-flop to the address state. */
static void reset_flip_flop(QTestState *qts)
{
    qtest_inb(qts, VGA_IS1_RC);
}

/*
 * 0x3c0 returns the index with the palette address source bit in both
 * flip-flop states, and a read of it leaves the flip-flop where it was.
 */
static void test_read_index(const void *data)
{
    const VgaCase *c = data;
    QTestState *qts = start(c);

    reset_flip_flop(qts);
    qtest_outb(qts, VGA_ATT_W, AR_PAS | AR_OVERSCAN);       /* now data */
    g_assert_cmphex(qtest_inb(qts, VGA_ATT_W), ==, AR_PAS | AR_OVERSCAN);
    g_assert_cmphex(qtest_inb(qts, VGA_ATT_W), ==, AR_PAS | AR_OVERSCAN);

    /* still in the data state: this write is the overscan colour */
    qtest_outb(qts, VGA_ATT_W, 0x5a);                        /* now address */
    g_assert_cmphex(qtest_inb(qts, VGA_ATT_R), ==, 0x5a);
    g_assert_cmphex(qtest_inb(qts, VGA_ATT_W), ==, AR_PAS | AR_OVERSCAN);

    /* and in the address state this write is an index */
    qtest_outb(qts, VGA_ATT_W, AR_PAS | AR_MODE);           /* now data */
    g_assert_cmphex(qtest_inb(qts, VGA_ATT_W), ==, AR_PAS | AR_MODE);

    /* without the palette address source bit */
    reset_flip_flop(qts);
    qtest_outb(qts, VGA_ATT_W, 0x05);
    g_assert_cmphex(qtest_inb(qts, VGA_ATT_W), ==, 0x05);
    qtest_outb(qts, VGA_ATT_W, 0x15);                        /* palette 5 */
    g_assert_cmphex(qtest_inb(qts, VGA_ATT_R), ==, 0x15);
    g_assert_cmphex(qtest_inb(qts, VGA_ATT_W), ==, 0x05);

    qtest_quit(qts);
}

/*
 * The Incredible Machine's palette load: save the address after writing
 * an index (in the data state), load the palette registers (the game
 * loads 15 to 1, here all 16), write the saved address back. The palette
 * address source bit must survive.
 */
static void test_palette_load(const void *data)
{
    const VgaCase *c = data;
    QTestState *qts = start(c);
    uint8_t saved;
    int i;

    reset_flip_flop(qts);
    qtest_outb(qts, VGA_ATT_W, AR_PAS);                     /* display on */
    saved = qtest_inb(qts, VGA_ATT_W);                      /* data state */
    g_assert_cmphex(saved, ==, AR_PAS);

    for (i = 0; i < 16; i++) {
        reset_flip_flop(qts);
        qtest_outb(qts, VGA_ATT_W, i);
        qtest_outb(qts, VGA_ATT_W, 0x3f - i);
    }

    reset_flip_flop(qts);
    qtest_outb(qts, VGA_ATT_W, saved);
    g_assert_cmphex(qtest_inb(qts, VGA_ATT_W) & AR_PAS, ==, AR_PAS);
    reset_flip_flop(qts);
    g_assert_cmphex(qtest_inb(qts, VGA_ATT_W) & AR_PAS, ==, AR_PAS);

    /* the palette registers took the values (read with PAS clear) */
    for (i = 0; i < 16; i++) {
        reset_flip_flop(qts);
        qtest_outb(qts, VGA_ATT_W, i);
        g_assert_cmphex(qtest_inb(qts, VGA_ATT_R), ==, 0x3f - i);
    }

    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    size_t i;

    g_test_init(&argc, &argv, NULL);

    for (i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *read_name = NULL;
        g_autofree char *load_name = NULL;

        if (!qtest_has_machine(cases[i].machine) ||
            !qtest_has_device(cases[i].device)) {
            continue;
        }
        read_name = g_strdup_printf("vga-ar-index/%s/read", cases[i].name);
        load_name = g_strdup_printf("vga-ar-index/%s/palette-load",
                                    cases[i].name);
        qtest_add_data_func(read_name, &cases[i], test_read_index);
        qtest_add_data_func(load_name, &cases[i], test_palette_load);
    }

    return g_test_run();
}
