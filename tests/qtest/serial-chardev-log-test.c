/*
 * QTest: a 16550 on a socket chardev with a logfile, its peer not reading
 *
 * The UART writes one byte at a time.  When the peer stops reading, the
 * socket's send buffer fills and the backend answers EAGAIN; the UART keeps
 * the byte in its transmit shift register and sends it again from a watch
 * once the socket can take it.  The logfile has to show every byte once,
 * as the peer gets it: the byte that met EAGAIN was logged a second time.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include <sys/socket.h>
#include <sys/un.h>
#include "libqtest.h"

#define COM1        0x3f8
#define UART_LSR    5
#define LSR_THRE    0x20
#define LSR_TEMT    0x40

/*
 * Enough 1-byte writes to fill a unix socket's send buffer: Linux counts
 * hundreds of bytes for each, macOS counts the bytes and takes 8 KiB
 */
#define NBYTES      16384

static uint8_t pattern(int i)
{
    return 'A' + i % 26;
}

static size_t drain(int fd, uint8_t *got, size_t have, size_t max)
{
    for (;;) {
        ssize_t n = recv(fd, got + have, max - have, MSG_DONTWAIT);
        if (n <= 0) {
            return have;
        }
        have += n;
    }
}

static void test_log_no_doubles(void)
{
    g_autofree char *dir = g_dir_make_tmp("qtest-serial-log-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "sock", NULL);
    g_autofree char *logf = g_build_filename(dir, "log", NULL);
    g_autofree uint8_t *got = g_malloc0(NBYTES * 2);
    g_autofree gchar *logged = NULL;
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    size_t have = 0, loglen = 0;
    int lsock, fd, i, polls;
    gboolean blocked = FALSE;
    QTestState *qts;

    g_assert_nonnull(dir);
    lsock = socket(AF_UNIX, SOCK_STREAM, 0);
    g_assert_cmpint(lsock, >=, 0);
    g_strlcpy(addr.sun_path, sock, sizeof(addr.sun_path));
    g_assert_cmpint(bind(lsock, (struct sockaddr *)&addr, sizeof(addr)), ==, 0);
    g_assert_cmpint(listen(lsock, 1), ==, 0);

    /* QEMU connects as a client while it starts: the test is the peer */
    qts = qtest_initf("-machine pc -nodefaults "
                      "-chardev socket,id=ser0,path=%s,logfile=%s "
                      "-serial chardev:ser0", sock, logf);
    fd = accept(lsock, NULL, NULL);
    g_assert_cmpint(fd, >=, 0);

    for (i = 0; i < NBYTES; i++) {
        /*
         * Wait for THRE as a guest's polled output does.  When the backend
         * is stuck the byte stays in THR: read what the peer has, which
         * lets the UART's watch send it.
         */
        for (polls = 0; !(qtest_inb(qts, COM1 + UART_LSR) & LSR_THRE);
             polls++) {
            blocked = TRUE;
            if (polls % 16 == 15) {
                have = drain(fd, got, have, NBYTES * 2);
            }
            g_assert_cmpint(polls, <, 100000);
        }
        qtest_outb(qts, COM1, pattern(i));
    }
    for (polls = 0; !(qtest_inb(qts, COM1 + UART_LSR) & LSR_TEMT) ||
         have < NBYTES; polls++) {
        have = drain(fd, got, have, NBYTES * 2);
        g_assert_cmpint(polls, <, 100000);
    }
    have = drain(fd, got, have, NBYTES * 2);

    /* the peer stalled the UART at least once, or this tests nothing */
    g_assert_true(blocked);
    g_assert_cmpuint(have, ==, NBYTES);
    for (i = 0; i < NBYTES; i++) {
        g_assert_cmpint(got[i], ==, pattern(i));
    }

    g_assert_true(g_file_get_contents(logf, &logged, &loglen, NULL));
    g_assert_cmpuint(loglen, ==, NBYTES);
    g_assert_cmpmem(logged, loglen, got, have);

    qtest_quit(qts);
    close(fd);
    close(lsock);
    unlink(sock);
    unlink(logf);
    rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/serial/chardev-log/no-doubles", test_log_no_doubles);
    return g_test_run();
}
