/*
 * QTest: CS4231 playback through the APC DMA engine on the SPARCstation 5
 *
 * The test programs the chip the way the SunOS and NetBSD drivers do:
 * IOMMU mappings for two u-law buffers, the playback format in the codec,
 * the first buffer in the APC's next registers, the CSR with DMA on and
 * its interrupts enabled, and then playback on in the codec (PEN). Driven
 * by the virtual clock, the APC must take the first buffer (PI, the next
 * registers free again: PD), take the second one when the first has been
 * played and then run empty (PMI, PM, and the second buffer's PI with
 * them), in real time at 8000 Hz, with each
 * of those interrupts at SBus level 5, the CPU's level 9, as on the real
 * machine and as OpenBIOS's "intr" 9 says. The samples must reach the
 * audiodev decoded, all of them, also when the driver turns the DMA off as
 * soon as the pipe is empty: a wav file with the right values for exactly
 * the length of the two buffers.
 *
 * underrun-resume: a 10 ms buffer whose PI the driver answers with
 * nothing, so the pipe runs empty (PI and PMI); the next buffer, loaded
 * 1 ms later, is taken at once with its PI, and plays from where the
 * codec ran dry (its PMI 9 ms after the load), not from the next audio
 * callback (a 20 ms period here). One loaded 105 ms after the pipe ran
 * empty starts a stream, at the next callback.
 *
 * The capture cases at the end record the audiodev's input (silence from
 * -audiodev none) through the APC's capture registers; capture-gain sets
 * the input gain and source in I0 and I1 and checks that the codec takes
 * them (its trace) and that silence stays silence.
 *
 * The mixer cases at the very end use the codec's internal paths: the
 * post-mixed DAC output as the record source (I0/I1 source 3), with the
 * DAC's attenuation and mute, and the digital loopback (LBE and LBA in
 * I13), which with that source feeds the mixer's output back into the
 * DAC: a 6 dB loopback doubles a steady tone (1 / (1 - 0.5)). The wav
 * backend has no input, so the analog inputs AUX1 and LINE add silence;
 * mix-playback plays the two buffers with AUX1 unmuted, through the
 * codec's own mixer, and the wav file must still hold every sample in
 * place, without a gap. mix-registers checks the reset values (the
 * mixer's inputs muted) and how the codec reads the mixer registers.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"

/* SPARCstation 5 */
#define CS_BASE         0x6c000000ULL
#define IOMMU_BASE      0x10000000ULL
#define INTCTL_CPU0     0x71e00000ULL   /* per-CPU pending: 1 << PIL */
#define INTCTL_SYS      0x71e10000ULL   /* system pending: 1 << bit */

/* Codec and APC registers */
#define CS_IAR          (CS_BASE + 0x00)
#define CS_IDR          (CS_BASE + 0x04)
#define CS_STATUS       (CS_BASE + 0x08)
#define APC_CSR         (CS_BASE + 0x10)
#define APC_PVA         (CS_BASE + 0x30)
#define APC_PC          (CS_BASE + 0x34)
#define APC_PNVA        (CS_BASE + 0x38)
#define APC_PNC         (CS_BASE + 0x3c)

#define APC_IP          0x00800000
#define APC_PI          0x00400000
#define APC_EI          0x00100000
#define APC_IE          0x00080000
#define APC_PIE         0x00040000
#define APC_EIE         0x00010000
#define APC_PMI         0x00008000
#define APC_PM          0x00004000
#define APC_PD          0x00002000
#define APC_PMIE        0x00001000
#define APC_PPAUSE      0x00000080
#define APC_PDMA_GO     0x00000008
#define APC_ENABLES     (APC_IE | APC_PIE | APC_PMIE | APC_PDMA_GO)

#define CS_PFMT         8
#define CS_ICONF        9
#define CS_PFMT_ULAW_8K 0x20            /* u-law, mono, 24.576 MHz / 3072 */
#define CS_PEN          0x01
#define CS_IRQSTAT      24
#define CS_IRQ_PI       0x10
#define CS_IRQ_ALL      0x70            /* PI, CI and TI */
#define CS_INT          0x01            /* in CS_STATUS */
#define CS_ESI          11
#define CS_ESI_PUR      0x40            /* playback underrun (in CS_ESI) */

/* The buffers in RAM and their DVMA addresses through the IOMMU */
#define IOPTE_TABLE     0x200000ULL
#define BUF_RAM         0x100000ULL
#define BUF_DVMA        0xff000000U
#define BUF_LEN         800             /* 100 ms at 8000 Hz */
#define BUF2_OFFSET     0x1000          /* the second one on the next page */

#define CS_LEVEL        9               /* processor level, the "intr" */
#define CS_INTBIT       11              /* system bit: SBus level 5 */
#define OTHER_LEVELS    ((1u << 5) | (1u << 11))    /* not these */
#define IOMMU_INTBIT    30              /* system bit: the IOMMU, level 15 */
#define IOMMU_PGFLUSH   (IOMMU_BASE + 0x18)
#define IOMMU_AFSR      (IOMMU_BASE + 0x1000)
#define IOMMU_AFSR_ERR  0x80000000

/* Two u-law values and what they decode to (G.711) */
#define ULAW_POS        0xa0
#define ULAW_NEG        0x20
#define PCM_VALUE       7932

static void codec_write(QTestState *qts, uint8_t reg, uint8_t val)
{
    qtest_writeb(qts, CS_IAR, reg);
    qtest_writeb(qts, CS_IDR, val);
}

static uint8_t codec_read(QTestState *qts, uint8_t reg)
{
    qtest_writeb(qts, CS_IAR, reg);
    return qtest_readb(qts, CS_IDR);
}

/* Linux reads the status register as a byte */
static bool codec_int(QTestState *qts)
{
    return qtest_readb(qts, CS_STATUS) & CS_INT;
}

static bool level_pending(QTestState *qts, int level)
{
    return qtest_readl(qts, INTCTL_CPU0) & (1u << level);
}

/* Step the virtual clock 1 ms at a time until the CSR has `bits` */
static int64_t wait_csr(QTestState *qts, uint32_t bits, int64_t limit_ms)
{
    int64_t ms;

    for (ms = 0; ms < limit_ms; ms++) {
        if ((qtest_readl(qts, APC_CSR) & bits) == bits) {
            return ms;
        }
        qtest_clock_step(qts, 1000 * 1000);
    }
    g_assert_not_reached();
}

/*
 * The wav file is stereo: the mixer doubles a mono voice played into a
 * mono output (it adds left and right), so the test does not use one.
 */
static void check_wav(const char *path)
{
    g_autofree uint8_t *wav = NULL;
    gsize len, frames, i, start, sound;
    int16_t l, r;

    g_assert_true(g_file_get_contents(path, (gchar **)&wav, &len, NULL));
    g_assert_cmpuint(len, >, 44);
    g_assert_cmpmem(wav, 4, "RIFF", 4);
    g_assert_cmpuint(lduw_le_p(wav + 22), ==, 2);           /* channels */
    g_assert_cmpuint(ldl_le_p(wav + 24), ==, 8000);         /* Hz */
    g_assert_cmpuint(lduw_le_p(wav + 34), ==, 16);          /* bits */
    frames = (len - 44) / 4;

    /* Skip any silence before the sound starts */
    for (start = 0; start < frames; start++) {
        if (lduw_le_p(wav + 44 + 4 * start) != 0) {
            break;
        }
    }
    /* Both buffers, every sample, in order, and nothing after them */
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

#define CS_LAUX1        2
#define CS_RAUX1        3

static void do_playback(bool mixing)
{
    g_autofree char *wav = NULL;
    g_autofree char *log = NULL;
    g_autofree char *trace = NULL;
    uint8_t buf[BUF_LEN];
    QTestState *qts;
    uint32_t csr;
    int64_t t1, t2;
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    fd = g_file_open_tmp("sun4m-cs4231-mixplay-XXXXXX", &log, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = qtest_initf("-machine SS-5,audiodev=snd0 "
                      "-audiodev wav,id=snd0,path=%s,out.frequency=8000,"
                      "out.channels=2,out.format=s16 -trace cs4231_mix -D %s",
                      wav, log);
    if (mixing) {
        /* AUX1 unmuted at 0 dB: the codec mixes its output itself */
        codec_write(qts, CS_LAUX1, 0x08);
        codec_write(qts, CS_RAUX1, 0x08);
    }

    /* Before anything is loaded: the pipe is empty, no interrupt */
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_PM | APC_PD | APC_IP), ==, APC_PM | APC_PD);

    /* Two pages mapped at BUF_DVMA, the second buffer on the second */
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOPTE_TABLE + 4, ((BUF_RAM + BUF2_OFFSET) >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);         /* 16 MB range, enabled */
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    memset(buf, ULAW_NEG, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + BUF2_OFFSET, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);

    /* Loaded, but the codec has not asked for samples: nothing taken */
    qtest_clock_step(qts, 50 * 1000 * 1000);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_PI | APC_PD | APC_IP), ==, 0);
    g_assert_false(level_pending(qts, CS_LEVEL));

    /* PEN: the first buffer is taken at the next audio callback */
    codec_write(qts, CS_ICONF, CS_PEN);
    t1 = wait_csr(qts, APC_PI, 100);
    g_assert_cmpint(t1, <=, 20);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_IP | APC_PD | APC_PM), ==, APC_IP | APC_PD);
    g_assert_cmphex(qtest_readl(qts, APC_PVA) & 0xfffff000, ==, BUF_DVMA);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), <=, BUF_LEN);
    g_assert_true(level_pending(qts, CS_LEVEL));
    g_assert_true(qtest_readl(qts, INTCTL_SYS) & (1u << CS_INTBIT));
    g_assert_false(qtest_readl(qts, INTCTL_CPU0) & OTHER_LEVELS);

    /* The driver clears PI and loads the second buffer */
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_PI | APC_IP));
    g_assert_false(level_pending(qts, CS_LEVEL));
    qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    g_assert_false(qtest_readl(qts, APC_CSR) & APC_PD);

    /* It takes the second one when the first has played: about 100 ms */
    t2 = wait_csr(qts, APC_PI, 300);
    g_assert_cmpint(t2, >=, 80);
    g_assert_cmpint(t2, <=, 130);
    g_assert_cmphex(qtest_readl(qts, APC_PVA) & 0xfffff000, ==,
                    BUF_DVMA + BUF2_OFFSET);
    g_assert_true(qtest_readl(qts, APC_CSR) & APC_PD);
    g_assert_true(level_pending(qts, CS_LEVEL));
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);

    /*
     * No third buffer: the pipe runs empty when the second has played, and
     * the second buffer's end gives a PI with the PMI
     */
    t2 = wait_csr(qts, APC_PMI, 300);
    g_assert_cmpint(t2, >=, 80);
    g_assert_cmpint(t2, <=, 130);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_IP | APC_PI | APC_PM | APC_PD), ==,
                    APC_IP | APC_PI | APC_PM | APC_PD);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), ==, 0);
    g_assert_cmphex(qtest_readl(qts, APC_PVA), ==,
                    BUF_DVMA + BUF2_OFFSET + BUF_LEN);
    g_assert_true(level_pending(qts, CS_LEVEL));

    /* At once PI and PMI cleared and the DMA off, as a driver may: quiet */
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI);
    g_assert_false(qtest_readl(qts, APC_CSR) & APC_IP);
    g_assert_false(level_pending(qts, CS_LEVEL));
    /* The backend still plays what was taken ahead; then the file */
    qtest_clock_step(qts, 300 * 1000 * 1000);
    qtest_quit(qts);
    check_wav(wav);
    unlink(wav);
    g_assert_true(g_file_get_contents(log, &trace, NULL, NULL));
    unlink(log);
    g_assert_true(!!strstr(trace, "the codec mixes its output: 1") == mixing);
}

static void test_playback(void)
{
    do_playback(false);
}

/*
 * PUR in I11: set while the codec has nothing to play, clear while it
 * plays. Solaris's audiocs waits for it after it stops the playback DMA
 * (100000 reads of I11 at most); without it audioplay came back late.
 */
static void test_underrun(void)
{
    uint8_t buf[BUF_LEN];
    QTestState *qts;

    qts = qtest_init("-machine SS-5,audiodev=snd0 -audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    /* Nothing given to the codec yet, with or without PEN */
    g_assert_true(codec_read(qts, CS_ESI) & CS_ESI_PUR);
    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);

    /* Playing the 100 ms buffer: no underrun */
    wait_csr(qts, APC_PI, 100);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    g_assert_false(codec_read(qts, CS_ESI) & CS_ESI_PUR);
    qtest_clock_step(qts, 50 * 1000 * 1000);
    g_assert_false(codec_read(qts, CS_ESI) & CS_ESI_PUR);

    /* Played: the pipe is empty, and so is the codec */
    wait_csr(qts, APC_PMI, 200);
    g_assert_true(codec_read(qts, CS_ESI) & CS_ESI_PUR);

    /* audiocs's stop: pause, then PUR at once, without the clock moving */
    qtest_writel(qts, APC_CSR, APC_PMI | APC_ENABLES | APC_PPAUSE);
    g_assert_true(qtest_readl(qts, APC_CSR) & APC_PM);
    qtest_writel(qts, APC_CSR, APC_IE | APC_PIE | APC_PMIE);
    g_assert_true(codec_read(qts, CS_ESI) & CS_ESI_PUR);
    /* I11 stays read only */
    codec_write(qts, CS_ESI, 0x00);
    g_assert_true(codec_read(qts, CS_ESI) & CS_ESI_PUR);
    qtest_quit(qts);
}

#define RESUME_LEN      80              /* 10 ms at 8000 Hz */

static void test_underrun_resume(void)
{
    uint8_t buf[RESUME_LEN];
    QTestState *qts;
    int64_t t;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0,timer-period=20000");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + 0x100, buf, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + 0x200, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, RESUME_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);

    /* Its PI answered with nothing: the pipe runs empty 10 ms later */
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    t = wait_csr(qts, APC_PMI, 100);
    g_assert_cmpint(t, >=, 9);
    g_assert_cmpint(t, <=, 11);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);

    /*
     * The next buffer 1 ms later: its PI soon, not at the callback. It is
     * within the 5 ms in which a late buffer leaves no gap, where the PI
     * waits 2 ms for the driver to be out of its write.
     */
    qtest_clock_step(qts, 1000 * 1000);
    qtest_writel(qts, APC_PNVA, BUF_DVMA + 0x100);
    qtest_writel(qts, APC_PNC, RESUME_LEN);
    t = wait_csr(qts, APC_PI, 100);
    g_assert_cmpint(t, <=, 2);
    g_assert_true(qtest_readl(qts, APC_CSR) & APC_PD);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);

    /* It plays from where the codec ran dry: empty 9 ms after the load */
    t += wait_csr(qts, APC_PMI, 100);
    g_assert_cmpint(t, >=, 8);
    g_assert_cmpint(t, <=, 10);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);

    /* 105 ms later the next one starts a stream: at the next callback */
    qtest_clock_step(qts, 105 * 1000 * 1000);
    qtest_writel(qts, APC_PNVA, BUF_DVMA + 0x200);
    qtest_writel(qts, APC_PNC, RESUME_LEN);
    t = wait_csr(qts, APC_PI, 100);
    g_assert_cmpint(t, >=, 1);
    g_assert_cmpint(t, <=, 20);
    qtest_quit(qts);
}

/* DMA off drops the buffers, and the reset bit clears the APC */
static void test_stop_reset(void)
{
    QTestState *qts = qtest_init("-machine SS-5,audiodev=snd0 "
                                 "-audiodev none,id=snd0");

    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);
    g_assert_true(level_pending(qts, CS_LEVEL));

    /* DMA off: the buffer is dropped, the pipe empty */
    qtest_writel(qts, APC_CSR, APC_PI | (APC_ENABLES & ~APC_PDMA_GO));
    g_assert_cmpuint(qtest_readl(qts, APC_PC), ==, 0);
    g_assert_true(qtest_readl(qts, APC_CSR) & APC_PM);
    g_assert_false(level_pending(qts, CS_LEVEL));

    /* Reset: CSR back to the empty state, nothing pending */
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, 0x1);
    g_assert_cmphex(qtest_readl(qts, APC_CSR) & ~0x1, ==,
                    APC_PM | APC_PD | 0x800 | 0x400);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), ==, 0);
    qtest_quit(qts);
}

/*
 * A short sound, as SimCity's audiomixer writes them: one buffer of 40
 * bytes (5 ms). SunOS's interrupt handler looks at PMI before PI and acts
 * on PMI only after a PI has found nothing more to load, so the two must
 * come in two interrupts: PI first, PMI only after PI has been cleared
 * and the codec has played the buffer. Before the fix both were set in
 * the same audio callback.
 */
#define SHORT_LEN       40

static void test_short_buffer(void)
{
    QTestState *qts;
    uint8_t buf[SHORT_LEN];
    uint32_t csr;
    int64_t ms;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, SHORT_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);

    /* The first interrupt: PI alone */
    for (ms = 0; ms < 100; ms++) {
        csr = qtest_readl(qts, APC_CSR);
        if (csr & (APC_PI | APC_PMI)) {
            break;
        }
        qtest_clock_step(qts, 1000 * 1000);
    }
    g_assert_cmpint(ms, <, 100);
    g_assert_cmphex(csr & (APC_PI | APC_PMI), ==, APC_PI);

    /* While the driver has not cleared PI, no PMI, however long */
    qtest_clock_step(qts, 50 * 1000 * 1000);
    g_assert_false(qtest_readl(qts, APC_CSR) & APC_PMI);

    /*
     * PI cleared, nothing more loaded: the buffer has long been played,
     * so PMI comes at once, as an interrupt of its own, with the PI of
     * the buffer's end
     */
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    g_assert_cmpint(wait_csr(qts, APC_PMI, 20), ==, 0);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_IP | APC_PI | APC_PM | APC_PD), ==,
                    APC_IP | APC_PI | APC_PM | APC_PD);
    g_assert_true(level_pending(qts, CS_LEVEL));
    qtest_quit(qts);
}

/*
 * A long buffer and then a short one: the short one's PI comes when the
 * codec gets to it, and its PMI not before the codec has played it.
 */
static void test_short_tail(void)
{
    QTestState *qts;
    uint8_t buf[BUF_LEN];
    int64_t t_pi, t_pmi;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOPTE_TABLE + 4, ((BUF_RAM + BUF2_OFFSET) >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + BUF2_OFFSET, buf, SHORT_LEN);

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_PNC, SHORT_LEN);

    /* PI for the 5 ms buffer when the 100 ms one has played, PMI apart */
    t_pi = wait_csr(qts, APC_PI, 300);
    g_assert_cmpint(t_pi, >=, 80);
    g_assert_false(qtest_readl(qts, APC_CSR) & APC_PMI);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    t_pmi = wait_csr(qts, APC_PMI, 100);
    g_assert_cmpint(t_pmi, >=, 3);
    g_assert_cmpint(t_pmi, <=, 20);
    qtest_quit(qts);
}

/*
 * A driver that loads the next buffer as soon as the next registers are
 * free (PD), without waiting for the PI: 800 bytes, then 40, then 40 more
 * when PD shows. Each buffer taken must give a PI of its own, so PD must
 * not show before the PI of the buffer that was taken.
 */
static void test_load_on_pd(void)
{
    QTestState *qts;
    uint8_t buf[BUF_LEN];
    uint32_t csr;
    int64_t ms;
    int npi = 0, npmi = 0;
    bool loaded = false;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOPTE_TABLE + 4, ((BUF_RAM + BUF2_OFFSET) >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + BUF2_OFFSET, buf, SHORT_LEN);

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);
    npi++;
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_PNC, SHORT_LEN);

    for (ms = 0; ms < 400; ms++) {
        csr = qtest_readl(qts, APC_CSR);
        if (!loaded && (csr & APC_PD) && !(csr & APC_PI)) {
            /* the same 40 bytes once more */
            qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF2_OFFSET);
            qtest_writel(qts, APC_PNC, SHORT_LEN);
            loaded = true;
        }
        if ((csr & (APC_PI | APC_PMI)) == APC_PI) {
            npi++;
            qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
        }
        if (csr & APC_PMI) {
            /* the last buffer's end: its PI with the PMI */
            g_assert_true(csr & APC_PI);
            npmi++;
            qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
        }
        qtest_clock_step(qts, 1000 * 1000);
    }
    g_assert_true(loaded);
    g_assert_cmpint(npi, ==, 3);
    g_assert_cmpint(npmi, ==, 1);
    qtest_quit(qts);
}

/*
 * A stream of short buffers, each loaded when the PI for the one before
 * comes: 20 times 40 bytes are 100 ms of sound and must play in that
 * time, one after the other. Taken only at the audio callbacks, every
 * 10 ms, each 5 ms buffer was followed by 5 ms of nothing.
 */
#define CHAIN_BUFS      20

static void test_short_chain(void)
{
    QTestState *qts;
    uint8_t buf[SHORT_LEN];
    uint32_t csr;
    int64_t ms;
    int loaded = 1;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, SHORT_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);

    for (ms = 0; ms < 400; ms++) {
        csr = qtest_readl(qts, APC_CSR);
        if (csr & APC_PMI) {
            break;
        }
        if (csr & APC_PI) {
            /* never with the PMI: that is short-buffer's case */
            qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
            if (loaded < CHAIN_BUFS) {
                qtest_writel(qts, APC_PNVA, BUF_DVMA);
                qtest_writel(qts, APC_PNC, SHORT_LEN);
                loaded++;
            }
        }
        qtest_clock_step(qts, 1000 * 1000);
    }
    g_assert_cmpint(loaded, ==, CHAIN_BUFS);
    g_assert_cmpint(ms, >=, 95);
    g_assert_cmpint(ms, <=, 125);
    qtest_quit(qts);
}

/*
 * The same stream from a driver that loads each buffer only on the PMI of
 * the one before, as OpenBSD's does. It comes a moment after the pipe ran
 * empty, and must follow without a gap: the codec asks for samples all the
 * time. Taken only at the next audio callback, each left some ms of nothing.
 * The driver counts a buffer as played at its PMI and only clears a PI, so
 * the PMIs are what must be one for each buffer.
 */
static void test_pmi_chain(void)
{
    QTestState *qts;
    uint8_t buf[SHORT_LEN];
    uint32_t csr;
    int64_t ms;
    int loaded = 1, npmi = 0;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, SHORT_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);

    for (ms = 0; ms < 600; ms++) {
        csr = qtest_readl(qts, APC_CSR);
        qtest_writel(qts, APC_CSR, (csr & (APC_PI | APC_PMI)) | APC_ENABLES);
        if (csr & APC_PMI) {
            npmi++;
            if (loaded == CHAIN_BUFS) {
                break;
            }
            qtest_writel(qts, APC_PNVA, BUF_DVMA);
            qtest_writel(qts, APC_PNC, SHORT_LEN);
            loaded++;
            /* no PI yet: the driver is still in its interrupt handler */
            g_assert_false(qtest_readl(qts, APC_CSR) & APC_PI);
        }
        qtest_clock_step(qts, 1000 * 1000);
    }
    g_assert_cmpint(loaded, ==, CHAIN_BUFS);
    g_assert_cmpint(npmi, ==, CHAIN_BUFS);
    g_assert_cmpint(ms, >=, 95);
    g_assert_cmpint(ms, <=, 125);
    qtest_quit(qts);
}

/*
 * The drivers' interrupt handlers, as far as the playback goes: what each
 * takes for a played buffer, and when it loads the next one. All read the
 * CSR and write it back first.
 *
 * OpenBSD (sparc and sparc64) and FreeBSD: a PMI is a played buffer, and
 * only then is the next one loaded. A PI is just cleared.
 * NetBSD: a PI with PD, whatever PMI says, and one load.
 * Linux 2.6 and later: a PI with PD and without PMI, and loads while PD.
 */
typedef enum { DRV_PMI, DRV_PI, DRV_PI_NO_PMI } PlayDriver;

typedef struct {
    int loaded, done, pi, both;
} PlayCount;

static void drv_load(QTestState *qts, PlayCount *c)
{
    if (c->loaded < CHAIN_BUFS) {
        qtest_writel(qts, APC_PNVA, BUF_DVMA + (c->loaded & 1) * SHORT_LEN);
        qtest_writel(qts, APC_PNC, SHORT_LEN);
        c->loaded++;
    }
}

static void drv_intr(QTestState *qts, PlayDriver drv, PlayCount *c)
{
    uint32_t csr = qtest_readl(qts, APC_CSR);

    qtest_writel(qts, APC_CSR, (csr & (APC_PI | APC_PMI)) | APC_ENABLES);
    c->pi += !!(csr & APC_PI);
    c->both += (csr & (APC_PI | APC_PMI)) == (APC_PI | APC_PMI);
    switch (drv) {
    case DRV_PMI:
        if (csr & APC_PMI) {
            c->done++;
            drv_load(qts, c);
        }
        break;
    case DRV_PI:
        if ((csr & APC_PI) && (csr & APC_PD)) {
            c->done++;
            drv_load(qts, c);
        }
        break;
    case DRV_PI_NO_PMI:
        if ((csr & APC_PI) && (csr & APC_PD) && !(csr & APC_PMI)) {
            c->done++;
            while (c->loaded < CHAIN_BUFS &&
                   (qtest_readl(qts, APC_CSR) & APC_PD)) {
                drv_load(qts, c);
            }
        }
        break;
    }
}

/*
 * Play CHAIN_BUFS buffers of 5 ms. The interrupt is answered within 100 us,
 * but once, in the middle, 12 ms late if late is set: the pipe has run
 * empty by then. Returns the ms until 30 ms went by without an interrupt.
 */
static int64_t drv_play(PlayDriver drv, bool late, PlayCount *c)
{
    QTestState *qts;
    uint8_t buf[2 * SHORT_LEN];
    int64_t t, last = 0;

    memset(c, 0, sizeof(*c));
    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    drv_load(qts, c);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);

    for (t = 0; t - last < 300; t++) {
        if (level_pending(qts, CS_LEVEL)) {
            if (late && c->loaded == CHAIN_BUFS / 2) {
                late = false;
                qtest_clock_step(qts, 12 * 1000 * 1000);
                t += 120;
            }
            drv_intr(qts, drv, c);
            last = t;
        }
        if (!level_pending(qts, CS_LEVEL)) {
            qtest_clock_step(qts, 100 * 1000);
        }
    }
    qtest_quit(qts);
    return last / 10;
}

/*
 * Each driver must play all its buffers, count each once and not stop,
 * also after a late answer. The APC raises more PIs than there are
 * buffers when it runs empty between them: one with the PMI at a buffer's
 * end and one when the codec starts the buffer loaded after it. Neither
 * can be left out. Solaris 2.6 needs the first (end-pi). Without the
 * second NetBSD counts a buffer too few, and Linux, which ignores a PI
 * that comes with a PMI, never loads again.
 */
static void drv_check(PlayDriver drv, int done)
{
    PlayCount c;
    int64_t ms;
    int late;

    for (late = 0; late < 2; late++) {
        ms = drv_play(drv, late, &c);
        g_test_message("%s: %d loaded, %d done, %d PI (%d with PMI), %"
                       PRId64 " ms", late ? "late" : "in time",
                       c.loaded, c.done, c.pi, c.both, ms);
        g_assert_cmpint(c.loaded, ==, CHAIN_BUFS);
        g_assert_cmpint(c.done, ==, done);
        g_assert_cmpint(ms, >=, 95);
        /* 12 ms late: the 5 ms still playing, 2 ms of the gap made up */
        g_assert_cmpint(ms, <=, late ? 135 : 125);
    }
}

static void test_driver_pmi(void)
{
    drv_check(DRV_PMI, CHAIN_BUFS);
}

/* the first buffer's start is a PI too, so one more than the buffers */
static void test_driver_pi(void)
{
    drv_check(DRV_PI, CHAIN_BUFS + 1);
}

/* the same, less the end of the last buffer, which comes with the PMI */
static void test_driver_pi_no_pmi(void)
{
    drv_check(DRV_PI_NO_PMI, CHAIN_BUFS);
}

/*
 * FreeBSD turns the DMA off to stop, then waits for the codec's underrun flag
 * and complains after half a second without it.
 */
static void test_underrun_go_off(void)
{
    QTestState *qts;
    uint8_t buf[SHORT_LEN];

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, SHORT_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);
    g_assert_cmphex(codec_read(qts, 11) & 0x40, ==, 0);
    qtest_writel(qts, APC_CSR, 0);
    g_assert_cmphex(codec_read(qts, 11) & 0x40, ==, 0x40);
    qtest_quit(qts);
}

/*
 * Linux's snd_cs4231_sbus_interrupt() whole, with the codec's flags: it
 * does nothing, not even clear the APC, unless the codec's INT is set. It
 * clears what it read from the CSR, acts on a PI with PD and without PMI,
 * and at the end clears the flags in I24. An interrupt that the APC raises
 * between the two must still be seen. Returns false if not handled.
 */
static bool linux_intr(QTestState *qts, PlayCount *c, int64_t in_handler)
{
    uint32_t csr;

    if (!codec_int(qts)) {
        return false;
    }
    csr = qtest_readl(qts, APC_CSR);
    qtest_writel(qts, APC_CSR, (csr & (APC_PI | APC_PMI)) | APC_ENABLES);
    if (in_handler) {
        qtest_clock_step(qts, in_handler);
    }
    c->pi += !!(csr & APC_PI);
    c->both += (csr & (APC_PI | APC_PMI)) == (APC_PI | APC_PMI);
    if ((csr & APC_PI) && (csr & APC_PD) && !(csr & APC_PMI)) {
        c->done++;
        while (c->loaded < CHAIN_BUFS &&
               (qtest_readl(qts, APC_CSR) & APC_PD)) {
            drv_load(qts, c);
        }
    }
    if (codec_read(qts, CS_IRQSTAT) & CS_IRQ_PI) {
        codec_write(qts, CS_IRQSTAT, 0);
    }
    return true;
}

/*
 * CHAIN_BUFS buffers of 5 ms with that handler. From the middle on, nlate
 * answers in a row come late: the first late_us[0] after its interrupt,
 * the second late_us[1] and so on in turns; and if in_handler_us is set the
 * handler itself is held up that long between the APC and the load. It
 * must play all and not stop.
 */
static void linux_play(const char *name, int nlate, const int late_us[2],
                       int in_handler_us)
{
    QTestState *qts;
    uint8_t buf[2 * SHORT_LEN];
    PlayCount c = { 0 };
    int idle, n = 0, unhandled = 0, max_unhandled = 0;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    drv_load(qts, &c);
    codec_write(qts, CS_ICONF, CS_PEN);

    /* until 100 ms went by without an interrupt that was handled */
    for (idle = 0; idle < 1000; idle++) {
        if (level_pending(qts, CS_LEVEL)) {
            bool late = c.loaded >= CHAIN_BUFS / 2 && n < nlate;

            if (late && late_us[n & 1]) {
                qtest_clock_step(qts, late_us[n & 1] * 1000);
            }
            if (linux_intr(qts, &c, late ? in_handler_us * 1000 : 0)) {
                n += late;
                idle = 0;
                unhandled = 0;
            } else {
                unhandled++;
                max_unhandled = MAX(max_unhandled, unhandled);
            }
        }
        qtest_clock_step(qts, 100 * 1000);
    }
    g_test_message("%s: %d loaded, %d done, %d PI (%d with PMI), not handled "
                   "%d times in a row", name, c.loaded, c.done, c.pi, c.both,
                   max_unhandled);
    g_assert_cmpint(c.loaded, ==, CHAIN_BUFS);
    /* the end of the last buffer comes with the PMI, and is not counted */
    g_assert_cmpint(c.done, ==, CHAIN_BUFS);
    g_assert_cmpint(max_unhandled, ==, 0);
    qtest_quit(qts);
}

static void test_linux_in_time(void)
{
    linux_play("in time", 0, (int[2]) { 0, 0 }, 0);
}

static void test_linux_late(void)
{
    linux_play("one late", 1, (int[2]) { 12000, 0 }, 0);
}

static void test_linux_late_twice(void)
{
    linux_play("two late", 2, (int[2]) { 12000, 2000 }, 0);
    linux_play("two later", 2, (int[2]) { 12000, 12000 }, 0);
}

static void test_linux_late_often(void)
{
    linux_play("late in turns", 1000, (int[2]) { 7000, 2000 }, 0);
    linux_play("all late", 1000, (int[2]) { 12000, 12000 }, 0);
}

/* The host takes the CPU away in the middle of the handler */
static void test_linux_late_inside(void)
{
    linux_play("late inside", 1000, (int[2]) { 0, 0 }, 7000);
    linux_play("late and inside", 1000, (int[2]) { 7000, 2000 }, 2000);
}

static void migrate_to_file(QTestState *qts, const char *uri)
{
    QDict *rsp;
    const char *status;
    int i;

    qtest_qmp_assert_success(qts, "{'execute': 'migrate',"
                             " 'arguments': {'uri': %s}}", uri);
    for (i = 0; i < 3000; i++) {
        rsp = qtest_qmp_assert_success_ref(qts,
                                           "{'execute': 'query-migrate'}");
        status = qdict_haskey(rsp, "status") ? qdict_get_str(rsp, "status")
                                             : "";
        if (!strcmp(status, "completed")) {
            qobject_unref(rsp);
            return;
        }
        g_assert_cmpstr(status, !=, "failed");
        qobject_unref(rsp);
        g_usleep(10 * 1000);
    }
    g_assert_not_reached();
}

/*
 * The destination loads the file and resumes before our QMP client has
 * connected, so its RESUME event is lost: poll the status instead.
 */
static void wait_running(QTestState *qts)
{
    QDict *rsp;
    bool running;
    int i;

    for (i = 0; i < 1000; i++) {
        rsp = qtest_qmp_assert_success_ref(qts,
                                           "{'execute': 'query-status'}");
        running = !strcmp(qdict_get_str(rsp, "status"), "running");
        qobject_unref(rsp);
        if (running) {
            return;
        }
        g_usleep(10 * 1000);
    }
    g_error("destination not running 10 s after -incoming");
}

/*
 * A buffer loaded while a PMI is pending: its PI waits until the driver has
 * cleared the PMI, however long that takes, and also over a migration.
 * Until then PD stays clear. I24 cleared with the PMI pending leaves the
 * codec's INT set, or Linux would never look at the PMI; without one it
 * clears INT.
 */
static void test_pi_after_pmi(void)
{
    g_autofree char *path = NULL;
    g_autofree char *uri = NULL;
    QTestState *qts, *dst;
    uint8_t buf[SHORT_LEN];
    uint32_t csr;
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-XXXXXX.mig", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    uri = g_strdup_printf("file:%s", path);

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, SHORT_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);

    /* the PI answered 12 ms late: the PMI at once; then the next buffer */
    qtest_clock_step(qts, 12 * 1000 * 1000);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    g_assert_true(qtest_readl(qts, APC_CSR) & APC_PMI);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, SHORT_LEN);
    codec_write(qts, CS_IRQSTAT, 0);
    g_assert_true(codec_int(qts));
    g_assert_cmphex(codec_read(qts, CS_IRQSTAT) & CS_IRQ_PI, ==, CS_IRQ_PI);

    /* no PI of the new buffer: PD would come with it */
    qtest_clock_step(qts, 20 * 1000 * 1000);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_PMI | APC_PD), ==, APC_PMI);
    migrate_to_file(qts, uri);
    qtest_quit(qts);

    dst = qtest_initf("-machine SS-5,audiodev=snd0 -audiodev none,id=snd0 "
                      "-incoming %s", uri);
    wait_running(dst);
    csr = qtest_readl(dst, APC_CSR);
    g_assert_cmphex(csr & (APC_PMI | APC_PD), ==, APC_PMI);
    qtest_writel(dst, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    /* at once but for qtest, whose clock starts again on the other side */
    wait_csr(dst, APC_PI, 100);
    csr = qtest_readl(dst, APC_CSR);
    g_assert_cmphex(csr & (APC_PI | APC_PMI | APC_PD), ==, APC_PI | APC_PD);
    g_assert_true(level_pending(dst, CS_LEVEL));
    g_assert_true(codec_int(dst));

    /* DMA off: nothing pending any more, and I24 clears INT */
    qtest_writel(dst, APC_CSR, APC_PI | APC_PMI);
    codec_write(dst, CS_IRQSTAT, 0);
    g_assert_false(codec_int(dst));
    qtest_quit(dst);
    unlink(path);
}

/*
 * A migration in the middle of a short sound: the 40 bytes have been
 * taken and PI is set, the driver has not cleared it yet, and PMI waits
 * behind it. On the other side the PI is cleared, and PMI must still
 * come: SunOS's AUDIO_DRAIN sleeps until it does.
 */
static void test_migrate(void)
{
    g_autofree char *path = NULL;
    g_autofree char *uri = NULL;
    QTestState *src, *dst;
    uint8_t buf[SHORT_LEN];
    uint32_t csr;
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-XXXXXX.mig", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    uri = g_strdup_printf("file:%s", path);

    src = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(src, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(src, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(src, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(src, BUF_RAM, buf, sizeof(buf));
    codec_write(src, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(src, APC_PNVA, BUF_DVMA);
    qtest_writel(src, APC_PNC, SHORT_LEN);
    qtest_writel(src, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(src, CS_ICONF, CS_PEN);
    wait_csr(src, APC_PI, 100);
    csr = qtest_readl(src, APC_CSR);
    g_assert_cmphex(csr & (APC_PI | APC_PMI), ==, APC_PI);
    migrate_to_file(src, uri);
    qtest_quit(src);

    dst = qtest_initf("-machine SS-5,audiodev=snd0 -audiodev none,id=snd0 "
                      "-incoming %s", uri);
    wait_running(dst);
    csr = qtest_readl(dst, APC_CSR);
    g_assert_cmphex(csr & (APC_PI | APC_PMI), ==, APC_PI);
    g_assert_true(level_pending(dst, CS_LEVEL));

    /*
     * The driver clears the PI; the buffer plays out, then PMI, with the
     * PI of the buffer's end (the cs4231/pmi-pi subsection)
     */
    qtest_writel(dst, APC_CSR, APC_PI | APC_ENABLES);
    g_assert_cmpint(wait_csr(dst, APC_PMI | APC_PI, 100), <=, 20);
    g_assert_true(level_pending(dst, CS_LEVEL));
    qtest_quit(dst);
    unlink(path);
}

/*
 * The codec's INT status bit and I24's PI come with the APC's playback
 * interrupts: Linux ignores an interrupt without INT. Writing I24 clears
 * the flags written as 0 and INT with the last one; writing the status
 * register clears INT and all of I24's flags. They do not drive the interrupt line: SunOS never
 * clears them, and the line follows the APC CSR alone.
 */
static void test_codec_int(void)
{
    QTestState *qts;
    uint8_t buf[BUF_LEN];

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    g_assert_false(codec_int(qts));
    g_assert_cmphex(codec_read(qts, CS_IRQSTAT), ==, 0);

    /* The APC's PI sets INT and I24's PI */
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);
    g_assert_true(level_pending(qts, CS_LEVEL));
    g_assert_true(codec_int(qts));
    g_assert_cmphex(codec_read(qts, CS_IRQSTAT) & CS_IRQ_PI, ==, CS_IRQ_PI);

    /* PI cleared in the APC only, as SunOS does: the line goes, INT stays */
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    g_assert_false(level_pending(qts, CS_LEVEL));
    g_assert_true(codec_int(qts));

    /* A 1 written to I24's PI keeps it; a 0 clears it, and INT with it */
    codec_write(qts, CS_IRQSTAT, CS_IRQ_PI);
    g_assert_true(codec_int(qts));
    g_assert_cmphex(codec_read(qts, CS_IRQSTAT) & CS_IRQ_PI, ==, CS_IRQ_PI);
    codec_write(qts, CS_IRQSTAT, 0);
    g_assert_false(codec_int(qts));
    g_assert_cmphex(codec_read(qts, CS_IRQSTAT), ==, 0);

    /*
     * No next buffer: PMI (with the end's PI) sets them again; a status
     * write clears INT and
     * I24's PI, CI and TI
     */
    wait_csr(qts, APC_PMI, 300);
    g_assert_true(level_pending(qts, CS_LEVEL));
    g_assert_true(codec_int(qts));
    g_assert_cmphex(codec_read(qts, CS_IRQSTAT) & CS_IRQ_PI, ==, CS_IRQ_PI);
    qtest_writeb(qts, CS_STATUS, 0);
    g_assert_false(codec_int(qts));
    g_assert_cmphex(codec_read(qts, CS_IRQSTAT) & CS_IRQ_ALL, ==, 0);
    /* the line still follows the APC */
    g_assert_true(level_pending(qts, CS_LEVEL));
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    g_assert_false(level_pending(qts, CS_LEVEL));
    qtest_quit(qts);
}

/* The frames of sound in a wav file, after any silence before them */
static gsize wav_sound_frames(const char *path)
{
    g_autofree uint8_t *wav = NULL;
    gsize len, frames, start, sound;

    g_assert_true(g_file_get_contents(path, (gchar **)&wav, &len, NULL));
    g_assert_cmpuint(len, >, 44);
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
    return sound;
}

/*
 * A stop in the middle of a buffer, as Linux stops when its last period
 * has played: the driver zeroes the counts and turns the DMA off while
 * the APC has taken up to 50 ms past the codec's position. What was
 * taken past that point must not reach the audiodev: the wav file must
 * end where the codec was at the stop. playback checks that a stop at
 * PMI still plays everything that was taken.
 */
#define STOP_MS         40

static void test_mid_stop(void)
{
    g_autofree char *wav = NULL;
    uint8_t buf[BUF_LEN];
    QTestState *qts;
    gsize sound;
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = qtest_initf("-machine SS-5,audiodev=snd0 "
                      "-audiodev wav,id=snd0,path=%s,out.frequency=8000,"
                      "out.channels=2,out.format=s16", wav);
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);

    /* The codec starts on the buffer with its PI */
    wait_csr(qts, APC_PI, 100);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    qtest_clock_step(qts, STOP_MS * 1000 * 1000);
    g_assert_false(qtest_readl(qts, APC_CSR) & APC_PMI);

    /* Linux's stop: counts to 0, then the DMA off */
    qtest_writel(qts, APC_PNC, 0);
    qtest_writel(qts, APC_PNVA, 0);
    qtest_writel(qts, APC_PC, 0);
    qtest_writel(qts, APC_PVA, 0);
    qtest_writel(qts, APC_CSR, APC_IE | APC_PIE | APC_PMIE);
    qtest_clock_step(qts, 300 * 1000 * 1000);
    qtest_quit(qts);

    /* What the codec played in STOP_MS ms at 8000 Hz, and no more */
    sound = wav_sound_frames(wav);
    g_assert_cmpuint(sound, >=, (STOP_MS - 2) * 8);
    g_assert_cmpuint(sound, <=, (STOP_MS + 2) * 8);
    unlink(wav);
}

/*
 * A migration while the APC has taken samples ahead of the codec: 20 ms
 * into a 100 ms buffer it has taken up to 70 ms of it. On the other side
 * the address and count must read as before (the codec's position), the
 * codec must play the rest of the buffer, what was taken ahead included,
 * and PMI must come when it has, 80 ms later.
 */
static void test_migrate_fifo(void)
{
    g_autofree char *path = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *wav = NULL;
    QTestState *src, *dst;
    uint8_t buf[BUF_LEN];
    uint32_t pva, pc;
    int64_t t, now;
    gsize sound;
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-XXXXXX.mig", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    uri = g_strdup_printf("file:%s", path);
    fd = g_file_open_tmp("sun4m-cs4231-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);

    src = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(src, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(src, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(src, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(src, BUF_RAM, buf, sizeof(buf));
    codec_write(src, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(src, APC_PNVA, BUF_DVMA);
    qtest_writel(src, APC_PNC, BUF_LEN);
    qtest_writel(src, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(src, CS_ICONF, CS_PEN);
    wait_csr(src, APC_PI, 100);
    qtest_writel(src, APC_CSR, APC_PI | APC_ENABLES);
    qtest_clock_step(src, 20 * 1000 * 1000);

    /* The codec's position, about 160 bytes in, not the APC's */
    now = qtest_clock_step(src, 1);
    pva = qtest_readl(src, APC_PVA);
    pc = qtest_readl(src, APC_PC);
    g_assert_cmphex(pva + pc, ==, BUF_DVMA + BUF_LEN);
    g_assert_cmpuint(pc, >=, BUF_LEN - 180);
    g_assert_cmpuint(pc, <=, BUF_LEN - 150);
    migrate_to_file(src, uri);
    qtest_quit(src);

    dst = qtest_initf("-machine SS-5,audiodev=snd0 "
                      "-audiodev wav,id=snd0,path=%s,out.frequency=8000,"
                      "out.channels=2,out.format=s16 -incoming %s", wav, uri);
    wait_running(dst);
    /*
     * Under TCG and KVM the virtual clock goes on from the source's; the
     * qtest clock starts at 0 in each process, so set it
     */
    qtest_clock_step(dst, now - qtest_clock_step(dst, 1));
    g_assert_cmphex(qtest_readl(dst, APC_PVA), ==, pva);
    g_assert_cmphex(qtest_readl(dst, APC_PC), ==, pc);

    /* PMI when the codec has played the other 80 ms */
    t = wait_csr(dst, APC_PMI, 200);
    g_assert_cmpint(t, >=, 75);
    g_assert_cmpint(t, <=, 90);
    qtest_writel(dst, APC_CSR, APC_PMI | APC_ENABLES);
    qtest_clock_step(dst, 300 * 1000 * 1000);
    qtest_quit(dst);

    /* All of those 80 ms reached the audiodev, 640 frames */
    sound = wav_sound_frames(wav);
    g_assert_cmpuint(sound, >=, 620);
    g_assert_cmpuint(sound, <=, 660);
    unlink(wav);
    unlink(path);
}

/*
 * Registers read back what was written, I3 (right auxiliary #2 input)
 * too: Solaris 8 and 9 write 0x88 to it and check. Its neighbours and the
 * read only registers come first, as they were before I3 could be read.
 */
#define CS_AUX1_L       2
#define CS_AUX1_R       3
#define CS_AUX2_L       4
#define CS_AUX2_R       5
#define CS_VERSION      25

static void test_registers(void)
{
    QTestState *qts = qtest_init("-machine SS-5,audiodev=snd0 "
                                 "-audiodev none,id=snd0");
    uint8_t ver = codec_read(qts, CS_VERSION);

    /* The other auxiliary inputs read back, each its own value */
    codec_write(qts, CS_AUX1_L, 0x9f);
    codec_write(qts, CS_AUX2_L, 0x84);
    codec_write(qts, CS_AUX2_R, 0x85);
    g_assert_cmphex(codec_read(qts, CS_AUX1_L), ==, 0x9f);
    g_assert_cmphex(codec_read(qts, CS_AUX2_L), ==, 0x84);
    g_assert_cmphex(codec_read(qts, CS_AUX2_R), ==, 0x85);

    /* I11 and I25 ignore writes; idle, I11 has only PUR */
    codec_write(qts, CS_ESI, 0xff);
    g_assert_cmphex(codec_read(qts, CS_ESI), ==, CS_ESI_PUR);
    codec_write(qts, CS_VERSION, ver ^ 0xff);
    g_assert_cmphex(codec_read(qts, CS_VERSION), ==, ver);

    /* I3: what was written, and its neighbours keep theirs */
    codec_write(qts, CS_AUX1_R, 0x88);
    g_assert_cmphex(codec_read(qts, CS_AUX1_R), ==, 0x88);
    codec_write(qts, CS_AUX1_R, 0x1f);
    g_assert_cmphex(codec_read(qts, CS_AUX1_R), ==, 0x1f);
    g_assert_cmphex(codec_read(qts, CS_AUX1_L), ==, 0x9f);
    g_assert_cmphex(codec_read(qts, CS_AUX2_L), ==, 0x84);

    /* A reset mutes them again, at 0 dB (the datasheet's 1xx0 1000) */
    qtest_writel(qts, APC_CSR, 0x1);
    g_assert_cmphex(codec_read(qts, CS_AUX1_L), ==, 0x88);
    g_assert_cmphex(codec_read(qts, CS_AUX1_R), ==, 0x88);
    g_assert_cmphex(codec_read(qts, CS_AUX2_L), ==, 0x88);
    qtest_quit(qts);
}

/*
 * SunOS 4.1.4's abort of a play (Ctrl-C, AUDIO_FLUSH), in its order: with
 * one buffer playing and the next loaded it pauses the APC, reads the
 * counts, turns PEN off and unmaps the buffers. At the next open it
 * unpauses, loads only a next buffer and turns PEN on. That buffer must be
 * the first one played, with its PI, and nothing may be read from the
 * unmapped pages: the IOMMU's fault interrupt is level 15, which SunOS
 * never clears. The old current buffer was played from them.
 */
#define BUF3_OFFSET     0x2000          /* the new buffer, on the third page */

static void test_pause_abort(void)
{
    QTestState *qts;
    uint8_t buf[BUF_LEN];
    uint32_t csr;
    int64_t t;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOPTE_TABLE + 4, ((BUF_RAM + BUF2_OFFSET) >> 4) | 0x2);
    qtest_writel(qts, IOPTE_TABLE + 8, ((BUF_RAM + BUF3_OFFSET) >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + BUF2_OFFSET, buf, sizeof(buf));
    memset(buf, ULAW_NEG, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + BUF3_OFFSET, buf, sizeof(buf));

    /* The first play: one buffer taken, the next loaded, 20 ms in */
    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_clock_step(qts, 20 * 1000 * 1000);

    /* The abort: pause, PMI cleared, the counts read, PEN off, unmapped */
    qtest_writel(qts, APC_CSR, APC_ENABLES | APC_PPAUSE);
    g_assert_true(qtest_readl(qts, APC_CSR) & APC_PM);
    qtest_writel(qts, APC_CSR, APC_PMI | APC_ENABLES | APC_PPAUSE);
    g_assert_cmpuint(qtest_readl(qts, APC_PNC), ==, BUF_LEN);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), <, BUF_LEN);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), >, 0);
    codec_write(qts, CS_ICONF, 0);
    qtest_writel(qts, IOPTE_TABLE, 0);
    qtest_writel(qts, IOPTE_TABLE + 4, 0);
    qtest_writel(qts, IOMMU_PGFLUSH, BUF_DVMA);
    qtest_writel(qts, IOMMU_PGFLUSH, BUF_DVMA + BUF2_OFFSET);
    qtest_clock_step(qts, 500 * 1000 * 1000);

    /* The next open: PIE off, unpaused, a new next buffer, PEN */
    qtest_writel(qts, APC_CSR, (APC_ENABLES & ~APC_PIE) | APC_PPAUSE);
    qtest_writel(qts, APC_CSR, APC_ENABLES & ~APC_PIE);
    qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF3_OFFSET);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);

    /* Nothing faulted, and the new buffer is taken at once, with its PI */
    t = wait_csr(qts, APC_PI, 200);
    g_assert_false(qtest_readl(qts, INTCTL_SYS) & (1u << IOMMU_INTBIT));
    g_assert_false(qtest_readl(qts, IOMMU_AFSR) & IOMMU_AFSR_ERR);
    g_assert_cmpint(t, <=, 20);
    g_assert_cmphex(qtest_readl(qts, APC_PVA) & 0xfffff000, ==,
                    BUF_DVMA + BUF3_OFFSET);

    /* It plays to the end and the pipe runs empty, still without a fault */
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    t = wait_csr(qts, APC_PMI, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_PM | APC_PD), ==, APC_PM | APC_PD);
    g_assert_false(qtest_readl(qts, INTCTL_SYS) & (1u << IOMMU_INTBIT));
    g_assert_false(qtest_readl(qts, IOMMU_AFSR) & IOMMU_AFSR_ERR);
    qtest_quit(qts);
}

/*
 * A pause with PEN on keeps the buffers, with or without the abort above:
 * at the resume the APC goes on where it stopped. Paused 20 ms into a
 * 100 ms buffer, when the APC has taken 70 ms of it, the 50 ms taken
 * ahead play during the pause, as before; after the resume the other
 * 30 ms play, then the next buffer with its PI (about 40 ms after the
 * resume, at the audio callbacks), and the pipe runs empty 100 ms later.
 */
static void test_pause_resume(void)
{
    QTestState *qts;
    uint8_t buf[BUF_LEN];
    int64_t t;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOPTE_TABLE + 4, ((BUF_RAM + BUF2_OFFSET) >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + BUF2_OFFSET, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_clock_step(qts, 20 * 1000 * 1000);

    qtest_writel(qts, APC_CSR, APC_ENABLES | APC_PPAUSE);
    qtest_clock_step(qts, 200 * 1000 * 1000);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_PI | APC_PMI));
    g_assert_cmpuint(qtest_readl(qts, APC_PNC), ==, BUF_LEN);

    qtest_writel(qts, APC_CSR, APC_ENABLES);
    t = wait_csr(qts, APC_PI, 300);
    g_assert_cmpint(t, >=, 30);
    g_assert_cmpint(t, <=, 50);
    g_assert_cmphex(qtest_readl(qts, APC_PVA) & 0xfffff000, ==,
                    BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    t = wait_csr(qts, APC_PMI, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    g_assert_false(qtest_readl(qts, INTCTL_SYS) & (1u << IOMMU_INTBIT));
    qtest_quit(qts);
}

/*
 * A buffer at a DVMA address without an IOMMU mapping: the APC stops with
 * EI (EIE enabled, as SunOS has it) at its first read of it, the buffers
 * are dropped and the pipe is empty, and it does not read the address
 * again: once the IOMMU's fault is cleared it stays clear. Before, the APC
 * read it again at every audio callback and played what it got.
 */
static void test_dma_error(void)
{
    QTestState *qts;
    uint32_t csr;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);         /* nothing mapped */
    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES | APC_EIE);
    codec_write(qts, CS_ICONF, CS_PEN);

    /* EI; the buffer was taken from the next registers first (its PI) */
    g_assert_cmpint(wait_csr(qts, APC_EI, 100), <=, 20);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_IP | APC_EI | APC_PM | APC_PD), ==,
                    APC_IP | APC_EI | APC_PM | APC_PD);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), ==, 0);
    g_assert_true(level_pending(qts, CS_LEVEL));

    /* EI and PI cleared with 1s: the line goes */
    qtest_writel(qts, APC_CSR, APC_EI | APC_PI | APC_ENABLES | APC_EIE);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_EI | APC_PI | APC_IP));
    g_assert_false(level_pending(qts, CS_LEVEL));

    /*
     * The fault, once: cleared, it does not come back, and no PMI. A read
     * that faults is latched but does not interrupt the CPU on sun4m
     * (sun4m-iommu.read-fault-irq is off there).
     */
    g_assert_false(qtest_readl(qts, INTCTL_SYS) & (1u << IOMMU_INTBIT));
    g_assert_true(qtest_readl(qts, IOMMU_AFSR) & IOMMU_AFSR_ERR);
    qtest_writel(qts, IOMMU_AFSR, 0);
    g_assert_false(qtest_readl(qts, INTCTL_SYS) & (1u << IOMMU_INTBIT));
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_false(qtest_readl(qts, INTCTL_SYS) & (1u << IOMMU_INTBIT));
    g_assert_false(qtest_readl(qts, IOMMU_AFSR) & IOMMU_AFSR_ERR);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_PMI | APC_EI | APC_IP));
    qtest_quit(qts);
}

/*
 * Solaris loads two buffers before it sets GO. The first moves into the
 * empty current registers and the second waits in the next ones: both
 * must play, each with its PI, and PD must stay clear until the codec
 * gets to the second. With one pair of registers the second load
 * replaced the first, and the first buffer's sound was lost.
 */
static void test_two_loads(void)
{
    g_autofree char *wav = NULL;
    uint8_t buf[BUF_LEN];
    QTestState *qts;
    uint32_t csr;
    int64_t t;
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = qtest_initf("-machine SS-5,audiodev=snd0 "
                      "-audiodev wav,id=snd0,path=%s,out.frequency=8000,"
                      "out.channels=2,out.format=s16", wav);
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOPTE_TABLE + 4, ((BUF_RAM + BUF2_OFFSET) >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    memset(buf, ULAW_NEG, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + BUF2_OFFSET, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    /* Both loads before GO, with nothing in between */
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), ==, BUF_LEN);
    qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    g_assert_cmphex(qtest_readl(qts, APC_PVA), ==, BUF_DVMA);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);

    /* Nothing taken and no PI before PEN; both pairs are loaded */
    qtest_clock_step(qts, 50 * 1000 * 1000);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_PI | APC_PMI | APC_PD | APC_PM | APC_IP),
                    ==, 0);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), ==, BUF_LEN);

    /* PEN: the first buffer's PI; the second still waits, so no PD */
    codec_write(qts, CS_ICONF, CS_PEN);
    t = wait_csr(qts, APC_PI, 100);
    g_assert_cmpint(t, <=, 20);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_PD | APC_PM | APC_PMI), ==, 0);
    g_assert_true(level_pending(qts, CS_LEVEL));
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    g_assert_false(level_pending(qts, CS_LEVEL));

    /* The second buffer's PI when the first has played, then PD */
    t = wait_csr(qts, APC_PI, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    g_assert_false(qtest_readl(qts, APC_CSR) & APC_PMI);
    g_assert_true(qtest_readl(qts, APC_CSR) & APC_PD);
    g_assert_cmphex(qtest_readl(qts, APC_PVA) & 0xfffff000, ==,
                    BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);

    /* And the pipe runs empty when that one has played */
    t = wait_csr(qts, APC_PMI, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    qtest_writel(qts, APC_CSR, APC_PMI);
    qtest_clock_step(qts, 300 * 1000 * 1000);
    qtest_quit(qts);
    /* every sample of both buffers, the first one first */
    check_wav(wav);
    unlink(wav);
}

/*
 * A zero next count unloads a buffer that was moved into the current
 * registers before the codec got to it: nothing of it plays and no PI
 * comes for it. A buffer loaded after that plays as the first.
 */
static void test_moved_unload(void)
{
    QTestState *qts;
    uint8_t buf[BUF_LEN];
    uint32_t csr;
    int64_t t;

    qts = qtest_init("-machine SS-5,audiodev=snd0 "
                     "-audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOPTE_TABLE + 4, ((BUF_RAM + BUF2_OFFSET) >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + BUF2_OFFSET, buf, SHORT_LEN);

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_PNC, 0);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), ==, 0);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_PD | APC_PM), ==, APC_PD | APC_PM);

    /*
     * The short buffer alone: its PI, then PMI about 5 ms on, with the PI
     * of its end; none for the unloaded one, which would hold the PMI back
     */
    qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_PNC, SHORT_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    t = wait_csr(qts, APC_PI, 100);
    g_assert_cmpint(t, <=, 20);
    g_assert_cmphex(qtest_readl(qts, APC_PVA) & 0xfffff000, ==,
                    BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    t = wait_csr(qts, APC_PMI, 100);
    g_assert_cmpint(t, <=, 20);
    g_assert_true(qtest_readl(qts, APC_CSR) & APC_PI);
    qtest_quit(qts);
}

/*
 * Capture. The codec records the machine's audiodev input; -audiodev none
 * gives silence at the codec's rate, which each format encodes as one
 * byte value. The buffers are filled with CAP_FILL first, so what the APC
 * wrote, and where it stopped, can be read back.
 */
#define APC_CVA         (CS_BASE + 0x20)
#define APC_CC          (CS_BASE + 0x24)
#define APC_CNVA        (CS_BASE + 0x28)
#define APC_CNC         (CS_BASE + 0x2c)
#define APC_CI          0x00200000
#define APC_CIE         0x00020000
#define APC_CM          0x00000800
#define APC_CD          0x00000400
#define APC_CMI         0x00000200
#define APC_CMIE        0x00000100
#define APC_CPAUSE      0x00000040
#define APC_CDMA_GO     0x00000004
#define APC_CENABLES    (APC_IE | APC_CIE | APC_CMIE | APC_CDMA_GO)

#define CS_MODE         12
#define CS_MODE2        0x40
#define CS_CFMT         28
#define CS_CEN          0x02
#define CS_IRQ_CI       0x20
#define CS_FMT_ULAW     0x20            /* u-law, mono */
#define CS_FMT_ALAW     0x60            /* A-law, mono */
#define CS_FMT_S16BE_ST 0xd0            /* 16-bit big endian, stereo */
#define CS_PFMT_U8_8K   0x00            /* 8-bit unsigned, mono, 8000 Hz */

#define CAP_FILL        0x5a
#define CAP_GUARD       16              /* after each buffer, not written */
#define SILENCE_ULAW    0xff
#define SILENCE_ALAW    0xd5
#define SILENCE_U8      0x80

static QTestState *cap_init_args(uint8_t pfmt, uint8_t cfmt, bool mode2,
                                 uint32_t iopte_flags, const char *args)
{
    QTestState *qts;
    uint8_t fill[BUF2_OFFSET + BUF_LEN + CAP_GUARD];

    qts = qtest_initf("-machine SS-5,audiodev=snd0 "
                      "-audiodev none,id=snd0 %s", args);
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | iopte_flags);
    qtest_writel(qts, IOPTE_TABLE + 4,
                 ((BUF_RAM + BUF2_OFFSET) >> 4) | iopte_flags);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(fill, CAP_FILL, sizeof(fill));
    qtest_memwrite(qts, BUF_RAM, fill, sizeof(fill));
    if (mode2) {
        codec_write(qts, CS_MODE, CS_MODE2);
    }
    codec_write(qts, CS_PFMT, pfmt);
    codec_write(qts, CS_CFMT, cfmt);
    return qts;
}

static QTestState *cap_init(uint8_t pfmt, uint8_t cfmt, bool mode2,
                            uint32_t iopte_flags)
{
    return cap_init_args(pfmt, cfmt, mode2, iopte_flags, "");
}

/* Bytes equal to val in len bytes at addr */
static gsize cap_count(QTestState *qts, uint64_t addr, gsize len,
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

/*
 * Capture as NetBSD and Linux start it: the first buffer moves into the
 * empty current registers at once (CD set again), the second waits in
 * the next ones. Nothing is recorded before CEN. Then the first buffer's
 * CI comes with its first samples, the second's when the first is full,
 * 100 ms later at 8000 Hz u-law, with CD set, and CMI when the second is
 * full and nothing is loaded. Every byte of both buffers is u-law
 * silence and nothing past them is written. A buffer loaded after that
 * gets its CI with its first samples; capture DMA off drops it.
 */
static void test_capture(void)
{
    QTestState *qts;
    uint32_t csr;
    int64_t t;
    gsize n;

    qts = cap_init(CS_PFMT_ULAW_8K, CS_FMT_ULAW, true, 0x6);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_CM | APC_CD | APC_IP), ==, APC_CM | APC_CD);

    qtest_writel(qts, APC_CNVA, BUF_DVMA);
    qtest_writel(qts, APC_CNC, BUF_LEN);
    g_assert_cmphex(qtest_readl(qts, APC_CVA), ==, BUF_DVMA);
    g_assert_cmpuint(qtest_readl(qts, APC_CC), ==, BUF_LEN);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_CM | APC_CD), ==, APC_CM | APC_CD);
    qtest_writel(qts, APC_CSR, APC_CI | APC_CMI | APC_CENABLES);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_CM | APC_CD | APC_CI), ==, APC_CD);
    qtest_writel(qts, APC_CNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_CNC, BUF_LEN);
    g_assert_false(qtest_readl(qts, APC_CSR) & APC_CD);

    /* GO, but no CEN: nothing recorded, no CI */
    qtest_clock_step(qts, 50 * 1000 * 1000);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_CI | APC_IP));
    g_assert_cmpuint(cap_count(qts, BUF_RAM, BUF_LEN, CAP_FILL), ==,
                     BUF_LEN);
    g_assert_false(level_pending(qts, CS_LEVEL));

    /* CEN: the first samples and the first buffer's CI */
    codec_write(qts, CS_ICONF, CS_CEN);
    t = wait_csr(qts, APC_CI, 100);
    g_assert_cmpint(t, <=, 20);
    g_assert_true(level_pending(qts, CS_LEVEL));
    g_assert_true(codec_int(qts));
    g_assert_cmphex(codec_read(qts, CS_IRQSTAT) & CS_IRQ_ALL, ==, CS_IRQ_CI);
    g_assert_false(qtest_readl(qts, APC_CSR) & APC_CD);
    g_assert_cmpuint(cap_count(qts, BUF_RAM, BUF_LEN, SILENCE_ULAW), >, 0);
    qtest_writel(qts, APC_CSR, APC_CI | APC_CENABLES);
    qtest_writeb(qts, CS_STATUS, 0);
    g_assert_false(level_pending(qts, CS_LEVEL));

    /* the first is full: the second moves in, CI with CD */
    t = wait_csr(qts, APC_CI, 300);
    g_assert_cmpint(t, >=, 70);
    g_assert_cmpint(t, <=, 110);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_CD | APC_CM | APC_CMI), ==, APC_CD);
    g_assert_cmphex(qtest_readl(qts, APC_CVA) & 0xfffff000, ==,
                    BUF_DVMA + BUF2_OFFSET);
    g_assert_cmpuint(cap_count(qts, BUF_RAM, BUF_LEN, SILENCE_ULAW), ==,
                     BUF_LEN);
    g_assert_cmpuint(cap_count(qts, BUF_RAM + BUF_LEN, CAP_GUARD, CAP_FILL),
                     ==, CAP_GUARD);
    qtest_writel(qts, APC_CSR, APC_CI | APC_CENABLES);

    /* the second is full with nothing loaded: CMI, the pipe is empty */
    t = wait_csr(qts, APC_CMI, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 110);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_CI | APC_CM | APC_CD), ==, APC_CM | APC_CD);
    g_assert_cmpuint(qtest_readl(qts, APC_CC), ==, 0);
    g_assert_true(level_pending(qts, CS_LEVEL));
    g_assert_cmpuint(cap_count(qts, BUF_RAM + BUF2_OFFSET, BUF_LEN,
                               SILENCE_ULAW), ==, BUF_LEN);
    g_assert_cmpuint(cap_count(qts, BUF_RAM + BUF2_OFFSET + BUF_LEN,
                               CAP_GUARD, CAP_FILL), ==, CAP_GUARD);
    qtest_writel(qts, APC_CSR, APC_CMI | APC_CENABLES);
    g_assert_false(level_pending(qts, CS_LEVEL));

    /* loaded again after that: CI with its first samples */
    qtest_memset(qts, BUF_RAM, CAP_FILL, BUF_LEN);
    qtest_writel(qts, APC_CNVA, BUF_DVMA);
    qtest_writel(qts, APC_CNC, BUF_LEN);
    g_assert_cmpint(wait_csr(qts, APC_CI, 100), <=, 20);
    g_assert_cmpuint(cap_count(qts, BUF_RAM, BUF_LEN, CAP_FILL), <, BUF_LEN);

    /* capture DMA off: the buffer is dropped and nothing more written */
    qtest_writel(qts, APC_CSR, APC_CI | APC_IE | APC_CIE | APC_CMIE);
    g_assert_cmpuint(qtest_readl(qts, APC_CC), ==, 0);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_CM | APC_CD), ==, APC_CM | APC_CD);
    n = cap_count(qts, BUF_RAM, BUF_LEN, CAP_FILL);
    qtest_clock_step(qts, 50 * 1000 * 1000);
    g_assert_cmpuint(cap_count(qts, BUF_RAM, BUF_LEN, CAP_FILL), ==, n);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_CI | APC_CMI));
    qtest_quit(qts);
}

/*
 * NetBSD's halt_input pauses the capture DMA, waits for CM and turns CEN
 * off, and never turns the DMA off; its next trigger loads a new buffer
 * and unpauses. The paused APC reads as empty (CM), and CEN off then
 * drops the old buffers: the new one alone is written.
 */
static void test_capture_halt(void)
{
    QTestState *qts;
    gsize n;

    qts = cap_init(CS_PFMT_ULAW_8K, CS_FMT_ULAW, true, 0x6);
    qtest_writel(qts, APC_CNVA, BUF_DVMA);
    qtest_writel(qts, APC_CNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_CI | APC_CMI | APC_CENABLES);
    codec_write(qts, CS_ICONF, CS_CEN);
    wait_csr(qts, APC_CI, 100);
    qtest_clock_step(qts, 30 * 1000 * 1000);

    /* halt: pause, CM, CEN off */
    qtest_writel(qts, APC_CSR, APC_CI | APC_CENABLES | APC_CPAUSE);
    g_assert_true(qtest_readl(qts, APC_CSR) & APC_CM);
    codec_write(qts, CS_ICONF, 0);
    g_assert_cmpuint(qtest_readl(qts, APC_CC), ==, 0);
    n = cap_count(qts, BUF_RAM, BUF_LEN, CAP_FILL);
    g_assert_cmpuint(n, <, BUF_LEN);

    /* trigger: a new buffer, unpause, CEN: only the new one is written */
    qtest_writel(qts, APC_CNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_CNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_CENABLES);
    codec_write(qts, CS_ICONF, CS_CEN);
    g_assert_cmpint(wait_csr(qts, APC_CI, 100), <=, 20);
    qtest_clock_step(qts, 30 * 1000 * 1000);
    g_assert_cmpuint(cap_count(qts, BUF_RAM, BUF_LEN, CAP_FILL), ==, n);
    g_assert_cmpuint(cap_count(qts, BUF_RAM + BUF2_OFFSET, BUF_LEN,
                               SILENCE_ULAW), >, 0);
    qtest_quit(qts);
}

/* Record until the first buffer is full: when, and the byte it holds */
static int64_t cap_fill_time(QTestState *qts, uint8_t silence)
{
    int64_t t;

    qtest_writel(qts, APC_CNVA, BUF_DVMA);
    qtest_writel(qts, APC_CNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_CI | APC_CMI | APC_CENABLES);
    qtest_writel(qts, APC_CNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_CNC, BUF_LEN);
    codec_write(qts, CS_ICONF, CS_CEN);
    wait_csr(qts, APC_CI, 100);
    qtest_writel(qts, APC_CSR, APC_CI | APC_CENABLES);
    t = wait_csr(qts, APC_CI, 300);
    g_assert_cmpuint(cap_count(qts, BUF_RAM, BUF_LEN, silence), ==, BUF_LEN);
    return t;
}

/*
 * The capture format is I28's in mode 2 and I8's in mode 1, at I8's rate
 * either way: A-law and 16-bit big-endian stereo silence in mode 2, and
 * 8-bit unsigned silence in mode 1 with A-law in I28. 800 bytes of
 * 16-bit stereo at 8000 Hz fill in 25 ms instead of 100.
 */
static void test_capture_formats(void)
{
    QTestState *qts;
    int64_t t;

    qts = cap_init(CS_PFMT_ULAW_8K, CS_FMT_ALAW, true, 0x6);
    t = cap_fill_time(qts, SILENCE_ALAW);
    g_assert_cmpint(t, >=, 70);
    g_assert_cmpint(t, <=, 110);
    qtest_quit(qts);

    qts = cap_init(CS_PFMT_ULAW_8K, CS_FMT_S16BE_ST, true, 0x6);
    t = cap_fill_time(qts, 0);
    g_assert_cmpint(t, >=, 10);
    g_assert_cmpint(t, <=, 40);
    qtest_quit(qts);

    qts = cap_init(CS_PFMT_U8_8K, CS_FMT_ALAW, false, 0x6);
    t = cap_fill_time(qts, SILENCE_U8);
    g_assert_cmpint(t, >=, 70);
    g_assert_cmpint(t, <=, 110);
    qtest_quit(qts);
}

/*
 * The input gain: I0 (left) the microphone with its 20 dB (MGE) and a
 * gain of 15, I1 (right) the line input with a gain of 5 and MGE, which
 * does nothing for the line input. The codec must take them (its trace),
 * and the gain must leave silence silent, in u-law and in 16-bit stereo.
 */
#define CS_LADC         0
#define CS_RADC         1
#define CS_ADC_MIC      0x80
#define CS_ADC_MGE      0x20

static void test_capture_gain(void)
{
    g_autofree char *log = NULL;
    g_autofree char *args = NULL;
    g_autofree char *trace = NULL;
    QTestState *qts;
    int64_t t;
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-gain-XXXXXX", &log, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    args = g_strdup_printf("-trace cs4231_capture_input -D %s", log);

    qts = cap_init_args(CS_PFMT_ULAW_8K, CS_FMT_ULAW, true, 0x6, args);
    codec_write(qts, CS_LADC, CS_ADC_MIC | CS_ADC_MGE | 15);
    codec_write(qts, CS_RADC, CS_ADC_MGE | 5);
    t = cap_fill_time(qts, SILENCE_ULAW);
    g_assert_cmpint(t, >=, 70);
    g_assert_cmpint(t, <=, 110);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &trace, NULL, NULL));
    g_assert_nonnull(strstr(trace, "input left mic gain 15 boost 20 dB, "
                                   "right line gain 5 boost 0 dB"));

    qts = cap_init_args(CS_PFMT_ULAW_8K, CS_FMT_S16BE_ST, true, 0x6, "");
    codec_write(qts, CS_LADC, CS_ADC_MIC | CS_ADC_MGE | 15);
    codec_write(qts, CS_RADC, CS_ADC_MIC | CS_ADC_MGE | 15);
    t = cap_fill_time(qts, 0);
    g_assert_cmpint(t, >=, 10);
    g_assert_cmpint(t, <=, 40);
    qtest_quit(qts);
    unlink(log);
}

/*
 * A buffer the APC cannot write (here mapped read-only) stops the capture
 * DMA with EI: the buffers are dropped, and no CMI follows.
 */
static void test_capture_error(void)
{
    QTestState *qts;
    uint32_t csr;

    qts = cap_init(CS_PFMT_ULAW_8K, CS_FMT_ULAW, true, 0x2);
    qtest_writel(qts, APC_CNVA, BUF_DVMA);
    qtest_writel(qts, APC_CNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_CI | APC_CMI | APC_CENABLES | APC_EIE);
    codec_write(qts, CS_ICONF, CS_CEN);
    g_assert_cmpint(wait_csr(qts, APC_EI, 100), <=, 20);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_EI | APC_CM | APC_CD | APC_CMI), ==,
                    APC_EI | APC_CM | APC_CD);
    g_assert_cmpuint(qtest_readl(qts, APC_CC), ==, 0);
    g_assert_true(level_pending(qts, CS_LEVEL));
    g_assert_cmpuint(cap_count(qts, BUF_RAM, BUF_LEN, CAP_FILL), ==, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_EI | APC_CI | APC_CENABLES | APC_EIE);
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_EI | APC_CMI));
    qtest_writel(qts, IOMMU_AFSR, 0);
    qtest_quit(qts);
}

/*
 * A migration while capturing, with the second buffer still in the next
 * registers: on the other side capture goes on into the first, the
 * second moves in with its CI, and CMI comes when it is full.
 */
static void test_capture_migrate(void)
{
    g_autofree char *path = NULL;
    g_autofree char *uri = NULL;
    QTestState *src, *dst;
    int64_t t;
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-XXXXXX.mig", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    uri = g_strdup_printf("file:%s", path);

    src = cap_init(CS_PFMT_ULAW_8K, CS_FMT_ULAW, true, 0x6);
    qtest_writel(src, APC_CNVA, BUF_DVMA);
    qtest_writel(src, APC_CNC, BUF_LEN);
    qtest_writel(src, APC_CSR, APC_CI | APC_CMI | APC_CENABLES);
    qtest_writel(src, APC_CNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(src, APC_CNC, BUF_LEN);
    codec_write(src, CS_ICONF, CS_CEN);
    wait_csr(src, APC_CI, 100);
    qtest_writel(src, APC_CSR, APC_CI | APC_CENABLES);
    qtest_clock_step(src, 20 * 1000 * 1000);
    migrate_to_file(src, uri);
    qtest_quit(src);

    dst = qtest_initf("-machine SS-5,audiodev=snd0 -audiodev none,id=snd0 "
                      "-incoming %s", uri);
    wait_running(dst);
    g_assert_false(qtest_readl(dst, APC_CSR) & APC_CD);
    t = wait_csr(dst, APC_CI, 300);
    g_assert_cmpint(t, <=, 100);
    g_assert_cmpuint(cap_count(dst, BUF_RAM, BUF_LEN, SILENCE_ULAW), ==,
                     BUF_LEN);
    qtest_writel(dst, APC_CSR, APC_CI | APC_CENABLES);
    t = wait_csr(dst, APC_CMI, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 110);
    g_assert_cmpuint(cap_count(dst, BUF_RAM + BUF2_OFFSET, BUF_LEN,
                               SILENCE_ULAW), ==, BUF_LEN);
    qtest_quit(dst);
    unlink(path);
}

/*
 * Linux 2.2 ends with a zero next address and count, written in the PI
 * of the last buffer, and frees that buffer on the next PI with PD and
 * without PMI: the empty pair's, at the end. PMI after that PI.
 */
static void test_zero_end(void)
{
    uint8_t buf[BUF_LEN];
    QTestState *qts;
    uint32_t csr;
    int64_t t;

    qts = qtest_init("-machine SS-5,audiodev=snd0 -audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    t = wait_csr(qts, APC_PI, 100);
    g_assert_cmpint(t, <=, 20);

    /* In that PI: nothing more, a zero pair. It waits in the registers */
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    qtest_writel(qts, APC_PNVA, 0);
    qtest_writel(qts, APC_PNC, 0);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_PD | APC_PM));

    /* The end of the buffer: the pair's PI with PD, PMI not yet */
    t = wait_csr(qts, APC_PI, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_IP | APC_PD | APC_PMI), ==, APC_IP | APC_PD);
    qtest_clock_step(qts, 20 * 1000 * 1000);
    g_assert_false(qtest_readl(qts, APC_CSR) & APC_PMI);

    /* Cleared, and the zero pair written again: PMI, no other PI */
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    qtest_writel(qts, APC_PNVA, 0);
    qtest_writel(qts, APC_PNC, 0);
    t = wait_csr(qts, APC_PMI, 20);
    g_assert_cmpint(t, <=, 2);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_PI | APC_PM | APC_PD), ==, APC_PM | APC_PD);
    qtest_writel(qts, APC_CSR, APC_PMI | APC_ENABLES);
    qtest_clock_step(qts, 200 * 1000 * 1000);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_PI | APC_PMI | APC_IP));
    qtest_quit(qts);
}

/*
 * Linux 2.2 with more to play after an underrun: in the empty pair's PI
 * it loads the next buffer, and on the PMI after it writes the same
 * address and count again. The buffer plays once: its PI when the
 * codec gets to it, PMI one buffer (100 ms) later, not two.
 */
static void test_zero_reload(void)
{
    uint8_t buf[BUF_LEN];
    QTestState *qts;
    int64_t t;

    qts = qtest_init("-machine SS-5,audiodev=snd0 -audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOPTE_TABLE + 4, ((BUF_RAM + BUF2_OFFSET) >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + BUF2_OFFSET, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    wait_csr(qts, APC_PI, 100);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    qtest_writel(qts, APC_PNVA, 0);
    qtest_writel(qts, APC_PNC, 0);

    /* The empty pair's PI: cleared first, PMI then; the next buffer */
    wait_csr(qts, APC_PI, 300);
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    /* On the PMI: the same pair again */
    qtest_writel(qts, APC_CSR, APC_PMI | APC_ENABLES);
    qtest_writel(qts, APC_PNVA, BUF_DVMA + BUF2_OFFSET);
    qtest_writel(qts, APC_PNC, BUF_LEN);

    /* Its PI, then the pipe empty one buffer later */
    t = wait_csr(qts, APC_PI, 100);
    g_assert_cmpint(t, <=, 20);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    t = wait_csr(qts, APC_PMI | APC_PI, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    qtest_clock_step(qts, 200 * 1000 * 1000);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_PI | APC_PMI));
    qtest_quit(qts);
}

/*
 * Solaris 2.6's close() of /dev/audio without AUDIO_DRAIN (dd or cat to
 * /dev/audio): in the last buffer's PI the driver loads nothing more,
 * reads the count (nonzero: the codec has just started the buffer) and
 * the CSR, and then ignores PMI until a PI shows the count at 0. The end
 * of the buffer must give that PI, with the PMI, in one interrupt.
 */
static void test_end_pi(void)
{
    uint8_t buf[BUF_LEN];
    QTestState *qts;
    uint32_t csr;
    int64_t t;

    qts = qtest_init("-machine SS-5,audiodev=snd0 -audiodev none,id=snd0");
    qtest_writel(qts, IOPTE_TABLE, (BUF_RAM >> 4) | 0x2);
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));

    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    qtest_writel(qts, APC_PNVA, BUF_DVMA);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    t = wait_csr(qts, APC_PI, 100);
    g_assert_cmpint(t, <=, 20);

    /* The driver's PI: acknowledged, the count read, nothing loaded */
    qtest_writel(qts, APC_CSR, APC_PI | APC_ENABLES);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), >, BUF_LEN / 2);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_PI | APC_PMI | APC_PM | APC_PD), ==, APC_PD);

    /* The buffer's end: PI and PMI in one interrupt, the count at 0 */
    t = wait_csr(qts, APC_PMI, 300);
    g_assert_cmpint(t, >=, 80);
    g_assert_cmpint(t, <=, 130);
    csr = qtest_readl(qts, APC_CSR);
    g_assert_cmphex(csr & (APC_IP | APC_PI | APC_PMI | APC_PM | APC_PD), ==,
                    APC_IP | APC_PI | APC_PMI | APC_PM | APC_PD);
    g_assert_cmpuint(qtest_readl(qts, APC_PC), ==, 0);
    g_assert_true(level_pending(qts, CS_LEVEL));

    /* Both acknowledged: quiet, no other PI or PMI */
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    g_assert_false(level_pending(qts, CS_LEVEL));
    qtest_clock_step(qts, 200 * 1000 * 1000);
    g_assert_false(qtest_readl(qts, APC_CSR) & (APC_PI | APC_PMI | APC_IP));
    qtest_quit(qts);
}

/*
 * The codec's internal paths. The play buffer is on a third page, so
 * that playback and capture run at once: u-law 8000 Hz mono playback of
 * a steady PCM_VALUE, and 16-bit big-endian stereo capture of the
 * post-mixed DAC output. Capture starts 30 ms into the 100 ms tone, so
 * the 25 ms it records lie inside it.
 */
#define CS_LDAC         6
#define CS_RDAC         7
#define CS_LOOPBACK     13
#define CS_LLINE        18
#define CS_RLINE        19
#define CS_ADC_MIXED    0xc0
#define CS_LBE          0x01
#define PLAY3_OFFSET    0x2000
#define CAP_FRAMES      (BUF_LEN / 4)

/*
 * Play the tone with the DAC at dac (I6/I7) and the loopback at lb (I13),
 * record the mixed output, and return the frames recorded (left and right)
 * and the wav file's frames
 */
static void mix_run(uint8_t dac, uint8_t lb, int16_t *cap, const char *wav)
{
    uint8_t buf[BUF_LEN];
    uint8_t raw[BUF_LEN];
    QTestState *qts;
    int i;

    qts = qtest_initf("-machine SS-5,audiodev=snd0 "
                      "-audiodev wav,id=snd0,path=%s,out.frequency=8000,"
                      "out.channels=2,out.format=s16", wav);
    for (i = 0; i < 3; i++) {
        qtest_writel(qts, IOPTE_TABLE + 4 * i,
                     ((BUF_RAM + i * BUF2_OFFSET) >> 4) | 0x6);
    }
    qtest_writel(qts, IOMMU_BASE + 4, IOPTE_TABLE >> 4);
    qtest_writel(qts, IOMMU_BASE, 0x1);
    memset(buf, CAP_FILL, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM, buf, sizeof(buf));
    memset(buf, ULAW_POS, sizeof(buf));
    qtest_memwrite(qts, BUF_RAM + PLAY3_OFFSET, buf, sizeof(buf));

    codec_write(qts, CS_MODE, CS_MODE2);
    codec_write(qts, CS_PFMT, CS_PFMT_ULAW_8K);
    codec_write(qts, CS_CFMT, CS_FMT_S16BE_ST);
    codec_write(qts, CS_LDAC, dac);
    codec_write(qts, CS_RDAC, dac);
    codec_write(qts, CS_LADC, CS_ADC_MIXED);
    codec_write(qts, CS_RADC, CS_ADC_MIXED);
    codec_write(qts, CS_LOOPBACK, lb);

    qtest_writel(qts, APC_PNVA, BUF_DVMA + PLAY3_OFFSET);
    qtest_writel(qts, APC_PNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_PI | APC_PMI | APC_ENABLES);
    codec_write(qts, CS_ICONF, CS_PEN);
    qtest_clock_step(qts, 30 * 1000 * 1000);

    qtest_writel(qts, APC_CNVA, BUF_DVMA);
    qtest_writel(qts, APC_CNC, BUF_LEN);
    qtest_writel(qts, APC_CSR, APC_ENABLES | APC_CENABLES);
    codec_write(qts, CS_ICONF, CS_PEN | CS_CEN);
    wait_csr(qts, APC_CMI, 200);
    qtest_memread(qts, BUF_RAM, raw, sizeof(raw));
    for (i = 0; i < 2 * CAP_FRAMES; i++) {
        cap[i] = lduw_be_p(raw + 2 * i);
    }
    qtest_clock_step(qts, 200 * 1000 * 1000);
    qtest_quit(qts);
}

/* The largest sample in the wav file, and that left and right agree */
static int wav_peak(const char *path)
{
    g_autofree uint8_t *wav = NULL;
    gsize len, i;
    int peak = 0;

    g_assert_true(g_file_get_contents(path, (gchar **)&wav, &len, NULL));
    g_assert_cmpuint(lduw_le_p(wav + 22), ==, 2);
    for (i = 44; i + 4 <= len; i += 4) {
        int16_t l = lduw_le_p(wav + i), r = lduw_le_p(wav + i + 2);

        g_assert_cmpint(l, ==, r);
        peak = MAX(peak, abs(l));
    }
    return peak;
}

/*
 * Every recorded frame, left and right, within 2 of value. When the mixer
 * starts with capture (nothing else had it on), its first frame's ADC
 * sample is from before it ran: silence.
 */
static void check_cap(const int16_t *cap, int value, bool starts)
{
    int i = 0;

    if (starts) {
        g_assert_cmpint(cap[0], ==, 0);
        g_assert_cmpint(cap[1], ==, 0);
        i = 2;
    }
    for (; i < 2 * CAP_FRAMES; i++) {
        g_assert_cmpint(cap[i], >=, value - 2);
        g_assert_cmpint(cap[i], <=, value + 2);
    }
}

/*
 * The post-mixed DAC output as the record source: capture records what
 * the DAC plays, after its attenuation: the tone at 0 dB, the tone 6 dB
 * down (four 1.5 dB steps), silence with the DAC muted.
 */
static void test_mix_record(void)
{
    g_autofree char *wav = NULL;
    int16_t cap[2 * CAP_FRAMES];
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-mix-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);

    mix_run(0x00, 0, cap, wav);
    check_cap(cap, PCM_VALUE, true);
    g_assert_cmpint(wav_peak(wav), ==, PCM_VALUE);

    mix_run(0x04, 0, cap, wav);
    check_cap(cap, PCM_VALUE * 0.50119, true);    /* 10^(-6 / 20) */
    g_assert_cmpint(abs(wav_peak(wav) - (int)(PCM_VALUE * 0.50119)), <=, 2);

    mix_run(0x80, 0, cap, wav);
    check_cap(cap, 0, true);
    g_assert_cmpint(wav_peak(wav), ==, 0);
    unlink(wav);
}

/*
 * The digital loopback with the mixed output recorded: the ADC's samples,
 * 6 dB down (LBA 4), are added to the DAC's, so the steady tone settles at
 * PCM_VALUE / (1 - 10^(-6 / 20)), in the recording and in what is played.
 * With LBE clear the LBA does nothing.
 */
static void test_mix_loopback(void)
{
    g_autofree char *wav = NULL;
    int16_t cap[2 * CAP_FRAMES];
    int expect = PCM_VALUE / (1 - 0.50119);
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-loop-XXXXXX.wav", &wav, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);

    mix_run(0x00, 4 << 2 | CS_LBE, cap, wav);
    check_cap(cap, expect, false);
    g_assert_cmpint(abs(wav_peak(wav) - expect), <=, 2);

    mix_run(0x00, 4 << 2, cap, wav);
    check_cap(cap, PCM_VALUE, true);
    g_assert_cmpint(wav_peak(wav), ==, PCM_VALUE);
    unlink(wav);
}

/* Playback through the codec's own mixer: every sample, without a gap */
static void test_mix_playback(void)
{
    do_playback(true);
}

/*
 * The mixer's inputs and the loopback, as the codec reads them (its
 * trace): AUX1 and LINE start muted, each channel's mute and gain, and
 * the codec mixes its output while one of them, or the loopback, is on.
 */
static void test_mix_registers(void)
{
    g_autofree char *log = NULL;
    g_autofree char *trace = NULL;
    g_auto(GStrv) on = NULL;
    g_auto(GStrv) off = NULL;
    QTestState *qts;
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-mixreg-XXXXXX", &log, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = qtest_initf("-machine SS-5,audiodev=snd0 -audiodev none,id=snd0 "
                      "-trace cs4231_mix -trace cs4231_mixer_input "
                      "-trace cs4231_loopback -D %s", log);
    g_assert_cmphex(codec_read(qts, CS_LLINE), ==, 0x88);
    g_assert_cmphex(codec_read(qts, CS_RLINE), ==, 0x88);
    g_assert_cmphex(codec_read(qts, CS_LOOPBACK), ==, 0);

    codec_write(qts, CS_LAUX1, 0x03);
    codec_write(qts, CS_LAUX1, 0x83);
    codec_write(qts, CS_RLINE, 0x1f);
    codec_write(qts, CS_RLINE, 0x9f);
    codec_write(qts, CS_LOOPBACK, 0x3f << 2 | CS_LBE);
    codec_write(qts, CS_LOOPBACK, 0);
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log, &trace, NULL, NULL));
    g_assert_nonnull(strstr(trace, "mixer aux1 left mute 0 gain 3, "
                                   "right mute 1 gain 8"));
    g_assert_nonnull(strstr(trace, "mixer line left mute 1 gain 8, "
                                   "right mute 0 gain 31"));
    g_assert_nonnull(strstr(trace, "digital loopback 1 attenuation 63"));
    g_assert_nonnull(strstr(trace, "digital loopback 0 attenuation 0"));
    /* on and off three times, not at reset */
    on = g_strsplit(trace, "the codec mixes its output: 1", -1);
    off = g_strsplit(trace, "the codec mixes its output: 0", -1);
    g_assert_cmpint(g_strv_length(on), ==, 4);
    g_assert_cmpint(g_strv_length(off), ==, 4);
    unlink(log);
}

/*
 * A state from before the mixer, version 2: the inputs' registers were 0
 * after a reset and did nothing. Loading it must not turn the inputs on;
 * a register that the guest wrote stays as it is.
 *
 * The state is one of this QEMU, changed in the file: the section's
 * version, and the registers as the old reset left them. The layout of
 * the section is the same in both versions.
 */
#define CS_SECTION_REGS 16      /* 32-bit registers before the codec's */

static void test_mix_old_state(void)
{
    static const uint8_t inputs[] = { 2, 3, 4, 5, 18, 19 };
    static const char name[] = "cs4231";
    g_autofree char *path = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *data = NULL;
    QTestState *src, *dst;
    uint8_t *p, *sec = NULL;
    gsize len, i;
    int fd;

    fd = g_file_open_tmp("sun4m-cs4231-XXXXXX.mig", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    uri = g_strdup_printf("file:%s", path);

    src = qtest_init("-machine SS-5,audiodev=snd0 -audiodev none,id=snd0");
    for (i = 0; i < ARRAY_SIZE(inputs); i++) {
        g_assert_cmphex(codec_read(src, inputs[i]), ==, 0x88);
    }
    migrate_to_file(src, uri);
    qtest_quit(src);

    /* the section: its name, the instance, the version, then the fields */
    g_assert_true(g_file_get_contents(path, &data, &len, NULL));
    for (i = 0; i + sizeof(name) + 8 < len; i++) {
        p = (uint8_t *)data + i;
        if (!memcmp(p, name, sizeof(name) - 1) &&
            !ldl_be_p(p + sizeof(name) - 1) &&
            ldl_be_p(p + sizeof(name) - 1 + 4) - 2 < 2) {
            g_assert_null(sec);
            sec = p + sizeof(name) - 1 + 4;
        }
    }
    g_assert_nonnull(sec);
    stl_be_p(sec, 2);
    p = sec + 4 + CS_SECTION_REGS * 4;
    for (i = 0; i < ARRAY_SIZE(inputs); i++) {
        g_assert_cmphex(p[inputs[i]], ==, 0x88);
        p[inputs[i]] = 0;
    }
    /* the left LINE input, as a guest left it: on, with a gain */
    p[18] = 0x05;
    g_assert_true(g_file_set_contents(path, data, len, NULL));

    dst = qtest_initf("-machine SS-5,audiodev=snd0 -audiodev none,id=snd0 "
                      "-incoming %s", uri);
    wait_running(dst);
    for (i = 0; i < ARRAY_SIZE(inputs); i++) {
        g_assert_cmphex(codec_read(dst, inputs[i]), ==,
                        inputs[i] == 18 ? 0x05 : 0x88);
    }
    qtest_quit(dst);
    unlink(path);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("sun4m-cs4231/playback", test_playback);
    qtest_add_func("sun4m-cs4231/stop-reset", test_stop_reset);
    qtest_add_func("sun4m-cs4231/underrun", test_underrun);
    qtest_add_func("sun4m-cs4231/underrun-resume", test_underrun_resume);
    qtest_add_func("sun4m-cs4231/short-buffer", test_short_buffer);
    qtest_add_func("sun4m-cs4231/short-tail", test_short_tail);
    qtest_add_func("sun4m-cs4231/load-on-pd", test_load_on_pd);
    qtest_add_func("sun4m-cs4231/short-chain", test_short_chain);
    qtest_add_func("sun4m-cs4231/pmi-chain", test_pmi_chain);
    qtest_add_func("sun4m-cs4231/driver-pmi", test_driver_pmi);
    qtest_add_func("sun4m-cs4231/driver-pi", test_driver_pi);
    qtest_add_func("sun4m-cs4231/driver-pi-no-pmi", test_driver_pi_no_pmi);
    qtest_add_func("sun4m-cs4231/linux-in-time", test_linux_in_time);
    qtest_add_func("sun4m-cs4231/linux-late", test_linux_late);
    qtest_add_func("sun4m-cs4231/linux-late-twice", test_linux_late_twice);
    qtest_add_func("sun4m-cs4231/linux-late-often", test_linux_late_often);
    qtest_add_func("sun4m-cs4231/linux-late-inside", test_linux_late_inside);
    qtest_add_func("sun4m-cs4231/underrun-go-off", test_underrun_go_off);
    qtest_add_func("sun4m-cs4231/pi-after-pmi", test_pi_after_pmi);
    qtest_add_func("sun4m-cs4231/migrate", test_migrate);
    qtest_add_func("sun4m-cs4231/codec-int", test_codec_int);
    qtest_add_func("sun4m-cs4231/mid-stop", test_mid_stop);
    qtest_add_func("sun4m-cs4231/migrate-fifo", test_migrate_fifo);
    qtest_add_func("sun4m-cs4231/registers", test_registers);
    qtest_add_func("sun4m-cs4231/pause-abort", test_pause_abort);
    qtest_add_func("sun4m-cs4231/pause-resume", test_pause_resume);
    qtest_add_func("sun4m-cs4231/dma-error", test_dma_error);
    qtest_add_func("sun4m-cs4231/two-loads", test_two_loads);
    qtest_add_func("sun4m-cs4231/moved-unload", test_moved_unload);
    qtest_add_func("sun4m-cs4231/zero-end", test_zero_end);
    qtest_add_func("sun4m-cs4231/zero-reload", test_zero_reload);
    qtest_add_func("sun4m-cs4231/end-pi", test_end_pi);
    qtest_add_func("sun4m-cs4231/capture", test_capture);
    qtest_add_func("sun4m-cs4231/capture-halt", test_capture_halt);
    qtest_add_func("sun4m-cs4231/capture-formats", test_capture_formats);
    qtest_add_func("sun4m-cs4231/capture-gain", test_capture_gain);
    qtest_add_func("sun4m-cs4231/capture-error", test_capture_error);
    qtest_add_func("sun4m-cs4231/capture-migrate", test_capture_migrate);
    qtest_add_func("sun4m-cs4231/mix-record", test_mix_record);
    qtest_add_func("sun4m-cs4231/mix-loopback", test_mix_loopback);
    qtest_add_func("sun4m-cs4231/mix-playback", test_mix_playback);
    qtest_add_func("sun4m-cs4231/mix-registers", test_mix_registers);
    qtest_add_func("sun4m-cs4231/mix-old-state", test_mix_old_state);

    return g_test_run();
}
