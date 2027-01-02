/*
 * QTest: interrupt vectors between the two CPUs of the Sun Ultra 2
 *
 * Small programs in place of the boot PROM send vectors through ASI 0x77 and
 * take them through ASIs 0x49 and 0x7f, with interrupts off, and note in RAM
 * what they saw. Both CPUs start at the same instruction; the CPU's number in
 * ASI_UPA_CONFIG tells them apart.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "qobject/qdict.h"

#define PROM_SIZE       (1 * MiB)
#define PROM_START      0x20

/* the receive register and the queue behind it */
#define HELD            17
#define SENT            (HELD + 1)
/* one vector after the other, from CPU 0 to CPU 1 */
#define STREAM          4000

/* where the programs keep things in the RAM */
#define MID(n)          (0x700 + (n) * 8)       /* its number, plus 1 */
#define ABSENT          0x710   /* the status of a vector to no CPU, plus 1 */
#define READY           0x720   /* the vectors are sent */
#define GO              0x728   /* set by the test: take them */
#define DONE            0x730
#define STATUS          0x738   /* all of the stream's statuses, ORed */
#define WRONG           0x740   /* vectors not in their order */
#define LOG             0x800

#define G(n)            (n)
#define O(n)            (8 + (n))
#define OP3(op3, rd, rs1) ((3U << 30) | ((rd) << 25) | ((op3) << 19) | \
                           ((rs1) << 14))
#define ALU(op3, rs1, imm, rd) ((2U << 30) | ((rd) << 25) | ((op3) << 19) | \
                                ((rs1) << 14) | (1 << 13) | ((imm) & 0x1fff))
#define LDXA(rs1, asi, rd)      (OP3(0x1b, rd, rs1) | ((asi) << 5))
#define STXA(rd, rs1, asi)      (OP3(0x1e, rd, rs1) | ((asi) << 5))
#define LDX(rs1, imm, rd)       (OP3(0x0b, rd, rs1) | (1 << 13) | (imm))
#define STX(rd, rs1, imm)       (OP3(0x0e, rd, rs1) | (1 << 13) | (imm))
#define ADD(rs1, imm, rd)       ALU(0x00, rs1, imm, rd)
#define AND(rs1, imm, rd)       ALU(0x01, rs1, imm, rd)
#define OR(rs1, rs2, rd)        ((2U << 30) | ((rd) << 25) | (2 << 19) | \
                                 ((rs1) << 14) | (rs2))
#define SLLX(rs1, n, rd)        ALU(0x25, rs1, 0x1000 | (n), rd)
#define SRLX(rs1, n, rd)        ALU(0x26, rs1, 0x1000 | (n), rd)
#define TST(rs1, imm)           ALU(0x11, rs1, imm, 0)
#define CMP(rs1, imm)           ALU(0x14, rs1, imm, 0)
#define CMPR(rs1, rs2)          ((2U << 30) | (0x14 << 19) | ((rs1) << 14) | \
                                 (rs2))
#define BICC(cond, disp)        (((cond) << 25) | (2 << 22) | \
                                 ((disp) & 0x3fffff))
#define BE(disp)                BICC(1, disp)
#define BA(disp)                BICC(8, disp)
#define BNE(disp)               BICC(9, disp)
#define NOP                     0x01000000

#define ASI_INTR_DISPATCH_STAT  0x48
#define ASI_INTR_RECEIVE        0x49
#define ASI_UPA_CONFIG          0x4a
#define ASI_INTR_W              0x77
#define ASI_INTR_R              0x7f

/*
 * Note the number of the CPU, and set %g1 to %g4 for a vector to CPU 0:
 * the three data registers and the command. CPU 1 goes on %1 instructions
 * after the last one here.
 */
#define PROLOGUE(cpu1)                          \
        LDXA(G(0), ASI_UPA_CONFIG, G(7)),       \
        SRLX(G(7), 17, G(7)),                   \
        AND(G(7), 0x1f, G(7)),                  \
        SLLX(G(7), 3, G(5)),                    \
        ADD(G(7), 1, G(6)),                     \
        STX(G(6), G(5), MID(0)),                \
        ADD(G(0), 0x40, G(1)),                  \
        ADD(G(0), 0x50, G(2)),                  \
        ADD(G(0), 0x60, G(3)),                  \
        ADD(G(0), 0x70, G(4)),                  \
        ADD(G(0), 1, O(2)),                     \
        CMP(G(7), 0),                           \
        BNE((cpu1) + 2),                        \
        NOP

/*
 * A CPU keeps the vectors sent to it while it still holds one: a sender must
 * not get a NACK just because the other CPU is slow, as OpenBSD can miss it.
 * CPU 0 sends itself more vectors than it can hold and then takes them all;
 * CPU 1 stands by.
 */
static const uint32_t queue_code[] = {
    PROLOGUE(38),
    /* to a CPU that is not there: port 5 */
    ADD(G(0), 5, G(5)),
    SLLX(G(5), 14, G(5)),
    ADD(G(5), 0x70, G(5)),
    STXA(G(0), G(5), ASI_INTR_W),
    LDXA(G(0), ASI_INTR_DISPATCH_STAT, O(3)),
    ADD(O(3), 1, O(3)),
    STX(O(3), G(0), ABSENT),
    ADD(G(0), LOG, O(1)),
    /* send: the number of the vector as its data, note the status */
    STXA(O(2), G(1), ASI_INTR_W),
    STXA(O(2), G(2), ASI_INTR_W),
    STXA(O(2), G(3), ASI_INTR_W),
    STXA(G(0), G(4), ASI_INTR_W),
    LDXA(G(0), ASI_INTR_DISPATCH_STAT, O(3)),
    STX(O(3), O(1), 0),
    ADD(O(1), 8, O(1)),
    ADD(O(2), 1, O(2)),
    CMP(O(2), SENT + 1),
    BNE(-9),
    NOP,
    STX(O(2), G(0), READY),
    LDX(G(0), GO, O(3)),
    CMP(O(3), 0),
    BE(-2),
    NOP,
    /* take: note the receive status and the last data word */
    ADD(G(0), 1, O(2)),
    LDXA(G(0), ASI_INTR_RECEIVE, O(3)),
    STX(O(3), O(1), 0),
    LDXA(G(3), ASI_INTR_R, O(3)),
    STX(O(3), O(1), 8),
    STXA(G(0), G(0), ASI_INTR_RECEIVE),
    ADD(O(1), 16, O(1)),
    ADD(O(2), 1, O(2)),
    CMP(O(2), SENT + 1),
    BNE(-8),
    NOP,
    STX(O(2), G(0), DONE),
    BA(0),
    NOP,
    /* CPU 1 */
    BA(0),
    NOP,
};

/*
 * CPU 0 sends a stream of numbered vectors and never looks back, CPU 1 takes
 * them as they come: each arrives once, whole and in its order.
 */
static const uint32_t stream_code[] = {
    PROLOGUE(18),
    ADD(G(0), 1, G(5)),
    SLLX(G(5), 14, G(5)),
    ADD(G(5), 0x70, G(5)),
    ADD(G(0), 0, O(4)),
    STXA(O(2), G(1), ASI_INTR_W),
    STXA(O(2), G(2), ASI_INTR_W),
    STXA(O(2), G(3), ASI_INTR_W),
    STXA(G(0), G(5), ASI_INTR_W),
    LDXA(G(0), ASI_INTR_DISPATCH_STAT, O(3)),
    OR(O(4), O(3), O(4)),
    ADD(O(2), 1, O(2)),
    CMP(O(2), STREAM + 1),
    BNE(-8),
    NOP,
    STX(O(4), G(0), STATUS),
    STX(O(2), G(0), READY),
    BA(0),
    NOP,
    /* CPU 1 */
    ADD(G(0), 0, O(4)),
    LDXA(G(0), ASI_INTR_RECEIVE, O(3)),
    TST(O(3), 0x20),
    BE(-2),
    NOP,
    LDXA(G(1), ASI_INTR_R, O(3)),
    LDXA(G(3), ASI_INTR_R, O(5)),
    STXA(G(0), G(0), ASI_INTR_RECEIVE),
    CMPR(O(3), O(2)),
    BNE(5),
    NOP,
    CMPR(O(5), O(2)),
    BE(3),
    NOP,
    ADD(O(4), 1, O(4)),
    ADD(O(2), 1, O(2)),
    CMP(O(2), STREAM + 1),
    BNE(-16),
    NOP,
    STX(O(4), G(0), WRONG),
    STX(O(2), G(0), DONE),
    BA(0),
    NOP,
};

static char *write_prom(const uint32_t *code, size_t n)
{
    g_autofree uint8_t *prom = g_malloc0(PROM_SIZE);
    char *path;
    int fd;

    memcpy(prom, "OBMD", 4);
    for (size_t i = 0; i < n; i++) {
        stl_be_p(prom + PROM_START + i * 4, code[i]);
    }
    fd = g_file_open_tmp("ultra2-prom-XXXXXX", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, prom, PROM_SIZE), ==, PROM_SIZE);
    close(fd);
    return path;
}

static QTestState *start(const char *prom, int cpus, const char *args)
{
    return qtest_initf("-M ultra2 -accel tcg -nographic -serial null -bios %s "
                       "-smp %d %s", prom, cpus, args);
}

static void wait_for(QTestState *qts, uint64_t addr, uint64_t val)
{
    for (int i = 0; i < 3000 && qtest_readq(qts, addr) != val; i++) {
        g_usleep(10000);
    }
    g_assert_cmphex(qtest_readq(qts, addr), ==, val);
}

static void check_sent(QTestState *qts)
{
    wait_for(qts, READY, SENT + 1);
    g_assert_cmphex(qtest_readq(qts, ABSENT), ==, 2 + 1);
    for (int i = 0; i < SENT; i++) {
        /* NACK only for the one that does not fit */
        g_assert_cmphex(qtest_readq(qts, LOG + i * 8), ==, i < HELD ? 0 : 2);
    }
}

static void check_taken(QTestState *qts)
{
    uint64_t addr = LOG + SENT * 8;

    qtest_writeq(qts, GO, 1);
    wait_for(qts, DONE, SENT + 1);
    for (int i = 0; i < SENT; i++, addr += 16) {
        g_assert_cmphex(qtest_readq(qts, addr), ==, i < HELD ? 0x20 : 0);
        if (i < HELD) {
            g_assert_cmphex(qtest_readq(qts, addr + 8), ==, i + 1);
        }
    }
}

static void test_queue(void)
{
    g_autofree char *prom = write_prom(queue_code, ARRAY_SIZE(queue_code));
    QTestState *qts = start(prom, 2, "");

    check_sent(qts);
    /* each CPU has its own number */
    wait_for(qts, MID(1), 2);
    g_assert_cmphex(qtest_readq(qts, MID(0)), ==, 1);
    check_taken(qts);
    qtest_quit(qts);
    unlink(prom);
}

/* A reset empties the queue and the receive register */
static void test_reset(void)
{
    g_autofree char *prom = write_prom(queue_code, ARRAY_SIZE(queue_code));
    QTestState *qts = start(prom, 2, "");

    check_sent(qts);
    /* the RAM keeps what the first run noted */
    qtest_qmp_assert_success(qts, "{ 'execute': 'stop' }");
    qtest_writeq(qts, READY, 0);
    qtest_memset(qts, LOG, 0xff, SENT * 8);
    qtest_system_reset(qts);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    check_sent(qts);
    check_taken(qts);
    qtest_quit(qts);
    unlink(prom);
}

static void test_stream(void)
{
    g_autofree char *prom = write_prom(stream_code, ARRAY_SIZE(stream_code));
    QTestState *qts = start(prom, 2, "");

    wait_for(qts, READY, STREAM + 1);
    wait_for(qts, DONE, STREAM + 1);
    g_assert_cmphex(qtest_readq(qts, STATUS), ==, 0);
    g_assert_cmphex(qtest_readq(qts, WRONG), ==, 0);
    qtest_quit(qts);
    unlink(prom);
}

/* Save the machine to a file; whether the vectors' new state is in it */
static char *save(QTestState *qts, bool *has_out, bool *has_queue)
{
    g_autofree char *data = NULL, *uri = NULL;
    char *path;
    gsize size;
    int fd = g_file_open_tmp("ultra2-state-XXXXXX", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    uri = g_strconcat("file:", path, NULL);
    qtest_qmp_assert_success(qts, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    for (int i = 0; ; i++) {
        QDict *rsp = qtest_qmp_assert_success_ref(qts,
            "{ 'execute': 'query-migrate' }");
        bool done = g_str_equal(qdict_get_try_str(rsp, "status") ?: "",
                                "completed");

        qobject_unref(rsp);
        if (done) {
            break;
        }
        g_assert_cmpint(i, <, 3000);
        g_usleep(10000);
    }
    g_assert_true(g_file_get_contents(path, &data, &size, NULL));
    *has_out = memmem(data, size, "cpu/sparc64_ivec_out", 20) != NULL;
    *has_queue = memmem(data, size, "cpu/sparc64_ivec_queue", 22) != NULL;
    return path;
}

/* The destination resumes before our QMP client connects: poll */
static void wait_running(QTestState *qts)
{
    for (int i = 0; i < 1000; i++) {
        QDict *rsp = qtest_qmp_assert_success_ref(qts,
            "{ 'execute': 'query-status' }");
        bool running = g_str_equal(qdict_get_str(rsp, "status"), "running");

        qobject_unref(rsp);
        if (running) {
            return;
        }
        g_usleep(10000);
    }
    g_error("destination not running 10 s after -incoming");
}

/* A full queue goes along to the other side */
static void test_migrate(void)
{
    g_autofree char *prom = write_prom(queue_code, ARRAY_SIZE(queue_code));
    g_autofree char *args = NULL, *path = NULL;
    QTestState *qts = start(prom, 2, "");
    bool has_out, has_queue;

    check_sent(qts);
    path = save(qts, &has_out, &has_queue);
    g_assert_true(has_out);
    g_assert_true(has_queue);
    qtest_quit(qts);

    args = g_strdup_printf("-incoming file:%s", path);
    qts = start(prom, 2, args);
    wait_running(qts);
    check_taken(qts);
    qtest_quit(qts);
    unlink(path);
    unlink(prom);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    if (qtest_has_accel("tcg")) {
        qtest_add_func("/ultra2/ivec/queue", test_queue);
        qtest_add_func("/ultra2/ivec/reset", test_reset);
        qtest_add_func("/ultra2/ivec/stream", test_stream);
        qtest_add_func("/ultra2/ivec/migrate", test_migrate);
    }
    return g_test_run();
}
