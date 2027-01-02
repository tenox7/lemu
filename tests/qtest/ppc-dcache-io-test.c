/*
 * QTest testcase for the PowerPC cache instructions on a device's registers
 *
 * dcbi, dcbst, dcbf and icbi must not read or write the device. A small
 * program in the 40p's ROM does them on the serial port's data register. A
 * write there sends a byte, and a read takes the byte that came in.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"

#define ROM_SIZE    (1 * 1024 * 1024)
#define RESET_PC    0x100           /* in the last MB, 0xfff00000 */

static const uint32_t code[] = {
    0x3c608000,     /*      lis     r3,0x8000       ISA I/O */
    0x606303f8,     /*      ori     r3,r3,0x3f8 */
    0x88830005,     /* 1:   lbz     r4,5(r3)        wait for a byte */
    0x70840001,     /*      andi.   r4,r4,1 */
    0x4182fff8,     /*      beq     1b */
    0x38800041,     /*      li      r4,'A' */
    0x98830000,     /*      stb     r4,0(r3) */
    0x7c001bac,     /*      dcbi    0,r3 */
    0x7c00186c,     /*      dcbst   0,r3 */
    0x7c0018ac,     /*      dcbf    0,r3 */
    0x7c001fac,     /*      icbi    0,r3 */
    0x88a30005,     /*      lbz     r5,5(r3) */
    0x38800042,     /*      li      r4,'B' */
    0x98830000,     /*      stb     r4,0(r3) */
    0x70a50001,     /*      andi.   r5,r5,1         is the byte still there? */
    0x4182000c,     /*      beq     2f */
    0x38800052,     /*      li      r4,'R' */
    0x98830000,     /*      stb     r4,0(r3) */
    0x3880002e,     /* 2:   li      r4,'.' */
    0x98830000,     /*      stb     r4,0(r3) */
    0x48000000,     /* 3:   b       3b */
};

static void test_dcache_io(void)
{
    g_autofree char *rom = g_malloc0(ROM_SIZE);
    g_autofree char *args = NULL;
    g_autofree char *path = NULL;
    GString *out = g_string_new(NULL);
    QTestState *qts;
    int fd, sock, i;
    char c;

    for (i = 0; i < ARRAY_SIZE(code); i++) {
        stl_be_p(rom + RESET_PC + i * 4, code[i]);
    }
    fd = g_file_open_tmp("ppc-dcache-XXXXXX", &path, NULL);
    g_assert(fd >= 0);
    g_assert(write(fd, rom, ROM_SIZE) == ROM_SIZE);
    close(fd);

    args = g_strdup_printf("-accel tcg -M 40p -vga none -nic none "
                           "-bios %s",
                           path);
    qts = qtest_init_with_serial(args, &sock);
    g_assert(write(sock, "x", 1) == 1);

    while (out->len < 64 && read(sock, &c, 1) == 1) {
        g_string_append_printf(out, c >= 32 && c < 127 ? "%c" : "<%02x>",
                               (uint8_t)c);
        if (c == '.') {
            break;
        }
    }
    /* "A<..>B": dcbi wrote to the device; no "R": one of them read it */
    g_assert_cmpstr(out->str, ==, "ABR.");

    close(sock);
    qtest_quit(qts);
    unlink(path);
    g_string_free(out, true);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/ppc/dcache-io", test_dcache_io);

    return g_test_run();
}
