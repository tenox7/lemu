/*
 * The Ultra 5/10's CS4231 on the PCIO ebus, with its two ebus DMA engines
 *
 * Copyright (c) 2026 Hans Christian Winther-Sorensen
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/*
 * The Ultra 5/10's sound: a CS4231 on the PCIO ebus, fed by two of the
 * PCIO's ebus DMA engines (Sun 802-7837, Linux ebus_dma, Solaris and
 * illumos audiocs "eb2dma", NetBSD cs4231_ebus). OpenBoot 3.31 gives the
 * node SUNW,CS4231@14,200000 with "dma-model" eb2dma, reg 14,200000 (the
 * codec, its four registers 4 bytes apart), 14,702000 (playback DMA),
 * 14,704000 (capture DMA) and 14,722000 (auxio, bit 0 powers the codec
 * down), and "interrupts" 1 and 2, which the ebus' interrupt-map gives
 * the sabre's INO 0x23 (capture) and 0x24 (playback): Linux takes the
 * first for capture and the second for playback.
 *
 * An engine has a current address and count, and a next pair. The
 * drivers write the count, then the address: an address written with
 * no current buffer loads the current one (A_LOADED), one written while
 * a current buffer is loaded and EN_NEXT is set loads the next one
 * (NA_LOADED). When the current count runs out, the engine sets TC,
 * raises INT_PEND (unless TCI_DIS) and its interrupt (with INT_EN), and
 * goes on with the next buffer, if loaded. TC and ERR_PEND clear when
 * written with 1; RESET drops the buffers. The address and count read
 * as the current ones.
 *
 * Playback takes samples only when the codec asks for them (PEN, and the
 * engine on with EN_DMA), up to 50 ms ahead, as the APC glue in cs4231.c
 * does, but not from a buffer before the codec gets to it: NetBSD and Linux
 * load the next buffer's address in the interrupt and fill it afterwards,
 * as the real engine, with its small FIFO, reads it only when it gets
 * there. Taken any earlier, NetBSD's first blocks played what was in its
 * ring before (one stale sample a block). So the engine takes a buffer
 * when the codec has played the one before, and that buffer's TC comes
 * then, when the codec has played it; the registers read as the codec's
 * position: A_LOADED and the address and count of the buffer the codec
 * plays, NA_LOADED while the one after it is loaded.
 *
 * A buffer loaded after the codec ran dry (the driver answered the last
 * TC after the codec had played everything it had, with no next buffer
 * loaded) plays from the load on: the engine, idle, fetches at once, and
 * the codec, in underrun, takes the samples as they come. Its TC comes
 * when it has played, as for any other buffer; the engine takes it from
 * memory at the next audio callback or at that TC, whichever comes first,
 * not in the register write, since NetBSD fills a buffer after it loads
 * its address. Starting it at the next audio callback instead, as before,
 * locked a driver that keeps one buffer loaded into one buffer per
 * callback period: Solaris 10's mixer loads one 5.7 ms buffer per TC, so
 * one late TC left it playing 57% of the time with a 10 ms callback,
 * until the stream ended. The real engine's TC comes when it has fetched
 * the last of the buffer, in 64-byte bursts as the codec's 16-sample
 * FIFO drains, a fraction of a millisecond before the codec has played
 * it; the model raises it when the codec has. Solaris's audiocs takes
 * TC with a zero count as all of the buffer gone to the codec, and waits
 * 1 ms for the engine's FIFO to drain before it resets the engine.
 *
 * The model's TC comes from a timer, which the host may run late. A
 * buffer loaded in answer to a TC that came late plays from its load
 * less that lateness, up to CS4231_LATE_NS (not before the codec ran
 * dry): when the driver would have loaded it had the TC come on time.
 * Otherwise a driver that loads one buffer per TC lost the host's timer
 * latency on every buffer. A buffer loaded within CS4231_LATE_NS of the
 * codec running dry follows on without a gap, whatever made it late: on
 * the chip the driver answers the TC while the FIFO still plays, and an
 * emulated CPU answers later than a real one. Solaris 10's mixer, one
 * buffer per TC after a run dry, answered each TC about 1 ms late in
 * TCG, and its 48 kHz stream played at 41 kHz with a gap each time.
 *
 * The two add up, and a later answer loses only what it is later: a
 * buffer loaded in answer to a TC (within 50 ms of it) plays from when
 * the codec ran dry, or from its load less the TC's lateness (up to
 * CS4231_LATE_NS) and CS4231_LATE_NS more, whichever is later, as the
 * chip leaves a gap of only what the driver was later than its FIFO. A
 * TC's lateness counts from when the codec ran dry, also when the engine
 * took the buffer at its TC timer. A buffer loaded with no TC to answer
 * starts a new stream, from its load (or follows on within CS4231_LATE_NS
 * of the codec running dry, as above).
 *
 * Capture writes what the codec recorded into the current buffer; its TC
 * comes when it is full, and it moves on to the next one at once.
 */

#include "qemu/osdep.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/audio/cs4231-codec.h"
#include "hw/audio/cs4231-ebus.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_device.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "system/dma.h"
#include "trace.h"

/* the ebus DMA engine's CSR */
#define EB_INT_PEND     0x00000001u /* R/O */
#define EB_ERR_PEND     0x00000002u /* R/O, 1 clears */
#define EB_DRAIN        0x00000004u /* R/O */
#define EB_INT_EN       0x00000010u
#define EB_RESET        0x00000080u
#define EB_WRITE        0x00000100u /* to memory */
#define EB_EN_DMA       0x00000200u
#define EB_CYC_PEND     0x00000400u /* R/O */
#define EB_EN_CNT       0x00002000u
#define EB_TC           0x00004000u /* 1 clears */
#define EB_TCI_DIS      0x00800000u
#define EB_EN_NEXT      0x01000000u
#define EB_DMA_ON       0x02000000u /* R/O */
#define EB_A_LOADED     0x04000000u /* R/O */
#define EB_NA_LOADED    0x08000000u /* R/O */
#define EB_DEV_ID       0xc0000000u /* R/O, Solaris's EB2_ID_VALUE */
#define EB_RO           (EB_INT_PEND | EB_ERR_PEND | EB_DRAIN | EB_CYC_PEND | \
                         EB_TC | EB_DMA_ON | EB_A_LOADED | EB_NA_LOADED | \
                         0xf0000000u)

/* the engine's registers */
#define EB_CSR          0x0
#define EB_ADDR         0x4
#define EB_COUNT        0x8

#define EB_PLAY         0
#define EB_CAP          1

typedef struct EbdmaEngine {
    uint32_t csr;           /* the bits that are written */
    uint32_t addr;          /* current address */
    uint32_t count;         /* current count */
    uint32_t next_addr;
    uint32_t next_count;    /* the count register writes it */
    bool a_loaded;
    bool na_loaded;
    bool tc;
    bool err;
    uint32_t taken;         /* playback: bytes taken of the current buffer */
    int64_t tc_at;          /* playback: the TC of the buffer taken last */
    uint32_t done_end;      /* playback: that buffer's end address */
    uint32_t done_len;      /* playback: and its length */
    int64_t take_at;        /* playback: a resumed buffer is taken by then */
    int64_t tc_late;        /* playback: the last TC was raised this late */
    int64_t tc_due;         /* playback: when the codec gets to tc_at's TC */
    int64_t tc_raised;      /* playback: the TC no load has answered, or -1 */
} EbdmaEngine;

/* A buffer loaded this long after the last TC starts a new stream */
#define EB_ANSWER_NS    (NANOSECONDS_PER_SECOND / 20)

OBJECT_DECLARE_SIMPLE_TYPE(CSEbusState, CS4231_EBUS)

struct CSEbusState {
    SysBusDevice parent_obj;

    MemoryRegion codec_mr;
    MemoryRegion dma_mr[2];
    MemoryRegion auxio_mr;
    qemu_irq irq[2];        /* capture, playback */
    PCIDevice *pci_dev;
    AddressSpace *dma_as;
    CS4231Codec codec;
    EbdmaEngine eng[2];     /* playback, capture */
    uint32_t auxio;
    QEMUTimer *tc_timer;    /* raises playback TC when it is due */
};

static uint32_t eb_csr(CSEbusState *s, int n)
{
    EbdmaEngine *e = &s->eng[n];
    uint32_t csr = e->csr | EB_DEV_ID;

    if (e->tc) {
        csr |= EB_TC;
    }
    if (e->err) {
        csr |= EB_ERR_PEND;
    }
    if ((e->tc && !(e->csr & EB_TCI_DIS)) || e->err) {
        csr |= EB_INT_PEND;
    }
    if ((e->csr & (EB_EN_DMA | EB_RESET)) == EB_EN_DMA) {
        csr |= EB_DMA_ON;
    }
    /*
     * Playback: while the codec plays a buffer taken in full (its TC still
     * due), that one is the engine's current buffer and the loaded one is
     * its next
     */
    if (e->a_loaded || e->tc_at >= 0) {
        csr |= EB_A_LOADED;
    }
    if (e->tc_at >= 0 ? e->a_loaded : e->na_loaded) {
        csr |= EB_NA_LOADED;
    }
    return csr;
}

static void eb_update_irq(CSEbusState *s)
{
    for (int n = 0; n < 2; n++) {
        uint32_t csr = eb_csr(s, n);

        qemu_set_irq(s->irq[n == EB_PLAY ? CS4231_EBUS_IRQ_PLAY
                                         : CS4231_EBUS_IRQ_CAPTURE],
                     (csr & EB_INT_PEND) && (csr & EB_INT_EN));
    }
}

static bool eb_go(CSEbusState *s, int n)
{
    return (s->eng[n].csr & (EB_EN_DMA | EB_RESET)) == EB_EN_DMA;
}

/* As the APC: the engine takes samples only when the codec asks */
static bool eb_play_fetch(CSEbusState *s)
{
    return eb_go(s, EB_PLAY) && cs4231_codec_pen(&s->codec);
}

static bool eb_play_active(CSEbusState *s)
{
    return eb_play_fetch(s) && s->eng[EB_PLAY].a_loaded;
}

static void eb_play_update(CSEbusState *s)
{
    cs4231_codec_play_run(&s->codec, eb_play_active(s),
                          qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

static void eb_cap_update(CSEbusState *s)
{
    cs4231_codec_capture_run(&s->codec,
                             eb_go(s, EB_CAP) && cs4231_codec_cen(&s->codec));
}

/*
 * Raise the playback TC when it is due, and set the timer for the next TC
 * or for the take of a resumed buffer
 */
static bool eb_play_irqs(CSEbusState *s)
{
    EbdmaEngine *e = &s->eng[EB_PLAY];
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t next = INT64_MAX;
    bool raised = false;

    if (e->tc_at >= 0 && !(e->csr & EB_RESET)) {
        if (now >= e->tc_at) {
            e->tc = true;
            e->tc_late = now - MIN(e->tc_due, e->tc_at);
            e->tc_raised = now;
            e->tc_at = -1;
            raised = true;
            cs4231_codec_play_irq(&s->codec);
            trace_cs4231_ebus_tc(EB_PLAY, e->done_end, 0);
        } else {
            next = e->tc_at;
        }
    }
    if (e->take_at >= 0) {
        next = MIN(next, e->take_at);
    }
    if (next != INT64_MAX) {
        timer_mod(s->tc_timer, next);
    } else {
        timer_del(s->tc_timer);
    }
    eb_update_irq(s);
    return raised;
}

static void eb_play_feed(void *opaque, int64_t now);

/*
 * The codec got to the next buffer: its TC, and the engine takes the next;
 * or a resumed buffer is due to have been taken in full
 */
static void eb_tc_timer(void *opaque)
{
    CSEbusState *s = opaque;
    EbdmaEngine *e = &s->eng[EB_PLAY];
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    bool take = e->take_at >= 0 && now >= e->take_at;

    if (take) {
        e->take_at = -1;
    }
    if ((eb_play_irqs(s) || take) && s->codec.voice &&
        s->codec.play_running) {
        eb_play_feed(s, now);
    }
}

/* The current buffer is used up: the next one moves in, if loaded */
static void eb_next(EbdmaEngine *e)
{
    if (e->na_loaded) {
        e->addr = e->next_addr;
        e->count = e->next_count;
        e->na_loaded = false;
        e->a_loaded = e->count != 0;
    } else {
        e->a_loaded = false;
    }
    e->taken = 0;
}

/* The last of a playback buffer was taken: its TC when it is played */
static void eb_play_done(CSEbusState *s, int64_t now)
{
    EbdmaEngine *e = &s->eng[EB_PLAY];

    /* the codec has played it then; a take at the TC timer comes later */
    e->tc_due = s->codec.play_end;
    e->tc_at = MAX(s->codec.play_end, now);
    e->take_at = -1;
    e->done_end = e->addr;
    e->done_len = e->taken;
    eb_next(e);
    if (e->a_loaded) {
        trace_cs4231_play_next(e->addr, e->count);
    } else {
        trace_cs4231_play_empty();
    }
    eb_play_irqs(s);
}

static void eb_dma_error(CSEbusState *s, int n)
{
    EbdmaEngine *e = &s->eng[n];

    e->err = true;
    e->a_loaded = false;
    e->na_loaded = false;
    e->count = 0;
    if (n == EB_PLAY) {
        e->tc_at = -1;
        e->take_at = -1;
        timer_del(s->tc_timer);
    }
    eb_update_irq(s);
}

/* Take samples from the playback buffers into the codec's FIFO */
static void eb_play_feed(void *opaque, int64_t now)
{
    CSEbusState *s = opaque;
    EbdmaEngine *e = &s->eng[EB_PLAY];
    uint8_t in[1024];
    uint32_t unit_in, unit_out;
    uint64_t budget;

    budget = cs4231_codec_play_budget(&s->codec, now);
    cs4231_codec_play_units(&s->codec, &unit_in, &unit_out);
    /* nothing of a buffer before the codec gets to it (its TC timer) */
    while (eb_play_fetch(s) && e->a_loaded && e->tc_at < 0) {
        uint32_t units;

        if (e->count < unit_in) {
            /* a partial sample at the end of a buffer: skip it */
            e->addr += e->count;
            e->taken += e->count;
            e->count = 0;
        } else {
            units = MIN(e->count / unit_in, cs4231_codec_play_room(&s->codec));
            units = MIN(units, sizeof(in) / unit_in);
            units = MIN(units, budget);
            if (units == 0) {
                break;
            }
            if (dma_memory_read(s->dma_as, e->addr, in, units * unit_in,
                                MEMTXATTRS_UNSPECIFIED) != MEMTX_OK) {
                trace_cs4231_play_dma_error(e->addr, e->count);
                eb_dma_error(s, EB_PLAY);
                break;
            }
            cs4231_codec_play_push(&s->codec, in, units);
            e->addr += units * unit_in;
            e->count -= units * unit_in;
            e->taken += units * unit_in;
            budget -= units;
        }
        if (e->count == 0) {
            eb_play_done(s, now);
        }
    }
    if (!eb_play_active(s)) {
        cs4231_codec_play_stopped(&s->codec, now);
    }
}

/*
 * Bytes taken but not yet played, at most len: the address and count read
 * at the codec's position, as in cs4231.c
 */
static uint32_t eb_play_back(CSEbusState *s, uint32_t len)
{
    uint32_t unit_in, unit_out, ahead;

    if (!s->codec.voice) {
        return 0;
    }
    cs4231_codec_play_units(&s->codec, &unit_in, &unit_out);
    ahead = cs4231_codec_play_ahead(&s->codec,
                                    qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    return MIN(ahead * unit_in, len);
}

/*
 * The codec recorded len bytes: write them to the capture buffers, with
 * the device marked busy as in cs4231.c
 */
static void eb_capture(void *opaque, const uint8_t *data, uint32_t len)
{
    CSEbusState *s = opaque;
    EbdmaEngine *e = &s->eng[EB_CAP];
    MemReentrancyGuard *g = &DEVICE(s)->mem_reentrancy_guard;
    bool busy = g->engaged_in_io;
    uint32_t n;

    g->engaged_in_io = true;
    while (len && eb_go(s, EB_CAP) && e->a_loaded) {
        n = MIN(len, e->count);
        if (dma_memory_write(s->dma_as, e->addr, data, n,
                             MEMTXATTRS_UNSPECIFIED) != MEMTX_OK) {
            trace_cs4231_capture_dma_error(e->addr, e->count);
            eb_dma_error(s, EB_CAP);
            break;
        }
        e->addr += n;
        e->count -= n;
        data += n;
        len -= n;
        if (e->count == 0) {
            e->tc = true;
            cs4231_codec_capture_irq(&s->codec);
            trace_cs4231_ebus_tc(EB_CAP, e->addr, e->count);
            eb_next(e);
            if (e->a_loaded) {
                trace_cs4231_capture_next(e->addr, e->count);
            } else {
                trace_cs4231_capture_empty();
            }
            eb_update_irq(s);
        }
    }
    g->engaged_in_io = busy;
}

static void eb_reg_written(void *opaque, int reg, uint8_t old)
{
    CSEbusState *s = opaque;

    switch (reg) {
    case CS4231_PFMT:
    case CS4231_ICONF:
        eb_play_update(s);
        eb_cap_update(s);
        break;
    case CS4231_MODE:
    case CS4231_CFMT:
        eb_cap_update(s);
        break;
    }
}

static const CS4231CodecOps eb_codec_ops = {
    .reg_written = eb_reg_written,
    .play_feed = eb_play_feed,
    .capture = eb_capture,
};

/* RESET: the engine drops its buffers and what it took ahead */
static void eb_engine_reset(CSEbusState *s, int n)
{
    EbdmaEngine *e = &s->eng[n];
    bool had = e->a_loaded || e->na_loaded || e->tc_at >= 0;

    e->a_loaded = false;
    e->na_loaded = false;
    e->tc = false;
    e->err = false;
    e->count = 0;
    e->taken = 0;
    e->tc_at = -1;
    e->take_at = -1;
    e->tc_late = 0;
    e->tc_raised = -1;
    if (n == EB_PLAY) {
        timer_del(s->tc_timer);
        if (had) {
            cs4231_codec_play_drop(&s->codec,
                                   qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        }
    }
}

static uint64_t eb_dma_read(CSEbusState *s, int n, hwaddr addr)
{
    EbdmaEngine *e = &s->eng[n];
    bool playing = n == EB_PLAY && e->tc_at >= 0;
    uint32_t back = 0;
    uint32_t val;

    if (playing) {
        /* the codec is in the buffer taken last */
        back = eb_play_back(s, e->done_len);
    } else if (n == EB_PLAY) {
        back = eb_play_back(s, e->taken);
    }
    switch (addr) {
    case EB_CSR:
        val = eb_csr(s, n);
        break;
    case EB_ADDR:
        val = (playing ? e->done_end : e->addr) - back;
        break;
    case EB_COUNT:
        val = (playing ? 0 : e->count) + back;
        break;
    default:
        val = 0;
        break;
    }
    trace_cs4231_ebus_dma_read(n, addr, val);
    return val;
}

static void eb_dma_write(CSEbusState *s, int n, hwaddr addr, uint32_t val)
{
    EbdmaEngine *e = &s->eng[n];
    bool was_running;
    int64_t now, end, late, slack;
    bool feed;

    trace_cs4231_ebus_dma_write(n, addr, val);
    if (n == EB_PLAY) {
        /* a TC that is due, and what follows it, before the write */
        eb_tc_timer(s);
    }
    was_running = s->codec.play_running;
    switch (addr) {
    case EB_CSR:
        if (val & EB_TC) {
            e->tc = false;
        }
        if (val & EB_ERR_PEND) {
            e->err = false;
        }
        e->csr = val & ~EB_RO;
        if (val & EB_RESET) {
            eb_engine_reset(s, n);
        }
        break;
    case EB_ADDR:
        if (!e->a_loaded) {
            e->addr = val;
            e->count = e->next_count;
            e->a_loaded = e->count != 0;
            e->taken = 0;
            if (e->a_loaded) {
                trace_cs4231_ebus_load(n, 0, e->addr, e->count);
            }
        } else if (e->csr & EB_EN_NEXT) {
            e->next_addr = val;
            e->na_loaded = e->next_count != 0;
            trace_cs4231_ebus_load(n, 1, val, e->next_count);
        } else {
            /* no chaining: the address replaces the current one */
            e->addr = val;
            e->count = e->next_count;
            e->a_loaded = e->count != 0;
            e->taken = 0;
        }
        break;
    case EB_COUNT:
        e->next_count = val & 0xffffff;
        break;
    default:
        return;
    }
    if (n == EB_PLAY) {
        now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        end = s->codec.play_end;
        feed = addr == EB_ADDR && now < end;
        eb_play_update(s);
        /*
         * Loaded while the codec still plays the end of the last buffer:
         * take it now, for the codec to go on without a gap (cs4231.c)
         */
        if (feed && s->codec.voice && s->codec.play_running) {
            eb_play_feed(s, now);
        } else if (addr == EB_ADDR && !was_running && s->codec.voice &&
                   s->codec.play_running && e->tc_at < 0) {
            /*
             * Loaded after the codec ran dry: its TC comes when it has
             * played, not a callback period on (above). It is taken at
             * the next callback or by then. Loaded within CS4231_LATE_NS
             * of the codec running dry, it follows on from there without
             * a gap: on the chip the TC comes when the engine has fetched
             * the last of the buffer, before the codec has played it, and
             * the driver answers in the FIFO's time; an emulated CPU takes
             * longer (a Solaris 10 guest about 1 ms), and a gap each time
             * played its one-buffer-per-TC stream at 85% of its rate.
             * In answer to a TC the driver has CS4231_LATE_NS from when
             * it saw the TC, which the host may have raised late (up to
             * CS4231_LATE_NS of that counts): loaded later, it leaves a
             * gap of only what it was later than that. Making the gap
             * all of the answer's time once it was over the window lost
             * 2 ms more for an answer 2.1 ms late than for one 1.9 ms
             * late: Solaris 10's mixer played 97.2-98.9% of its rate in
             * the lab that way, 99.2-99.8% with only the late part lost.
             * A load with no TC to answer (none raised since the last
             * load, or the last over 50 ms ago) starts a new stream from
             * its load.
             */
            slack = 0;
            if (e->tc_raised >= 0 && now - e->tc_raised <= EB_ANSWER_NS) {
                slack = CS4231_LATE_NS + MIN(e->tc_late, CS4231_LATE_NS);
            } else if (now - end <= CS4231_LATE_NS) {
                slack = CS4231_LATE_NS;
            }
            late = MIN(MAX(now - end, 0), slack);
            e->take_at = cs4231_codec_play_resume(&s->codec, now - late,
                                                  e->count);
            trace_cs4231_ebus_resume(e->addr, e->count, e->tc_late);
            e->tc_late = 0;
            e->tc_raised = -1;
        }
        eb_play_irqs(s);
    } else {
        eb_cap_update(s);
        eb_update_irq(s);
    }
}

static uint64_t eb_pdma_read(void *opaque, hwaddr addr, unsigned size)
{
    return eb_dma_read(opaque, EB_PLAY, addr);
}

static void eb_pdma_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    eb_dma_write(opaque, EB_PLAY, addr, val);
}

static uint64_t eb_cdma_read(void *opaque, hwaddr addr, unsigned size)
{
    return eb_dma_read(opaque, EB_CAP, addr);
}

static void eb_cdma_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    eb_dma_write(opaque, EB_CAP, addr, val);
}

static const MemoryRegionOps eb_dma_ops[2] = {
    {
        .read = eb_pdma_read,
        .write = eb_pdma_write,
        .endianness = DEVICE_LITTLE_ENDIAN,
        .impl = { .min_access_size = 4, .max_access_size = 4 },
        .valid = { .min_access_size = 1, .max_access_size = 4 },
    }, {
        .read = eb_cdma_read,
        .write = eb_cdma_write,
        .endianness = DEVICE_LITTLE_ENDIAN,
        .impl = { .min_access_size = 4, .max_access_size = 4 },
        .valid = { .min_access_size = 1, .max_access_size = 4 },
    },
};

/* The codec's four registers, 4 bytes apart; the drivers read bytes */
static uint64_t eb_codec_read(void *opaque, hwaddr addr, unsigned size)
{
    CSEbusState *s = opaque;

    return cs4231_codec_read(&s->codec, (addr >> 2) & 3);
}

static void eb_codec_write(void *opaque, hwaddr addr, uint64_t val,
                           unsigned size)
{
    CSEbusState *s = opaque;

    cs4231_codec_write(&s->codec, (addr >> 2) & 3, val & 0xff);
}

static const MemoryRegionOps eb_codec_ops_mr = {
    .read = eb_codec_read,
    .write = eb_codec_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = { .min_access_size = 1, .max_access_size = 1 },
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/* auxio: bit 0 powers the codec down; kept, nothing else */
static uint64_t eb_auxio_read(void *opaque, hwaddr addr, unsigned size)
{
    return CS4231_EBUS(opaque)->auxio;
}

static void eb_auxio_write(void *opaque, hwaddr addr, uint64_t val,
                           unsigned size)
{
    CS4231_EBUS(opaque)->auxio = val;
}

static const MemoryRegionOps eb_auxio_ops = {
    .read = eb_auxio_read,
    .write = eb_auxio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = { .min_access_size = 4, .max_access_size = 4 },
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

static void eb_reset(DeviceState *d)
{
    CSEbusState *s = CS4231_EBUS(d);

    cs4231_codec_reset(&s->codec);
    memset(s->eng, 0, sizeof(s->eng));
    s->eng[EB_PLAY].tc_at = -1;
    s->eng[EB_CAP].tc_at = -1;
    s->eng[EB_PLAY].take_at = -1;
    s->eng[EB_CAP].take_at = -1;
    s->eng[EB_PLAY].tc_raised = -1;
    s->eng[EB_CAP].tc_raised = -1;
    s->auxio = 0;
    timer_del(s->tc_timer);
    eb_play_update(s);
    eb_cap_update(s);
    eb_update_irq(s);
}

static int eb_post_load(void *opaque, int version_id)
{
    CSEbusState *s = opaque;

    if (s->codec.fifo_len > CS4231_FIFO || s->codec.fifo_len % 2) {
        return -EINVAL;
    }
    cs4231_codec_post_load(&s->codec);
    /*
     * not migrated: a resumed buffer is taken at the next callback, one
     * loaded after a late TC plays from its load, and a TC still due is
     * late from when it is due
     */
    s->eng[EB_PLAY].take_at = -1;
    s->eng[EB_PLAY].tc_late = 0;
    s->eng[EB_PLAY].tc_due = s->eng[EB_PLAY].tc_at;
    s->eng[EB_PLAY].tc_raised = -1;
    eb_play_update(s);
    eb_cap_update(s);
    eb_play_irqs(s);
    return 0;
}

static const VMStateDescription vmstate_ebdma = {
    .name = "cs4231-ebus/dma",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(csr, EbdmaEngine),
        VMSTATE_UINT32(addr, EbdmaEngine),
        VMSTATE_UINT32(count, EbdmaEngine),
        VMSTATE_UINT32(next_addr, EbdmaEngine),
        VMSTATE_UINT32(next_count, EbdmaEngine),
        VMSTATE_BOOL(a_loaded, EbdmaEngine),
        VMSTATE_BOOL(na_loaded, EbdmaEngine),
        VMSTATE_BOOL(tc, EbdmaEngine),
        VMSTATE_BOOL(err, EbdmaEngine),
        VMSTATE_UINT32(taken, EbdmaEngine),
        VMSTATE_INT64(tc_at, EbdmaEngine),
        VMSTATE_UINT32(done_end, EbdmaEngine),
        VMSTATE_UINT32(done_len, EbdmaEngine),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_cs4231_ebus = {
    .name = "cs4231-ebus",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = eb_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(codec.regs, CSEbusState, CS4231_REGS),
        VMSTATE_UINT8_ARRAY(codec.dregs, CSEbusState, CS4231_DREGS),
        VMSTATE_STRUCT_ARRAY(eng, CSEbusState, 2, 1, vmstate_ebdma,
                             EbdmaEngine),
        VMSTATE_UINT32(auxio, CSEbusState),
        VMSTATE_INT64(codec.play_end, CSEbusState),
        VMSTATE_UINT32(codec.fifo_len, CSEbusState),
        VMSTATE_INT16_ARRAY(codec.fifo, CSEbusState, CS4231_FIFO / 2),
        VMSTATE_END_OF_LIST()
    }
};

static void cs4231_ebus_init(Object *obj)
{
    CSEbusState *s = CS4231_EBUS(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->codec_mr, obj, &eb_codec_ops_mr, s,
                          "cs4231-ebus-codec", 0x100);
    memory_region_init_io(&s->dma_mr[EB_PLAY], obj, &eb_dma_ops[EB_PLAY], s,
                          "cs4231-ebus-pdma", 0x10);
    memory_region_init_io(&s->dma_mr[EB_CAP], obj, &eb_dma_ops[EB_CAP], s,
                          "cs4231-ebus-cdma", 0x10);
    memory_region_init_io(&s->auxio_mr, obj, &eb_auxio_ops, s,
                          "cs4231-ebus-auxio", 4);
    sysbus_init_mmio(sbd, &s->codec_mr);
    sysbus_init_mmio(sbd, &s->dma_mr[EB_PLAY]);
    sysbus_init_mmio(sbd, &s->dma_mr[EB_CAP]);
    sysbus_init_mmio(sbd, &s->auxio_mr);
    sysbus_init_irq(sbd, &s->irq[CS4231_EBUS_IRQ_CAPTURE]);
    sysbus_init_irq(sbd, &s->irq[CS4231_EBUS_IRQ_PLAY]);
    cs4231_codec_init(&s->codec, &eb_codec_ops, s);
    s->tc_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, eb_tc_timer, s);
    s->eng[EB_PLAY].tc_at = -1;
    s->eng[EB_CAP].tc_at = -1;
    s->eng[EB_PLAY].take_at = -1;
    s->eng[EB_CAP].take_at = -1;
    s->eng[EB_PLAY].tc_raised = -1;
    s->eng[EB_CAP].tc_raised = -1;
}

static void cs4231_ebus_finalize(Object *obj)
{
    CSEbusState *s = CS4231_EBUS(obj);

    timer_free(s->tc_timer);
    cs4231_codec_finalize(&s->codec);
}

static void cs4231_ebus_realize(DeviceState *dev, Error **errp)
{
    CSEbusState *s = CS4231_EBUS(dev);

    if (!s->pci_dev) {
        error_setg(errp, "cs4231-ebus: the 'pci-dev' link is not set");
        return;
    }
    s->dma_as = pci_device_iommu_address_space(s->pci_dev);
    cs4231_codec_realize(&s->codec);
}

static const Property cs4231_ebus_properties[] = {
    DEFINE_AUDIO_PROPERTIES(CSEbusState, codec.audio_be),
    DEFINE_PROP_LINK("pci-dev", CSEbusState, pci_dev, TYPE_PCI_DEVICE,
                     PCIDevice *),
};

static void cs4231_ebus_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = cs4231_ebus_realize;
    device_class_set_legacy_reset(dc, eb_reset);
    device_class_set_props(dc, cs4231_ebus_properties);
    dc->vmsd = &vmstate_cs4231_ebus;
    dc->user_creatable = false;
    set_bit(DEVICE_CATEGORY_SOUND, dc->categories);
}

static const TypeInfo cs4231_ebus_info = {
    .name          = TYPE_CS4231_EBUS,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CSEbusState),
    .instance_init = cs4231_ebus_init,
    .instance_finalize = cs4231_ebus_finalize,
    .class_init    = cs4231_ebus_class_init,
};

static void cs4231_ebus_register_types(void)
{
    type_register_static(&cs4231_ebus_info);
}

type_init(cs4231_ebus_register_types)
