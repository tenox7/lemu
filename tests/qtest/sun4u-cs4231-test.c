/*
 * QTest: the Ultra 5/10's CS4231 on the ebus, and its two ebus DMA engines
 *
 * With an audiodev, sun4u has the CS4231 of an Ultra 5/10: under OpenBoot
 * (a PROM the machine takes for it, as in sun4u-ultra5-test) the codec is
 * at 0x200000 in the ebus' BAR1, the playback DMA engine at 0x702000, the
 * capture engine at 0x704000; the test reaches BAR1 at PCI memory
 * 0xf1000000, where OpenBoot does before it sets up PCI. With the sun4u
 * IOMMU off, the engines' addresses are physical ones.
 *
 * The engines' interrupts are the sabre's INO 0x23 (capture) and 0x24
 * (playback), as the ebus' interrupt-map on a real Ultra 5 gives the node's
 * "interrupts" 1 and 2; the test takes the sabre's requests instead of the
 * CPU.
 *
 * - playback: two u-law buffers chained as Linux and NetBSD load them
 *   (count, then address; the first into the current registers, the
 *   second into the next ones with EN_NEXT). Nothing moves before PEN.
 *   The first TC comes when the first buffer has played, about 100 ms at
 *   8000 Hz, with the second current; until then NA_LOADED reads set.
 *   The second TC 100 ms later, with nothing loaded. The wav file has
 *   both buffers, every sample in order.
 * - late-tc: Solaris 10's mixer keeps one buffer loaded and loads the
 *   next one on each TC. Answered late once, after the codec ran dry, it
 *   loads one 5 ms buffer per TC from then on: the first, loaded 7 ms
 *   after the codec ran dry, plays from 2 ms before its load (the
 *   driver's 2 ms to answer) and raises its TC 3 ms after it, not at the
 *   next 10 ms audio callback (which kept the stream at one buffer per
 *   callback); each of the others, loaded 1 ms after its
 *   TC, follows on from that TC, its own TC 4 ms after the load. The
 *   buffers are filled after their address is loaded, as NetBSD does, and
 *   all of them are played, none of what was there before.
 * - late-timer: the host runs the engine's TC timer late (here: the VM
 *   stopped with the clock going on). While the mixer keeps up, it loads
 *   each buffer on the TC of the one before, while the codec still plays
 *   that one: the codec goes on with the loaded buffer on time, as the
 *   engine fetched it before the codec got there, and its TC comes a
 *   buffer after the one before, not a buffer after the late timer. A
 *   timer 6 ms late is made up for by only 2 ms: the next TC comes 3 ms
 *   after it, not at once, so the driver can still load a buffer ahead.
 *   Once the codec runs dry at a TC, the buffer the mixer loads in answer
 *   to that late TC plays from when the TC was due.
 * - capture: two buffers filled with u-law silence; TC and the capture
 *   interrupt when each is full, the second 100 ms after the first, and
 *   nothing written past them.
 * - capture-gain: the input gain and source in I0 and I1 (the microphone
 *   with its 20 dB on the left, the line input on the right): the codec
 *   takes them (its trace), and a buffer of silence stays silent.
 * - reset: RESET drops the buffers and the interrupt; nothing more moves.
 * - mix: the post-mixed DAC output as the record source (I0/I1 source 3)
 *   while a u-law tone plays, recorded in 16-bit stereo: the tone; and
 *   with the digital loopback on (LBE, LBA 6 dB down in I13) the mixed
 *   output fed back into the DAC doubles it, in the recording and in the
 *   wav file.
 * - openbios: under OpenBIOS the codec is in the ebus' I/O space at 0x7000.
 * - answer-rate: 48 kHz 16-bit stereo, one 5.7 ms buffer loaded at a
 *   time, each TC answered 1 ms late with the next, as Solaris 10's mixer
 *   on an emulated CPU does after it once ran dry: the 350 TCs of 2 s
 *   come in 2 s. With a gap of the answer's time after each buffer, the
 *   stream played at 85% of its rate (298 TCs).
 * - late-answer: as answer-rate, each TC answered 2.5 ms late: 0.5 ms
 *   later than the driver's 2 ms, so a gap of 0.5 ms a buffer (315 TCs in
 *   2 s with the test's 0.1 ms steps), not one of the whole answer (243).
 *   Then TCs that the host runs
 *   1 ms late, each answered 1.5 ms after: the buffer follows on from when
 *   the TC was due, also when the engine took it at that late TC timer,
 *   and its TC comes a buffer after the one before.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include "hw/pci/pci_regs.h"

#define SABRE_CONFIG    0x1fe00000000ULL    /* sabre registers (big-endian) */
#define PCI_IO          0x1fe02000000ULL    /* PCI I/O space */
#define PCI_CONFIG      0x1fe01000000ULL    /* PCI configuration space */
#define DEVFN_SIMBA_A   0x09                /* 00:01.1, the ebus behind it */
#define BAR1            0x1fff1000000ULL    /* the ebus' BAR1, from reset */
#define CODEC           (BAR1 + 0x200000)
#define PDMA            (BAR1 + 0x702000)
#define CDMA            (BAR1 + 0x704000)

#define IMR_ENABLED     0x80000000
#define INO_CAPTURE     0x23
#define INO_PLAY        0x24
#define OBIO_IMR(ino)   (SABRE_CONFIG + 0x1000 + ((ino) & 0x1f) * 8 + 4)
#define OBIO_CLR(ino)   (SABRE_CONFIG + 0x1800 + ((ino) & 0x1f) * 8 + 4)

/* ebus DMA engine */
#define EB_CSR          0x0
#define EB_ADDR         0x4
#define EB_COUNT        0x8
#define EB_INT_PEND     0x00000001
#define EB_INT_EN       0x00000010
#define EB_RESET        0x00000080
#define EB_WRITE        0x00000100
#define EB_EN_DMA       0x00000200
#define EB_EN_CNT       0x00002000
#define EB_TC           0x00004000
#define EB_BURST_16     0x000c0000
#define EB_EN_NEXT      0x01000000
#define EB_A_LOADED     0x04000000
#define EB_NA_LOADED    0x08000000
#define EB_DEV_ID       0xf0000000
#define EB_GO           (EB_EN_NEXT | EB_EN_DMA | EB_EN_CNT | EB_INT_EN | \
                         EB_BURST_16)

/* codec */
#define CS_IAR          0x0
#define CS_IDR          0x4
#define CS_PFMT         8
#define CS_ICONF        9
#define CS_MODE         12
#define CS_CFMT         28
#define CS_PFMT_ULAW_8K 0x20
#define CS_FMT_ULAW     0x20
#define CS_MODE2        0x40
#define CS_PEN          0x01
#define CS_CEN          0x02
#define CS_LADC         0
#define CS_RADC         1
#define CS_ADC_MIC      0x80
#define CS_ADC_MGE      0x20

#define BUF_RAM         0x100000ULL
#define BUF_LEN         800             /* 100 ms at 8000 Hz */
#define BUF2_OFFSET     0x1000
#define CAP_GUARD       64
#define CAP_FILL        0x5a
#define SILENCE_ULAW    0xff

#define ULAW_POS        0xa0
#define ULAW_NEG        0x20
#define PCM_VALUE       7932

static char *obp_file;
static const char *sabre;

/* A PROM that the machine takes for Sun's OpenBoot (its magic, "OBMD") */
static const char *obp(void)
{
    static const char magic[64] = "OBMD";
    int fd;

    if (!obp_file) {
        fd = g_file_open_tmp("sun4u-obp-XXXXXX.bin", &obp_file, NULL);
        g_assert_cmpint(fd, >=, 0);
        g_assert_cmpint(write(fd, magic, sizeof(magic)), ==, sizeof(magic));
        close(fd);
    }
    return obp_file;
}

static const char *find_sabre(QTestState *qts)
{
    static char path[64];
    int i;

    for (i = 0; i < 64; i++) {
        QDict *rsp;
        bool found;

        snprintf(path, sizeof(path), "/machine/unattached/device[%d]", i);
        rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                        "{ 'path': %s, 'property': 'type' } }", path);
        found = qdict_haskey(rsp, "return") &&
                !strcmp(qdict_get_str(rsp, "return"), "sabre");
        qobject_unref(rsp);
        if (found) {
            return path;
        }
    }
    g_assert_not_reached();
}

static QTestState *setup(const char *audiodev)
{
    QTestState *qts = qtest_initf("-machine sun4u,audiodev=snd0 -nodefaults "
                                  "-bios %s -audiodev %s", obp(), audiodev);

    sabre = find_sabre(qts);
    qtest_irq_intercept_out_named(qts, sabre, "ivec-irq");
    qtest_writel(qts, OBIO_IMR(INO_CAPTURE), IMR_ENABLED);
    qtest_writel(qts, OBIO_IMR(INO_PLAY), IMR_ENABLED);
    return qts;
}

/* The engines are little-endian, the CPU big-endian */
static uint32_t eb_read(QTestState *qts, uint64_t eng, int reg)
{
    return bswap32(qtest_readl(qts, eng + reg));
}

static void eb_write(QTestState *qts, uint64_t eng, int reg, uint32_t val)
{
    qtest_writel(qts, eng + reg, bswap32(val));
}

/* A buffer as the drivers load one: the count, then the address */
static void eb_load(QTestState *qts, uint64_t eng, uint32_t addr,
                    uint32_t len)
{
    eb_write(qts, eng, EB_COUNT, len);
    eb_write(qts, eng, EB_ADDR, addr);
}

static void codec_write(QTestState *qts, uint64_t codec, uint8_t reg,
                        uint8_t val)
{
    qtest_writeb(qts, codec + CS_IAR, reg);
    qtest_writeb(qts, codec + CS_IDR, val);
}

static uint8_t codec_read(QTestState *qts, uint64_t codec, uint8_t reg)
{
    qtest_writeb(qts, codec + CS_IAR, reg);
    return qtest_readb(qts, codec + CS_IDR);
}

/* The sabre has a request out for ino */
static bool requested(QTestState *qts, int ino)
{
    return qtest_get_irq(qts, ino);
}

/* As the drivers' interrupt: the CSR written back clears TC */
static void handle(QTestState *qts, uint64_t eng, int ino)
{
    eb_write(qts, eng, EB_CSR, eb_read(qts, eng, EB_CSR));
    g_assert_false(eb_read(qts, eng, EB_CSR) & (EB_TC | EB_INT_PEND));
    qtest_writel(qts, OBIO_CLR(ino), 0);
    g_assert_false(requested(qts, ino));
}

/* Step the virtual clock 1 ms at a time until the CSR has TC */
static int64_t wait_tc(QTestState *qts, uint64_t eng, int64_t limit_ms)
{
    int64_t ms;

    for (ms = 0; ms < limit_ms; ms++) {
        if (eb_read(qts, eng, EB_CSR) & EB_TC) {
            return ms;
        }
        qtest_clock_step(qts, 1000 * 1000);
    }
    g_assert_not_reached();
}

/* Both buffers in the wav file, every sample, in order */
static void check_wav(const char *path)
{
    g_autofree uint8_t *wav = NULL;
    gsize len, frames, i, start, sound;
    int16_t l, r;

    g_assert_true(g_file_get_contents(path, (gchar **)&wav, &len, NULL));
    g_assert_cmpuint(len, >, 44);
    g_assert_cmpmem(wav, 4, "RIFF", 4);
    g_assert_cmpuint(lduw_le_p(wav + 22), ==, 2);
    g_assert_cmpuint(ldl_le_p(wav + 24), ==, 8000);
    g_assert_cmpuint(lduw_le_p(wav + 34), ==, 16);
    frames = (len - 44) / 4;
    for (start = 0; start < frames; start++) {
        if (lduw_le_p(wav + 44 + 4 * start) != 0) {
            break;
        }
    }
    for (sound = 0; start + sound < frames; sound++) {
        if (lduw_le_p(wav + 44 + 4 * (start + sound)) == 0) {
            break;
        }
    }
    g_assert_cmpuint(sound, ==, 2 * BUF_LEN);
    for (i = 0; i < 2 * BUF_LEN; i++) {
        l = lduw_le_p(wav + 44 + 4 * (start + i));
        r = lduw_le_p(wav + 44 + 4 * (start + i) + 2);
        g_assert_cmpint(l, ==, r);
        g_assert_cmpint(abs(l), >=, PCM_VALUE - 2);
        g_assert_cmpint(abs(l), <=, PCM_VALUE + 2);
        g_assert_cmpint(l > 0, ==, i < BUF_LEN);
    }
}

static void test_playback(void)
{
    g_autofree char *wav = NULL;
    g_autofree char *dev = NULL;
    uint8_t buf[BUF_LEN];
    QTestState *qts;
    uint32_t csr;
    int64_t t;
    int fd;

    fd = g_file_open_tmp("sun4u-cs4231-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    dev = g_strdup_printf("wav,id=snd0,path=%s,out.frequency=8000,"
                          "out.channels=2,out.format=s16", wav);
    qts = setup(dev);

    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    memset(buf, ULAW_NEG, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + BUF2_OFFSET, buf, sizeof(buf));

    /* Nothing loaded: Solaris's device ID, no buffer */
    csr = eb_read(qts, PDMA, EB_CSR);
    g_assert_cmphex(csr & EB_DEV_ID, ==, 0xc0000000);
    g_assert_cmphex(csr & (EB_A_LOADED | EB_NA_LOADED | EB_TC), ==, 0);

    /* NetBSD's trigger: reset, the CSR, the first buffer, the second */
    eb_write(qts, PDMA, EB_CSR, EB_RESET | EB_TC);
    eb_write(qts, PDMA, EB_CSR, 0);
    eb_write(qts, PDMA, EB_CSR, EB_GO);
    codec_write(qts, CODEC, CS_PFMT, CS_PFMT_ULAW_8K);
    eb_load(qts, PDMA, BUF_RAM, BUF_LEN);
    g_assert_cmphex(eb_read(qts, PDMA, EB_CSR) &
                    (EB_A_LOADED | EB_NA_LOADED), ==, EB_A_LOADED);
    eb_load(qts, PDMA, BUF_RAM + BUF2_OFFSET, BUF_LEN);
    g_assert_cmphex(eb_read(qts, PDMA, EB_CSR) &
                    (EB_A_LOADED | EB_NA_LOADED), ==,
                    EB_A_LOADED | EB_NA_LOADED);
    g_assert_cmphex(eb_read(qts, PDMA, EB_ADDR), ==, BUF_RAM);
    g_assert_cmpuint(eb_read(qts, PDMA, EB_COUNT), ==, BUF_LEN);

    /* No PEN: nothing taken */
    qtest_clock_step(qts, 50 * 1000 * 1000);
    g_assert_cmphex(eb_read(qts, PDMA, EB_ADDR), ==, BUF_RAM);
    g_assert_false(eb_read(qts, PDMA, EB_CSR) & EB_TC);
    g_assert_false(requested(qts, INO_PLAY));

    /* PEN: the first TC when the first buffer has played */
    codec_write(qts, CODEC, CS_ICONF, CS_PEN);
    t = wait_tc(qts, PDMA, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    csr = eb_read(qts, PDMA, EB_CSR);
    g_assert_cmphex(csr & (EB_INT_PEND | EB_A_LOADED | EB_NA_LOADED), ==,
                    EB_INT_PEND | EB_A_LOADED);
    g_assert_cmphex(eb_read(qts, PDMA, EB_ADDR) & ~0xfffULL, ==,
                    BUF_RAM + BUF2_OFFSET);
    g_assert_true(requested(qts, INO_PLAY));
    g_assert_false(requested(qts, INO_CAPTURE));
    handle(qts, PDMA, INO_PLAY);

    /* Nothing more loaded: the second TC, and the engine empty */
    t = wait_tc(qts, PDMA, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    csr = eb_read(qts, PDMA, EB_CSR);
    g_assert_cmphex(csr & (EB_INT_PEND | EB_A_LOADED | EB_NA_LOADED), ==,
                    EB_INT_PEND);
    g_assert_cmpuint(eb_read(qts, PDMA, EB_COUNT), ==, 0);
    g_assert_cmphex(eb_read(qts, PDMA, EB_ADDR), ==,
                    BUF_RAM + BUF2_OFFSET + BUF_LEN);
    g_assert_true(requested(qts, INO_PLAY));
    handle(qts, PDMA, INO_PLAY);

    qtest_clock_step(qts, 300 * 1000 * 1000);
    qtest_quit(qts);
    check_wav(wav);
    unlink(wav);
}

#define LATE_LEN        40              /* 5 ms at 8000 Hz */
#define LATE_BUFS       8

/* Frames above and below zero in the wav file */
static void wav_signs(const char *path, gsize *pos, gsize *neg)
{
    g_autofree uint8_t *wav = NULL;
    gsize len, i;
    int16_t l;

    g_assert_true(g_file_get_contents(path, (gchar **)&wav, &len, NULL));
    g_assert_cmpuint(len, >, 44);
    *pos = *neg = 0;
    for (i = 44; i + 4 <= len; i += 4) {
        l = lduw_le_p(wav + i);
        g_assert_cmpint(l, ==, (int16_t)lduw_le_p(wav + i + 2));
        *pos += l > 0;
        *neg += l < 0;
    }
}

static void test_late_tc(void)
{
    g_autofree char *wav = NULL;
    g_autofree char *dev = NULL;
    uint8_t fresh[LATE_LEN], stale[0x100 * (LATE_BUFS + 2)];
    QTestState *qts;
    gsize pos, neg;
    uint32_t addr;
    int i, fd;

    fd = g_file_open_tmp("sun4u-cs4231-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    dev = g_strdup_printf("wav,id=snd0,path=%s,out.frequency=8000,"
                          "out.channels=2,out.format=s16,timer-period=10000",
                          wav);
    qts = setup(dev);

    /* what the buffers held before: heard only if taken before the fill */
    memset(stale, ULAW_NEG, sizeof(stale));
    qtest_memwrite(qts, BUF_RAM, stale, sizeof(stale));
    memset(fresh, ULAW_POS, sizeof(fresh));
    qtest_memwrite(qts, BUF_RAM, fresh, sizeof(fresh));
    qtest_memwrite(qts, BUF_RAM + 0x100, fresh, sizeof(fresh));

    /* two buffers loaded, as at the start of a stream */
    eb_write(qts, PDMA, EB_CSR, EB_GO);
    codec_write(qts, CODEC, CS_PFMT, CS_PFMT_ULAW_8K);
    eb_load(qts, PDMA, BUF_RAM, LATE_LEN);
    eb_load(qts, PDMA, BUF_RAM + 0x100, LATE_LEN);
    codec_write(qts, CODEC, CS_ICONF, CS_PEN);
    wait_tc(qts, PDMA, 50);

    /* the first TC answered after the second buffer played too */
    qtest_clock_step(qts, 12 * 1000 * 1000);
    g_assert_cmphex(eb_read(qts, PDMA, EB_CSR) &
                    (EB_A_LOADED | EB_NA_LOADED), ==, 0);
    g_assert_cmphex(codec_read(qts, CODEC, 11) & 0x40, ==, 0x40);

    /* one buffer per TC from then on, each loaded 1 ms after the TC */
    for (i = 0; i < LATE_BUFS; i++) {
        handle(qts, PDMA, INO_PLAY);
        addr = BUF_RAM + 0x100 * (i + 2);
        eb_load(qts, PDMA, addr, LATE_LEN);
        qtest_memwrite(qts, addr, fresh, sizeof(fresh));
        g_assert_cmpint(wait_tc(qts, PDMA, 30), ==, (i ? 4 : 3));
        g_assert_cmpuint(eb_read(qts, PDMA, EB_COUNT), ==, 0);
        qtest_clock_step(qts, 1000 * 1000);
    }

    /* none loaded after the last: the stream ends, PUR, no more TC */
    handle(qts, PDMA, INO_PLAY);
    qtest_clock_step(qts, 300 * 1000 * 1000);
    g_assert_false(eb_read(qts, PDMA, EB_CSR) & EB_TC);
    g_assert_false(requested(qts, INO_PLAY));
    g_assert_cmphex(codec_read(qts, CODEC, 11) & 0x40, ==, 0x40);
    qtest_quit(qts);

    wav_signs(wav, &pos, &neg);
    g_assert_cmpuint(neg, ==, 0);
    g_assert_cmpuint(pos, ==, LATE_LEN * (LATE_BUFS + 2));
    unlink(wav);
}

#define STEP_NS         (100 * 1000)    /* 0.1 ms */

/* Step the virtual clock 0.1 ms at a time until the CSR has TC: the clock */
static int64_t wait_tc_at(QTestState *qts, uint64_t eng, int64_t limit_ms)
{
    int64_t now = qtest_clock_step(qts, 1);
    int64_t end = now + limit_ms * 1000 * 1000;

    while (now < end) {
        if (eb_read(qts, eng, EB_CSR) & EB_TC) {
            return now;
        }
        now = qtest_clock_step(qts, STEP_NS);
    }
    g_assert_not_reached();
}

#define MS              (1000 * 1000)

/*
 * The TC due at due comes late ms late: the VM stops 1 ms before it, the
 * clock goes on with no timer run, and the VM goes on; the timer runs then.
 * The CSR then has TC.
 */
static void late_tc(QTestState *qts, int64_t now, int64_t due, int late)
{
    qtest_clock_step(qts, due - MS - now);
    qtest_qmp_assert_success(qts, "{ 'execute': 'stop' }");
    qtest_clock_step(qts, MS + late * MS);
    g_assert_false(eb_read(qts, PDMA, EB_CSR) & EB_TC);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    qtest_clock_step(qts, 1);
    g_assert_true(eb_read(qts, PDMA, EB_CSR) & EB_TC);
}

/* TC came within 0.1 ms of ms after the first one */
static void tc_after(int64_t tc, int64_t tc0, int64_t ms)
{
    g_assert_cmpint(tc - tc0, >=, ms * MS - STEP_NS);
    g_assert_cmpint(tc - tc0, <=, ms * MS + STEP_NS);
}

static void test_late_timer(void)
{
    g_autofree char *wav = NULL;
    g_autofree char *dev = NULL;
    uint8_t fresh[LATE_LEN], stale[0x100 * 6];
    QTestState *qts;
    int64_t tc0, tc;
    gsize pos, neg;
    int i, fd;

    fd = g_file_open_tmp("sun4u-cs4231-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    dev = g_strdup_printf("wav,id=snd0,path=%s,out.frequency=8000,"
                          "out.channels=2,out.format=s16,timer-period=10000",
                          wav);
    qts = setup(dev);

    memset(stale, ULAW_NEG, sizeof(stale));
    qtest_memwrite(qts, BUF_RAM, stale, sizeof(stale));
    memset(fresh, ULAW_POS, sizeof(fresh));
    for (i = 0; i < 6; i++) {
        qtest_memwrite(qts, BUF_RAM + 0x100 * i, fresh, sizeof(fresh));
    }

    /* two buffers loaded at the start, then one on each TC */
    eb_write(qts, PDMA, EB_CSR, EB_GO);
    codec_write(qts, CODEC, CS_PFMT, CS_PFMT_ULAW_8K);
    eb_load(qts, PDMA, BUF_RAM, LATE_LEN);
    eb_load(qts, PDMA, BUF_RAM + 0x100, LATE_LEN);
    codec_write(qts, CODEC, CS_ICONF, CS_PEN);
    tc0 = wait_tc_at(qts, PDMA, 50);
    handle(qts, PDMA, INO_PLAY);
    eb_load(qts, PDMA, BUF_RAM + 0x200, LATE_LEN);

    /* the second TC, due 5 ms after the first, comes 1 ms late */
    late_tc(qts, tc0, tc0 + 5 * MS, 1);
    handle(qts, PDMA, INO_PLAY);
    eb_load(qts, PDMA, BUF_RAM + 0x300, LATE_LEN);

    /* the third buffer follows the second: its TC 10 ms after the first */
    tc = wait_tc_at(qts, PDMA, 30);
    tc_after(tc, tc0, 10);
    handle(qts, PDMA, INO_PLAY);
    eb_load(qts, PDMA, BUF_RAM + 0x400, LATE_LEN);

    /*
     * The fourth TC, due at 15 ms, comes 6 ms late: 2 ms of it are made up
     * for, the fifth buffer plays from 19 ms, its TC at 24 ms
     */
    late_tc(qts, tc, tc0 + 15 * MS, 6);
    g_assert_cmphex(eb_read(qts, PDMA, EB_CSR) &
                    (EB_A_LOADED | EB_NA_LOADED), ==, EB_A_LOADED);
    handle(qts, PDMA, INO_PLAY);

    /* none loaded on it: that TC comes 1 ms late, the codec dry */
    late_tc(qts, tc0 + 21 * MS, tc0 + 24 * MS, 1);
    g_assert_cmphex(eb_read(qts, PDMA, EB_CSR) &
                    (EB_A_LOADED | EB_NA_LOADED), ==, 0);
    handle(qts, PDMA, INO_PLAY);
    eb_load(qts, PDMA, BUF_RAM + 0x500, LATE_LEN);

    /* the sixth plays from when that TC was due: its TC at 29 ms */
    tc = wait_tc_at(qts, PDMA, 30);
    tc_after(tc, tc0, 29);
    handle(qts, PDMA, INO_PLAY);
    qtest_clock_step(qts, 300 * MS);
    qtest_quit(qts);

    /* all six buffers, nothing of what they held before */
    wav_signs(wav, &pos, &neg);
    g_assert_cmpuint(neg, ==, 0);
    g_assert_cmpuint(pos, ==, LATE_LEN * 6);
    unlink(wav);
}

/* Bytes equal to val in len bytes at addr */
static gsize count_bytes(QTestState *qts, uint64_t addr, gsize len,
                         uint8_t val)
{
    g_autofree uint8_t *buf = g_malloc(len);
    gsize i, n = 0;

    qtest_memread(qts, addr, buf, len);
    for (i = 0; i < len; i++) {
        n += buf[i] == val;
    }
    return n;
}

static void test_capture(void)
{
    uint8_t fill[BUF2_OFFSET + BUF_LEN + CAP_GUARD];
    QTestState *qts = setup("none,id=snd0");
    int64_t t;

    memset(fill, CAP_FILL, sizeof(fill));
    qtest_memwrite(qts, BUF_RAM, fill, sizeof(fill));
    codec_write(qts, CODEC, CS_MODE, CS_MODE2);
    codec_write(qts, CODEC, CS_PFMT, CS_PFMT_ULAW_8K);
    codec_write(qts, CODEC, CS_CFMT, CS_FMT_ULAW);

    eb_write(qts, CDMA, EB_CSR, EB_RESET);
    eb_write(qts, CDMA, EB_CSR, EB_GO | EB_WRITE);
    eb_load(qts, CDMA, BUF_RAM, BUF_LEN);
    eb_load(qts, CDMA, BUF_RAM + BUF2_OFFSET, BUF_LEN);

    /* No CEN: nothing recorded */
    qtest_clock_step(qts, 50 * 1000 * 1000);
    g_assert_cmpuint(count_bytes(qts, BUF_RAM, BUF_LEN, CAP_FILL), ==,
                     BUF_LEN);
    g_assert_false(eb_read(qts, CDMA, EB_CSR) & EB_TC);

    /* CEN: the first buffer full after 100 ms, the second current */
    codec_write(qts, CODEC, CS_ICONF, CS_CEN);
    t = wait_tc(qts, CDMA, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    g_assert_cmpuint(count_bytes(qts, BUF_RAM, BUF_LEN, SILENCE_ULAW), ==,
                     BUF_LEN);
    g_assert_cmphex(eb_read(qts, CDMA, EB_CSR) &
                    (EB_INT_PEND | EB_A_LOADED | EB_NA_LOADED), ==,
                    EB_INT_PEND | EB_A_LOADED);
    g_assert_true(requested(qts, INO_CAPTURE));
    g_assert_false(requested(qts, INO_PLAY));
    handle(qts, CDMA, INO_CAPTURE);

    /* The second, and nothing after it */
    t = wait_tc(qts, CDMA, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    g_assert_cmpuint(count_bytes(qts, BUF_RAM + BUF2_OFFSET, BUF_LEN,
                                 SILENCE_ULAW), ==, BUF_LEN);
    g_assert_cmphex(eb_read(qts, CDMA, EB_CSR) &
                    (EB_A_LOADED | EB_NA_LOADED), ==, 0);
    g_assert_true(requested(qts, INO_CAPTURE));
    handle(qts, CDMA, INO_CAPTURE);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmpuint(count_bytes(qts, BUF_RAM + BUF2_OFFSET + BUF_LEN,
                                 CAP_GUARD, CAP_FILL), ==, CAP_GUARD);
    g_assert_cmpuint(count_bytes(qts, BUF_RAM + BUF_LEN,
                                 BUF2_OFFSET - BUF_LEN, CAP_FILL), ==,
                     BUF2_OFFSET - BUF_LEN);
    qtest_quit(qts);
}

static void test_capture_gain(void)
{
    uint8_t fill[BUF_LEN];
    g_autofree char *log = NULL;
    g_autofree char *dev = NULL;
    g_autofree char *trace = NULL;
    QTestState *qts;
    int64_t t;
    int fd;

    fd = g_file_open_tmp("sun4u-cs4231-gain-XXXXXX", &log, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    dev = g_strdup_printf("none,id=snd0 -trace cs4231_capture_input -D %s",
                          log);
    qts = setup(dev);
    memset(fill, CAP_FILL, sizeof(fill));
    qtest_memwrite(qts, BUF_RAM, fill, sizeof(fill));
    codec_write(qts, CODEC, CS_MODE, CS_MODE2);
    codec_write(qts, CODEC, CS_PFMT, CS_PFMT_ULAW_8K);
    codec_write(qts, CODEC, CS_CFMT, CS_FMT_ULAW);
    codec_write(qts, CODEC, CS_LADC, CS_ADC_MIC | CS_ADC_MGE | 12);
    codec_write(qts, CODEC, CS_RADC, 3);

    eb_write(qts, CDMA, EB_CSR, EB_RESET);
    eb_write(qts, CDMA, EB_CSR, EB_GO | EB_WRITE);
    eb_load(qts, CDMA, BUF_RAM, BUF_LEN);
    codec_write(qts, CODEC, CS_ICONF, CS_CEN);
    t = wait_tc(qts, CDMA, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    g_assert_cmpuint(count_bytes(qts, BUF_RAM, BUF_LEN, SILENCE_ULAW), ==,
                     BUF_LEN);
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log, &trace, NULL, NULL));
    unlink(log);
    g_assert_nonnull(strstr(trace, "input left mic gain 12 boost 20 dB, "
                                   "right line gain 3 boost 0 dB"));
}

/* RESET drops the buffers and a pending TC; nothing more is written */
static void test_reset(void)
{
    uint8_t fill[BUF_LEN];
    QTestState *qts = setup("none,id=snd0");

    memset(fill, CAP_FILL, sizeof(fill));
    qtest_memwrite(qts, BUF_RAM, fill, sizeof(fill));
    codec_write(qts, CODEC, CS_MODE, CS_MODE2);
    codec_write(qts, CODEC, CS_CFMT, CS_FMT_ULAW);
    eb_write(qts, CDMA, EB_CSR, EB_GO | EB_WRITE);
    eb_load(qts, CDMA, BUF_RAM, 80);
    codec_write(qts, CODEC, CS_ICONF, CS_CEN);
    wait_tc(qts, CDMA, 100);
    g_assert_true(requested(qts, INO_CAPTURE));

    /* Solaris's stop: EN_DMA and INT_EN off, then RESET with TC */
    eb_write(qts, CDMA, EB_CSR,
             eb_read(qts, CDMA, EB_CSR) & ~(EB_EN_DMA | EB_INT_EN));
    eb_write(qts, CDMA, EB_CSR, eb_read(qts, CDMA, EB_CSR) |
             EB_RESET | EB_TC);
    g_assert_false(eb_read(qts, CDMA, EB_CSR) &
                   (EB_TC | EB_INT_PEND | EB_A_LOADED | EB_NA_LOADED));
    qtest_writel(qts, OBIO_CLR(INO_CAPTURE), 0);
    g_assert_false(requested(qts, INO_CAPTURE));

    /* Loaded again under RESET: nothing written */
    memset(fill, CAP_FILL, sizeof(fill));
    qtest_memwrite(qts, BUF_RAM, fill, sizeof(fill));
    eb_load(qts, CDMA, BUF_RAM, BUF_LEN);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_cmpuint(count_bytes(qts, BUF_RAM, BUF_LEN, CAP_FILL), ==,
                     BUF_LEN);
    qtest_quit(qts);
}

/* Byte accesses only: configuration space is little-endian */
static void simba_a_write(QTestState *qts, int reg, uint32_t val, int len)
{
    for (int i = 0; i < len; i++) {
        qtest_writeb(qts, PCI_CONFIG + (DEVFN_SIMBA_A << 8) + reg + i,
                     val >> (8 * i));
    }
}

/*
 * Under OpenBIOS the ebus is the PCI I/O space: the codec at 0x7000, the
 * engines at 0x7100 and 0x7110. The test opens the simba's I/O window to
 * its bus as OpenBIOS does.
 */
static void test_openbios(void)
{
    QTestState *qts = qtest_init("-machine sun4u,audiodev=snd0 -nodefaults "
                                 "-bios openbios-sparc64 "
                                 "-audiodev none,id=snd0");

    simba_a_write(qts, PCI_SECONDARY_BUS, 1, 1);
    simba_a_write(qts, PCI_SUBORDINATE_BUS, 1, 1);
    simba_a_write(qts, PCI_IO_BASE, 0x00, 1);
    simba_a_write(qts, PCI_IO_LIMIT, 0x70, 1);
    simba_a_write(qts, PCI_COMMAND, PCI_COMMAND_IO, 2);

    codec_write(qts, PCI_IO + 0x7000, CS_MODE, CS_MODE2);
    g_assert_cmphex(codec_read(qts, PCI_IO + 0x7000, CS_MODE) & CS_MODE2, ==,
                    CS_MODE2);
    g_assert_cmphex(bswap32(qtest_readl(qts, PCI_IO + 0x7100)) & EB_DEV_ID,
                    ==, 0xc0000000);
    g_assert_cmphex(bswap32(qtest_readl(qts, PCI_IO + 0x7110)) & EB_DEV_ID,
                    ==, 0xc0000000);
    qtest_quit(qts);
}

#define CS_LADC_MIXED   0xc0
#define CS_LOOPBACK     13
#define CS_LBE          0x01
#define CS_FMT_S16BE_ST 0xd0
#define PLAY3_OFFSET    0x2000
#define CAP_FRAMES      (BUF_LEN / 4)

/*
 * Play the tone with the loopback at lb (I13) and record 25 ms of the
 * mixed output from 30 ms in; return its frames and the wav file's peak
 */
static int mix_run(uint8_t lb, int16_t *cap)
{
    g_autofree char *wav = NULL;
    g_autofree char *dev = NULL;
    g_autofree uint8_t *data = NULL;
    uint8_t buf[BUF_LEN];
    QTestState *qts;
    gsize len, i;
    int fd, peak = 0;

    fd = g_file_open_tmp("sun4u-cs4231-mix-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    dev = g_strdup_printf("wav,id=snd0,path=%s,out.frequency=8000,"
                          "out.channels=2,out.format=s16", wav);
    qts = setup(dev);
    memset(buf, CAP_FILL, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + PLAY3_OFFSET, buf, sizeof(buf));

    codec_write(qts, CODEC, CS_MODE, CS_MODE2);
    codec_write(qts, CODEC, CS_PFMT, CS_PFMT_ULAW_8K);
    codec_write(qts, CODEC, CS_CFMT, CS_FMT_S16BE_ST);
    codec_write(qts, CODEC, CS_LADC, CS_LADC_MIXED);
    codec_write(qts, CODEC, CS_RADC, CS_LADC_MIXED);
    codec_write(qts, CODEC, CS_LOOPBACK, lb);

    eb_write(qts, PDMA, EB_CSR, EB_RESET);
    eb_write(qts, PDMA, EB_CSR, EB_GO);
    eb_load(qts, PDMA, BUF_RAM + PLAY3_OFFSET, BUF_LEN);
    codec_write(qts, CODEC, CS_ICONF, CS_PEN);
    qtest_clock_step(qts, 30 * 1000 * 1000);

    eb_write(qts, CDMA, EB_CSR, EB_RESET);
    eb_write(qts, CDMA, EB_CSR, EB_GO | EB_WRITE);
    eb_load(qts, CDMA, BUF_RAM, BUF_LEN);
    codec_write(qts, CODEC, CS_ICONF, CS_PEN | CS_CEN);
    wait_tc(qts, CDMA, 100);
    qtest_memread(qts, BUF_RAM, buf, sizeof(buf));
    for (i = 0; i < 2 * CAP_FRAMES; i++) {
        cap[i] = lduw_be_p(buf + 2 * i);
    }
    qtest_clock_step(qts, 200 * 1000 * 1000);
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(wav, (gchar **)&data, &len, NULL));
    for (i = 44; i + 4 <= len; i += 4) {
        int16_t l = lduw_le_p(data + i), r = lduw_le_p(data + i + 2);

        g_assert_cmpint(l, ==, r);
        peak = MAX(peak, abs(l));
    }
    unlink(wav);
    return peak;
}

static void test_mix(void)
{
    int16_t cap[2 * CAP_FRAMES];
    int expect = PCM_VALUE / (1 - 0.50119);    /* 1 / (1 - 10^(-6/20)) */
    int i;

    /*
     * The mixed output: the tone. The mixer starts with capture, and its
     * first ADC sample is from before it ran: silence.
     */
    g_assert_cmpint(mix_run(0, cap), ==, PCM_VALUE);
    g_assert_cmpint(cap[0], ==, 0);
    for (i = 2; i < 2 * CAP_FRAMES; i++) {
        g_assert_cmpint(cap[i], ==, PCM_VALUE);
    }

    /* The loopback adds the recorded output to the DAC's samples */
    g_assert_cmpint(abs(mix_run(4 << 2 | CS_LBE, cap) - expect), <=, 2);
    for (i = 0; i < 2 * CAP_FRAMES; i++) {
        g_assert_cmpint(abs(cap[i] - expect), <=, 2);
    }
}

#define RATE_PFMT_S16_48K   0x5c        /* S16LE stereo, 24.576 MHz / 512 */
#define RATE_LEN            1096        /* 274 frames: 5.7 ms at 48 kHz */
#define RATE_MS             2000
#define RATE_TCS            (RATE_MS * 48 / (RATE_LEN / 4))     /* 350 */

/*
 * The TCs in RATE_MS of virtual time while the driver keeps one buffer
 * loaded and answers each TC answer_ns after it with the next
 */
static int answer_tcs(const char *audiodev, int64_t answer_ns)
{
    QTestState *qts = setup(audiodev);
    int64_t now, end, answer = -1;
    int tcs = 0, next = 1;

    eb_write(qts, PDMA, EB_CSR, EB_GO);
    codec_write(qts, CODEC, CS_PFMT, RATE_PFMT_S16_48K);
    eb_load(qts, PDMA, BUF_RAM, RATE_LEN);
    codec_write(qts, CODEC, CS_ICONF, CS_PEN);
    now = qtest_clock_step(qts, 1);
    end = now + RATE_MS * MS;
    while (now < end) {
        now = qtest_clock_step(qts, STEP_NS);
        if (answer < 0 && (eb_read(qts, PDMA, EB_CSR) & EB_TC)) {
            answer = now + answer_ns;
            tcs++;
        }
        if (answer >= 0 && now >= answer) {
            handle(qts, PDMA, INO_PLAY);
            eb_load(qts, PDMA, BUF_RAM + 0x800 * (next++ & 1), RATE_LEN);
            answer = -1;
        }
    }
    qtest_quit(qts);
    return tcs;
}

static void test_answer_rate(void)
{
    int tcs;

    tcs = answer_tcs("none,id=snd0,out.frequency=48000", MS);
    g_test_message("none: %d TCs of %d", tcs, RATE_TCS);
    g_assert_cmpint(abs(tcs - RATE_TCS), <=, 2);
}

#define LATE_ANSWER_NS      (25 * MS / 10)
#define RATE_LEN_NS         5708333     /* 274 frames at 48 kHz */

static void test_late_answer(void)
{
    QTestState *qts;
    int64_t now, due, tc;
    int tcs, most, least, i;

    /*
     * Each answer 0.5 ms later than the window (and up to two 0.1 ms
     * steps more): a gap of 0.5-0.7 ms a buffer
     */
    most = (int64_t)RATE_MS * MS / (RATE_LEN_NS + LATE_ANSWER_NS - 2 * MS);
    least = (int64_t)RATE_MS * MS /
            (RATE_LEN_NS + LATE_ANSWER_NS + 2 * STEP_NS - 2 * MS);
    tcs = answer_tcs("none,id=snd0,out.frequency=48000", LATE_ANSWER_NS);
    g_test_message("2.5 ms answers: %d TCs, %d-%d", tcs, least, most);
    g_assert_cmpint(tcs, >=, least);
    g_assert_cmpint(tcs, <=, most);

    /*
     * No audio callback in the test's time (a 1 s period): the engine takes
     * each buffer at its TC timer. The first plays from its load.
     */
    qts = setup("none,id=snd0,out.frequency=48000,timer-period=1000000");
    eb_write(qts, PDMA, EB_CSR, EB_GO);
    codec_write(qts, CODEC, CS_PFMT, RATE_PFMT_S16_48K);
    codec_write(qts, CODEC, CS_ICONF, CS_PEN);
    now = qtest_clock_step(qts, 1);
    eb_load(qts, PDMA, BUF_RAM, RATE_LEN);
    due = now + RATE_LEN_NS;
    tc = wait_tc_at(qts, PDMA, 30);
    g_assert_cmpint(tc - due, >=, 0);
    g_assert_cmpint(tc - due, <=, STEP_NS);
    handle(qts, PDMA, INO_PLAY);
    eb_load(qts, PDMA, BUF_RAM + 0x800, RATE_LEN);
    due += RATE_LEN_NS;
    for (i = 0; i < 4; i++) {
        /* the TC comes 1 ms late, the answer 1.5 ms after it */
        late_tc(qts, tc, due, 1);
        qtest_clock_step(qts, 15 * MS / 10);
        handle(qts, PDMA, INO_PLAY);
        eb_load(qts, PDMA, BUF_RAM + 0x800 * (i & 1), RATE_LEN);

        /* it follows on from when that TC was due */
        tc = wait_tc_at(qts, PDMA, 30);
        g_assert_cmpint(tc - (due + RATE_LEN_NS), >=, 0);
        g_assert_cmpint(tc - (due + RATE_LEN_NS), <=, STEP_NS);
        handle(qts, PDMA, INO_PLAY);
        eb_load(qts, PDMA, BUF_RAM + 0x800 * (~i & 1), RATE_LEN);
        due += 2 * RATE_LEN_NS;
    }
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sun4u-cs4231/playback", test_playback);
    qtest_add_func("sun4u-cs4231/late-tc", test_late_tc);
    qtest_add_func("sun4u-cs4231/late-timer", test_late_timer);
    qtest_add_func("sun4u-cs4231/capture", test_capture);
    qtest_add_func("sun4u-cs4231/capture-gain", test_capture_gain);
    qtest_add_func("sun4u-cs4231/reset", test_reset);
    qtest_add_func("sun4u-cs4231/mix", test_mix);
    qtest_add_func("sun4u-cs4231/openbios", test_openbios);
    qtest_add_func("sun4u-cs4231/answer-rate", test_answer_rate);
    qtest_add_func("sun4u-cs4231/late-answer", test_late_answer);
    ret = g_test_run();
    if (obp_file) {
        unlink(obp_file);
    }
    return ret;
}
